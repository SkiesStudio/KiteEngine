#pragma once

#include <Kite/Export.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/VSMPageCache.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace Kite {

    struct VSMClipmapPrevState {
        glm::ivec2 OriginPages{ 0 };
        glm::ivec2 ToroidalOffset{ 0 };
        int32_t OriginDepthPage = 0;
        glm::vec3 LightDirection{ 0.0f, 1.0f, 0.0f };
        bool Valid = false;
    };

    struct VSMClipmapLevelResult {
        VSMViewDesc ViewDesc{};
        glm::ivec2 OriginPages{ 0 };
        glm::ivec2 DeltaPages{ 0 };
        glm::ivec2 NewToroidalOffset{ 0 };
        int32_t OriginDepthPage = 0;
        bool FullInvalidation = false;
    };

    struct VSMPhysicalTileMeta {
        uint32_t BoundEntryIndex = kVSMInvalidPageIndex;
        uint64_t LastUsedFrame = 0ull;
        VSMPagePriorityTier Priority = VSMPagePriorityTier::LocalFar;
        bool Pinned = false;
        bool Allocated = false;
    };

    struct VSMLocalBudgetPolicy {
        uint32_t MaxPhysicalPages = kVSMMaxPhysicalPages;
        uint32_t MaxLocalVirtualDim = kVSMLocalMaxVirtualDim;
        uint32_t GlobalMipBias = 0u;
        uint32_t NonHeroMipBias = 0u;
        uint32_t MaxActiveLocalViews = kVSMMaxLocalViews;
    };

    struct VSMPageAllocationStats {
        uint32_t RequestedPages = 0u;
        uint32_t AllocatedPages = 0u;
        uint32_t ReusedPages = 0u;
        uint32_t NewlyAllocatedPages = 0u;
        uint32_t EvictedPages = 0u;
        uint32_t DirtyPages = 0u;
        uint32_t OverflowPages = 0u;
    };

    KITE_API glm::ivec2 WrapToroidalPageCoord(glm::ivec2 coord,
                                              glm::ivec2 toroidalOffset,
                                              uint32_t dim = kVSMDirectionalPageTableDim) noexcept;

    KITE_API uint32_t SelectLocalLightPageTableDim(float screenProjectedPixels,
                                                   uint32_t maxDim = kVSMLocalMaxPageTableDim) noexcept;

    KITE_API VSMLocalMipTier PageTableDimToLocalMipTier(uint32_t dim) noexcept;

    KITE_API VSMClipmapLevelResult ComputeToroidalClipmapLevel(const glm::dvec3& cameraWorldPos,
                                                               const glm::vec3& lightDirection,
                                                               uint32_t levelIndex,
                                                               float clipmap0WorldExtent,
                                                               float depthRange,
                                                               const VSMClipmapPrevState& prev,
                                                               const glm::dvec3& viewOriginD = glm::dvec3(0.0)) noexcept;

    KITE_API uint32_t InvalidateToroidalExposedStrips(uint32_t baseOffset,
                                                      uint32_t dim,
                                                      glm::ivec2 prevToroidalOffset,
                                                      glm::ivec2 deltaPages,
                                                      std::vector<uint32_t>& ioPageTable,
                                                      std::vector<VSMPhysicalTileMeta>& ioPhysicalTiles) noexcept;

    KITE_API uint32_t FreeVSMPageTableRange(uint32_t beginEntry,
                                            uint32_t endEntry,
                                            std::vector<uint32_t>& ioPageTable,
                                            std::vector<VSMPhysicalTileMeta>& ioPhysicalTiles) noexcept;

    KITE_API void BuildLocalShadowViews(const RenderWorld& world,
                                        const PerspectiveCamera& camera,
                                        uint32_t viewportWidth,
                                        uint32_t viewportHeight,
                                        uint32_t directionalCount,
                                        std::vector<VSMViewDesc>& ioViews,
                                        VSMReceiverConstants& ioReceiverConstants,
                                        std::vector<VSMPagePriorityTier>& ioViewPriorities,
                                        const VSMLocalBudgetPolicy& budgetPolicy = {});

    KITE_API VSMPageAllocationStats AllocatePhysicalPagesPriorityTiered(
        uint32_t maxPhysicalPages,
        uint64_t currentFrame,
        std::span<const VSMViewDesc> views,
        std::span<const uint32_t> requestBits,
        std::vector<uint32_t>& ioPageTable,
        std::vector<VSMPhysicalTileMeta>& ioPhysicalTiles,
        std::span<const glm::ivec2> viewFocusPages = {});

    class KITE_API VirtualShadowMapManager {
    public:
        static constexpr size_t FrameSlotCount = 3u;

        struct FrameSlot {
            RHI::RHIBuffer ViewDescUploadBuffer;
            RHI::RHIBuffer ReceiverConstantsBuffer;
            RHI::RHIBuffer MarkConstantsBuffer;
            RHI::RHIBuffer PageTableUploadBuffer;
            RHI::RHIBuffer DirtyTileListUploadBuffer;
            RHI::RHIBuffer PageRequestReadbackBuffer;
            RHI::RHIBuffer MarkStatsReadbackBuffer;
            RHI::RHICompletionToken Completion{};
            uint64_t FrameIndex = 0ull;
            uint64_t SubmitSequence = 0ull;
            bool HasSubmittedReadback = false;
            bool InFlight = false;
        };

        VirtualShadowMapManager() = default;
        ~VirtualShadowMapManager();

        VirtualShadowMapManager(const VirtualShadowMapManager&) = delete;
        VirtualShadowMapManager& operator=(const VirtualShadowMapManager&) = delete;

        bool Init(RHI::RHIDevice& device, uint32_t physicalPoolBudgetMB = 64u);
        void Shutdown();
        bool IsInitialized() const { return m_Initialized; }

        bool BeginFrame(const RenderWorld& world,
                        const PerspectiveCamera& camera,
                        const SceneRenderSettings& settings,
                        uint32_t viewportWidth,
                        uint32_t viewportHeight,
                        uint64_t frameIndex);

        void PollCompletedReadbacks();
        void MarkSlotSubmitted(RHI::RHICompletionToken completion);

        void NotifyVPAGPageUpgraded(const glm::vec3& worldMin, const glm::vec3& worldMax);
        void SetDeformedCasterBounds(uint64_t casterKey, const glm::vec3& worldMin, const glm::vec3& worldMax);
        void ClearDeformedCasterBounds();
        uint32_t MarkDirtyPagesRasterized();

        bool HasPendingPageTableUpload() const { return m_PageTableUploadPending; }
        void ClearPendingPageTableUpload() { m_PageTableUploadPending = false; }
        bool HasUploadedPageTable() const { return m_PageTableUploadedOnGPU; }
        void MarkPageTableUploaded() { m_PageTableUploadedOnGPU = true; }
        bool HasUploadedDirtyTileList() const { return m_DirtyTileListUploadedOnGPU; }
        void MarkDirtyTileListUploaded() { m_DirtyTileListUploadedOnGPU = true; }
        bool IsPhysicalPoolInitializedOnGPU() const { return m_PhysicalPoolInitializedOnGPU; }
        void MarkPhysicalPoolInitializedOnGPU() { m_PhysicalPoolInitializedOnGPU = true; }
        bool IsDirtyPyramidInitializedOnGPU() const { return m_DirtyPyramidInitializedOnGPU; }
        void MarkDirtyPyramidInitializedOnGPU() { m_DirtyPyramidInitializedOnGPU = true; }

        const VSMPhysicalPoolConfig& GetPoolConfig() const { return m_PoolConfig; }
        const VSMReceiverConstants& GetReceiverConstants() const { return m_ReceiverConstants; }
        const VSMMarkPagesConstants& GetMarkPagesConstants() const { return m_MarkPagesConstants; }
        const VSMRenderTelemetry& GetTelemetry() const { return m_Telemetry; }
        const VSMInvalidationSummary& GetLastInvalidationSummary() const { return m_LastInvalidation; }
        const std::vector<VSMViewDesc>& GetViews() const { return m_Views; }
        const std::vector<uint32_t>& GetCPUPageTable() const { return m_PageTable; }
        const std::vector<uint32_t>& GetDirtyPhysicalTiles() const { return m_DirtyPhysicalTiles; }
        const std::vector<VSMPhysicalTileMeta>& GetPhysicalTiles() const { return m_PhysicalTiles; }
        uint32_t GetDirtyTileCount() const { return static_cast<uint32_t>(m_DirtyPhysicalTiles.size()); }
        bool IsExhaustionM23FallbackRecommended() const { return m_ExhaustionM23FallbackRecommended; }
        VSMPageCache& GetPageCache() { return m_PageCache; }
        const VSMPageCache& GetPageCache() const { return m_PageCache; }

        RHI::RHITexture& GetPhysicalPagePoolTexture() { return m_PhysicalPagePool; }
        const RHI::RHITexture& GetPhysicalPagePoolTexture() const { return m_PhysicalPagePool; }
        RHI::RHIBuffer& GetVirtualPageTableBuffer() { return m_VirtualPageTableBuffer; }
        const RHI::RHIBuffer& GetVirtualPageTableBuffer() const { return m_VirtualPageTableBuffer; }
        RHI::RHIBuffer& GetPageRequestBuffer() { return m_PageRequestBuffer; }
        RHI::RHIBuffer& GetMarkStatsBuffer() { return m_MarkStatsBuffer; }
        RHI::RHIBuffer& GetDirtyTileListBuffer() { return m_DirtyTileListBuffer; }
        RHI::RHIBuffer& GetDirtyPyramidBuffer() { return m_DirtyPyramidBuffer; }
        const RHI::RHIBuffer& GetDirtyPyramidBuffer() const { return m_DirtyPyramidBuffer; }
        RHI::RHIResourceLayout GetPhysicalPoolLastLayout() const { return m_PhysicalPoolLastLayout; }
        void SetPhysicalPoolLastLayout(RHI::RHIResourceLayout layout) { m_PhysicalPoolLastLayout = layout; }
        FrameSlot& GetActiveSlot() { return m_Slots[m_ActiveSlot]; }
        const FrameSlot& GetActiveSlot() const { return m_Slots[m_ActiveSlot]; }

        /// Test/diagnostic helper (stalls device only when explicitly invoked from tests).
        bool ReadbackPhysicalTileForTest(uint32_t physicalTileIndex, std::vector<uint32_t>& outTexels) const;
        bool ReadbackDirtyPyramidRootFlagsForTest(std::vector<uint32_t>& outViewRootDirty) const;
        bool ReadbackPageTableForTest(std::vector<uint32_t>& outEntries) const;

    private:
        bool AllocatePoolResources(RHI::RHIDevice& device, uint32_t budgetMB);
        void ReleaseTelemetryAllocation();

        RHI::RHIDevice* m_Device = nullptr;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        VSMPhysicalPoolConfig m_PoolConfig{};
        uint64_t m_RegisteredPoolBytes = 0ull;

        RHI::RHITexture m_PhysicalPagePool;
        RHI::RHIBuffer m_VirtualPageTableBuffer;
        RHI::RHIBuffer m_PageRequestBuffer;
        RHI::RHIBuffer m_MarkStatsBuffer;
        RHI::RHIBuffer m_DirtyTileListBuffer;
        RHI::RHIBuffer m_DirtyPyramidBuffer;
        std::array<FrameSlot, FrameSlotCount> m_Slots{};
        size_t m_ActiveSlot = 0u;

        std::array<VSMClipmapPrevState, kVSMMaxDirectionalClipmaps> m_PrevClipmaps{};
        uint32_t m_PrevDirectionalCount = 0u;
        float m_PrevClipmap0Extent = 16.0f;
        std::vector<glm::uvec2> m_PrevLocalViewLayout;
        uint32_t m_LocalNonHeroMipBias = 0u;
        uint32_t m_LocalGlobalMipBias = 0u;
        uint32_t m_DirectionalMipBias = 0u;
        uint32_t m_CalmPoolFrames = 0u;
        uint32_t m_SevereOverflowStreak = 0u;
        uint32_t m_FallbackCooldownFrames = 0u;
        bool m_ExhaustionM23FallbackRecommended = false;

        VSMPageCache m_PageCache;
        struct TerrainClipmapVSMState {
            uint64_t ContentRevision = 0ull;
            glm::dvec3 OriginD{ 0.0 };
        };
        std::unordered_map<uint64_t, TerrainClipmapVSMState> m_PrevTerrainVSMStates;
        VSMInvalidationSummary m_LastInvalidation{};
        std::vector<VSMViewDesc> m_Views;
        std::vector<VSMPagePriorityTier> m_ViewPriorities;
        VSMReceiverConstants m_ReceiverConstants{};
        VSMMarkPagesConstants m_MarkPagesConstants{};
        std::vector<uint32_t> m_PageTable;
        std::vector<uint32_t> m_LastGPURequestBits;
        std::vector<uint32_t> m_MergedRequestBits;
        std::vector<uint32_t> m_DirtyPhysicalTiles;
        std::vector<VSMPhysicalTileMeta> m_PhysicalTiles;
        VSMRenderTelemetry m_Telemetry{};
        uint64_t m_CurrentFrameIndex = 0ull;
        uint32_t m_LastViewportWidth = 0u;
        uint32_t m_LastViewportHeight = 0u;
        uint64_t m_LastSubmittedFrameIndex = 0ull;
        uint64_t m_SubmitSequence = 0ull;
        uint64_t m_LastReadbackSequence = 0ull;
        uint64_t m_LastBiasChangeSubmitSequence = 0ull;
        uint64_t m_LastOverflowCountedSequence = 0ull;
        uint64_t m_AllocationSequence = 0ull;
        bool m_HasSubmittedAnyFrame = false;
        bool m_HasGPURequestSnapshot = false;
        bool m_PageTableUploadPending = true;
        bool m_PageTableUploadedOnGPU = false;
        bool m_DirtyTileListUploadedOnGPU = false;
        bool m_PhysicalPoolInitializedOnGPU = false;
        bool m_DirtyPyramidInitializedOnGPU = false;
        RHI::RHIResourceLayout m_PhysicalPoolLastLayout = RHI::RHIResourceLayout::Undefined;
    };

} // namespace Kite
