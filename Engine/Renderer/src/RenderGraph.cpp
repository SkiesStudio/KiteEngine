#include <Kite/RenderGraph.hpp>
#include <Kite/RenderTransientFrame.hpp>
#include <Kite/RenderTransientGraph.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <algorithm>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace Kite {
    namespace {
        uint64_t MixSignature(uint64_t h, const void* data, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; ++i) {
                h ^= bytes[i];
                h *= 1099511628211ull;
            }
            return h ? h : 1ull;
        }

        template<typename T>
        void MixPodSig(uint64_t& h, const T& val) {
            h = MixSignature(h, &val, sizeof(T));
        }

        void MixStrSig(uint64_t& h, const std::string& s) {
            const uint64_t len = s.size();
            MixPodSig(h, len);
            if (!s.empty()) h = MixSignature(h, s.data(), s.size());
        }

        RenderTransientGraph::Access MapAccess(RenderGraph::Access mode) {
            switch (mode) {
                case RenderGraph::Access::Read: return RenderTransientGraph::Access::Read;
                case RenderGraph::Access::Write: return RenderTransientGraph::Access::Write;
                case RenderGraph::Access::ReadWrite: return RenderTransientGraph::Access::ReadWrite;
                default: return RenderTransientGraph::Access::Read;
            }
        }

        RenderTransientGraph::Load MapLoad(RenderGraph::Load op) {
            switch (op) {
                case RenderGraph::Load::None: return RenderTransientGraph::Load::None;
                case RenderGraph::Load::Load: return RenderTransientGraph::Load::Load;
                case RenderGraph::Load::Clear: return RenderTransientGraph::Load::Clear;
                case RenderGraph::Load::Discard: return RenderTransientGraph::Load::Discard;
                default: return RenderTransientGraph::Load::None;
            }
        }

        RenderTransientGraph::Store MapStore(RenderGraph::Store op) {
            switch (op) {
                case RenderGraph::Store::Preserve: return RenderTransientGraph::Store::Preserve;
                case RenderGraph::Store::Discard: return RenderTransientGraph::Store::Discard;
                default: return RenderTransientGraph::Store::Preserve;
            }
        }

        bool MapTextureUsage(RHI::RHIResourceLayout layout, RenderTransientGraph::Usage& outUsage) {
            using L = RHI::RHIResourceLayout;
            using U = RenderTransientGraph::Usage;
            switch (layout) {
                case L::ShaderResource: outUsage = U::ShaderResource; return true;
                case L::ShaderResourceStorage: outUsage = U::Storage; return true;
                case L::ColorAttachment: outUsage = U::ColorAttachment; return true;
                case L::DepthStencilWrite:
                case L::DepthStencilRead: outUsage = U::DepthAttachment; return true;
                case L::CopySource: outUsage = U::CopySource; return true;
                case L::CopyDest: outUsage = U::CopyDest; return true;
                case L::ResolveSource: outUsage = U::ResolveSource; return true;
                case L::ResolveDest: outUsage = U::ResolveDest; return true;
                default: return false;
            }
        }

        bool MapBufferUsage(RHI::RHIAccess access, RenderTransientGraph::Usage& outUsage) {
            using A = RHI::RHIAccess;
            using U = RenderTransientGraph::Usage;
            if ((access & A::CopyDest) != A::None) { outUsage = U::CopyDest; return true; }
            if ((access & A::CopySource) != A::None) { outUsage = U::CopySource; return true; }
            if ((access & A::ShaderResourceStorage) != A::None) { outUsage = U::Storage; return true; }
            if ((access & A::VertexBuffer) != A::None) { outUsage = U::VertexBuffer; return true; }
            if ((access & A::IndexBuffer) != A::None) { outUsage = U::IndexBuffer; return true; }
            if ((access & A::ConstantBuffer) != A::None) { outUsage = U::ConstantBuffer; return true; }
            if ((access & A::ArgumentBuffer) != A::None) { outUsage = U::IndirectBuffer; return true; }
            if ((access & A::ShaderResourceRead) != A::None) { outUsage = U::ShaderResource; return true; }
            return false;
        }

        uint64_t EstimateTextureBytes(const RHI::RHITextureDesc& d) {
            const uint64_t bpp =
                (d.Format == RHI::RHITextureFormat::RGBA32_FLOAT) ? 16ull :
                (d.Format == RHI::RHITextureFormat::RGBA16_FLOAT || d.Format == RHI::RHITextureFormat::RG32_UINT || d.Format == RHI::RHITextureFormat::R64_UINT) ? 8ull :
                (d.Format == RHI::RHITextureFormat::R16_UNORM) ? 2ull :
                (d.Format == RHI::RHITextureFormat::R8_UNORM) ? 1ull : 4ull;
            return static_cast<uint64_t>(std::max(1u, d.Width)) *
                   static_cast<uint64_t>(std::max(1u, d.Height)) *
                   static_cast<uint64_t>(std::max(1u, d.Depth)) *
                   static_cast<uint64_t>(std::max(1u, d.ArrayLayers)) * bpp;
        }

        RenderTransientFrame::AllocationMode MapAllocMode(RenderGraph::TransientAllocationMode mode) {
            switch (mode) {
                case RenderGraph::TransientAllocationMode::Committed: return RenderTransientFrame::AllocationMode::Committed;
                case RenderGraph::TransientAllocationMode::PlacedUnaliased: return RenderTransientFrame::AllocationMode::PlacedUnaliased;
                case RenderGraph::TransientAllocationMode::AliasingIfValidated:
                default: return RenderTransientFrame::AllocationMode::AliasingIfValidated;
            }
        }
    } // namespace

    struct RenderGraph::TransientState {
        struct TextureRecord {
            RHI::RHITextureDesc Desc;
            bool AllowAlias = true;
            RenderGraph::Resource GraphResource = UINT32_MAX;
        };
        struct BufferEntry {
            std::string Name;
            bool IsTransient = false;
            bool Defined = false;
            bool AllowAlias = true;
            RHI::RHIBufferDesc Desc{};
            RHI::RHIResourceLease ImportedLease;
            RHI::RHIBuffer* RealizedBuffer = nullptr;
        };

        std::vector<TextureRecord> Textures;
        std::vector<BufferEntry> Buffers;
        RenderTransientCache* ExternalCache = nullptr;
        std::unique_ptr<RenderTransientCache> OwnedCache;
        RHI::RHIViewTargetDesc TargetDesc{};
        uint64_t TargetGeneration = 1;
        bool HasBoundCache = false;
        RenderGraph::TransientAllocationMode Mode = RenderGraph::TransientAllocationMode::AliasingIfValidated;
        uint64_t CallerSignature = 0;

        RenderTransientBorrowScope Scope;
        bool ScopeActive = false;
        std::vector<RHI::RHIResourceHandle> KeptAliveCommandHandles;
        std::vector<RenderTransientGraph::Resource> TextureToTGraph;
        std::vector<RenderTransientGraph::Resource> BufferToTGraph;
        RenderGraph::TransientStats LastStats{};

        void ClearRealized() {
            Scope.Abandon();
            ScopeActive = false;
            KeptAliveCommandHandles.clear();
            TextureToTGraph.clear();
            BufferToTGraph.clear();
            for (auto& buf : Buffers) {
                buf.RealizedBuffer = nullptr;
            }
            LastStats = {};
        }

        void Reset() {
            Scope.ClearPublished();
            Textures.clear();
            Buffers.clear();
            ExternalCache = nullptr;
            TargetDesc = {};
            TargetGeneration = 1;
            HasBoundCache = false;
            Mode = RenderGraph::TransientAllocationMode::AliasingIfValidated;
            CallerSignature = 0;
            ScopeActive = false;
            KeptAliveCommandHandles.clear();
            TextureToTGraph.clear();
            BufferToTGraph.clear();
            LastStats = {};
        }
    };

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

    void RenderGraph::Reset() {
        EndRecording();
        m_BackendPolicy = nullptr;
        m_PassObserver = nullptr;
        m_PrePassAliasHook = {};
        m_PrePassBufferAliasHook = {};
        m_ActiveCommands = nullptr;
        m_PassOpen = false;
        m_Textures.clear();
        m_Passes.clear();
        m_LivePassOrder.clear();
        m_OutputTextures.clear();
        m_OutputBuffers.clear();
        m_OutputBufferHandles.clear();
        m_SideEffectPassNames.clear();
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

    void RenderGraph::MarkPassSideEffect(std::string_view passName) {
        if (passName.empty()) return;
        std::string s(passName);
        if (std::find(m_SideEffectPassNames.begin(), m_SideEffectPassNames.end(), s) == m_SideEffectPassNames.end()) {
            m_SideEffectPassNames.push_back(std::move(s));
        }
        m_EnableDeadPassCulling = true;
    }

    void RenderGraph::SetEnableDeadPassCulling(bool enable) {
        m_EnableDeadPassCulling = enable;
    }

    bool RenderGraph::RequirePassFeatures(std::string_view name, std::vector<BackendFeature> features) {
        if (m_Sealed) return Fail("Feature declaration after graph compile");
        auto pass = std::find_if(m_Passes.begin(), m_Passes.end(), [&](const auto& p) { return p.Name == name; });
        if (pass == m_Passes.end()) return Fail(std::string(name) + ": feature declaration references unknown pass");
        for (BackendFeature f : features) {
            if (std::find(pass->RequiredFeatures.begin(), pass->RequiredFeatures.end(), f) == pass->RequiredFeatures.end()) {
                pass->RequiredFeatures.push_back(f);
            }
        }
        return true;
    }

    bool RenderGraph::DeclareBuffer(std::string_view name, RHI::RHIResourceLease lease, RHI::RHIAccess access, Access mode, bool defined, std::string resourceName) {
        if (m_Sealed) return Fail("Buffer declaration after graph compile");
        auto pass = std::find_if(m_Passes.begin(), m_Passes.end(), [&](const auto& p) { return p.Name == name; });
        const std::string tag = resourceName.empty() ? std::string{} : (" (" + resourceName + ")");
        if (pass == m_Passes.end() || !lease.IsLive() || access == RHI::RHIAccess::None)
            return Fail(std::string(name) + ": invalid buffer input" + tag);
        for (auto& use : pass->Buffers) if (use.Lease.GetHandle() == lease.GetHandle()) {
            if (use.Mode != mode) return Fail(std::string(name) + ": conflicting buffer access" + tag);
            use.Access |= access;
            if (use.Name.empty() && !resourceName.empty()) use.Name = std::move(resourceName);
            return true;
        }
        pass->Buffers.push_back({std::move(lease), access, mode, defined, std::move(resourceName), UINT32_MAX});
        return true;
    }

    bool RenderGraph::DeclareTransientBuffer(std::string_view name, BufferResource buffer, RHI::RHIAccess access, Access mode) {
        if (m_Sealed) return Fail("Transient buffer declaration after graph compile");
        auto pass = std::find_if(m_Passes.begin(), m_Passes.end(), [&](const auto& p) { return p.Name == name; });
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
            access, mode, entry.Defined, entry.Name, buffer
        });
        return true;
    }

    bool RenderGraph::DeclareRead(std::string_view name, const void* alias) {
        if (m_Sealed) return Fail("Input declaration after graph compile");
        auto& resources = RHI::RHIDevice::Get().GetResources();
        auto lease = resources.AcquireNative(alias);
        if (!lease.IsLive() || !resources.HasLiveDependencies(lease)) return Fail(std::string(name) + ": input has no live generation");
        auto pass = std::find_if(m_Passes.begin(), m_Passes.end(), [&](const auto& p) { return p.Name == name; });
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
            if (pending.Access == RHI::RHIAccess::None) {
                const auto usage = RHI::RHIDevice::Get().GetNRICore().GetBufferDesc(*pending.Buffer).usage;
                if ((usage & nri::BufferUsageBits::CONSTANT) != 0) {
                    pending.Access = RHI::RHIAccess::ConstantBuffer;
                } else if ((usage & nri::BufferUsageBits::SHADER_RESOURCE) != 0) {
                    pending.Access = RHI::RHIAccess::ShaderResourceRead;
                } else {
                    pending.Access = RHI::RHIAccess::ConstantBuffer;
                }
            }
            if (!DeclareBuffer(name, std::move(pending.Resource), pending.Access)) return false;
        }
        return true;
    }

    bool RenderGraph::Validate(const RHI::RHIResourceAccess& input) {
        if (!m_Compiled || m_ActivePass >= m_Passes.size()) return Fail("Resource access outside a compiled pass");
        const auto& pass = m_Passes[m_ActivePass];
        if (input.Texture) {
            bool sawTexture = false;
            bool layoutMismatch = false;
            std::string mismatchName;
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
                    mismatchName);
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
        m_Textures.push_back({std::move(name), texture, defined, std::move(lease), false, UINT32_MAX});
        return static_cast<Resource>(m_Textures.size() - 1);
    }

    RenderGraph::Resource RenderGraph::CreateTexture(std::string name, const RHI::RHITextureDesc& desc, bool allowAlias) {
        if (m_Sealed) { Fail("CreateTexture after graph compile"); return UINT32_MAX; }
        m_Compiled = false;
        auto& ts = EnsureTransient();
        const uint32_t slot = static_cast<uint32_t>(ts.Textures.size());
        const Resource id = static_cast<Resource>(m_Textures.size());
        m_Textures.push_back({name.empty() ? ("TransientTex_" + std::to_string(slot)) : std::move(name),
                              nullptr, false, {}, true, slot});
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
        Pass pass{};
        pass.Name = std::move(name);
        pass.Uses = std::move(uses);
        pass.Required = std::move(dependencies);
        pass.RequestedQueue = queue;
        pass.EffectiveQueue = queue;
        m_Passes.push_back(std::move(pass));
    }

    bool RenderGraph::SetPassQueue(std::string_view passName, PassQueue queue) {
        if (m_Sealed) return Fail("Queue declaration after graph compile");
        auto pass = std::find_if(m_Passes.begin(), m_Passes.end(), [&](const auto& p) { return p.Name == passName; });
        if (pass == m_Passes.end()) return Fail(std::string(passName) + ": queue declaration references unknown pass");
        m_Compiled = false;
        pass->RequestedQueue = queue;
        pass->EffectiveQueue = queue;
        return true;
    }

    RenderGraph::PassQueue RenderGraph::GetPassQueue(std::string_view passName) const {
        for (const auto& pass : m_Passes) {
            if (pass.Name == passName) return pass.RequestedQueue;
        }
        return PassQueue::Graphics;
    }

    RenderGraph::PassQueue RenderGraph::GetEffectivePassQueue(std::string_view passName) const {
        for (const auto& pass : m_Passes) {
            if (pass.Name == passName) return pass.EffectiveQueue;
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

    bool RenderGraph::RealizeTransients(bool strictPhysicalResources) {
        if (!m_Transient) return true;
        auto& ts = *m_Transient;
        ts.ClearRealized();

        const bool hasAnyTransient = std::any_of(m_Textures.begin(), m_Textures.end(), [](const Texture& t) { return t.IsTransient; }) ||
                                     std::any_of(ts.Buffers.begin(), ts.Buffers.end(), [](const TransientState::BufferEntry& b) { return b.IsTransient; });
        if (!hasAnyTransient) return true;

        std::vector<bool> liveTex(m_Textures.size(), false);
        std::vector<bool> liveBuf(ts.Buffers.size(), false);
        for (uint32_t passIdx : m_LivePassOrder) {
            const auto& pass = m_Passes[passIdx];
            for (const auto& use : pass.Uses) {
                if (use.Texture < liveTex.size() && m_Textures[use.Texture].IsTransient) {
                    liveTex[use.Texture] = true;
                }
            }
            for (const auto& buse : pass.Buffers) {
                if (buse.TransientBuffer < liveBuf.size() && ts.Buffers[buse.TransientBuffer].IsTransient) {
                    liveBuf[buse.TransientBuffer] = true;
                }
            }
        }

        uint32_t liveTransients = 0;
        uint32_t culledTransients = 0;
        RenderTransientGraph tgraph;
        ts.TextureToTGraph.assign(ts.Textures.size(), UINT32_MAX);
        ts.BufferToTGraph.assign(ts.Buffers.size(), UINT32_MAX);

        auto& device = RHI::RHIDevice::Get();
        const bool canSubmit = device.CanSubmit();

        uint32_t maxW = 1, maxH = 1;
        for (size_t i = 0; i < ts.Textures.size(); ++i) {
            const auto& rec = ts.Textures[i];
            if (!liveTex[rec.GraphResource]) {
                ++culledTransients;
                continue;
            }
            ++liveTransients;
            maxW = std::max(maxW, rec.Desc.Width);
            maxH = std::max(maxH, rec.Desc.Height);
            uint64_t sizeBytes = EstimateTextureBytes(rec.Desc);
            uint64_t align = 1;
            uint64_t gran = 1;
            uint32_t memType = 0;
            bool mustDedicated = false;
            auto heapCat = RHI::RHITransientHeapCategory::Default;
            bool allowMsaa = rec.Desc.SampleCount > 1;
            if (canSubmit) {
                RHI::RHITransientRequirements req{};
                if (RHI::RHITransientResources::QueryRequirements(rec.Desc, req)) {
                    sizeBytes = req.SizeBytes;
                    align = req.Alignment;
                    gran = req.Granularity;
                    memType = req.MemoryType;
                    mustDedicated = req.MustBeDedicated;
                    heapCat = req.HeapCategory;
                    allowMsaa = req.AllowMultisample;
                }
            }
            ts.TextureToTGraph[i] = tgraph.AddResource({
                m_Textures[rec.GraphResource].Name,
                RenderTransientGraph::Kind::TransientTexture,
                rec.Desc,
                {sizeBytes, align, gran, memType, mustDedicated, heapCat, allowMsaa},
                false,
                rec.AllowAlias
            });
        }
        for (size_t i = 0; i < ts.Buffers.size(); ++i) {
            const auto& rec = ts.Buffers[i];
            if (!rec.IsTransient) continue;
            if (!liveBuf[i]) {
                ++culledTransients;
                continue;
            }
            ++liveTransients;
            uint64_t sizeBytes = rec.Desc.Size;
            uint64_t align = 1;
            uint64_t gran = 1;
            uint32_t memType = 0;
            bool mustDedicated = false;
            auto heapCat = RHI::RHITransientHeapCategory::Default;
            if (canSubmit) {
                RHI::RHITransientRequirements req{};
                if (RHI::RHITransientResources::QueryRequirements(rec.Desc, req)) {
                    sizeBytes = req.SizeBytes;
                    align = req.Alignment;
                    gran = req.Granularity;
                    memType = req.MemoryType;
                    mustDedicated = req.MustBeDedicated;
                    heapCat = req.HeapCategory;
                }
            }
            ts.BufferToTGraph[i] = tgraph.AddResource({
                rec.Name,
                RenderTransientGraph::Kind::TransientBuffer,
                rec.Desc,
                {sizeBytes, align, gran, memType, mustDedicated, heapCat, false},
                false,
                rec.AllowAlias
            });
        }

        m_CompileStats.LiveTransientResources = liveTransients;
        m_CompileStats.CulledTransientResources = culledTransients;
        if (liveTransients == 0) return true;

        RenderTransientGraph::PassId prevTPass = UINT32_MAX;
        for (uint32_t passIdx : m_LivePassOrder) {
            const auto& pass = m_Passes[passIdx];
            std::vector<RenderTransientGraph::Use> uses;
            for (const auto& use : pass.Uses) {
                const auto& tex = m_Textures[use.Texture];
                if (!tex.IsTransient) continue;
                const auto tgId = ts.TextureToTGraph[tex.TransientSlot];
                if (tgId == UINT32_MAX) continue;
                RenderTransientGraph::Usage tUsage{};
                if (!MapTextureUsage(use.Layout, tUsage)) {
                    return Fail(pass.Name + ": unsupported transient texture layout for " + tex.Name);
                }
                auto existing = std::find_if(uses.begin(), uses.end(), [&](const auto& u) { return u.Id == tgId; });
                if (existing != uses.end()) {
                    const auto nextAcc = MapAccess(use.Mode);
                    if (existing->Mode != nextAcc) {
                        existing->Mode = RenderTransientGraph::Access::ReadWrite;
                    }
                    if (use.Mode != Access::Read) {
                        existing->State = tUsage;
                        existing->LoadOp = MapLoad(use.LoadOp);
                        existing->StoreOp = MapStore(use.StoreOp);
                    }
                } else {
                    uses.push_back({tgId, tUsage, MapAccess(use.Mode), MapLoad(use.LoadOp), MapStore(use.StoreOp)});
                }
            }
            for (const auto& buse : pass.Buffers) {
                if (buse.TransientBuffer >= ts.Buffers.size() || !ts.Buffers[buse.TransientBuffer].IsTransient) continue;
                const auto tgId = ts.BufferToTGraph[buse.TransientBuffer];
                if (tgId == UINT32_MAX) continue;
                RenderTransientGraph::Usage bUsage{};
                if (!MapBufferUsage(buse.Access, bUsage)) {
                    return Fail(pass.Name + ": unsupported transient buffer access for " + buse.Name);
                }
                uses.push_back({tgId, bUsage, MapAccess(buse.Mode), RenderTransientGraph::Load::None, RenderTransientGraph::Store::Preserve});
            }
            std::vector<RenderTransientGraph::PassId> deps;
            if (prevTPass != UINT32_MAX) deps.push_back(prevTPass);
            prevTPass = tgraph.AddPass({pass.Name, std::move(uses), std::move(deps)});
        }

        RenderTransientGraph::Plan tplan{};
        std::string tErr;
        const uint32_t heapTier = canSubmit ? device.GetCapabilities().MemoryHeapTier : 1u;
        if (!tgraph.Compile(tplan, RenderTransientGraph::Options{true, heapTier}, &tErr)) {
            return Fail("Unified RDG transient plan failed: " + tErr);
        }

        if (!canSubmit) {
            if (strictPhysicalResources) {
                return Fail("Unified RDG strict realization requires live RHI device");
            }
            ts.LastStats.Valid = false;
            ts.LastStats.UsesPlacedMemory = false;
            ts.LastStats.UsesAliasing = !tplan.AliasEvents.empty();
            ts.LastStats.NativeRequestedBytes = tplan.RequestedBytes;
            ts.LastStats.AllocatedBackingBytes = tplan.PlannedAllocationBytes;
            ts.LastStats.EstimatedPlanBytes = tplan.PlannedAllocationBytes;
            ts.LastStats.HeapCount = tplan.BlockCount;
            ts.LastStats.AliasEventCount = static_cast<uint32_t>(tplan.AliasEvents.size());
            ts.LastStats.Diagnostic = tplan.Diagnostic;
            return true;
        }

        RenderTransientCache* cache = ts.ExternalCache;
        if (!cache) {
            if (!ts.OwnedCache) ts.OwnedCache = std::make_unique<RenderTransientCache>();
            cache = ts.OwnedCache.get();
        }
        RHI::RHIViewTargetDesc targetDesc = ts.TargetDesc;
        if (!ts.HasBoundCache) {
            targetDesc.Width = maxW;
            targetDesc.Height = maxH;
            targetDesc.UseTransientIntermediates = true;
        }
        uint64_t sig = ts.CallerSignature ? ts.CallerSignature : 0x29b0c110ull;
        MixPodSig(sig, m_ViewKindValue);
        for (uint32_t passIdx : m_LivePassOrder) {
            MixStrSig(sig, m_Passes[passIdx].Name);
        }

        if (!ts.Scope.Prepare(*cache, targetDesc, ts.TargetGeneration, tplan, MapAllocMode(ts.Mode), sig)) {
            return Fail("Unified RDG transient allocation failed: " + ts.Scope.GetError());
        }
        ts.ScopeActive = true;

        for (size_t i = 0; i < ts.Textures.size(); ++i) {
            const auto tgId = ts.TextureToTGraph[i];
            if (tgId == UINT32_MAX) continue;
            RHI::RHITexture* tex = ts.Scope.GetTexture(tgId);
            if (!tex || !tex->IsValid()) {
                ts.ClearRealized();
                return Fail("Unified RDG failed to retrieve realized transient texture");
            }
            auto& entry = m_Textures[ts.Textures[i].GraphResource];
            entry.Native = tex->GetNative();
            entry.Lease = tex->AcquireLease();
        }
        for (size_t i = 0; i < ts.Buffers.size(); ++i) {
            if (!ts.Buffers[i].IsTransient) continue;
            const auto tgId = ts.BufferToTGraph[i];
            if (tgId == UINT32_MAX) continue;
            RHI::RHIBuffer* buf = ts.Scope.GetBuffer(tgId);
            if (!buf || !buf->IsValid()) {
                ts.ClearRealized();
                return Fail("Unified RDG failed to retrieve realized transient buffer");
            }
            ts.Buffers[i].RealizedBuffer = buf;
        }
        for (uint32_t passIdx : m_LivePassOrder) {
            for (auto& buse : m_Passes[passIdx].Buffers) {
                if (buse.TransientBuffer < ts.Buffers.size()) {
                    const auto& bufEntry = ts.Buffers[buse.TransientBuffer];
                    if (bufEntry.IsTransient && bufEntry.RealizedBuffer) {
                        buse.Lease = bufEntry.RealizedBuffer->AcquireLease();
                    }
                }
            }
        }

        const auto scopeDiag = ts.Scope.GetDiagnostics();
        ts.LastStats.Valid = scopeDiag.Valid;
        ts.LastStats.UsesPlacedMemory = scopeDiag.UsesPlacedMemory;
        ts.LastStats.UsesAliasing = scopeDiag.UsesAliasing;
        ts.LastStats.FromPlanCache = scopeDiag.FromPlanCache;
        ts.LastStats.FromAllocationCache = scopeDiag.FromAllocationCache;
        ts.LastStats.NativeRequestedBytes = scopeDiag.NativeRequestedBytes;
        ts.LastStats.AllocatedBackingBytes = scopeDiag.AllocatedBackingBytes;
        ts.LastStats.EstimatedPlanBytes = scopeDiag.EstimatedPlanBytes;
        ts.LastStats.HeapCount = scopeDiag.BlockCount;
        ts.LastStats.AliasEventCount = scopeDiag.AliasEventCount;
        ts.LastStats.Diagnostic = scopeDiag.Diagnostic;
        return true;
    }

    bool RenderGraph::Compile(bool strictPhysicalResources, bool validateBindings) {
        m_ValidateBindings = validateBindings;
        if (!m_Error.empty()) return false;
        m_Compiled = false;
        m_NextPass = 0;
        m_LivePassOrder.clear();
        m_CrossQueueSyncs.clear();
        m_CompileStats = {};

        struct BufferState {
            BufferResource TransientSlot = UINT32_MAX;
            RHI::RHIResourceHandle Handle;
            bool Defined = false;
            int64_t Writer = -1;
            std::vector<uint32_t> Readers;
        };
        struct SubresourceTracker {
            uint16_t Mips = 1;
            uint16_t Layers = 1;
            std::vector<bool> Defined;
            std::vector<int64_t> Writers;
            std::vector<std::vector<uint32_t>> Readers;
        };
        std::vector<BufferState> buffers;
        std::vector<SubresourceTracker> texTrackers(m_Textures.size());
        {
            std::vector<bool> hasSubresourceUse(m_Textures.size(), false);
            std::vector<uint16_t> inferredMips(m_Textures.size(), 1);
            std::vector<uint16_t> inferredLayers(m_Textures.size(), 1);
            for (const auto& pass : m_Passes) {
                for (const auto& use : pass.Uses) {
                    if (use.Texture >= m_Textures.size()) continue;
                    if (!use.Subresource.IsWholeResource()) {
                        hasSubresourceUse[use.Texture] = true;
                    }
                    const uint16_t mEnd = use.Subresource.MipNum == nri::REMAINING
                        ? static_cast<uint16_t>(use.Subresource.MipOffset + 1u)
                        : static_cast<uint16_t>(use.Subresource.MipOffset + use.Subresource.MipNum);
                    const uint16_t lEnd = use.Subresource.LayerNum == nri::REMAINING
                        ? static_cast<uint16_t>(use.Subresource.LayerOffset + 1u)
                        : static_cast<uint16_t>(use.Subresource.LayerOffset + use.Subresource.LayerNum);
                    inferredMips[use.Texture] = std::max(inferredMips[use.Texture], mEnd);
                    inferredLayers[use.Texture] = std::max(inferredLayers[use.Texture], lEnd);
                }
            }
            const bool canQueryNative = RHI::RHIDevice::Get().IsNativeReady();
            for (size_t t = 0; t < m_Textures.size(); ++t) {
                auto& tr = texTrackers[t];
                if (hasSubresourceUse[t]) {
                    uint16_t mips = inferredMips[t];
                    uint16_t layers = inferredLayers[t];
                    if (m_Textures[t].IsTransient && m_Transient && m_Textures[t].TransientSlot < m_Transient->Textures.size()) {
                        const auto& td = m_Transient->Textures[m_Textures[t].TransientSlot].Desc;
                        mips = std::max<uint16_t>(mips, static_cast<uint16_t>(std::max(1u, td.MipLevels)));
                        layers = std::max<uint16_t>(layers, static_cast<uint16_t>(std::max(1u, td.ArrayLayers)));
                    } else if (canQueryNative && m_Textures[t].Native) {
                        const auto& nd = RHI::RHIDevice::Get().GetNRICore().GetTextureDesc(*m_Textures[t].Native);
                        mips = std::max<uint16_t>(mips, std::max<uint16_t>(1u, nd.mipNum));
                        layers = std::max<uint16_t>(layers, std::max<uint16_t>(1u, nd.layerNum));
                    }
                    tr.Mips = mips;
                    tr.Layers = layers;
                }
                const size_t totalSub = static_cast<size_t>(tr.Mips) * tr.Layers;
                tr.Defined.assign(totalSub, m_Textures[t].Defined);
                tr.Writers.assign(totalSub, -1);
                tr.Readers.resize(totalSub);
            }
        }
        std::unordered_map<std::string, uint32_t> names;

        for (uint32_t p = 0; p < m_Passes.size(); ++p) {
            auto& pass = m_Passes[p];
            pass.Dependencies.clear();
            pass.DataDependencies.clear();
            pass.Culled = false;

            if (pass.Name.empty() || !names.insert({pass.Name, p}).second) {
                return Fail("Duplicate or empty pass name: " + pass.Name);
            }
            if (m_BackendPolicy) {
                for (BackendFeature feature : pass.RequiredFeatures) {
                    if (!m_BackendPolicy->Supports(feature)) {
                        const auto decision = m_BackendPolicy->GetDecision(feature);
                        return Fail(pass.Name + ": required feature '" + BackendFeatureName(feature) +
                                    "' unavailable (" + decision.Reason + ")");
                    }
                }
            }
            auto depend = [&](uint32_t previous) {
                if (std::find(pass.Dependencies.begin(), pass.Dependencies.end(), previous) == pass.Dependencies.end())
                    pass.Dependencies.push_back(previous);
            };
            auto dataDepend = [&](uint32_t previous) {
                if (std::find(pass.DataDependencies.begin(), pass.DataDependencies.end(), previous) == pass.DataDependencies.end())
                    pass.DataDependencies.push_back(previous);
            };

            for (const auto& required : pass.Required) {
                auto found = names.find(required);
                if (found == names.end() || found->second == p) {
                    return Fail(pass.Name + ": dependency must precede its consumer: " + required);
                }
                depend(found->second);
                dataDepend(found->second);
            }

            std::unordered_map<Resource, std::vector<RHI::RHISubresourceRange>> usedRanges;
            for (const auto& use : pass.Uses) {
                if (use.Texture >= m_Textures.size()) return Fail(pass.Name + ": undefined resource");
                auto& ranges = usedRanges[use.Texture];
                for (const auto& prevRange : ranges) {
                    if (RHI::SubresourceRangesOverlap(prevRange, use.Subresource)) {
                        return Fail(pass.Name + ": aliased or duplicate resource use");
                    }
                }
                ranges.push_back(use.Subresource);
                const auto& texture = m_Textures[use.Texture];

                const bool reads = use.Mode != Access::Write || use.LoadOp == Load::Load;
                const bool writes = use.Mode != Access::Read;
                const bool attachment = use.Layout == RHI::RHIResourceLayout::ColorAttachment ||
                                        use.Layout == RHI::RHIResourceLayout::DepthStencilWrite;
                if (use.Layout == RHI::RHIResourceLayout::Undefined) return Fail(pass.Name + ": undefined layout");
                const bool readLayout = use.Layout == RHI::RHIResourceLayout::ShaderResource ||
                    use.Layout == RHI::RHIResourceLayout::CopySource || use.Layout == RHI::RHIResourceLayout::ResolveSource ||
                    use.Layout == RHI::RHIResourceLayout::DepthStencilRead;
                const bool writeLayout = use.Layout == RHI::RHIResourceLayout::CopyDest || use.Layout == RHI::RHIResourceLayout::ResolveDest;
                if ((attachment || use.Layout == RHI::RHIResourceLayout::ShaderResourceStorage) && use.Mode == Access::Read)
                    return Fail(pass.Name + ": writable view requires explicit write access: " + texture.Name);
                if ((readLayout && use.Mode != Access::Read) || (writeLayout && use.Mode != Access::Write))
                    return Fail(pass.Name + ": layout/access mismatch: " + texture.Name);
                if ((use.LoadOp != Load::None && (!writes || !attachment)) ||
                    (writes && attachment && use.LoadOp == Load::None))
                    return Fail(pass.Name + ": invalid attachment load declaration: " + texture.Name);
                if (!writes && use.StoreOp == Store::Discard) return Fail(pass.Name + ": read cannot discard contents");

                auto& tr = texTrackers[use.Texture];
                const uint16_t mipBegin = use.Subresource.MipOffset;
                const uint16_t mipCount = use.Subresource.MipNum == nri::REMAINING
                    ? (mipBegin < tr.Mips ? static_cast<uint16_t>(tr.Mips - mipBegin) : 0u)
                    : use.Subresource.MipNum;
                const uint16_t layerBegin = use.Subresource.LayerOffset;
                const uint16_t layerCount = use.Subresource.LayerNum == nri::REMAINING
                    ? (layerBegin < tr.Layers ? static_cast<uint16_t>(tr.Layers - layerBegin) : 0u)
                    : use.Subresource.LayerNum;
                if (mipCount == 0 || layerCount == 0 ||
                    mipBegin + mipCount > tr.Mips || layerBegin + layerCount > tr.Layers) {
                    return Fail(pass.Name + ": subresource range out of bounds: " + texture.Name);
                }

                for (uint16_t l = layerBegin; l < layerBegin + layerCount; ++l) {
                    for (uint16_t m = mipBegin; m < mipBegin + mipCount; ++m) {
                        const size_t subIdx = static_cast<size_t>(l) * tr.Mips + m;
                        if (reads && !tr.Defined[subIdx]) {
                            return Fail(pass.Name + ": read/LOAD before stored write: " + texture.Name);
                        }
                        if (tr.Writers[subIdx] >= 0) {
                            depend(static_cast<uint32_t>(tr.Writers[subIdx]));
                            if (reads) dataDepend(static_cast<uint32_t>(tr.Writers[subIdx]));
                        }
                        if (writes) {
                            for (auto prior : tr.Readers[subIdx]) depend(prior); // WAR as well as RAW/WAW.
                            tr.Readers[subIdx].clear();
                            tr.Writers[subIdx] = p;
                            tr.Defined[subIdx] = use.StoreOp == Store::Preserve;
                        } else {
                            tr.Readers[subIdx].push_back(p);
                        }
                    }
                }
            }

            for (const auto& use : pass.Buffers) {
                const std::string tag = use.Name.empty() ? std::string{} : (" (" + use.Name + ")");
                const bool isTransientBuf = (use.TransientBuffer != UINT32_MAX && m_Transient &&
                                             use.TransientBuffer < m_Transient->Buffers.size() &&
                                             m_Transient->Buffers[use.TransientBuffer].IsTransient);
                if (!isTransientBuf && !use.Lease.IsLive()) {
                    return Fail(pass.Name + ": missing buffer generation" + tag);
                }
                const auto writes = RHI::RHIAccess::CopyDest | RHI::RHIAccess::ShaderResourceStorage;
                if ((use.Mode == Access::Read) == ((use.Access & writes) != RHI::RHIAccess::None))
                    return Fail(pass.Name + ": buffer layout/access mismatch" + tag);

                auto state = std::find_if(buffers.begin(), buffers.end(), [&](const BufferState& b) {
                    if (use.TransientBuffer != UINT32_MAX && b.TransientSlot != UINT32_MAX) {
                        return b.TransientSlot == use.TransientBuffer;
                    }
                    return b.Handle && b.Handle == use.Lease.GetHandle();
                });
                if (state == buffers.end()) {
                    buffers.push_back({use.TransientBuffer, use.Lease.GetHandle(), use.Defined, -1, {}});
                    state = buffers.end() - 1;
                }
                if (use.Mode != Access::Write && !state->Defined) return Fail(pass.Name + ": buffer read before stored write" + tag);
                if (state->Writer >= 0) {
                    depend(static_cast<uint32_t>(state->Writer));
                    if (use.Mode != Access::Write) dataDepend(static_cast<uint32_t>(state->Writer));
                }
                if (use.Mode == Access::Read) {
                    state->Readers.push_back(p);
                } else {
                    for (auto reader : state->Readers) depend(reader);
                    state->Readers.clear();
                    state->Writer = p;
                    state->Defined = true;
                }
            }
        }

        const bool cullingActive = m_EnableDeadPassCulling || !m_OutputTextures.empty() ||
                                   !m_OutputBuffers.empty() || !m_OutputBufferHandles.empty() ||
                                   !m_SideEffectPassNames.empty();
        if (cullingActive && !m_Passes.empty()) {
            std::vector<bool> keep(m_Passes.size(), false);
            std::queue<uint32_t> work;
            auto enqueuePass = [&](uint32_t idx) {
                if (idx < m_Passes.size() && !keep[idx]) {
                    keep[idx] = true;
                    work.push(idx);
                }
            };
            for (uint32_t p = 0; p < m_Passes.size(); ++p) {
                const auto& pass = m_Passes[p];
                if (std::find(m_SideEffectPassNames.begin(), m_SideEffectPassNames.end(), pass.Name) != m_SideEffectPassNames.end()) {
                    enqueuePass(p);
                    continue;
                }
                bool writesOutput = false;
                for (const auto& use : pass.Uses) {
                    if (use.Mode != Access::Read &&
                        std::find(m_OutputTextures.begin(), m_OutputTextures.end(), use.Texture) != m_OutputTextures.end()) {
                        writesOutput = true;
                        break;
                    }
                }
                if (!writesOutput) {
                    for (const auto& buse : pass.Buffers) {
                        if (buse.Mode == Access::Read) continue;
                        if ((buse.TransientBuffer != UINT32_MAX &&
                             std::find(m_OutputBuffers.begin(), m_OutputBuffers.end(), buse.TransientBuffer) != m_OutputBuffers.end()) ||
                            (buse.Lease.GetHandle() &&
                             std::find(m_OutputBufferHandles.begin(), m_OutputBufferHandles.end(), buse.Lease.GetHandle()) != m_OutputBufferHandles.end())) {
                            writesOutput = true;
                            break;
                        }
                    }
                }
                if (writesOutput) enqueuePass(p);
            }
            while (!work.empty()) {
                const uint32_t cur = work.front();
                work.pop();
                for (uint32_t dep : m_Passes[cur].DataDependencies) {
                    enqueuePass(dep);
                }
            }
            for (uint32_t p = 0; p < m_Passes.size(); ++p) {
                m_Passes[p].Culled = !keep[p];
                if (!m_Passes[p].Culled) {
                    m_LivePassOrder.push_back(p);
                } else {
                    ++m_CompileStats.CulledPasses;
                }
            }
        } else {
            m_LivePassOrder.reserve(m_Passes.size());
            for (uint32_t p = 0; p < m_Passes.size(); ++p) {
                m_Passes[p].Culled = false;
                m_LivePassOrder.push_back(p);
            }
        }

        m_CompileStats.TotalPasses = static_cast<uint32_t>(m_Passes.size());
        m_CompileStats.LivePasses = static_cast<uint32_t>(m_LivePassOrder.size());

        {
            const auto& rhiCaps = RHI::RHIDevice::Get().GetCapabilities();
            const bool allowAsyncCompute = m_AsyncComputeOverride.value_or(rhiCaps.SupportsAsyncCompute);
            const bool allowAsyncCopy = m_AsyncCopyOverride.value_or(rhiCaps.SupportsAsyncCopy);

            for (uint32_t p : m_LivePassOrder) {
                auto& pass = m_Passes[p];
                switch (pass.RequestedQueue) {
                    case PassQueue::AsyncCompute:
                        pass.EffectiveQueue = allowAsyncCompute ? PassQueue::AsyncCompute : PassQueue::Graphics;
                        break;
                    case PassQueue::AsyncCopy:
                        pass.EffectiveQueue = allowAsyncCopy ? PassQueue::AsyncCopy : PassQueue::Graphics;
                        break;
                    case PassQueue::Graphics:
                    default:
                        pass.EffectiveQueue = PassQueue::Graphics;
                        break;
                }
                if (pass.EffectiveQueue == PassQueue::AsyncCompute) {
                    ++m_CompileStats.AsyncComputePasses;
                } else if (pass.EffectiveQueue == PassQueue::AsyncCopy) {
                    ++m_CompileStats.AsyncCopyPasses;
                }
            }

            std::vector<std::array<int32_t, 3>> knownQueuePass(m_Passes.size(), {-1, -1, -1});
            for (uint32_t p : m_LivePassOrder) {
                const auto& pass = m_Passes[p];
                const size_t waitQIdx = static_cast<size_t>(pass.EffectiveQueue);
                std::array<int32_t, 3> latestDepOnQueue = {-1, -1, -1};
                for (uint32_t depIdx : pass.Dependencies) {
                    if (depIdx >= m_Passes.size() || m_Passes[depIdx].Culled) continue;
                    const size_t depQIdx = static_cast<size_t>(m_Passes[depIdx].EffectiveQueue);
                    for (size_t q = 0; q < 3; ++q) {
                        knownQueuePass[p][q] = std::max(knownQueuePass[p][q], knownQueuePass[depIdx][q]);
                    }
                    knownQueuePass[p][depQIdx] = std::max(knownQueuePass[p][depQIdx], static_cast<int32_t>(depIdx));
                    if (depQIdx != waitQIdx) {
                        latestDepOnQueue[depQIdx] = std::max(latestDepOnQueue[depQIdx], static_cast<int32_t>(depIdx));
                    }
                }
                for (size_t sq = 0; sq < 3; ++sq) {
                    if (sq == waitQIdx || latestDepOnQueue[sq] < 0) continue;
                    bool alreadyCoveredBySameQueue = false;
                    for (uint32_t depIdx : pass.Dependencies) {
                        if (depIdx >= m_Passes.size() || m_Passes[depIdx].Culled) continue;
                        if (static_cast<size_t>(m_Passes[depIdx].EffectiveQueue) == waitQIdx &&
                            knownQueuePass[depIdx][sq] >= latestDepOnQueue[sq]) {
                            alreadyCoveredBySameQueue = true;
                            break;
                        }
                    }
                    if (!alreadyCoveredBySameQueue) {
                        m_CrossQueueSyncs.push_back({
                            static_cast<uint32_t>(latestDepOnQueue[sq]),
                            p,
                            static_cast<PassQueue>(sq),
                            pass.EffectiveQueue
                        });
                    }
                }
            }
            m_CompileStats.CrossQueueSyncEdges = static_cast<uint32_t>(m_CrossQueueSyncs.size());
        }

        if (!RealizeTransients(strictPhysicalResources)) {
            return false;
        }

        if (strictPhysicalResources) {
            auto& resources = RHI::RHIDevice::Get().GetResources();
            const auto& core = RHI::RHIDevice::Get().GetNRICore();
            for (uint32_t p : m_LivePassOrder) {
                const auto& pass = m_Passes[p];
                for (const auto& use : pass.Uses) {
                    const auto& texture = m_Textures[use.Texture];
                    if (!texture.Native || !texture.Lease.IsLive()) {
                        return Fail(pass.Name + ": resource has no live physical generation: " + texture.Name);
                    }
                    const auto usage = core.GetTextureDesc(*texture.Native).usage;
                    const bool supported =
                        (use.Layout != RHI::RHIResourceLayout::ShaderResource || bool(usage & nri::TextureUsageBits::SHADER_RESOURCE)) &&
                        (use.Layout != RHI::RHIResourceLayout::ShaderResourceStorage || bool(usage & nri::TextureUsageBits::SHADER_RESOURCE_STORAGE)) &&
                        (use.Layout != RHI::RHIResourceLayout::ColorAttachment || bool(usage & nri::TextureUsageBits::COLOR_ATTACHMENT)) &&
                        ((use.Layout != RHI::RHIResourceLayout::DepthStencilWrite && use.Layout != RHI::RHIResourceLayout::DepthStencilRead) ||
                         bool(usage & nri::TextureUsageBits::DEPTH_STENCIL_ATTACHMENT));
                    if (!supported) {
                        return Fail(pass.Name + ": physical texture usage does not support declaration: " + texture.Name);
                    }
                }
                for (const auto& use : pass.Buffers) {
                    const std::string tag = use.Name.empty() ? std::string{} : (" (" + use.Name + ")");
                    bool physical = false;
                    for (const auto& input : resources.GetAccesses(use.Lease)) {
                        if (!input.Buffer) continue;
                        physical = true;
                        const auto usage = core.GetBufferDesc(*input.Buffer).usage;
                        const auto supports = [&](RHI::RHIAccess access, nri::BufferUsageBits flag) {
                            return (use.Access & access) == RHI::RHIAccess::None || bool(usage & flag);
                        };
                        if (!supports(RHI::RHIAccess::VertexBuffer, nri::BufferUsageBits::VERTEX) ||
                            !supports(RHI::RHIAccess::IndexBuffer, nri::BufferUsageBits::INDEX) ||
                            !supports(RHI::RHIAccess::ConstantBuffer, nri::BufferUsageBits::CONSTANT) ||
                            !supports(RHI::RHIAccess::ShaderResourceRead, nri::BufferUsageBits::SHADER_RESOURCE) ||
                            !supports(RHI::RHIAccess::ShaderResourceStorage, nri::BufferUsageBits::SHADER_RESOURCE_STORAGE) ||
                            !supports(RHI::RHIAccess::ArgumentBuffer, nri::BufferUsageBits::ARGUMENT)) {
                            return Fail(pass.Name + ": physical buffer usage does not support declaration" + tag);
                        }
                    }
                    if (!use.Lease.IsLive() || !physical) {
                        return Fail(pass.Name + ": missing buffer generation" + tag);
                    }
                }
            }
        }

        m_Compiled = true;
        m_Sealed = true;
        return true;
    }

    void RenderGraph::PrepareForQueueSwitch() {
        if (m_PassOpen && m_PassObserver && m_ActiveCommands && m_ActivePass < m_Passes.size()) {
            m_PassObserver->OnPassEnd(m_Passes[m_ActivePass].Name, *m_ActiveCommands);
        }
        m_PassOpen = false;
        m_ActiveCommands = nullptr;
        if (m_Commands) {
            RHI::RHIDevice::Get().GetResources().ClearAccessValidator(m_Commands, this);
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
        } else if (needTextureAliasHook || needBufferAliasHook) {
            if (m_Commands) RHI::RHIDevice::Get().GetResources().ClearAccessValidator(native, this);
        }

        if (needTextureAliasHook) {
            std::vector<nri::Texture*> passTextures;
            std::vector<RHI::RHIResourceLayout> passLayouts;
            passTextures.reserve(m_Passes[passIndex].Uses.size());
            passLayouts.reserve(m_Passes[passIndex].Uses.size());
            for (const auto& use : m_Passes[passIndex].Uses) {
                passTextures.push_back(m_Textures[use.Texture].Native);
                passLayouts.push_back(use.Layout);
            }
            if (m_Transient && m_Transient->ScopeActive &&
                !m_Transient->Scope.EmitAliasesForTextures(commands, passTextures, passLayouts)) {
                return Fail(std::string(name) + ": transient texture alias barrier failed: " + m_Transient->Scope.GetError());
            }
            if (m_PrePassAliasHook && !m_PrePassAliasHook(name, passTextures, passLayouts, commands)) {
                return Fail(std::string(name) + ": transient alias barrier failed");
            }
        }

        auto& resources = RHI::RHIDevice::Get().GetResources();
        if (needBufferAliasHook && !m_Passes[passIndex].Buffers.empty()) {
            std::vector<nri::Buffer*> passBuffers;
            std::vector<RHI::RHIAccess> passAccesses;
            passBuffers.reserve(m_Passes[passIndex].Buffers.size());
            passAccesses.reserve(m_Passes[passIndex].Buffers.size());
            for (const auto& use : m_Passes[passIndex].Buffers) {
                for (const auto& input : resources.GetAccesses(use.Lease)) {
                    if (!input.Buffer) continue;
                    passBuffers.push_back(input.Buffer);
                    passAccesses.push_back(use.Access);
                    break;
                }
            }
            if (m_Transient && m_Transient->ScopeActive &&
                !m_Transient->Scope.EmitAliasesForBuffers(commands, passBuffers, passAccesses)) {
                return Fail(std::string(name) + ": transient buffer alias barrier failed: " + m_Transient->Scope.GetError());
            }
            if (m_PrePassBufferAliasHook && !m_PrePassBufferAliasHook(name, passBuffers, passAccesses, commands)) {
                return Fail(std::string(name) + ": transient buffer alias barrier failed");
            }
        }

        if (m_ValidateBindings && !resources.SetAccessValidator(native, this,
            [this](const RHI::RHIResourceAccess& input) { return Validate(input); }))
            return Fail(std::string(name) + ": command access scope unavailable");
        m_Commands = native;
        m_CommandLease = commandLease;
        RHI::RHIBarrierGroup barrierGroup;
        for (const auto& use : m_Passes[passIndex].Uses) {
            auto& texture = m_Textures[use.Texture];
            if (!texture.Native) return Fail(std::string(name) + ": missing physical texture: " + texture.Name);
            if (!texture.Lease.IsLive() || !commands.KeepAlive(texture.Lease))
                return Fail(std::string(name) + ": dead texture generation: " + texture.Name);
            // Undefined is a request to consult the device's transactional state
            // journal, not an instruction to discard an already written image.
            barrierGroup.AddTexture(texture.Native, RHI::RHIResourceLayout::Undefined, use.Layout, use.Subresource);
        }
        std::vector<nri::Buffer*> seenBuffers;
        for (const auto& use : m_Passes[passIndex].Buffers) {
            const std::string tag = use.Name.empty() ? std::string{} : (" (" + use.Name + ")");
            if (!use.Lease.IsLive())
                return Fail(std::string(name) + ": dead buffer generation" + tag);
            if (use.Access == RHI::RHIAccess::ConstantBuffer && resources.IsHostBackedBuffer(use.Lease)) {
                // Host-upload pass uniforms are frequently updated via RHIBuffer::UpdateData
                // immediately after BeginPass; SetRootDescriptor / DeclareDescriptorRead retains
                // their lease cleanly at bind time without forcing an in-use reallocation here.
                continue;
            }
            if (!commands.KeepAlive(use.Lease))
                return Fail(std::string(name) + ": dead buffer generation" + tag);
            const auto writeMask = RHI::RHIAccess::CopyDest | RHI::RHIAccess::ShaderResourceStorage;
            const auto initialAccess = ((use.Access & writeMask) != RHI::RHIAccess::None)
                ? (use.Access & writeMask)
                : use.Access;
            const auto afterStage = RHI::GetDefaultStageForBufferAccess(initialAccess);
            for (const auto& input : resources.GetAccesses(use.Lease)) {
                if (!input.Buffer) continue;
                if (std::find(seenBuffers.begin(), seenBuffers.end(), input.Buffer) != seenBuffers.end()) continue;
                seenBuffers.push_back(input.Buffer);
                barrierGroup.AddBuffer(input.Buffer, RHI::RHIAccess::None, initialAccess, RHI::RHIPipelineStage::None, afterStage);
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
        for (const auto& pass : m_Passes) {
            if (pass.Name == passName) return pass.Culled;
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
        for (size_t i = 0; i < m_Passes.size(); ++i) {
            if (m_Passes[i].Name == passName) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    std::string_view RenderGraph::GetPassName(uint32_t passIndex) const {
        return passIndex < m_Passes.size() ? std::string_view(m_Passes[passIndex].Name) : std::string_view{};
    }
}
