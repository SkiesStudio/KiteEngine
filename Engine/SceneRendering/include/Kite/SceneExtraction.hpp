#pragma once
#include <Kite/Export.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/ViewportDebugDrawSettings.hpp>
#include <span>
#include <unordered_set>

namespace Kite {
    class Scene;
    struct SceneRenderSettings;
    struct SpatialView;

    namespace MeshView {
        inline constexpr uint32_t Main = 1u, Shadow = 2u, Probe = 4u, Reflection = 8u,
            Capture = 16u, RayTracing = 32u, Selection = 1u << 31;
    }

    enum class CameraRelativeOriginMode : uint8_t {
        AutoTileSnapped = 0, // Uses ViewOriginOverrideD, else Scene WorldOriginFrame if non-zero, else round(camPosD/1024)*1024
        ExactCamera     = 1, // Always subtracts exact camera world position
        Disabled        = 2  // Legacy raw world coordinates (ViewOriginD = 0)
    };

    struct SceneExtractionOptions {
        const PerspectiveCamera* CameraOverride = nullptr;
        const std::unordered_set<uint32_t>* SelectedEntities = nullptr;
        bool ResolveResources = true; // Compatibility field; GPU resolution belongs to RenderService.
        bool UpdateTransforms = true;
        float FallbackAspectRatio = 16.0f / 9.0f;
        uint32_t CullingMask = 0xFFFFFFFFu;
        std::optional<bool> IsGameplayViewOverride;
        std::optional<float> PresentationAlphaOverride;
        std::optional<float> SceneTimeOverride;
        std::optional<float> PrevSceneTimeOverride;
        std::optional<SkinningRoutePolicy> SkinningRouteOverride;
        std::optional<uint32_t> SkeletalLODOverride;
        CameraRelativeOriginMode CameraRelativeMode = CameraRelativeOriginMode::AutoTileSnapped;
        std::optional<glm::dvec3> ViewOriginOverrideD;
        std::optional<glm::dvec3> PrevViewOriginOverrideD;
        std::string SkipTargetTextureId;
        ViewportDebugDrawSettings DebugDraw{};
        // Borrowed only during extraction. Explicit views describe the full
        // demand of a shared snapshot. Empty uses the active camera and passes.
        const SceneRenderSettings* Settings = nullptr;
        std::span<const SpatialView> MeshViews{};
        size_t MeshScratchBudget = SIZE_MAX;
        bool ForceMeshReferenceScan = false;
        bool SharedCameraSnapshot = false;
        uint32_t EditorSelection = UINT32_MAX;
    };

    KITE_API bool ResolveRenderWorldResources(RenderWorld& world);
    bool RenderWorldNeedsResourceResolution(const RenderWorld& world, bool forNativeRHI);
    KITE_API std::optional<RenderVolumetricFog> ExtractVolumetricFog(const Scene& scene);
    KITE_API std::optional<RenderDDGIProbeGrid> ExtractDDGIProbeGrid(const Scene& scene);
    KITE_API bool SceneRequiresSubsurfacePass(const Scene& scene, const SceneRenderSettings& settings, uint8_t sampleCount = 1u);

    struct ProceduralMaterialCacheStats {
        uint64_t Hits = 0;
        uint64_t Misses = 0;
    };

    KITE_API ProceduralMaterialCacheStats GetProceduralMaterialCacheStats();
    KITE_API void ResetProceduralMaterialCacheForTest();

    struct SceneExtractionScratchStats {
        uint64_t CapacityBytes = 0;
        uint64_t LastUsedBytes = 0;
        uint64_t PeakUsedBytes = 0;
        uint64_t CurrentUsedBytes = 0;
        uint64_t OverflowCount = 0;
        uint64_t ExtractCount = 0;
    };

    KITE_API SceneExtractionScratchStats GetSceneExtractionScratchStats();
    KITE_API void ResetSceneExtractionScratchStatsForTest();

    // Extracts an immutable RenderWorld snapshot into a caller-reused destination
    // to eliminate steady-state per-frame heap allocations on owner threads.
    KITE_API void ExtractRenderWorldInto(Scene& scene, RenderWorld& outWorld, const SceneExtractionOptions& options = {});
    KITE_API void ExtractRenderWorldInto(const Scene& scene, RenderWorld& outWorld, const SceneExtractionOptions& options = {});

    // Extracts an immutable RenderWorld snapshot from a Scene.
    // Captures owned material/pose/particle values on the scene owner thread.
    // Does not allocate GPU resources during ECS iteration and does not retain mutable ECS pointers.
    KITE_API RenderWorld ExtractRenderWorld(Scene& scene, const SceneExtractionOptions& options = {});
    KITE_API RenderWorld ExtractRenderWorld(const Scene& scene, const SceneExtractionOptions& options = {});
}
