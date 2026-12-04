#pragma once
#include <Kite/Export.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/ViewportDebugDrawSettings.hpp>
#include <unordered_set>

namespace Kite {
    class Scene;
    struct SceneRenderSettings;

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
        std::string SkipTargetTextureId;
        ViewportDebugDrawSettings DebugDraw{};
    };

    bool ResolveRenderWorldResources(RenderWorld& world);
    bool RenderWorldNeedsResourceResolution(const RenderWorld& world, bool forNativeRHI);
    KITE_API std::optional<RenderVolumetricFog> ExtractVolumetricFog(const Scene& scene);
    KITE_API std::optional<RenderDDGIProbeGrid> ExtractDDGIProbeGrid(const Scene& scene);
    KITE_API bool SceneRequiresSubsurfacePass(const Scene& scene, const SceneRenderSettings& settings, uint8_t sampleCount = 1u);

    // Extracts an immutable RenderWorld snapshot from a Scene.
    // Captures owned material/pose/particle values on the scene owner thread.
    // Does not allocate GPU resources during ECS iteration and does not retain mutable ECS pointers.
    KITE_API RenderWorld ExtractRenderWorld(Scene& scene, const SceneExtractionOptions& options = {});
    KITE_API RenderWorld ExtractRenderWorld(const Scene& scene, const SceneExtractionOptions& options = {});
}
