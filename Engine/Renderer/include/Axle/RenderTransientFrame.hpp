#pragma once
#include <Axle/RenderTransientGraph.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHITransientResources.hpp>
#include <Axle/RHI/RHIViewTargets.hpp>
#include <functional>
#include <memory>

namespace Axle {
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

        RenderTransientCache();
        ~RenderTransientCache();
        RenderTransientCache(const RenderTransientCache&) = delete;
        RenderTransientCache& operator=(const RenderTransientCache&) = delete;
        RenderTransientCache(RenderTransientCache&&) noexcept;
        RenderTransientCache& operator=(RenderTransientCache&&) noexcept;

        void Clear();
        void RetireGeneration(uint64_t targetGeneration);
        CacheStats GetStats() const;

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
        RenderTransientFrame();
        ~RenderTransientFrame();
        RenderTransientFrame(const RenderTransientFrame&) = delete;
        RenderTransientFrame& operator=(const RenderTransientFrame&) = delete;
        bool Prepare(const RenderTransientGraph::Plan& declarations, const std::vector<Import>& imports = {},
                     AllocationMode mode = AllocationMode::Committed);
        bool PrepareCached(RenderTransientCache& cache,
                           const RHI::RHIViewTargetDesc& targetDesc,
                           uint64_t targetGeneration,
                           const RenderTransientGraph::Plan& declarations,
                           const std::vector<Import>& imports = {},
                           AllocationMode mode = AllocationMode::AliasingIfValidated,
                           uint64_t graphSignature = 0);
        bool Record(RenderTransientGraph::PassId pass, const Recorder& recorder);
        bool Submit();
        bool Abandon();
        // Borrow only for declared work in the current callback. Aliased views
        // are unavailable outside their declared pass; external outputs must be
        // imported persistent generations. Never export/capture an aliased view.
        const RHI::RHITransientView* Get(RenderTransientGraph::Resource resource) const;
        const RenderTransientGraph::Plan* GetPlan() const;
        // Owner-thread value snapshot. Byte totals describe this generation's
        // explicit native allocation requests, not whole-device physical VRAM.
        Diagnostics GetDiagnostics() const;
        uint64_t GetPublishedGeneration() const { return m_Generation; }
        RHI::RHICompletionToken GetCompletion() const { return m_Completion; }
        bool IsPoisoned() const;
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

        RenderTransientBorrowScope();
        ~RenderTransientBorrowScope();
        RenderTransientBorrowScope(const RenderTransientBorrowScope&) = delete;
        RenderTransientBorrowScope& operator=(const RenderTransientBorrowScope&) = delete;

        bool Prepare(RenderTransientCache& cache,
                     const RHI::RHIViewTargetDesc& targetDesc,
                     uint64_t targetGeneration,
                     const RenderTransientGraph::Plan& declarations,
                     RenderTransientFrame::AllocationMode mode = RenderTransientFrame::AllocationMode::AliasingIfValidated,
                     uint64_t graphSignature = 0);
        RHI::RHITexture* GetTexture(RenderTransientGraph::Resource resource) const;
        bool EmitAliasesForTextures(RHI::RHICommandBuffer& commands,
                                    const std::vector<nri::Texture*>& textures,
                                    const std::vector<RHI::RHIResourceLayout>& layouts);
        bool KeepAliveAll(RHI::RHICommandBuffer& commands) const;
        bool MarkSubmitted(const RHI::RHICompletionToken& token);
        void Abandon();
        void ClearPublished();

        Diagnostics GetDiagnostics() const;
        const RenderTransientGraph::Plan* GetPlan() const;
        const std::string& GetError() const { return m_Error; }

    private:
        struct Storage;
        std::unique_ptr<Storage> m_Pending, m_Published;
        std::string m_Error;
    };
}
