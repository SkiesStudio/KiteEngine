#include "RenderGraphInternal.hpp"

namespace Kite {
    void RenderGraph::PrepareForQueueSwitch() {
        if (m_PassOpen && m_PassObserver && m_ActiveCommands && m_ActivePass < m_Passes.size()) {
            m_PassObserver->OnPassEnd(m_Passes[m_ActivePass].Name, *m_ActiveCommands);
        }
        m_PassOpen = false;
        m_ActiveCommands = nullptr;
        if (m_Commands) {
            RHI::RHIDevice::Get().GetResources().ClearAccessValidator(m_Commands, this);
            m_Commands = nullptr;
            m_CommandLease = {};
        }
    }

    bool RenderGraph::PrepareTexturesForComputeQueue(uint32_t startPassIndex, RHI::RHICommandBuffer& graphicsCommands, bool* outEmittedWork) {
        if (outEmittedWork) *outEmittedWork = false;
        if (!m_Compiled) return false;
        if (graphicsCommands.GetQueueType() != RHI::RHIQueueType::Graphics) return true;
        if (!graphicsCommands.IsRecording()) return false;

        size_t livePos = m_LivePassOrder.size();
        for (size_t idx = 0; idx < m_LivePassOrder.size(); ++idx) {
            if (m_LivePassOrder[idx] == startPassIndex) {
                livePos = idx;
                break;
            }
        }
        if (livePos >= m_LivePassOrder.size()) return true;

        auto& resources = RHI::RHIDevice::Get().GetResources();
        std::vector<bool> seenTextures(m_Textures.size(), false);
        struct PendingTex {
            nri::Texture* Native = nullptr;
            RHI::RHIResourceLease Lease;
            RHI::RHIResourceLayout Layout = RHI::RHIResourceLayout::Undefined;
            RHI::RHISubresourceRange Subresource{};
        };
        std::vector<PendingTex> pending;
        std::vector<nri::Texture*> allComputeTextures;
        std::vector<RHI::RHIResourceLayout> allComputeLayouts;

        for (size_t pos = livePos; pos < m_LivePassOrder.size(); ++pos) {
            const uint32_t pIdx = m_LivePassOrder[pos];
            if (GetEffectivePassQueue(pIdx) != PassQueue::AsyncCompute) break;
            for (const auto& use : m_Passes[pIdx].Uses) {
                if (use.Texture >= m_Textures.size() || seenTextures[use.Texture]) continue;
                seenTextures[use.Texture] = true;
                const bool computeCompatible =
                    use.Layout == RHI::RHIResourceLayout::ShaderResource ||
                    use.Layout == RHI::RHIResourceLayout::ShaderResourceStorage ||
                    use.Layout == RHI::RHIResourceLayout::CopySource ||
                    use.Layout == RHI::RHIResourceLayout::CopyDest;
                if (!computeCompatible) continue;
                const auto& tex = m_Textures[use.Texture];
                if (!tex.Native || !tex.Lease.IsLive()) continue;
                allComputeTextures.push_back(tex.Native);
                allComputeLayouts.push_back(use.Layout);
                if (resources.NeedsGraphicsQueueTransition(
                        graphicsCommands.GetNative(),
                        tex.Native,
                        use.Subresource.MipOffset, use.Subresource.MipNum,
                        use.Subresource.LayerOffset, use.Subresource.LayerNum,
                        use.Subresource.Planes,
                        RHI::ToNRILayout(use.Layout))) {
                    pending.push_back({tex.Native, tex.Lease, use.Layout, use.Subresource});
                }
            }
        }

        if (allComputeTextures.empty() && pending.empty()) return true;

        const auto commandLease = graphicsCommands.AcquireLease();
        bool emittedAlias = false;
        bool hookRan = false;
        if (m_Transient && m_Transient->ScopeActive && !allComputeTextures.empty()) {
            const auto cmdHandle = commandLease.GetHandle();
            if (std::find(m_Transient->KeptAliveCommandHandles.begin(),
                          m_Transient->KeptAliveCommandHandles.end(),
                          cmdHandle) == m_Transient->KeptAliveCommandHandles.end()) {
                if (!m_Transient->Scope.KeepAliveAll(graphicsCommands)) {
                    return Fail("PrepareTexturesForComputeQueue: transient KeepAliveAll failed");
                }
                m_Transient->KeptAliveCommandHandles.push_back(cmdHandle);
            }
            if (!m_Transient->Scope.EmitAliasesForTextures(graphicsCommands, allComputeTextures, allComputeLayouts, &emittedAlias)) {
                return Fail("PrepareTexturesForComputeQueue: transient texture alias barrier failed: " + m_Transient->Scope.GetError());
            }
        }
        if (m_PrePassAliasHook && !allComputeTextures.empty()) {
            if (!m_PrePassAliasHook(GetPassName(startPassIndex), allComputeTextures, allComputeLayouts, graphicsCommands)) {
                return Fail("PrepareTexturesForComputeQueue: pre-pass alias hook failed");
            }
            hookRan = true;
        }

        RHI::RHIBarrierGroup group;
        for (const auto& item : pending) {
            if (!graphicsCommands.KeepAlive(item.Lease)) {
                return Fail("PrepareTexturesForComputeQueue: dead texture lease");
            }
            group.AddTexture(item.Native, RHI::RHIResourceLayout::Undefined, item.Layout, item.Subresource);
        }
        if (!group.IsEmpty()) {
            graphicsCommands.PipelineBarrier(group);
            if (!graphicsCommands.IsRecording()) {
                return Fail("PrepareTexturesForComputeQueue: barrier recording failed");
            }
        }
        if (outEmittedWork) {
            *outEmittedWork = emittedAlias || !pending.empty() || hookRan;
        }
        return true;
    }

    bool RenderGraph::BeginPass(std::string_view name, RHI::RHICommandBuffer& commands) {
        if (!m_Compiled || m_NextPass >= m_LivePassOrder.size())
            return Fail("Pass recording differs from compiled order: " + std::string(name));
        const uint32_t passIndex = m_LivePassOrder[m_NextPass];
        if (m_Passes[passIndex].Name != name)
            return Fail("Pass recording differs from compiled order: " + std::string(name));

        if (m_PassOpen && m_PassObserver && m_ActiveCommands && m_ActivePass < m_Passes.size()) {
            m_PassObserver->OnPassEnd(m_Passes[m_ActivePass].Name, *m_ActiveCommands);
        }
        m_PassOpen = false;
        const auto commandLease = commands.AcquireLease();
        const auto* native = commands.GetNative();
        m_ActivePass = passIndex;

        if (m_Transient && m_Transient->ScopeActive) {
            const auto cmdHandle = commandLease.GetHandle();
            if (std::find(m_Transient->KeptAliveCommandHandles.begin(),
                          m_Transient->KeptAliveCommandHandles.end(),
                          cmdHandle) == m_Transient->KeptAliveCommandHandles.end()) {
                if (!m_Transient->Scope.KeepAliveAll(commands)) {
                    return Fail(std::string(name) + ": transient KeepAliveAll failed");
                }
                m_Transient->KeptAliveCommandHandles.push_back(cmdHandle);
            }
        }

        if (std::find(m_RecordedCommandPointers.begin(), m_RecordedCommandPointers.end(), native) == m_RecordedCommandPointers.end()) {
            m_RecordedCommandPointers.push_back(native);
            m_RecordedCommandLeases.push_back(commandLease);
        }

        const bool needTextureAliasHook = (m_PrePassAliasHook || (m_Transient && m_Transient->ScopeActive));
        const bool needBufferAliasHook = (m_PrePassBufferAliasHook || (m_Transient && m_Transient->ScopeActive));

        if (m_Commands && m_Commands != native) {
            RHI::RHIDevice::Get().GetResources().ClearAccessValidator(m_Commands, this);
        } else if (m_ValidateBindings && (needTextureAliasHook || needBufferAliasHook)) {
            if (m_Commands) RHI::RHIDevice::Get().GetResources().ClearAccessValidator(native, this);
        }

        auto& scratch = EnsureScratch();
        if (needTextureAliasHook) {
            scratch.PassTextures.clear();
            scratch.PassLayouts.clear();
            scratch.PassTextures.reserve(m_Passes[passIndex].Uses.size());
            scratch.PassLayouts.reserve(m_Passes[passIndex].Uses.size());
            for (const auto& use : m_Passes[passIndex].Uses) {
                scratch.PassTextures.push_back(m_Textures[use.Texture].Native);
                scratch.PassLayouts.push_back(use.Layout);
            }
            if (m_Transient && m_Transient->ScopeActive &&
                !m_Transient->Scope.EmitAliasesForTextures(commands, scratch.PassTextures, scratch.PassLayouts)) {
                return Fail(std::string(name) + ": transient texture alias barrier failed: " + m_Transient->Scope.GetError());
            }
            if (m_PrePassAliasHook && !m_PrePassAliasHook(name, scratch.PassTextures, scratch.PassLayouts, commands)) {
                return Fail(std::string(name) + ": transient alias barrier failed");
            }
        }

        auto& resources = RHI::RHIDevice::Get().GetResources();
        if (needBufferAliasHook && !m_Passes[passIndex].Buffers.empty()) {
            scratch.PassBuffers.clear();
            scratch.PassAccesses.clear();
            scratch.PassBuffers.reserve(m_Passes[passIndex].Buffers.size());
            scratch.PassAccesses.reserve(m_Passes[passIndex].Buffers.size());
            for (const auto& use : m_Passes[passIndex].Buffers) {
                for (nri::Buffer* buf : resources.GetCachedBuffers(use.Lease)) {
                    if (!buf) continue;
                    scratch.PassBuffers.push_back(buf);
                    scratch.PassAccesses.push_back(use.Access);
                    break;
                }
            }
            if (m_Transient && m_Transient->ScopeActive &&
                !m_Transient->Scope.EmitAliasesForBuffers(commands, scratch.PassBuffers, scratch.PassAccesses)) {
                return Fail(std::string(name) + ": transient buffer alias barrier failed: " + m_Transient->Scope.GetError());
            }
            if (m_PrePassBufferAliasHook && !m_PrePassBufferAliasHook(name, scratch.PassBuffers, scratch.PassAccesses, commands)) {
                return Fail(std::string(name) + ": transient buffer alias barrier failed");
            }
        }

        if (m_ValidateBindings) {
            if (!resources.SetAccessValidator(native, this,
                [this](const RHI::RHIResourceAccess& input) { return Validate(input); }))
                return Fail(std::string(name) + ": command access scope unavailable");
        } else if (m_Commands != native) {
            if (!resources.SetGraphScope(native, this))
                return Fail(std::string(name) + ": command access scope unavailable");
        }
        m_Commands = native;
        m_CommandLease = commandLease;
        auto& barrierGroup = scratch.BarrierGroup;
        barrierGroup.Clear();
        for (const auto& use : m_Passes[passIndex].Uses) {
            auto& texture = m_Textures[use.Texture];
            if (!texture.Native) return Fail(std::string(name) + ": missing physical texture: " + texture.Name);
            if (!texture.Lease.IsLive() || !commands.KeepAlive(texture.Lease))
                return Fail(std::string(name) + ": dead texture generation: " + texture.Name);
            // Undefined is a request to consult the device's transactional state
            // journal, not an instruction to discard an already written image.
            barrierGroup.AddTexture(texture.Native, RHI::RHIResourceLayout::Undefined, use.Layout, use.Subresource);
        }
        scratch.SeenBuffers.clear();
        for (const auto& use : m_Passes[passIndex].Buffers) {
            auto makeTag = [&]() -> std::string {
                return use.Name.empty() ? std::string{} : (" (" + use.Name + ")");
            };
            if (!use.Lease.IsLive())
                return Fail(std::string(name) + ": dead buffer generation" + makeTag());
            if (use.Access == RHI::RHIAccess::ConstantBuffer && resources.IsHostBackedBuffer(use.Lease)) {
                // Host-upload pass uniforms are frequently updated via RHIBuffer::UpdateData
                // immediately after BeginPass; SetRootDescriptor / DeclareDescriptorRead retains
                // their lease cleanly at bind time without forcing an in-use reallocation here.
                continue;
            }
            if (!commands.KeepAlive(use.Lease))
                return Fail(std::string(name) + ": dead buffer generation" + makeTag());
            const auto writeMask = RHI::RHIAccess::CopyDest | RHI::RHIAccess::ShaderResourceStorage |
                RHI::RHIAccess::AccelerationStructureWrite | RHI::RHIAccess::Scratch;
            const auto initialAccess = ((use.Access & writeMask) != RHI::RHIAccess::None)
                ? (use.Access & writeMask)
                : use.Access;
            const auto afterStage = (use.StageOverride != RHI::RHIPipelineStage::None &&
                                     initialAccess == use.Access)
                ? use.StageOverride
                : RHI::GetDefaultStageForBufferAccess(initialAccess);
            for (nri::Buffer* buf : resources.GetCachedBuffers(use.Lease)) {
                if (!buf) continue;
                if (std::find(scratch.SeenBuffers.begin(), scratch.SeenBuffers.end(), buf) != scratch.SeenBuffers.end()) continue;
                scratch.SeenBuffers.push_back(buf);
                barrierGroup.AddBuffer(buf, RHI::RHIAccess::None, initialAccess, RHI::RHIPipelineStage::None, afterStage);
            }
        }
        if (!barrierGroup.IsEmpty()) {
            ++m_CompileStats.BatchedBarrierGroups;
            m_CompileStats.EmittedTextureBarriers += static_cast<uint32_t>(barrierGroup.GetTextureCount());
            m_CompileStats.EmittedBufferBarriers += static_cast<uint32_t>(barrierGroup.GetBufferCount());
            commands.PipelineBarrier(barrierGroup);
            if (!commands.IsRecording())
                return Fail(std::string(name) + ": pre-pass barrier recording failed");
        }
        ++m_NextPass;
        m_ActiveCommands = &commands;
        m_PassOpen = true;
        if (m_PassObserver) {
            m_PassObserver->OnPassBegin(m_Passes[m_ActivePass].Name, commands);
        }
        return true;
    }

    bool RenderGraph::DeclareDescriptorRead(const void* descriptor, RHI::RHICommandBuffer& commands) {
        if (!m_Compiled || m_NextPass == 0 || m_NextPass > m_LivePassOrder.size() || !descriptor ||
            !m_CommandLease || m_CommandLease.GetHandle() != commands.AcquireLease().GetHandle())
            return Fail("Descriptor read declared outside an active graph pass");
        // The graph owns the dependency/lifetime edge here.  Descriptor
        // resources may be declared while a graphics rendering scope is
        // active, so do not inject an implicit barrier from this helper;
        // texture layout transitions remain the graph's declared Use entries.
        auto lease = RHI::RHIDevice::Get().GetResources().AcquireNative(descriptor);
        if (!lease.IsLive() || !commands.KeepAlive(lease))
            return Fail("Descriptor read could not retain its transitive resource leases");
        return true;
    }

    RHI::RHITexture* RenderGraph::GetTransientTexture(Resource texture) const {
        if (!m_Transient || !m_Transient->ScopeActive || texture >= m_Textures.size()) return nullptr;
        const auto& tex = m_Textures[texture];
        if (!tex.IsTransient || tex.TransientSlot >= m_Transient->TextureToTGraph.size()) return nullptr;
        const auto tgId = m_Transient->TextureToTGraph[tex.TransientSlot];
        return tgId == UINT32_MAX ? nullptr : m_Transient->Scope.GetTexture(tgId);
    }

    RHI::RHIBuffer* RenderGraph::GetTransientBuffer(BufferResource buffer) const {
        if (!m_Transient || !m_Transient->ScopeActive || buffer >= m_Transient->BufferToTGraph.size()) return nullptr;
        const auto tgId = m_Transient->BufferToTGraph[buffer];
        return tgId == UINT32_MAX ? nullptr : m_Transient->Scope.GetBuffer(tgId);
    }

} // namespace Kite
