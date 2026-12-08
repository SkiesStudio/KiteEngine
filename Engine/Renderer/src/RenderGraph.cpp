#include "RenderGraphInternal.hpp"

namespace Kite {
    RenderGraph::RenderGraph() = default;
    RenderGraph::~RenderGraph() {
        EndRecording();
    }

    RenderGraph::TransientState& RenderGraph::EnsureTransient() {
        if (!m_Transient) {
            m_Transient = std::make_unique<TransientState>();
        }
        return *m_Transient;
    }

    RenderGraph::CompileScratch& RenderGraph::EnsureScratch() {
        if (!m_CompileScratch) {
            m_CompileScratch = std::make_unique<CompileScratch>();
        }
        return *m_CompileScratch;
    }

    void RenderGraph::Reset() {
        EndRecording();
        m_BackendPolicy = nullptr;
        m_PassObserver = nullptr;
        m_PrePassAliasHook = {};
        m_PrePassBufferAliasHook = {};
        m_ActiveCommands = nullptr;
        m_PassOpen = false;
        auto& scratch = EnsureScratch();
        for (size_t i = m_Textures.size(); i > 0u; --i) {
            auto& t = m_Textures[i - 1u];
            t.Name.clear();
            t.Native = nullptr;
            t.Defined = false;
            t.Lease.Reset();
            t.IsTransient = false;
            t.TransientSlot = UINT32_MAX;
            scratch.TexturePool.push_back(std::move(t));
        }
        m_Textures.clear();
        for (size_t i = m_Passes.size(); i > 0u; --i) {
            auto& p = m_Passes[i - 1u];
            p.Name.clear();
            p.NameHash = 0;
            p.Uses.clear();
            p.Required.clear();
            p.Dependencies.clear();
            p.DataDependencies.clear();
            p.Buffers.clear();
            p.RequiredFeatures.clear();
            p.RequestedQueue = PassQueue::Graphics;
            p.EffectiveQueue = PassQueue::Graphics;
            p.Culled = false;
            scratch.PassPool.push_back(std::move(p));
        }
        m_Passes.clear();
        m_LivePassOrder.clear();
        m_OutputTextures.clear();
        m_OutputBuffers.clear();
        m_OutputBufferHandles.clear();
        m_SideEffectPassNames.clear();
        m_SideEffectPassHashes.clear();
        m_EnableDeadPassCulling = false;
        m_ViewKindValue = 0;
        m_AsyncComputeOverride.reset();
        m_AsyncCopyOverride.reset();
        m_CrossQueueSyncs.clear();
        m_CompileStats = {};
        if (m_Transient) {
            m_Transient->Reset();
        }
        m_Error.clear();
        m_NextPass = m_ActivePass = 0;
        m_Compiled = m_Sealed = false;
    }

    void RenderGraph::EndRecording() {
        if (m_PassOpen && m_PassObserver && m_ActiveCommands && m_ActivePass < m_Passes.size()) {
            m_PassObserver->OnPassEnd(m_Passes[m_ActivePass].Name, *m_ActiveCommands);
        }
        m_PassOpen = false;
        m_ActiveCommands = nullptr;
        if (m_Commands && !IsComplete()) Fail("Incomplete graph recording cannot become executable");
        auto& resources = RHI::RHIDevice::Get().GetResources();
        if (m_Commands) resources.ClearAccessValidator(m_Commands, this);
        for (const void* cmdPtr : m_RecordedCommandPointers) {
            if (cmdPtr) resources.ClearAccessValidator(cmdPtr, this);
        }
        m_Commands = nullptr;
        m_CommandLease.Reset();
        m_RecordedCommandPointers.clear();
        m_RecordedCommandLeases.clear();
    }

    void RenderGraph::SetViewKind(RenderViewKind kind) {
        m_ViewKindValue = static_cast<uint8_t>(kind);
    }

    void RenderGraph::BindTransientCache(RenderTransientCache* cache,
                                         const RHI::RHIViewTargetDesc& targetDesc,
                                         uint64_t targetGeneration,
                                         TransientAllocationMode mode,
                                         uint64_t graphSignature) {
        auto& ts = EnsureTransient();
        ts.ExternalCache = cache;
        ts.TargetDesc = targetDesc;
        ts.TargetGeneration = targetGeneration ? targetGeneration : 1ull;
        ts.HasBoundCache = (cache != nullptr);
        ts.Mode = mode;
        ts.CallerSignature = graphSignature;
    }

    void RenderGraph::MarkOutput(Resource texture) {
        if (std::find(m_OutputTextures.begin(), m_OutputTextures.end(), texture) == m_OutputTextures.end()) {
            m_OutputTextures.push_back(texture);
        }
        m_EnableDeadPassCulling = true;
    }

    void RenderGraph::MarkBufferOutput(BufferResource buffer) {
        if (std::find(m_OutputBuffers.begin(), m_OutputBuffers.end(), buffer) == m_OutputBuffers.end()) {
            m_OutputBuffers.push_back(buffer);
        }
        m_EnableDeadPassCulling = true;
    }

    void RenderGraph::MarkBufferHandleOutput(RHI::RHIResourceHandle handle) {
        if (!handle) return;
        if (std::find(m_OutputBufferHandles.begin(), m_OutputBufferHandles.end(), handle) == m_OutputBufferHandles.end()) {
            m_OutputBufferHandles.push_back(handle);
        }
        m_EnableDeadPassCulling = true;
    }

    void RenderGraph::MarkAccelerationStructureHandleOutput(RHI::RHIResourceHandle handle) {
        MarkBufferHandleOutput(handle);
    }

    void RenderGraph::MarkPassSideEffect(std::string_view passName) {
        if (passName.empty()) return;
        const uint64_t h = HashPassName(passName);
        for (size_t i = 0; i < m_SideEffectPassNames.size(); ++i) {
            if (m_SideEffectPassHashes[i] == h && m_SideEffectPassNames[i] == passName) {
                m_EnableDeadPassCulling = true;
                return;
            }
        }
        m_SideEffectPassNames.emplace_back(passName);
        m_SideEffectPassHashes.push_back(h);
        m_EnableDeadPassCulling = true;
    }

    void RenderGraph::SetEnableDeadPassCulling(bool enable) {
        m_EnableDeadPassCulling = enable;
    }

    bool RenderGraph::RequirePassFeatures(std::string_view name, std::vector<BackendFeature> features) {
        if (m_Sealed) return Fail("Feature declaration after graph compile");
        const uint64_t h = HashPassName(name);
        auto pass = std::find_if(m_Passes.begin(), m_Passes.end(), [&](const auto& p) { return p.NameHash == h && p.Name == name; });
        if (pass == m_Passes.end()) return Fail(std::string(name) + ": feature declaration references unknown pass");
        for (BackendFeature f : features) {
            if (std::find(pass->RequiredFeatures.begin(), pass->RequiredFeatures.end(), f) == pass->RequiredFeatures.end()) {
                pass->RequiredFeatures.push_back(f);
            }
        }
        return true;
    }

    bool RenderGraph::DeclareBuffer(std::string_view name, RHI::RHIResourceLease lease, RHI::RHIAccess access, Access mode, bool defined, std::string resourceName, RHI::RHIPipelineStage stageOverride) {
        if (m_Sealed) return Fail("Buffer declaration after graph compile");
        const uint64_t h = HashPassName(name);
        auto pass = std::find_if(m_Passes.begin(), m_Passes.end(), [&](const auto& p) { return p.NameHash == h && p.Name == name; });
        auto makeTag = [&]() -> std::string {
            return resourceName.empty() ? std::string{} : (" (" + resourceName + ")");
        };
        if (pass == m_Passes.end() || !lease.IsLive() || access == RHI::RHIAccess::None)
            return Fail(std::string(name) + ": invalid buffer input" + makeTag());
        for (auto& use : pass->Buffers) if (use.Lease.GetHandle() == lease.GetHandle()) {
            if (use.Mode != mode) return Fail(std::string(name) + ": conflicting buffer access" + makeTag());
            use.Access |= access;
            if (stageOverride != RHI::RHIPipelineStage::None) {
                use.StageOverride = (use.StageOverride == RHI::RHIPipelineStage::None)
                    ? stageOverride
                    : (use.StageOverride | stageOverride);
            }
            if (use.Name.empty() && !resourceName.empty()) use.Name = std::move(resourceName);
            return true;
        }
        pass->Buffers.push_back({std::move(lease), access, mode, defined, std::move(resourceName), UINT32_MAX, false, stageOverride});
        return true;
    }

    bool RenderGraph::DeclareAccelerationStructure(std::string_view name,
                                                   RHI::RHIResourceLease accelerationStructure,
                                                   RHI::RHIAccess access,
                                                   Access mode,
                                                   bool contentsDefined,
                                                   std::string resourceName) {
        if (m_Sealed) return Fail("AccelerationStructure declaration after graph compile");
        const uint64_t h = HashPassName(name);
        auto pass = std::find_if(m_Passes.begin(), m_Passes.end(), [&](const auto& p) { return p.NameHash == h && p.Name == name; });
        auto makeTag = [&]() -> std::string {
            return resourceName.empty() ? std::string{} : (" (" + resourceName + ")");
        };
        auto& resources = RHI::RHIDevice::Get().GetResources();
        if (pass == m_Passes.end() || !accelerationStructure.IsLive() ||
            !resources.IsAccelerationStructure(accelerationStructure) ||
            access == RHI::RHIAccess::None ||
            (access & ~RHI::RHIAccess::AccelerationStructure) != RHI::RHIAccess::None) {
            return Fail(std::string(name) + ": invalid acceleration structure input" + makeTag());
        }
        const bool requestsWrite = (access & RHI::RHIAccess::AccelerationStructureWrite) != RHI::RHIAccess::None;
        if ((mode == Access::Read && requestsWrite) || (mode != Access::Read && !requestsWrite)) {
            return Fail(std::string(name) + ": acceleration structure access mismatch" + makeTag());
        }
        for (auto& use : pass->Buffers) {
            if (use.Lease.GetHandle() == accelerationStructure.GetHandle()) {
                if (use.Mode != mode || !use.IsAccelerationStructure) {
                    return Fail(std::string(name) + ": conflicting acceleration structure access" + makeTag());
                }
                use.Access |= access;
                if (use.Name.empty() && !resourceName.empty()) use.Name = std::move(resourceName);
                return true;
            }
        }
        pass->Buffers.push_back({std::move(accelerationStructure), access, mode, contentsDefined, std::move(resourceName), UINT32_MAX, true});
        return true;
    }

    bool RenderGraph::DeclareTransientBuffer(std::string_view name, BufferResource buffer, RHI::RHIAccess access, Access mode) {
        if (m_Sealed) return Fail("Transient buffer declaration after graph compile");
        const uint64_t h = HashPassName(name);
        auto pass = std::find_if(m_Passes.begin(), m_Passes.end(), [&](const auto& p) { return p.NameHash == h && p.Name == name; });
        if (pass == m_Passes.end() || !m_Transient || buffer >= m_Transient->Buffers.size() || access == RHI::RHIAccess::None) {
            return Fail(std::string(name) + ": invalid transient buffer input");
        }
        const auto& entry = m_Transient->Buffers[buffer];
        for (auto& use : pass->Buffers) {
            if (use.TransientBuffer == buffer) {
                if (use.Mode != mode) return Fail(std::string(name) + ": conflicting transient buffer access (" + entry.Name + ")");
                use.Access |= access;
                return true;
            }
        }
        pass->Buffers.push_back({
            entry.IsTransient ? RHI::RHIResourceLease{} : entry.ImportedLease,
            access, mode, entry.Defined, entry.Name, buffer, false
        });
        return true;
    }

    bool RenderGraph::DeclareRead(std::string_view name, const void* alias) {
        if (m_Sealed) return Fail("Input declaration after graph compile");
        auto& resources = RHI::RHIDevice::Get().GetResources();
        auto lease = resources.AcquireNative(alias);
        if (!lease.IsLive() || !resources.HasLiveDependencies(lease)) return Fail(std::string(name) + ": input has no live generation");
        const uint64_t h = HashPassName(name);
        auto pass = std::find_if(m_Passes.begin(), m_Passes.end(), [&](const auto& p) { return p.NameHash == h && p.Name == name; });
        if (pass == m_Passes.end()) return Fail(std::string(name) + ": input has no pass");
        struct PendingBufferDeclare {
            RHI::RHIResourceLease Resource;
            nri::Buffer* Buffer = nullptr;
            RHI::RHIAccess Access = RHI::RHIAccess::None;
        };
        std::vector<PendingBufferDeclare> bufferDeclares;
        for (const auto& input : resources.GetAccesses(lease)) {
            if (input.Texture) {
                const auto id = Import("ExternalInput", input.Texture, true);
                bool hasShaderRead = false;
                const Use* wholeConflict = nullptr;
                for (const auto& use : pass->Uses) {
                    if (use.Texture != id) continue;
                    if (use.Layout == RHI::RHIResourceLayout::ShaderResource) {
                        hasShaderRead = true;
                    } else if (use.Subresource.IsWholeResource()) {
                        wholeConflict = &use;
                    }
                }
                if (!hasShaderRead) {
                    if (wholeConflict) {
                        return Fail(std::string(name) + ": sampled input conflicts with declared texture use " +
                            m_Textures[id].Name + " layout=" + std::to_string(static_cast<int>(wholeConflict->Layout)) +
                            " handle=" + std::to_string(lease.GetHandle().Slot));
                    }
                    pass->Uses.push_back({id, RHI::RHIResourceLayout::ShaderResource});
                }
            } else if (input.Buffer) {
                RHI::RHIAccess access = RHI::RHIAccess::None;
                if ((input.Access & nri::AccessBits::CONSTANT_BUFFER) != 0) {
                    access |= RHI::RHIAccess::ConstantBuffer;
                }
                if ((input.Access & nri::AccessBits::SHADER_RESOURCE) != 0) {
                    access |= RHI::RHIAccess::ShaderResourceRead;
                }
                if ((input.Access & nri::AccessBits::ACCELERATION_STRUCTURE_READ) != 0) {
                    access |= RHI::RHIAccess::AccelerationStructureRead;
                }
                auto existing = std::find_if(bufferDeclares.begin(), bufferDeclares.end(), [&](const PendingBufferDeclare& pending) {
                    return pending.Resource.GetHandle() == input.Resource.GetHandle();
                });
                if (existing == bufferDeclares.end()) {
                    bufferDeclares.push_back({input.Resource, input.Buffer, access});
                } else {
                    existing->Access |= access;
                }
            }
        }
        for (auto& pending : bufferDeclares) {
            const bool isAS = resources.IsAccelerationStructure(pending.Resource);
            if (pending.Access == RHI::RHIAccess::None) {
                if (isAS) {
                    pending.Access = RHI::RHIAccess::AccelerationStructureRead;
                } else {
                    const auto usage = RHI::RHIDevice::Get().GetNRICore().GetBufferDesc(*pending.Buffer).usage;
                    if ((usage & nri::BufferUsageBits::CONSTANT) != 0) {
                        pending.Access = RHI::RHIAccess::ConstantBuffer;
                    } else if ((usage & nri::BufferUsageBits::SHADER_RESOURCE) != 0) {
                        pending.Access = RHI::RHIAccess::ShaderResourceRead;
                    } else {
                        pending.Access = RHI::RHIAccess::ConstantBuffer;
                    }
                }
            }
            if (isAS) {
                const bool definedAS = resources.GetBufferState(pending.Resource.GetHandle()).has_value();
                if (!DeclareAccelerationStructure(name, std::move(pending.Resource), pending.Access, Access::Read, definedAS)) return false;
            } else {
                if (!DeclareBuffer(name, std::move(pending.Resource), pending.Access)) return false;
            }
        }
        return true;
    }

    bool RenderGraph::Validate(const RHI::RHIResourceAccess& input) {
        if (!m_Compiled || m_ActivePass >= m_Passes.size()) return Fail("Resource access outside a compiled pass");
        const auto& pass = m_Passes[m_ActivePass];
        if (input.Texture) {
            bool sawTexture = false;
            bool layoutMismatch = false;
            std::string_view mismatchName;
            for (const auto& use : pass.Uses) {
                const auto& texture = m_Textures[use.Texture];
                if (texture.Lease.GetHandle() != input.Resource.GetHandle()) continue;
                sawTexture = true;
                mismatchName = texture.Name;
                if (input.Layout != nri::Layout::UNDEFINED && input.Layout != RHI::ToNRILayout(use.Layout)) {
                    layoutMismatch = true;
                    continue;
                }
                const auto allowed = RHI::ToNRIAccessBits(RHI::GetDefaultAccessForLayout(use.Layout));
                if ((static_cast<uint32_t>(input.Access) & ~static_cast<uint32_t>(allowed)) != 0) {
                    continue;
                }
                return true;
            }
            if (sawTexture) {
                return Fail(pass.Name +
                    (layoutMismatch ? ": texture layout differs from declaration: " : ": texture access differs from declaration: ") +
                    std::string(mismatchName));
            }
        } else if (input.Buffer) {
            for (const auto& use : pass.Buffers) if (use.Lease.GetHandle() == input.Resource.GetHandle()) {
                if ((static_cast<uint32_t>(input.Access) & ~static_cast<uint32_t>(RHI::ToNRIAccessBits(use.Access))) != 0)
                    return Fail(pass.Name + ": buffer access differs from declaration");
                return true;
            }
        } else return true; // pipeline/layout/pool/sampler lifetime has no physical access
        const auto handle = input.Resource.GetHandle();
        return Fail(pass.Name + ": undeclared physical resource generation " + std::to_string(handle.Epoch) + ":" +
            std::to_string(handle.Slot) + ":" + std::to_string(handle.Generation));
    }

    RenderGraph::Resource RenderGraph::Import(std::string name, nri::Texture* texture, bool defined) {
        if (m_Sealed) { Fail("Import after graph compile"); return UINT32_MAX; }
        m_Compiled = false;
        // Different roles may alias the same external output (no HDR/FXAA/MSAA).
        if (texture) for (Resource i = 0; i < m_Textures.size(); ++i)
            if (!m_Textures[i].IsTransient && m_Textures[i].Native == texture) return i;
        auto lease = texture ? RHI::RHIDevice::Get().GetResources().AcquireNative(texture) : RHI::RHIResourceLease{};
        auto& scratch = EnsureScratch();
        Texture tex{};
        if (!scratch.TexturePool.empty()) {
            tex = std::move(scratch.TexturePool.back());
            scratch.TexturePool.pop_back();
        }
        tex.Name = std::move(name);
        tex.Native = texture;
        tex.Defined = defined;
        tex.Lease = std::move(lease);
        tex.IsTransient = false;
        tex.TransientSlot = UINT32_MAX;
        m_Textures.push_back(std::move(tex));
        return static_cast<Resource>(m_Textures.size() - 1);
    }

    RenderGraph::Resource RenderGraph::CreateTexture(std::string name, const RHI::RHITextureDesc& desc, bool allowAlias) {
        if (m_Sealed) { Fail("CreateTexture after graph compile"); return UINT32_MAX; }
        m_Compiled = false;
        auto& ts = EnsureTransient();
        auto& scratch = EnsureScratch();
        const uint32_t slot = static_cast<uint32_t>(ts.Textures.size());
        const Resource id = static_cast<Resource>(m_Textures.size());
        Texture tex{};
        if (!scratch.TexturePool.empty()) {
            tex = std::move(scratch.TexturePool.back());
            scratch.TexturePool.pop_back();
        }
        if (name.empty()) {
            tex.Name = "TransientTex_" + std::to_string(slot);
        } else {
            tex.Name = std::move(name);
        }
        tex.Native = nullptr;
        tex.Defined = false;
        tex.Lease.Reset();
        tex.IsTransient = true;
        tex.TransientSlot = slot;
        m_Textures.push_back(std::move(tex));
        auto texDesc = desc;
        if (texDesc.DebugName.empty()) texDesc.DebugName = m_Textures.back().Name;
        ts.Textures.push_back({std::move(texDesc), allowAlias, id});
        return id;
    }

    RenderGraph::BufferResource RenderGraph::ImportBuffer(std::string name, RHI::RHIResourceLease lease, bool contentsDefined) {
        if (m_Sealed) { Fail("ImportBuffer after graph compile"); return UINT32_MAX; }
        m_Compiled = false;
        auto& ts = EnsureTransient();
        const BufferResource id = static_cast<BufferResource>(ts.Buffers.size());
        TransientState::BufferEntry entry{};
        entry.Name = name.empty() ? ("ImportedBuf_" + std::to_string(id)) : std::move(name);
        entry.IsTransient = false;
        entry.Defined = contentsDefined;
        entry.AllowAlias = false;
        entry.ImportedLease = std::move(lease);
        ts.Buffers.push_back(std::move(entry));
        return id;
    }

    RenderGraph::BufferResource RenderGraph::CreateBuffer(std::string name, const RHI::RHIBufferDesc& desc, bool allowAlias) {
        if (m_Sealed) { Fail("CreateBuffer after graph compile"); return UINT32_MAX; }
        m_Compiled = false;
        auto& ts = EnsureTransient();
        const BufferResource id = static_cast<BufferResource>(ts.Buffers.size());
        TransientState::BufferEntry entry{};
        entry.Name = name.empty() ? ("TransientBuf_" + std::to_string(id)) : std::move(name);
        entry.IsTransient = true;
        entry.Defined = false;
        entry.AllowAlias = allowAlias;
        entry.Desc = desc;
        if (entry.Desc.DebugName.empty()) entry.Desc.DebugName = entry.Name;
        ts.Buffers.push_back(std::move(entry));
        return id;
    }

    void RenderGraph::AddPass(std::string name, std::vector<Use> uses, std::vector<std::string> dependencies) {
        AddPass(std::move(name), PassQueue::Graphics, std::move(uses), std::move(dependencies));
    }

    void RenderGraph::AddPass(std::string name, PassQueue queue, std::vector<Use> uses, std::vector<std::string> dependencies) {
        if (m_Sealed) { Fail("Pass declaration after graph compile"); return; }
        m_Compiled = false;
        auto& scratch = EnsureScratch();
        Pass pass{};
        if (!scratch.PassPool.empty()) {
            pass = std::move(scratch.PassPool.back());
            scratch.PassPool.pop_back();
        }
        pass.Name = std::move(name);
        pass.NameHash = HashPassName(pass.Name);
        pass.Uses = std::move(uses);
        pass.Required = std::move(dependencies);
        pass.Dependencies.clear();
        pass.DataDependencies.clear();
        pass.Buffers.clear();
        pass.RequiredFeatures.clear();
        pass.RequestedQueue = queue;
        pass.EffectiveQueue = queue;
        pass.Culled = false;
        m_Passes.push_back(std::move(pass));
    }

    bool RenderGraph::SetPassQueue(std::string_view passName, PassQueue queue) {
        if (m_Sealed) return Fail("Queue declaration after graph compile");
        const uint64_t h = HashPassName(passName);
        auto pass = std::find_if(m_Passes.begin(), m_Passes.end(), [&](const auto& p) { return p.NameHash == h && p.Name == passName; });
        if (pass == m_Passes.end()) return Fail(std::string(passName) + ": queue declaration references unknown pass");
        m_Compiled = false;
        pass->RequestedQueue = queue;
        pass->EffectiveQueue = queue;
        return true;
    }

    RenderGraph::PassQueue RenderGraph::GetPassQueue(std::string_view passName) const {
        const uint64_t h = HashPassName(passName);
        for (const auto& pass : m_Passes) {
            if (pass.NameHash == h && pass.Name == passName) return pass.RequestedQueue;
        }
        return PassQueue::Graphics;
    }

    RenderGraph::PassQueue RenderGraph::GetEffectivePassQueue(std::string_view passName) const {
        const uint64_t h = HashPassName(passName);
        for (const auto& pass : m_Passes) {
            if (pass.NameHash == h && pass.Name == passName) return pass.EffectiveQueue;
        }
        return PassQueue::Graphics;
    }

    RenderGraph::PassQueue RenderGraph::GetEffectivePassQueue(uint32_t passIndex) const {
        return passIndex < m_Passes.size() ? m_Passes[passIndex].EffectiveQueue : PassQueue::Graphics;
    }

    bool RenderGraph::Fail(std::string error) {
        if (m_Error.empty()) m_Error = std::move(error);
        m_Compiled = false;
        auto& resources = RHI::RHIDevice::Get().GetResources();
        if (m_Commands) resources.EndRecording(m_Commands, false);
        for (const void* cmdPtr : m_RecordedCommandPointers) {
            if (cmdPtr && cmdPtr != m_Commands) resources.EndRecording(cmdPtr, false);
        }
        return false;
    }


    bool RenderGraph::HasTransients() const {
        if (!m_Transient) return false;
        if (!m_Transient->Textures.empty()) return true;
        return std::any_of(m_Transient->Buffers.begin(), m_Transient->Buffers.end(),
            [](const TransientState::BufferEntry& b) { return b.IsTransient; });
    }

    RenderGraph::TransientStats RenderGraph::GetTransientStats() const {
        return m_Transient ? m_Transient->LastStats : TransientStats{};
    }

    bool RenderGraph::MarkTransientsSubmitted(const RHI::RHICompletionToken& token) {
        if (!m_Transient || !m_Transient->ScopeActive) return true;
        return m_Transient->Scope.MarkSubmitted(token);
    }

    void RenderGraph::AbandonTransients() {
        if (!m_Transient || !m_Transient->ScopeActive) return;
        m_Transient->Scope.Abandon();
        m_Transient->ScopeActive = false;
        m_Transient->KeptAliveCommandHandles.clear();
    }

    bool RenderGraph::IsPassCulled(std::string_view passName) const {
        const uint64_t h = HashPassName(passName);
        for (const auto& pass : m_Passes) {
            if (pass.NameHash == h && pass.Name == passName) return pass.Culled;
        }
        return false;
    }

    bool RenderGraph::IsPassCulled(uint32_t passIndex) const {
        return passIndex < m_Passes.size() ? m_Passes[passIndex].Culled : false;
    }

    uint32_t RenderGraph::GetCulledPassCount() const {
        return m_CompileStats.CulledPasses;
    }

    std::vector<std::string> RenderGraph::GetCulledPassNames() const {
        std::vector<std::string> out;
        for (const auto& pass : m_Passes) {
            if (pass.Culled) out.push_back(pass.Name);
        }
        return out;
    }

    RenderGraph::CompileStats RenderGraph::GetCompileStats() const {
        return m_CompileStats;
    }

    int32_t RenderGraph::FindPassIndex(std::string_view passName) const {
        const uint64_t h = HashPassName(passName);
        for (size_t i = 0; i < m_Passes.size(); ++i) {
            if (m_Passes[i].NameHash == h && m_Passes[i].Name == passName) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    std::string_view RenderGraph::GetPassName(uint32_t passIndex) const {
        return passIndex < m_Passes.size() ? std::string_view(m_Passes[passIndex].Name) : std::string_view{};
    }
}
