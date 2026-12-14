#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <glm/glm.hpp>

namespace Kite {

    // =========================================================================
    // Milestone 29 — Cluster-DAG Virtual Shadow Maps (VSM) CPU/GPU ABI
    // =========================================================================

    inline constexpr uint32_t kVSMPageSizeTexels           = 128u;
    inline constexpr uint32_t kVSMDirectionalVirtualDim    = 16384u;
    inline constexpr uint32_t kVSMDirectionalPageTableDim  = 128u;
    inline constexpr uint32_t kVSMMaxDirectionalClipmaps   = 6u;
    inline constexpr uint32_t kVSMDefaultDirectionalClipmaps = 4u;
    inline constexpr uint32_t kVSMLocalMaxVirtualDim       = 4096u;
    inline constexpr uint32_t kVSMLocalMaxPageTableDim     = 32u;
    inline constexpr uint32_t kVSMMaxLocalViews            = 48u;
    inline constexpr uint32_t kVSMMaxTotalViews            = kVSMMaxDirectionalClipmaps + kVSMMaxLocalViews; // 54

    inline constexpr uint32_t kVSMPhysicalPoolDim          = 4096u;
    inline constexpr uint32_t kVSMPhysicalPoolTilesPerAxis = 32u;
    inline constexpr uint32_t kVSMMaxPhysicalPages         = 1024u;
    inline constexpr uint32_t kVSMMaxSupportedPhysicalPages = 4096u;
    inline constexpr uint32_t kVSMDirtyPyramidLevels       = 7u;
    inline constexpr uint32_t kVSMDirtyPyramidMipCount     = 8u; // 128 -> 64 -> 32 -> 16 -> 8 -> 4 -> 2 -> 1
    inline constexpr uint32_t kVSMDirtyPyramidEntriesPerView =
        128u * 128u + 64u * 64u + 32u * 32u + 16u * 16u + 8u * 8u + 4u * 4u + 2u * 2u + 1u; // 21,845
    inline constexpr std::array<uint32_t, kVSMDirtyPyramidMipCount> kVSMDirtyPyramidMipOffsets{
        0u, 16384u, 20480u, 21504u, 21760u, 21824u, 21840u, 21844u
    };

    inline constexpr uint32_t kVSMStandardZClearUInt       = 0x3F800000u; // asuint(1.0f)
    inline constexpr uint32_t kVSMInvalidPageIndex         = 0xFFFFFFFFu;
    inline constexpr uint32_t kVSMMaxShadowedRectLights    = 8u;
    inline constexpr uint32_t kVSMInvalidRectViewIndex16   = 0xFFFFu;
    inline constexpr uint32_t kVSMPageTableMaxEntries      =
        kVSMMaxDirectionalClipmaps * kVSMDirectionalPageTableDim * kVSMDirectionalPageTableDim +
        kVSMMaxLocalViews * kVSMLocalMaxPageTableDim * kVSMLocalMaxPageTableDim; // 147,456 entries

    // Canonical collision-free space2 consumer bindings across VisDeferredLighting,
    // ForwardPBR, and MaterialSurface (b13 + t14..t16 avoid Vulkan [0..12] collisions).
    inline constexpr uint32_t kVSMConsumerConstantsBindPoint     = 13u;
    inline constexpr uint32_t kVSMConsumerPhysicalPagesBindPoint = 14u;
    inline constexpr uint32_t kVSMConsumerPageTableBindPoint     = 15u;
    inline constexpr uint32_t kVSMConsumerViewsBindPoint         = 16u;

    // Virtual page table entry bit layout (32-bit uint):
    //   [ 0..11] Physical tile index [0..4095]
    //   [12]     Mapped
    //   [13]     Requested
    //   [14]     Dirty
    //   [15]     Valid
    //   [16]     Pinned
    //   [20..22] Priority tier (VSMPagePriorityTier 0..7)
    inline constexpr uint32_t kVSMPagePhysicalIndexMask = 0x00000FFFu;
    inline constexpr uint32_t kVSMPageFlagMapped        = 1u << 12u;
    inline constexpr uint32_t kVSMPageFlagRequested     = 1u << 13u;
    inline constexpr uint32_t kVSMPageFlagDirty         = 1u << 14u;
    inline constexpr uint32_t kVSMPageFlagValid         = 1u << 15u;
    inline constexpr uint32_t kVSMPageFlagPinned        = 1u << 16u;
    inline constexpr uint32_t kVSMPagePriorityShift     = 20u;
    inline constexpr uint32_t kVSMPagePriorityMask      = 0x7u << kVSMPagePriorityShift;

    enum class VSMViewType : uint32_t {
        DirectionalClipmap = 0u,
        SpotLight          = 1u,
        PointLightFace     = 2u,
        RectLight          = 3u
    };

    enum class VSMPagePriorityTier : uint32_t {
        PinnedCoarseFallback = 0u,
        DirectionalNear      = 1u,
        DirectionalMidFar    = 2u,
        LocalHeroNear        = 3u,
        LocalMid             = 4u,
        LocalFar             = 5u
    };

    enum class VSMLocalMipTier : uint32_t {
        Tier4K  = 0u, // 32 x 32 pages (4096 x 4096 virtual)
        Tier2K  = 1u, // 16 x 16 pages (2048 x 2048 virtual)
        Tier1K  = 2u, //  8 x  8 pages (1024 x 1024 virtual)
        Tier512 = 3u  //  4 x  4 pages ( 512 x  512 virtual)
    };

    enum class VSMFilterMode : uint32_t {
        HardPCF = 0u,
        SoftPCF = 1u,
        PCSS    = 2u,
        SMRT    = 3u
    };

    inline constexpr uint32_t kVSMMarkTransitionMask          = 0x0000FFFFu; // transitionFrac * 1000
    inline constexpr uint32_t kVSMMarkFlagRequestCoarseBackup = 1u << 16u;
    inline constexpr uint32_t kVSMMarkDirBiasShift            = 17u;
    inline constexpr uint32_t kVSMMarkDirBiasMask             = 0x7u << kVSMMarkDirBiasShift;

    inline constexpr uint32_t kVSMViewFlagActive           = 1u << 0u;
    inline constexpr uint32_t kVSMViewFlagPinnedFallback   = 1u << 1u;
    inline constexpr uint32_t kVSMViewFlagFullInvalidation = 1u << 2u;
    inline constexpr uint32_t kVSMViewPriorityShift        = 8u;
    inline constexpr uint32_t kVSMViewPriorityMask         = 0x7u << kVSMViewPriorityShift;

    constexpr uint32_t VSMMakePageEntry(uint32_t physicalPageIndex,
                                        bool mapped,
                                        bool requested,
                                        bool dirty,
                                        bool valid,
                                        bool pinned,
                                        VSMPagePriorityTier priority) noexcept {
        uint32_t entry = (physicalPageIndex & kVSMPagePhysicalIndexMask);
        if (mapped) entry |= kVSMPageFlagMapped;
        if (requested) entry |= kVSMPageFlagRequested;
        if (dirty) entry |= kVSMPageFlagDirty;
        if (valid) entry |= kVSMPageFlagValid;
        if (pinned) entry |= kVSMPageFlagPinned;
        entry |= ((static_cast<uint32_t>(priority) & 0x7u) << kVSMPagePriorityShift);
        return entry;
    }

    constexpr uint32_t VSMGetPhysicalPageIndex(uint32_t entry) noexcept {
        return entry & kVSMPagePhysicalIndexMask;
    }
    constexpr bool VSMIsPageMapped(uint32_t entry) noexcept { return (entry & kVSMPageFlagMapped) != 0u; }
    constexpr bool VSMIsPageRequested(uint32_t entry) noexcept { return (entry & kVSMPageFlagRequested) != 0u; }
    constexpr bool VSMIsPageDirty(uint32_t entry) noexcept { return (entry & kVSMPageFlagDirty) != 0u; }
    constexpr bool VSMIsPageValid(uint32_t entry) noexcept { return (entry & kVSMPageFlagValid) != 0u; }
    constexpr bool VSMIsPagePinned(uint32_t entry) noexcept { return (entry & kVSMPageFlagPinned) != 0u; }
    constexpr VSMPagePriorityTier VSMGetPagePriority(uint32_t entry) noexcept {
        return static_cast<VSMPagePriorityTier>((entry & kVSMPagePriorityMask) >> kVSMPagePriorityShift);
    }

    constexpr glm::uvec2 VSMPhysicalPageToTileXY(uint32_t physicalPageIndex,
                                                 uint32_t tilesPerAxis = kVSMPhysicalPoolTilesPerAxis) noexcept {
        const uint32_t safeAxis = tilesPerAxis > 0u ? tilesPerAxis : 1u;
        return glm::uvec2(physicalPageIndex % safeAxis, physicalPageIndex / safeAxis);
    }

    struct VSMPhysicalPoolConfig {
        uint32_t PoolDim = kVSMPhysicalPoolDim;
        uint32_t PageSizeTexels = kVSMPageSizeTexels;
        uint32_t TilesPerAxis = kVSMPhysicalPoolTilesPerAxis;
        uint32_t MaxPhysicalPages = kVSMMaxPhysicalPages;
        uint64_t PoolBytes = 64ull * 1024ull * 1024ull;
    };

    inline VSMPhysicalPoolConfig ComputeVSMPhysicalPoolConfig(uint32_t budgetMB,
                                                              uint32_t maxTextureDim2D = 16384u) noexcept {
        const uint32_t clampedBudgetMB = std::clamp(budgetMB, 16u, 256u);
        const uint32_t clampedMaxDim = std::max(kVSMPageSizeTexels * 8u, maxTextureDim2D);
        const uint64_t maxBytes = static_cast<uint64_t>(clampedBudgetMB) * 1024ull * 1024ull;

        uint32_t dim = 1024u;
        while ((dim * 2u) <= clampedMaxDim) {
            const uint32_t nextDim = dim * 2u;
            const uint32_t nextTilesPerAxis = nextDim / kVSMPageSizeTexels;
            const uint32_t nextPages = nextTilesPerAxis * nextTilesPerAxis;
            const uint64_t nextBytes = static_cast<uint64_t>(nextDim) * static_cast<uint64_t>(nextDim) * 4ull;
            if (nextBytes > maxBytes || nextPages > kVSMMaxSupportedPhysicalPages) {
                break;
            }
            dim = nextDim;
        }

        VSMPhysicalPoolConfig cfg{};
        cfg.PoolDim = dim;
        cfg.PageSizeTexels = kVSMPageSizeTexels;
        cfg.TilesPerAxis = dim / kVSMPageSizeTexels;
        cfg.MaxPhysicalPages = cfg.TilesPerAxis * cfg.TilesPerAxis;
        cfg.PoolBytes = static_cast<uint64_t>(dim) * static_cast<uint64_t>(dim) * 4ull;
        return cfg;
    }

    struct alignas(16) VSMViewDesc {
        glm::mat4 LightViewProjection{ 1.0f };
        glm::mat4 LightView{ 1.0f };
        glm::vec4 LightPositionOrDir{ 0.0f };   // xyz: world pos (local) or dir toward sun (directional); w: range or clipmap world extent
        glm::ivec4 ToroidalPageOffset{ 0 };     // xy: toroidal page offset, z: mip tier [0..3], w: light/clipmap index
        glm::uvec4 TableLayoutAndFlags{ 0u };   // x: pageTableBaseOffset, y: pageTableDim, z: VSMViewType, w: viewFlags
        glm::vec4 ProjectionParams{ 0.0f };     // x: texelWorldSize, y: nearClip, z: farClip, w: normalBiasScale
    };
    static_assert(sizeof(VSMViewDesc) == 192u, "VSMViewDesc must be 192 bytes");

    struct alignas(16) VSMReceiverConstants {
        glm::uvec4 Config{ 0u };                // x: enabled (0/1), y: directionalClipmapCount, z: localViewCount, w: totalViewCount
        glm::uvec4 PoolParams{ kVSMPhysicalPoolDim, kVSMPageSizeTexels, kVSMPhysicalPoolTilesPerAxis, 0u };
        glm::vec4 BiasParams{ 0.0005f, 1.5f, 0.015f, 1.5f };
        glm::vec4 ClipmapRangeParams{ 16.0f, 2.0f, 150.0f, 3.0f }; // x: clipmap0Extent, y: scaleRatio, z: maxShadowDist, w: pinnedFallbackClipmapIdx
        std::array<glm::uvec4, 4> SpotLightViewIndex{
            glm::uvec4{ kVSMInvalidPageIndex },
            glm::uvec4{ kVSMInvalidPageIndex },
            glm::uvec4{ kVSMInvalidPageIndex },
            glm::uvec4{ kVSMInvalidPageIndex }
        };
        std::array<glm::uvec4, 4> PointLightBaseViewIndex{
            glm::uvec4{ kVSMInvalidPageIndex },
            glm::uvec4{ kVSMInvalidPageIndex },
            glm::uvec4{ kVSMInvalidPageIndex },
            glm::uvec4{ kVSMInvalidPageIndex }
        };
        glm::vec4 ViewportParams{ 0.0f };       // x: width, y: height, z: 1/width, w: 1/height
        glm::vec4 SoftShadowParams{ 0.0f };     // x: angularRadius, y: smrtRays, z: coarseFallbackFlag, w: filterMode
        glm::vec4 Reserved[2]{};                // Reserved[0].x: clipmapTransitionFraction [0..0.25]; Reserved[1]: 8x16-bit RectLight VSM view indices
    };
    static_assert(sizeof(VSMReceiverConstants) == 256u, "VSMReceiverConstants must be 256 bytes");

    inline void VSMResetRectLightViewIndices(VSMReceiverConstants& constants) noexcept {
        const uint32_t packed = 0xFFFFFFFFu;
        float fill = 0.0f;
        static_assert(sizeof(fill) == sizeof(packed));
        std::memcpy(&fill, &packed, sizeof(fill));
        constants.Reserved[1] = glm::vec4(fill);
    }

    inline void VSMSetRectLightViewIndex(VSMReceiverConstants& constants,
                                         uint32_t rectIndex,
                                         uint32_t viewIndex) noexcept {
        if (rectIndex >= kVSMMaxShadowedRectLights) {
            return;
        }
        const uint32_t slot = rectIndex >> 1u;
        const uint32_t shift = (rectIndex & 1u) * 16u;
        uint32_t word = 0xFFFFFFFFu;
        std::memcpy(&word, &constants.Reserved[1][slot], sizeof(word));
        const uint32_t val16 = (viewIndex < kVSMMaxTotalViews) ? (viewIndex & 0xFFFFu) : kVSMInvalidRectViewIndex16;
        word = (word & ~(0xFFFFu << shift)) | (val16 << shift);
        std::memcpy(&constants.Reserved[1][slot], &word, sizeof(word));
    }

    inline uint32_t VSMGetRectLightViewIndex(const VSMReceiverConstants& constants,
                                             uint32_t rectIndex) noexcept {
        if (rectIndex >= kVSMMaxShadowedRectLights) {
            return kVSMInvalidPageIndex;
        }
        const uint32_t slot = rectIndex >> 1u;
        const uint32_t shift = (rectIndex & 1u) * 16u;
        uint32_t word = 0xFFFFFFFFu;
        std::memcpy(&word, &constants.Reserved[1][slot], sizeof(word));
        const uint32_t val16 = (word >> shift) & 0xFFFFu;
        return (val16 != kVSMInvalidRectViewIndex16 && val16 < kVSMMaxTotalViews) ? val16 : kVSMInvalidPageIndex;
    }

    struct alignas(16) VSMMarkPagesConstants {
        glm::mat4 InvViewProjectionZO{ 1.0f };
        glm::vec4 CameraPositionAndMaxDist{ 0.0f }; // xyz: camera world pos, w: max shadow dist
        glm::uvec4 ViewportAndCounts{ 0u };         // x: width, y: height, z: directionalViewCount, w: totalViewCount
        glm::vec4 ClipmapParams{ 0.0f };            // x: clipmap0Extent, y: scaleRatio, z: nearClip, w: farClip
        glm::uvec4 PoolBudgetParams{ 0u };          // x: maxPhysicalPages, y: localViewStart, z: pageTableEntryCount, w: flags
    };
    static_assert(sizeof(VSMMarkPagesConstants) == 128u, "VSMMarkPagesConstants must be 128 bytes");

    struct alignas(16) VSMTileBinRecord {
        uint32_t ClusterIndex = 0u;
        uint32_t VSMViewIndex = 0u;
        uint32_t VirtualPageCoordPacked = 0u;
        uint32_t PhysicalTileCoordPacked = 0u;
    };
    static_assert(sizeof(VSMTileBinRecord) == 16u, "VSMTileBinRecord must be 16 bytes");

    inline constexpr uint32_t kVSMMaxSelectedClusters = 65536u;
    inline constexpr uint32_t kVSMMaxTileBins         = 131072u;
    inline constexpr uint32_t kVSMMaxCullQueueNodes   = 65536u;
    inline constexpr uint32_t kVSMMaxBVHDepth         = 10u;

    constexpr uint32_t VSMPackCoord16(uint32_t x, uint32_t y) noexcept {
        return (x & 0xFFFFu) | ((y & 0xFFFFu) << 16u);
    }
    constexpr uint32_t VSMUnpackCoord16X(uint32_t packed) noexcept {
        return packed & 0xFFFFu;
    }
    constexpr uint32_t VSMUnpackCoord16Y(uint32_t packed) noexcept {
        return (packed >> 16u) & 0xFFFFu;
    }

    struct VSMCullTelemetry {
        uint32_t CulledNodes = 0u;
        uint32_t DirtyPyramidRejected = 0u;
        uint32_t SurvivedClusters = 0u;
        uint32_t SWBinnedTiles = 0u;
        uint32_t HWBinnedTiles = 0u;
        uint32_t VPAGRequestsEmitted = 0u;
    };

    struct VSMRenderTelemetry {
        bool Active = false;
        uint32_t PhysicalPoolBudgetMB = 64u;
        uint32_t PhysicalPagesAllocated = 0u;
        uint32_t PhysicalPagesCapacity = kVSMMaxPhysicalPages;
        uint32_t RequestedPagesThisFrame = 0u;
        uint32_t CachedPagesReused = 0u;
        uint32_t DirtyPagesInvalidated = 0u;
        uint32_t OverflowDowngradedPages = 0u;
        float CacheHitRate = 0.0f;
        uint32_t ActiveDirectionalClipmaps = 0u;
        uint32_t ActiveLocalVSMViews = 0u;
        uint32_t MarkedDirectionalPagesGPU = 0u;
        uint32_t MarkedLocalPagesGPU = 0u;
        uint32_t ActiveLocalMipBias = 0u;
        bool ExhaustionFallbackActive = false;
    };

} // namespace Kite
