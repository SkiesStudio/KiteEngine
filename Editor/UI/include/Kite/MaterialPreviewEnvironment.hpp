#pragma once

#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Kite {

    enum class PreviewMeshType {
        Sphere = 0,
        Cube = 1,
        Cylinder = 2,
        Plane = 3,
        Custom = 4,
        SubdividedPlane = 5
    };

    struct PreviewMapping {
        bool Physical = false;
        glm::vec2 TileMeters{0.85f};
        glm::vec2 Repeats(PreviewMeshType mesh) const;
        bool Draw(PreviewMeshType mesh);
        void Apply(MaterialComponent& mat, PreviewMeshType mesh) const;
    };

    enum class MaterialPreviewPreset : uint8_t {
        DarkStudio = 0,
        NeutralGrey = 1,
        OutdoorSky = 2,
        MatchScene = 3,
        Checkerboard = 4
    };

    struct MaterialPreviewLookDevConfig {
        MaterialPreviewPreset Preset = MaterialPreviewPreset::DarkStudio;
        float KeyAzimuthDeg = 38.0f;
        float KeyElevationDeg = 32.0f;
        float KeyIntensity = 2.6f;
        float KeyAmbientIntensity = 0.08f;
        float RimAzimuthDeg = -140.0f;
        float RimElevationDeg = 18.0f;
        float RimIntensity = 0.35f;
        bool EnableKeyLight = true;
        bool EnableRimLight = true;
        bool EnableTessellation = false;
        bool AutoTessellation = true;
        PreviewMapping Mapping;
        float PreviewUVTiling = 1.0f;
        std::string CustomHDRIPath;
        std::optional<bool> ForceCheckerboardBackdrop;
        bool Wireframe = false;
    };

    struct MaterialPreviewTelemetrySummary {
        std::string RouteLabel;
        std::string IBLLabel;
        std::string ReliefLabel;
        uint32_t MicroTriangles = 0u;
    };

    /**
     * @brief Shared UE5/Quixel-grade Studio Look-Dev environment rig and render policy
     *        for AssetPreviewPanel, MaterialGraphStudioPanel, and MaterialInstanceEditorPanel.
     */
    class MaterialPreviewEnvironment {
    public:
        static const char* PresetLabel(MaterialPreviewPreset preset) noexcept;
        static MaterialPreviewPreset NextPreset(MaterialPreviewPreset preset) noexcept;

        static bool MaterialWantsAutoTessellation(const MaterialComponent& mat) noexcept;
        static bool MaterialIsTransparentOrRefractive(const MaterialComponent& mat) noexcept;
        static bool ResolveEffectiveTessellation(const MaterialPreviewLookDevConfig& cfg,
                                                 const MaterialComponent* mat) noexcept;

        static void ApplyStudioEnvironmentToScene(Scene& scene,
                                                  const MaterialPreviewLookDevConfig& cfg,
                                                  bool materialIsTransparent,
                                                  Entity& outKeyLight,
                                                  Entity& outRimLight,
                                                  Entity& outSkyEntity);

        static void DestroyStudioEnvironmentEntities(Scene& scene,
                                                     Entity& ioKeyLight,
                                                     Entity& ioRimLight,
                                                     Entity& ioSkyEntity);

        static void ClearMatchedSceneLighting(Scene* previewScene,
                                              std::vector<Entity>& ioMatchedEntities,
                                              bool& ioHasMatched);

        static bool SyncMatchedSceneLighting(Scene* previewScene,
                                             Scene* sourceScene,
                                             std::vector<Entity>& ioMatchedEntities,
                                             bool& ioHasMatched,
                                             std::string& outFallbackReason);

        static MaterialComponent BuildEffectivePreviewMaterial(const MaterialComponent& source,
                                                               const MaterialPreviewLookDevConfig& cfg,
                                                               PreviewMeshType mesh = PreviewMeshType::Sphere);

        static SceneRenderSettings BuildPreviewRenderSettings(const MaterialPreviewLookDevConfig& cfg,
                                                              bool isMaterial,
                                                              bool wantsTess,
                                                              bool wantsSSS,
                                                              bool isTransparent,
                                                              bool hasMatchedSceneLights,
                                                              bool matchScenePolicy,
                                                              const Scene* previewScene,
                                                              const SceneRenderSettings* matchedSceneSettings = nullptr);

        static MaterialPreviewTelemetrySummary BuildTelemetrySummary(const MaterialPreviewLookDevConfig& cfg,
                                                                   bool wantsTess,
                                                                   const MaterialComponent* mat,
                                                                   const EffectiveRouteReport& route,
                                                                   bool hasMatchedSceneLights,
                                                                   uint32_t microTriangles = 0u);
    };

} // namespace Kite
