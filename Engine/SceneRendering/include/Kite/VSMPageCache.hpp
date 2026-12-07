#pragma once

#include <Kite/Export.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/VirtualShadowMapData.hpp>

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace Kite {

    struct VSMTrackedCasterBounds {
        glm::vec3 WorldMin{ 0.0f };
        glm::vec3 WorldMax{ 0.0f };
        uint64_t GeometryFingerprint = 0ull;
        float MaxWPOExtent = 0.0f;
        bool CastsShadows = true;
        bool Visible = true;
        bool IsDynamic = false;
    };

    struct VSMInvalidationSummary {
        uint32_t InvalidatedPages = 0u;
        uint32_t DirtyPagesTotal = 0u;
        uint32_t MovedOrResizedCasters = 0u;
        uint32_t SpawnedCasters = 0u;
        uint32_t DeletedCasters = 0u;
        uint32_t ToggledCasters = 0u;
        uint32_t SwappedCasters = 0u;
        uint32_t VPAGUpgradesApplied = 0u;
        uint32_t LightViewInvalidations = 0u;
    };

    struct VSMBootstrapCameraFilter {
        glm::vec3 CameraPosition{ 0.0f };
        glm::vec3 CameraForward{ 0.0f, 0.0f, -1.0f };
        float FovYDegrees = 60.0f;
        float NearClip = 0.1f;
        float OrthoSize = 10.0f;
        uint32_t ViewportHeight = 0u;
        bool IsOrthographic = false;
        bool Enabled = false;
    };

    /**
     * @brief Edit-Mode + Play-Mode shadow-caster bounds tracker and selective VSM page cache invalidator (`M29-B1.1`).
     *        Diffs world-space shadow caster AABBs across every frame (augmented by M22 motion history,
     *        WPO extents, active deformed skeletal bounds, light transforms, and VPAG stream upgrades)
     *        so cached physical shadow tiles retain `>= 90%` reuse while moved/toggled/deleted casters
     *        invalidate both previous and current virtual page footprints immediately.
     */
    class KITE_API VSMPageCache {
    public:
        void Reset();

        /// Registers active deformed skeletal world bounds computed by ComputeSkinningArena for this frame.
        void SetDeformedCasterBounds(uint64_t casterKey, const glm::vec3& worldMin, const glm::vec3& worldMax);
        void ClearDeformedCasterBounds();

        /// Queues a world-space AABB invalidation for a newly activated VPAG page (`VirtualGeometryStreamer`).
        void QueueVPAGUpgradeInvalidation(const glm::vec3& worldMin, const glm::vec3& worldMax);

        /// Invalidates all mapped virtual pages whose projection intersects [worldMin, worldMax] across `views`.
        uint32_t InvalidateWorldAABB(const glm::vec3& worldMin,
                                     const glm::vec3& worldMax,
                                     std::span<const VSMViewDesc> views,
                                     std::vector<uint32_t>& ioPageTable) noexcept;

        /// Marks all mapped virtual pages belonging to `viewIndex` as dirty (`Valid=0, Dirty=1`).
        uint32_t InvalidateViewPages(uint32_t viewIndex,
                                     const VSMViewDesc& view,
                                     std::vector<uint32_t>& ioPageTable) noexcept;

        /// Diffs `RenderWorld` shadow casters (meshes, skins, instanced foliage) against previous frame bounds
        /// in both Edit Mode and Play Mode, plus queued VPAG upgrades and light transform deltas.
        VSMInvalidationSummary DiffAndInvalidate(const RenderWorld& world,
                                                 std::span<const VSMViewDesc> views,
                                                 std::vector<uint32_t>& ioPageTable);

        /// Marks requests for an arbitrary world-space AABB (used for frame-0 bootstrap and moved/new casters).
        static uint32_t MarkWorldAABBRequests(const glm::vec3& worldMin,
                                              const glm::vec3& worldMax,
                                              std::span<const VSMViewDesc> views,
                                              std::vector<uint32_t>& ioRequestBits,
                                              int32_t maxSpanPerAxis = 0,
                                              const glm::vec3* focusWorldPos = nullptr) noexcept;

        /// Builds conservative CPU requests for dirty/unmapped visible shadow casters or views when needed.
        static void BuildBootstrapPageRequests(const RenderWorld& world,
                                               std::span<const VSMViewDesc> views,
                                               std::span<const uint32_t> existingPageTable,
                                               std::vector<uint32_t>& ioRequestBits,
                                               const VSMBootstrapCameraFilter* cameraFilter = nullptr);

        /// Clears stale request bits on the wrapped toroidal entries exposed by `deltaPages`.
        static void ClearExposedStripRequestBits(const VSMViewDesc& view,
                                                 glm::ivec2 deltaPages,
                                                 std::vector<uint32_t>& ioRequestBits) noexcept;

        /// Clears stale wrapped bits and proactively requests caster-overlapping pages inside
        /// the newly exposed toroidal strip of directional clipmap `view` intersecting the
        /// camera frustum (zero allocations).
        static void BuildExposedStripPageRequests(const RenderWorld& world,
                                                  const VSMViewDesc& view,
                                                  glm::ivec2 deltaPages,
                                                  const glm::mat4& invCameraViewProjZO,
                                                  const glm::vec3& cameraWorldPos,
                                                  float nearClip,
                                                  float farClip,
                                                  std::vector<uint32_t>& ioRequestBits) noexcept;

        /// Collects deduplicated physical tile indices whose page-table entries are currently mapped & dirty.
        static void CollectDirtyPhysicalTiles(std::span<const VSMViewDesc> views,
                                              std::span<const uint32_t> pageTable,
                                              std::vector<uint32_t>& outTileIndices);

        static uint64_t MakeSkinCasterKey(const RenderSkinInstance& skin, size_t fallbackIndex) noexcept;

        /// Transitions all mapped dirty page-table entries to clean valid entries once GPU shadow raster runs.
        static uint32_t MarkDirtyPagesRasterized(std::span<const VSMViewDesc> views,
                                                 std::vector<uint32_t>& ioPageTable) noexcept;

        const std::unordered_map<uint64_t, VSMTrackedCasterBounds>& GetTrackedCasters() const {
            return m_PrevShadowCasterBounds;
        }

    private:
        struct QueuedAABB {
            glm::vec3 Min{ 0.0f };
            glm::vec3 Max{ 0.0f };
        };

        struct PrevLightSignature {
            glm::mat4 LightViewProjection{ 1.0f };
            uint32_t TableDim = 0u;
            uint32_t TableOffset = 0u;
            VSMViewType Type = VSMViewType::DirectionalClipmap;
        };

        static uint64_t MakeMeshCasterKey(const RenderMeshInstance& mesh, size_t fallbackIndex) noexcept;
        static uint64_t MakeBatchCasterKey(const RenderInstancedBatch& batch, size_t fallbackIndex) noexcept;
        static bool ComputeMeshWorldAABB(const RenderWorld& world,
                                         const RenderMeshInstance& mesh,
                                         glm::vec3& outMin,
                                         glm::vec3& outMax,
                                         uint64_t& outGeoFingerprint) noexcept;

        std::unordered_map<uint64_t, VSMTrackedCasterBounds> m_PrevShadowCasterBounds;
        std::unordered_map<uint64_t, QueuedAABB> m_DeformedBoundsByKey;
        std::vector<QueuedAABB> m_PendingVPAGUpgrades;
        std::vector<PrevLightSignature> m_PrevLightSignatures;
        glm::dvec3 m_LastViewOriginD{ 0.0 };
        bool m_HasLastViewOrigin = false;
    };

} // namespace Kite
