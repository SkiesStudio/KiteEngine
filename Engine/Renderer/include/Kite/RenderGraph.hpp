#pragma once

#include <Kite/Export.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIResource.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {
    class RenderTransientCache;
    enum class RenderViewKind : uint8_t;
    namespace RHI {
        class RHIBuffer;
        class RHICommandBuffer;
        class RHITexture;
        struct RHIBufferDesc;
        struct RHICompletionToken;
        struct RHITextureDesc;
        struct RHIViewTargetDesc;
    }

    class IRenderGraphPassObserver {
    public:
        virtual ~IRenderGraphPassObserver() = default;
        virtual void OnPassBegin(std::string_view passName, const RHI::RHICommandBuffer& commands) = 0;
        virtual void OnPassEnd(std::string_view passName, const RHI::RHICommandBuffer& commands) = 0;
    };

    // Unified Render Dependency Graph (v2): manages imported leases and graph-owned
    // transient allocations, subresource transitions, alias barriers, and dead-pass culling.
    class RenderGraph {
    public:
        KITE_API RenderGraph();
        RenderGraph(const RenderGraph&) = delete;
        RenderGraph& operator=(const RenderGraph&) = delete;
        KITE_API ~RenderGraph();
        KITE_API void Reset();
        using Resource = uint32_t;
        using BufferResource = uint32_t;
        enum class Access { Read, Write, ReadWrite };
        enum class Load { None, Load, Clear, Discard };
        enum class Store { Preserve, Discard };
        enum class TransientAllocationMode : uint8_t { Committed, PlacedUnaliased, AliasingIfValidated };
        enum class PassQueue : uint8_t { Graphics = 0, AsyncCompute = 1, AsyncCopy = 2 };
        struct CrossQueueSync {
            uint32_t SignalPassIndex = UINT32_MAX;
            uint32_t WaitPassIndex = UINT32_MAX;
            PassQueue SignalQueue = PassQueue::Graphics;
            PassQueue WaitQueue = PassQueue::Graphics;
        };
        struct Use {
            Resource Texture;
            RHI::RHIResourceLayout Layout;
            Access Mode = Access::Read;
            Load LoadOp = Load::None;
            Store StoreOp = Store::Preserve;
            RHI::RHISubresourceRange Subresource = RHI::RHISubresourceRange::Whole();
        };
        struct CompileStats {
            uint32_t TotalPasses = 0;
            uint32_t LivePasses = 0;
            uint32_t CulledPasses = 0;
            uint32_t LiveTransientResources = 0;
            uint32_t CulledTransientResources = 0;
            uint32_t BatchedBarrierGroups = 0;
            uint32_t EmittedTextureBarriers = 0;
            uint32_t EmittedBufferBarriers = 0;
            uint32_t AsyncComputePasses = 0;
            uint32_t AsyncCopyPasses = 0;
            uint32_t CrossQueueSyncEdges = 0;
        };
        struct TransientStats {
            bool Valid = false;
            bool UsesPlacedMemory = false;
            bool UsesAliasing = false;
            bool FromPlanCache = false;
            bool FromAllocationCache = false;
            uint64_t NativeRequestedBytes = 0;
            uint64_t AllocatedBackingBytes = 0;
            uint64_t EstimatedPlanBytes = 0;
            uint32_t HeapCount = 0;
            uint32_t AliasEventCount = 0;
            std::string Diagnostic;
        };

        KITE_API Resource Import(std::string name, nri::Texture* texture, bool contentsDefined = false);
        KITE_API Resource CreateTexture(std::string name, const RHI::RHITextureDesc& desc, bool allowAlias = true);
        KITE_API BufferResource ImportBuffer(std::string name, RHI::RHIResourceLease lease, bool contentsDefined = true);
        KITE_API BufferResource CreateBuffer(std::string name, const RHI::RHIBufferDesc& desc, bool allowAlias = true);
        KITE_API void AddPass(std::string name, std::vector<Use> uses,
                              std::vector<std::string> dependencies = {});
        KITE_API void AddPass(std::string name, PassQueue queue, std::vector<Use> uses,
                              std::vector<std::string> dependencies = {});
        KITE_API bool SetPassQueue(std::string_view passName, PassQueue queue);
        KITE_API PassQueue GetPassQueue(std::string_view passName) const;
        KITE_API PassQueue GetEffectivePassQueue(std::string_view passName) const;
        KITE_API PassQueue GetEffectivePassQueue(uint32_t passIndex) const;
        const std::vector<CrossQueueSync>& GetCrossQueueSyncs() const { return m_CrossQueueSyncs; }
        void SetQueueCapabilitiesOverride(std::optional<bool> asyncCompute, std::optional<bool> asyncCopy) {
            m_AsyncComputeOverride = asyncCompute;
            m_AsyncCopyOverride = asyncCopy;
        }
        // Prepare may add exact immutable external inputs before Compile. Record
        // only consumes them; binding never expands the declared resource set.
        void SetBackendPolicy(const RenderBackendPolicy* policy) { m_BackendPolicy = policy; }
        KITE_API void SetViewKind(RenderViewKind kind);
        KITE_API void BindTransientCache(RenderTransientCache* cache,
                                         const RHI::RHIViewTargetDesc& targetDesc,
                                         uint64_t targetGeneration,
                                         TransientAllocationMode mode = TransientAllocationMode::AliasingIfValidated,
                                         uint64_t graphSignature = 0);
        KITE_API void MarkOutput(Resource texture);
        KITE_API void MarkBufferOutput(BufferResource buffer);
        KITE_API void MarkBufferHandleOutput(RHI::RHIResourceHandle handle);
        KITE_API void MarkAccelerationStructureHandleOutput(RHI::RHIResourceHandle handle);
        KITE_API void MarkPassSideEffect(std::string_view passName);
        KITE_API void SetEnableDeadPassCulling(bool enable);
        KITE_API bool RequirePassFeatures(std::string_view pass, std::vector<BackendFeature> features);
        KITE_API bool DeclareRead(std::string_view pass, const void* alias);
        KITE_API bool DeclareBuffer(std::string_view pass, RHI::RHIResourceLease buffer,
            RHI::RHIAccess access, Access mode = Access::Read, bool contentsDefined = true,
            std::string resourceName = {},
            RHI::RHIPipelineStage stageOverride = RHI::RHIPipelineStage::None);
        KITE_API bool DeclareTransientBuffer(std::string_view pass, BufferResource buffer,
            RHI::RHIAccess access, Access mode = Access::Read);
        KITE_API bool DeclareAccelerationStructure(std::string_view pass, RHI::RHIResourceLease accelerationStructure,
            RHI::RHIAccess access, Access mode = Access::Read, bool contentsDefined = false,
            std::string resourceName = {});
        // When strictPhysicalResources is true, every resource used by a live pass
        // must have a native resource and live generation lease (transients are realized here).
        KITE_API bool Compile(bool strictPhysicalResources = false, bool validateBindings = true);
        KITE_API bool BeginPass(std::string_view name, RHI::RHICommandBuffer& commands);
        KITE_API void PrepareForQueueSwitch();
        KITE_API bool PrepareTexturesForComputeQueue(uint32_t startPassIndex, RHI::RHICommandBuffer& graphicsCommands, bool* outEmittedWork = nullptr);
        void SetPassObserver(IRenderGraphPassObserver* observer) { m_PassObserver = observer; }
        // Validate and retain a descriptor's actual transitive inputs against
        // the compiled pass. This never adds inputs or injects a late barrier.
        KITE_API bool DeclareDescriptorRead(const void* descriptor, RHI::RHICommandBuffer& commands);
        using PrePassAliasHook = std::function<bool(std::string_view passName,
                                                    const std::vector<nri::Texture*>& textures,
                                                    const std::vector<RHI::RHIResourceLayout>& layouts,
                                                    RHI::RHICommandBuffer& commands)>;
        using PrePassBufferAliasHook = std::function<bool(std::string_view passName,
                                                          const std::vector<nri::Buffer*>& buffers,
                                                          const std::vector<RHI::RHIAccess>& accesses,
                                                          RHI::RHICommandBuffer& commands)>;
        void SetPrePassAliasHook(PrePassAliasHook hook) { m_PrePassAliasHook = std::move(hook); }
        void SetPrePassBufferAliasHook(PrePassBufferAliasHook hook) { m_PrePassBufferAliasHook = std::move(hook); }
        KITE_API RHI::RHITexture* GetTransientTexture(Resource texture) const;
        KITE_API RHI::RHIBuffer* GetTransientBuffer(BufferResource buffer) const;
        KITE_API bool HasTransients() const;
        KITE_API TransientStats GetTransientStats() const;
        KITE_API bool MarkTransientsSubmitted(const RHI::RHICompletionToken& token);
        KITE_API void AbandonTransients();
        KITE_API void EndRecording();
        bool IsComplete() const { return m_Compiled && m_NextPass == m_LivePassOrder.size(); }
        KITE_API bool IsPassCulled(std::string_view passName) const;
        KITE_API bool IsPassCulled(uint32_t passIndex) const;
        KITE_API uint32_t GetCulledPassCount() const;
        KITE_API std::vector<std::string> GetCulledPassNames() const;
        KITE_API CompileStats GetCompileStats() const;
        KITE_API int32_t FindPassIndex(std::string_view passName) const;
        KITE_API std::string_view GetPassName(uint32_t passIndex) const;
        size_t GetPassCount() const { return m_Passes.size(); }
        const std::string& GetError() const { return m_Error; }
        const std::vector<uint32_t>& GetDependencies(uint32_t pass) const { return m_Passes.at(pass).Dependencies; }

    private:
        struct Texture {
            std::string Name;
            nri::Texture* Native = nullptr;
            bool Defined = false;
            RHI::RHIResourceLease Lease;
            bool IsTransient = false;
            uint32_t TransientSlot = UINT32_MAX;
        };
        struct Pass {
            std::string Name;
            uint64_t NameHash = 0;
            std::vector<Use> Uses;
            std::vector<std::string> Required;
            std::vector<uint32_t> Dependencies;
            std::vector<uint32_t> DataDependencies;
            struct BufferUse {
                RHI::RHIResourceLease Lease;
                RHI::RHIAccess Access;
                RenderGraph::Access Mode;
                bool Defined;
                std::string Name;
                BufferResource TransientBuffer = UINT32_MAX;
                bool IsAccelerationStructure = false;
                RHI::RHIPipelineStage StageOverride = RHI::RHIPipelineStage::None;
            };
            std::vector<BufferUse> Buffers;
            std::vector<BackendFeature> RequiredFeatures;
            PassQueue RequestedQueue = PassQueue::Graphics;
            PassQueue EffectiveQueue = PassQueue::Graphics;
            bool Culled = false;
        };
        struct TransientState;
        struct CompileScratch;
        TransientState& EnsureTransient();
        CompileScratch& EnsureScratch();
        bool RealizeTransients(bool strictPhysicalResources);
        bool Validate(const RHI::RHIResourceAccess& access);
        bool Fail(std::string error);
        const RenderBackendPolicy* m_BackendPolicy = nullptr;
        std::vector<Texture> m_Textures;
        std::vector<Pass> m_Passes;
        std::vector<uint32_t> m_LivePassOrder;
        std::vector<Resource> m_OutputTextures;
        std::vector<BufferResource> m_OutputBuffers;
        std::vector<RHI::RHIResourceHandle> m_OutputBufferHandles;
        std::vector<std::string> m_SideEffectPassNames;
        std::vector<uint64_t> m_SideEffectPassHashes;
        bool m_EnableDeadPassCulling = false;
        uint8_t m_ViewKindValue = 0;
        std::optional<bool> m_AsyncComputeOverride;
        std::optional<bool> m_AsyncCopyOverride;
        std::vector<CrossQueueSync> m_CrossQueueSyncs;
        CompileStats m_CompileStats{};
        std::unique_ptr<TransientState> m_Transient;
        std::unique_ptr<CompileScratch> m_CompileScratch;
        PrePassAliasHook m_PrePassAliasHook;
        PrePassBufferAliasHook m_PrePassBufferAliasHook;
        IRenderGraphPassObserver* m_PassObserver = nullptr;
        const RHI::RHICommandBuffer* m_ActiveCommands = nullptr;
        bool m_PassOpen = false;
        std::string m_Error;
        size_t m_NextPass = 0;
        bool m_Compiled = false;
        bool m_Sealed = false;
        bool m_ValidateBindings = true;
        const void* m_Commands = nullptr;
        RHI::RHIResourceLease m_CommandLease;
        std::vector<const void*> m_RecordedCommandPointers;
        std::vector<RHI::RHIResourceLease> m_RecordedCommandLeases;
        size_t m_ActivePass = 0;
    };
}
