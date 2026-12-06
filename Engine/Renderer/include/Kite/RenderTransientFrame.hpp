#pragma once
#include <Kite/RenderTransientGraph.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHITransientResources.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <functional>
#include <memory>

namespace Kite {
    class RenderTransientFrame;
    class RenderTransientBorrowScope;

    // Owner-thread cache of compiled transient graph plans and ring-slotted
    // placed allocations keyed by RHIViewTargetDesc generation and graph structure.
    class RenderTransientCache {
    public:
        struct CacheStats {
            uint64_t PlanCompiles = 0;
            uint64_t PlanCacheHits = 0;
            uint64_t AllocationCreates = 0;
            uint64_t AllocationCacheHits = 0;
            uint32_t EntryCount = 0;
            uint32_t SlotCount = 0;
            uint64_t DeviceEpoch = 0;
        };

        KITE_API RenderTransientCache();
        KITE_API ~RenderTransientCache();
        RenderTransientCache(const RenderTransientCache&) = delete;
        RenderTransientCache& operator=(const RenderTransientCache&) = delete;
        KITE_API RenderTransientCache(RenderTransientCache&&) noexcept;
        KITE_API RenderTransientCache& operator=(RenderTransientCache&&) noexcept;

        KITE_API void Clear();
        KITE_API void RetireGeneration(uint64_t targetGeneration);
        KITE_API CacheStats GetStats() const;

    private:
        friend class RenderTransientFrame;
        friend class RenderTransientBorrowScope;
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };

    // Owns one pending transaction and the last successfully submitted generation.
    // The device's submission pins independently keep resources alive until GPU
    // completion, including after replacement or destruction of this wrapper.
    class RenderTransientFrame {
    public:
        enum class AllocationMode { Committed, PlacedUnaliased, AliasingIfValidated };
        enum class State { Empty, Prepared, Recording, Ready, Failed, Poisoned, Submitted };
        struct Diagnostics {
            bool Valid = false, UsesPlacedMemory = false, UsesAliasing = false;
            bool FromPlanCache = false, FromAllocationCache = false;
            State Lifecycle = State::Empty;
            AllocationMode RequestedMode = AllocationMode::Committed;
            uint64_t DeviceEpoch = 0, Generation = 0, LastPublishedGeneration = 0;
            uint64_t NativeRequestedBytes = 0, AllocatedBackingBytes = 0, EstimatedPlanBytes = 0;
            uint64_t RetainedPublishedBackingBytes = 0;
            uint32_t ResourceCount = 0, TransientCount = 0, BlockCount = 0, AliasEventCount = 0;
            RHI::RHICompletionToken Completion;
            std::string Diagnostic, FirstError;
        };
        struct Import { RenderTransientGraph::Resource Id; RHI::RHITransientView View; };
        // Trusted owner callback: record only declared work; do not end, reset,
        // submit or retain the borrowed command wrapper beyond this call.
        using Recorder = std::function<bool(RHI::RHICommandBuffer&)>;
        KITE_API RenderTransientFrame();
        KITE_API ~RenderTransientFrame();
        RenderTransientFrame(const RenderTransientFrame&) = delete;
        RenderTransientFrame& operator=(const RenderTransientFrame&) = delete;
        KITE_API bool Prepare(const RenderTransientGraph::Plan& declarations, const std::vector<Import>& imports = {},
                              AllocationMode mode = AllocationMode::Committed);
        KITE_API bool PrepareCached(RenderTransientCache& cache,
                                    const RHI::RHIViewTargetDesc& targetDesc,
                                    uint64_t targetGeneration,
                                    const RenderTransientGraph::Plan& declarations,
                                    const std::vector<Import>& imports = {},
                                    AllocationMode mode = AllocationMode::AliasingIfValidated,
                                    uint64_t graphSignature = 0);
        KITE_API bool Record(RenderTransientGraph::PassId pass, const Recorder& recorder);
        KITE_API bool Submit();
        KITE_API bool Abandon();
        // Borrow only for declared work in the current callback. Aliased views
        // are unavailable outside their declared pass; external outputs must be
        // imported persistent generations. Never export/capture an aliased view.
        KITE_API const RHI::RHITransientView* Get(RenderTransientGraph::Resource resource) const;
        KITE_API const RenderTransientGraph::Plan* GetPlan() const;
        // Owner-thread value snapshot. Byte totals describe this generation's
        // explicit native allocation requests, not whole-device physical VRAM.
        KITE_API Diagnostics GetDiagnostics() const;
        uint64_t GetPublishedGeneration() const { return m_Generation; }
        RHI::RHICompletionToken GetCompletion() const { return m_Completion; }
        KITE_API bool IsPoisoned() const;
        const std::string& GetError() const { return m_Error; }
    private:
        struct Storage;
        std::unique_ptr<Storage> m_Pending, m_Published;
        std::string m_Error;
        uint64_t m_Generation = 0;
        RHI::RHICompletionToken m_Completion;
        bool PrepareInternal(const RenderTransientGraph::Plan& declarations,
                             const std::vector<Import>& imports,
                             AllocationMode mode,
                             RenderTransientCache* cache,
                             const RHI::RHIViewTargetDesc* targetDesc,
                             uint64_t targetGeneration,
                             uint64_t graphSignature);
        bool Fail(std::string error);
    };

    class RenderTransientBorrowScope {
    public:
        struct Diagnostics {
            bool Valid = false, UsesPlacedMemory = false, UsesAliasing = false;
            bool FromPlanCache = false, FromAllocationCache = false;
            uint64_t DeviceEpoch = 0;
            uint64_t NativeRequestedBytes = 0, AllocatedBackingBytes = 0, EstimatedPlanBytes = 0;
            uint32_t ResourceCount = 0, TransientCount = 0, BlockCount = 0, AliasEventCount = 0;
            std::string Diagnostic, FirstError;
        };

        KITE_API RenderTransientBorrowScope();
        KITE_API ~RenderTransientBorrowScope();
        RenderTransientBorrowScope(const RenderTransientBorrowScope&) = delete;
        RenderTransientBorrowScope& operator=(const RenderTransientBorrowScope&) = delete;

        KITE_API bool Prepare(RenderTransientCache& cache,
                              const RHI::RHIViewTargetDesc& targetDesc,
                              uint64_t targetGeneration,
                              const RenderTransientGraph::Plan& declarations,
                              RenderTransientFrame::AllocationMode mode = RenderTransientFrame::AllocationMode::AliasingIfValidated,
                              uint64_t graphSignature = 0);
        KITE_API RHI::RHITexture* GetTexture(RenderTransientGraph::Resource resource) const;
        KITE_API RHI::RHIBuffer* GetBuffer(RenderTransientGraph::Resource resource) const;
        KITE_API bool EmitAliasesForTextures(RHI::RHICommandBuffer& commands,
                                             const std::vector<nri::Texture*>& textures,
                                             const std::vector<RHI::RHIResourceLayout>& layouts,
                                             bool* outEmittedAny = nullptr);
        KITE_API bool EmitAliasesForBuffers(RHI::RHICommandBuffer& commands,
                                            const std::vector<nri::Buffer*>& buffers,
                                            const std::vector<RHI::RHIAccess>& accesses,
                                            bool* outEmittedAny = nullptr);
        KITE_API bool KeepAliveAll(RHI::RHICommandBuffer& commands) const;
        KITE_API bool MarkSubmitted(const RHI::RHICompletionToken& token);
        KITE_API void Abandon();
        KITE_API void ClearPublished();

        KITE_API Diagnostics GetDiagnostics() const;
        KITE_API const RenderTransientGraph::Plan* GetPlan() const;
        const std::string& GetError() const { return m_Error; }

    private:
        struct Storage;
        std::unique_ptr<Storage> m_Pending, m_Published;
        std::string m_Error;
    };
}
