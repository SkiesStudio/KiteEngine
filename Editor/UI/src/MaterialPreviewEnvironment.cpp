#include <Kite/MaterialPreviewEnvironment.hpp>

#include <Kite/LightingComponents.hpp>

#include <Kite/BuiltinMesh.hpp>
#include <glm/gtc/constants.hpp>
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace Kite {

    const char* MaterialPreviewEnvironment::PresetLabel(MaterialPreviewPreset preset) noexcept {
        switch (preset) {
            case MaterialPreviewPreset::DarkStudio: return "Dark Studio";
            case MaterialPreviewPreset::NeutralGrey: return "Neutral Grey";
            case MaterialPreviewPreset::OutdoorSky: return "Outdoor Sky";
            case MaterialPreviewPreset::MatchScene: return "Match Scene";
            case MaterialPreviewPreset::Checkerboard: return "Checkerboard";
            default: return "Dark Studio";
        }
    }

    MaterialPreviewPreset MaterialPreviewEnvironment::NextPreset(MaterialPreviewPreset preset) noexcept {
        const uint8_t next = static_cast<uint8_t>((static_cast<uint8_t>(preset) + 1u) % 5u);
        return static_cast<MaterialPreviewPreset>(next);
    }

    bool MaterialPreviewEnvironment::MaterialWantsAutoTessellation(const MaterialComponent& mat) noexcept {
        if (mat.SurfaceType == SurfaceType::Transparent || mat.SurfaceType == SurfaceType::Additive) {
            return false;
        }
        const bool hasHeight = (mat.UseHeightMap && !mat.HeightPath.empty()) ||
                               (mat.PackORMHeightInAlpha && !mat.ORMPath.empty());
        if (mat.ReliefMode == MaterialReliefMode::NaniteTessellation) {
            return mat.DisplacementMagnitude > 1e-4f || hasHeight;
        }
        if (mat.ReliefMode == MaterialReliefMode::Auto) {
            return hasHeight && mat.DisplacementMagnitude > 1e-4f;
        }
        return false;
    }

    bool MaterialPreviewEnvironment::MaterialIsTransparentOrRefractive(const MaterialComponent& mat) noexcept {
        return mat.SurfaceType == SurfaceType::Transparent ||
               (mat.RefractionEnabled && mat.AlbedoColor.a < 0.999f);
    }

    bool MaterialPreviewEnvironment::ResolveEffectiveTessellation(const MaterialPreviewLookDevConfig& cfg,
                                                                  const MaterialComponent* mat) noexcept {
        if (cfg.EnableTessellation) {
            return true;
        }
        if (cfg.AutoTessellation && mat != nullptr) {
            return MaterialWantsAutoTessellation(*mat);
        }
        return false;
    }

    void MaterialPreviewEnvironment::DestroyStudioEnvironmentEntities(Scene& scene,
                                                                      Entity& ioKeyLight,
                                                                      Entity& ioRimLight,
                                                                      Entity& ioSkyEntity) {
        auto& reg = scene.GetRegistry();
        if (ioKeyLight && reg.valid(static_cast<entt::entity>(ioKeyLight))) {
            scene.DestroyEntity(ioKeyLight);
        }
        if (ioRimLight && reg.valid(static_cast<entt::entity>(ioRimLight))) {
            scene.DestroyEntity(ioRimLight);
        }
        if (ioSkyEntity && reg.valid(static_cast<entt::entity>(ioSkyEntity))) {
            scene.DestroyEntity(ioSkyEntity);
        }
        ioKeyLight = {};
        ioRimLight = {};
        ioSkyEntity = {};
    }

    void MaterialPreviewEnvironment::ApplyStudioEnvironmentToScene(Scene& scene,
                                                                   const MaterialPreviewLookDevConfig& cfg,
                                                                   bool materialIsTransparent,
                                                                   Entity& outKeyLight,
                                                                   Entity& outRimLight,
                                                                   Entity& outSkyEntity) {
        (void)materialIsTransparent;
        auto& reg = scene.GetRegistry();

        if (!outKeyLight || !reg.valid(static_cast<entt::entity>(outKeyLight))) {
            outKeyLight = scene.CreateEntity("PreviewStudioKeyLight");
            outKeyLight.AddComponent<DirectionalLightComponent>();
        }
        {
            auto& dlc = outKeyLight.GetComponent<DirectionalLightComponent>();
            // Extraction sorts atmosphere lights by index before choosing the shadow caster.
            dlc.AtmosphereSunLight = true;
            dlc.AtmosphereSunIndex = 0;
            dlc.Azimuth = cfg.KeyAzimuthDeg;
            dlc.Elevation = std::clamp(cfg.KeyElevationDeg, 5.0f, 85.0f);
            dlc.Color = glm::vec3(1.0f, 0.985f, 0.96f);
            dlc.Intensity = cfg.EnableKeyLight ? cfg.KeyIntensity : 0.0f;
            dlc.AmbientIntensity = std::clamp(cfg.KeyAmbientIntensity, 0.0f, 0.5f);
            dlc.CastShadows = true;
        }

        if (!outRimLight || !reg.valid(static_cast<entt::entity>(outRimLight))) {
            outRimLight = scene.CreateEntity("PreviewStudioRimLight");
            outRimLight.AddComponent<DirectionalLightComponent>();
        }
        {
            auto& flc = outRimLight.GetComponent<DirectionalLightComponent>();
            flc.AtmosphereSunLight = false;
            flc.Azimuth = cfg.RimAzimuthDeg;
            flc.Elevation = cfg.RimElevationDeg;
            flc.Color = glm::vec3(0.72f, 0.84f, 1.0f);
            flc.Intensity = cfg.EnableRimLight ? cfg.RimIntensity : 0.0f;
            flc.AmbientIntensity = 0.0f;
            flc.CastShadows = false;
        }

        if (!outSkyEntity || !reg.valid(static_cast<entt::entity>(outSkyEntity))) {
            outSkyEntity = scene.CreateEntity("PreviewStudioSkybox");
            outSkyEntity.AddComponent<SkyboxComponent>();
        }
        {
            auto& sb = outSkyEntity.GetComponent<SkyboxComponent>();
            sb.Enabled = true;
            sb.EnvironmentLighting = true;
            sb.SyncWithSun = true;
            sb.Exposure = 1.0f;
            sb.EnvironmentRotation = cfg.KeyAzimuthDeg - 38.0f;
            if (!cfg.CustomHDRIPath.empty()) {
                sb.Type = SkyboxType::HDRCubemap;
                sb.HDRPath = cfg.CustomHDRIPath;
                sb.Intensity = 0.55f;
            } else if (cfg.Preset == MaterialPreviewPreset::OutdoorSky) {
                sb.Type = SkyboxType::PhysicalAtmosphere;
                sb.HDRPath.clear();
                sb.Intensity = 0.85f;
            } else if (cfg.Preset == MaterialPreviewPreset::NeutralGrey) {
                sb.Type = SkyboxType::HDRCubemap;
                sb.HDRPath = "builtin://studio_neutral";
                sb.Intensity = 0.45f;
            } else {
                sb.Type = SkyboxType::HDRCubemap;
                sb.HDRPath = "builtin://studio_softbox";
                sb.Intensity = 0.18f;
            }
        }
    }

    void MaterialPreviewEnvironment::ClearMatchedSceneLighting(Scene* previewScene,
                                                               std::vector<Entity>& ioMatchedEntities,
                                                               bool& ioHasMatched) {
        if (previewScene) {
            auto& reg = previewScene->GetRegistry();
            for (Entity ent : ioMatchedEntities) {
                if (ent && reg.valid(static_cast<entt::entity>(ent))) {
                    previewScene->DestroyEntity(ent);
                }
            }
        }
        ioMatchedEntities.clear();
        ioHasMatched = false;
    }

    bool MaterialPreviewEnvironment::SyncMatchedSceneLighting(Scene* previewScene,
                                                              Scene* sourceScene,
                                                              std::vector<Entity>& ioMatchedEntities,
                                                              bool& ioHasMatched,
                                                              std::string& outFallbackReason) {
        if (!previewScene) {
            return false;
        }

        std::vector<entt::entity> sourceEnvEntities;
        if (sourceScene && sourceScene->CanMutate()) {
            auto& srcReg = sourceScene->GetRegistry();
            auto maybeAdd = [&](entt::entity id) {
                if (std::find(sourceEnvEntities.begin(), sourceEnvEntities.end(), id) == sourceEnvEntities.end()) {
                    sourceEnvEntities.push_back(id);
                }
            };
            for (auto id : srcReg.view<DirectionalLightComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<SkyboxComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<ReflectionProbeComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<VolumetricFogComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<DDGIProbeGridComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<PointLightComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<SpotLightComponent>()) maybeAdd(id);
            for (auto id : srcReg.view<RectLightComponent>()) maybeAdd(id);
        }

        if (sourceEnvEntities.empty()) {
            ClearMatchedSceneLighting(previewScene, ioMatchedEntities, ioHasMatched);
            outFallbackReason = sourceScene
                ? "Fallback: Studio lighting (active scene has no lights or skybox)"
                : "Fallback: Studio lighting (no active scene)";
            return false;
        }

        outFallbackReason.clear();
        auto& srcReg = sourceScene->GetRegistry();
        auto& dstReg = previewScene->GetRegistry();

        auto computeMatchID = [&](entt::entity srcEnt) -> uint64_t {
            const uint64_t base = srcReg.all_of<IDComponent>(srcEnt)
                ? static_cast<uint64_t>(srcReg.get<IDComponent>(srcEnt).ID)
                : static_cast<uint64_t>(entt::to_integral(srcEnt) + 1u);
            return base ? base : 1ULL;
        };

        std::unordered_map<uint64_t, Entity> existingByID;
        for (Entity prev : ioMatchedEntities) {
            if (prev && dstReg.valid(static_cast<entt::entity>(prev))) {
                existingByID[static_cast<uint64_t>(prev.GetUUID())] = prev;
            }
        }

        std::vector<Entity> nextMatched;
        nextMatched.reserve(sourceEnvEntities.size());
        for (entt::entity srcEnt : sourceEnvEntities) {
            const uint64_t matchID = computeMatchID(srcEnt);
            Entity dstEnt;
            if (auto it = existingByID.find(matchID); it != existingByID.end()) {
                dstEnt = it->second;
                existingByID.erase(it);
            } else {
                const std::string tag = srcReg.all_of<TagComponent>(srcEnt)
                    ? srcReg.get<TagComponent>(srcEnt).Tag
                    : "MatchedStudioEnv";
                dstEnt = previewScene->CreateEntityWithUUID(UUID(matchID), tag);
            }

            if (dstEnt && dstEnt.HasComponent<TransformComponent>()) {
                const glm::mat4 worldMat = sourceScene->GetWorldTransform(srcEnt);
                const glm::vec3 axisX(worldMat[0]);
                const glm::vec3 axisY(worldMat[1]);
                const glm::vec3 axisZ(worldMat[2]);
                auto safeLen = [](const glm::vec3& v) {
                    const float len = glm::length(v);
                    return (std::isfinite(len) && len > 1e-5f) ? len : 1.0f;
                };
                const glm::vec3 scale(safeLen(axisX), safeLen(axisY), safeLen(axisZ));
                auto& dstTc = dstEnt.GetComponent<TransformComponent>();
                dstTc.Translation = glm::vec3(worldMat[3]);
                dstTc.Scale = scale;
                const glm::mat3 rotMat(axisX / scale.x, axisY / scale.y, axisZ / scale.z);
                dstTc.Rotation = glm::normalize(glm::quat_cast(rotMat));
            }

            auto syncComp = [&]<typename T>() {
                if (srcReg.all_of<T>(srcEnt)) {
                    dstReg.emplace_or_replace<T>(static_cast<entt::entity>(dstEnt), srcReg.get<T>(srcEnt));
                } else {
                    dstReg.remove<T>(static_cast<entt::entity>(dstEnt));
                }
            };
            syncComp.template operator()<DirectionalLightComponent>();
            syncComp.template operator()<SkyboxComponent>();
            syncComp.template operator()<ReflectionProbeComponent>();
            syncComp.template operator()<VolumetricFogComponent>();
            syncComp.template operator()<DDGIProbeGridComponent>();
            syncComp.template operator()<PointLightComponent>();
            syncComp.template operator()<SpotLightComponent>();
            syncComp.template operator()<RectLightComponent>();
            nextMatched.push_back(dstEnt);
        }

        for (const auto& [unusedID, staleEnt] : existingByID) {
            (void)unusedID;
            if (staleEnt && dstReg.valid(static_cast<entt::entity>(staleEnt))) {
                previewScene->DestroyEntity(staleEnt);
            }
        }
        ioMatchedEntities = std::move(nextMatched);
        ioHasMatched = true;
        return true;
    }

    namespace {
        glm::vec2 MeasuredSpan(PreviewMeshType mesh) {
            if (mesh == PreviewMeshType::Sphere) {
                const float arc = glm::pi<float>() * BuiltinMeshes[1].Radius;
                return {2 * arc, arc};
            }
            if (mesh == PreviewMeshType::Plane || mesh == PreviewMeshType::SubdividedPlane)
                return glm::vec2(BuiltinMeshes[4].Size);
            return glm::vec2(0);
        }
    }

    glm::vec2 PreviewMapping::Repeats(PreviewMeshType mesh) const {
        const auto span = MeasuredSpan(mesh);
        if (!Physical || span.x == 0 || !std::isfinite(TileMeters.x) || !std::isfinite(TileMeters.y)
            || TileMeters.x < 0.001f || TileMeters.y < 0.001f) return glm::vec2(1);
        return span / TileMeters;
    }

    bool PreviewMapping::Draw(PreviewMeshType mesh) {
        bool changed = false;
        if (ImGui::SmallButton(Physical ? "UV (m)" : "UV")) ImGui::OpenPopup("Physical preview");
        if (ImGui::BeginPopup("Physical preview")) {
            const auto span = MeasuredSpan(mesh);
            changed |= ImGui::Checkbox("Use physical tile size", &Physical);
            if (span.x > 0) {
                ImGui::Text("UV span %.4f x %.4f m (before zoom)", span.x, span.y);
                changed |= ImGui::DragFloat2("Tile U/V (m)", &TileMeters.x, 0.005f, 0.001f, 1000.f,
                                             "%.4f", ImGuiSliderFlags_AlwaysClamp);
                if (Physical) {
                    const auto n = Repeats(mesh);
                    ImGui::Text("Repeats %.4f x %.4f", n.x, n.y);
                    if (mesh == PreviewMeshType::Sphere) {
                        ImGui::TextDisabled("Equator scale only. UVs compress at poles.");
                        if (std::abs(n.x - std::round(n.x)) > 0.0001f &&
                            ImGui::Button("Fit whole tiles at seam")) {
                            TileMeters.x = span.x / std::max(1.f, std::round(n.x));
                            changed = true;
                        }
                    }
                }
            } else ImGui::TextDisabled("Use a plane or sphere for measured UVs.");
            ImGui::TextDisabled("Preview only. Graphs require Float2 UVTiling.");
            ImGui::EndPopup();
        }
        return changed;
    }

    void PreviewMapping::Apply(MaterialComponent& mat, PreviewMeshType mesh) const {
        if (!Physical || MeasuredSpan(mesh).x == 0) return;
        const auto n = Repeats(mesh);
        if (mat.UseMaterialGraph)
            mat.GraphInstance.Overrides["UVTiling"] = MaterialValue{MaterialValueType::Float2, {n.x, n.y}};
        else {
            // Extraction reloads disk-backed assets unless this copy owns its overrides.
            mat.IsDynamicMaterialInstance = true;
            mat.UVScale = n;
        }
    }

    MaterialComponent MaterialPreviewEnvironment::BuildEffectivePreviewMaterial(const MaterialComponent& source,
                                                                               const MaterialPreviewLookDevConfig& cfg,
                                                                               PreviewMeshType mesh) {
        MaterialComponent out = source;
        if (cfg.Mapping.Physical && MeasuredSpan(mesh).x > 0) {
            cfg.Mapping.Apply(out, mesh);
            return out;
        }
        const float tiling = std::clamp(cfg.PreviewUVTiling, 0.25f, 8.0f);
        if (std::abs(tiling - 1.0f) > 1e-4f) {
            if (!out.UseMaterialGraph) out.IsDynamicMaterialInstance = true;
            out.UVScale *= tiling;
            if (out.UseMaterialGraph) {
                for (auto& [ovName, ovVal] : out.GraphInstance.Overrides) {
                    if (ovName == "UVTiling") {
                        for (float& c : ovVal.Components) {
                            c *= tiling;
                        }
                    }
                }
            }
        }
        return out;
    }

    SceneRenderSettings MaterialPreviewEnvironment::BuildPreviewRenderSettings(const MaterialPreviewLookDevConfig& cfg,
                                                                               bool isMaterial,
                                                                               bool wantsTess,
                                                                               bool wantsSSS,
                                                                               bool isTransparent,
                                                                               bool hasMatchedSceneLights,
                                                                               bool matchScenePolicy,
                                                                               const Scene* previewScene,
                                                                               const SceneRenderSettings* matchedSceneSettings) {
        const bool usingMatchedPolicy = (cfg.Preset == MaterialPreviewPreset::MatchScene || matchScenePolicy) &&
                                        matchedSceneSettings != nullptr;
        SceneRenderSettings settings = usingMatchedPolicy ? *matchedSceneSettings : SceneRenderSettings{};

        if (!usingMatchedPolicy) {
            settings.EnableToneMapping = true;
            settings.ToneMappingMode = 0;
            settings.EnableFXAA = true;
            settings.EnableTAA = false;
            settings.EnableAutoExposure = false;
            settings.UsePhysicalCameraExposure = false;
            settings.Exposure = 1.f;
            settings.ExposureCompensationEV = 0.f;
            settings.Gamma = 2.2f;
            settings.UseExactSRGBOETF = true;
            settings.EnableVolumetricFog = false;
            settings.EnableSSR = false;
            settings.EnableBloom = false;
            settings.EnableDDGI = false;
            settings.EnableRTShadows = false;
        }

        settings.Wireframe = cfg.Wireframe;
        settings.ShowPhysicsDebug = false;
        settings.EnablePlanarReflections = false;
        settings.EnableStudioLightLobes = false;

        const bool usingMatchedEnv = (cfg.Preset == MaterialPreviewPreset::MatchScene && hasMatchedSceneLights);
        if (!usingMatchedEnv) {
            settings.EnableShadows = isMaterial || wantsTess;
            settings.EnableVirtualShadowMaps = wantsTess || (isMaterial && cfg.Mapping.Physical);
            settings.EnableGTAO = isMaterial;
            settings.EnableContactShadows = isMaterial;
            settings.EnableVolumetricFog = false;
            settings.EnableDDGI = false;

            const bool useChecker = cfg.ForceCheckerboardBackdrop.value_or(
                cfg.Preset == MaterialPreviewPreset::Checkerboard ||
                (isTransparent && cfg.Preset == MaterialPreviewPreset::DarkStudio));
            if (useChecker) {
                settings.EnableSkybox = false;
                settings.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);
            } else if (cfg.Preset == MaterialPreviewPreset::OutdoorSky) {
                settings.EnableSkybox = true;
                settings.EnablePhysicalAtmosphere = true;
                settings.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            } else if (cfg.Preset == MaterialPreviewPreset::NeutralGrey) {
                settings.EnableSkybox = false;
                settings.ClearColor = glm::vec4(0.055f, 0.058f, 0.062f, 1.0f);
            } else {
                // Dark Studio #14161A background
                settings.EnableSkybox = false;
                settings.ClearColor = glm::vec4(0.0072f, 0.0080f, 0.0102f, 1.0f);
            }
        } else {
            bool hasSky = false, hasFog = false, hasDDGI = false;
            if (previewScene) {
                const auto& reg = previewScene->GetRegistry();
                for (auto id : reg.view<SkyboxComponent>()) {
                    if (reg.get<SkyboxComponent>(id).Enabled) { hasSky = true; break; }
                }
                for (auto id : reg.view<VolumetricFogComponent>()) {
                    if (reg.get<VolumetricFogComponent>(id).Enabled) { hasFog = true; break; }
                }
                for (auto id : reg.view<DDGIProbeGridComponent>()) {
                    if (reg.get<DDGIProbeGridComponent>(id).Enabled) { hasDDGI = true; break; }
                }
            }
            if (!usingMatchedPolicy) {
                settings.EnableShadows = true;
                settings.EnableSkybox = hasSky;
                settings.EnableVolumetricFog = hasFog;
                settings.EnableDDGI = false;
            } else {
                settings.EnableSkybox = settings.EnableSkybox && hasSky;
                settings.EnableVolumetricFog = settings.EnableVolumetricFog && hasFog;
                settings.EnableDDGI = settings.EnableDDGI && hasDDGI;
            }
            settings.ClearColor = settings.EnableSkybox
                ? glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)
                : glm::vec4(0.0072f, 0.0080f, 0.0102f, 1.0f);
        }

        // Scene defaults enable tessellation. An explicit preview opt-out must also
        // suppress Auto displacement when the visibility path uses one sample.
        if (isMaterial) settings.EnableNaniteTessellation = wantsTess;
        if (wantsTess) {
            settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            settings.EnableBindlessMaterials = true;
            settings.EnableNaniteTessellation = true;
            settings.NaniteTessellationMaxSubdiv = std::max(settings.NaniteTessellationMaxSubdiv, 6u);
            settings.NaniteTessellationTargetEdgePx = std::min(settings.NaniteTessellationTargetEdgePx, 2.0f);
            settings.MSAASamples = 1u;
            settings.EnableFXAA = true;
            settings.EnableShadows = true;
            settings.EnableVirtualShadowMaps = true;
            settings.EnableGTAO = true;
            settings.EnableContactShadows = true;
        } else {
            const bool needsSingleSample = wantsSSS || isTransparent;
            settings.MSAASamples = needsSingleSample ? 1u : 4u;
            if (!needsSingleSample && usingMatchedPolicy && matchedSceneSettings) {
                settings.MSAASamples = matchedSceneSettings->MSAASamples;
            }
        }
        return settings;
    }

    MaterialPreviewTelemetrySummary MaterialPreviewEnvironment::BuildTelemetrySummary(const MaterialPreviewLookDevConfig& cfg,
                                                                                        bool wantsTess,
                                                                                        const MaterialComponent* mat,
                                                                                        const EffectiveRouteReport& route,
                                                                                        bool hasMatchedSceneLights,
                                                                                        uint32_t microTriangles) {
        MaterialPreviewTelemetrySummary summary{};
        const bool visActive = route.EffectiveGeometryRoute.find("Visibility") != std::string::npos;
        if (visActive && wantsTess) {
            summary.RouteLabel = "VisBuffer+Tess";
        } else if (visActive) {
            summary.RouteLabel = "VisBuffer";
        } else if (mat && mat->ReliefMode == MaterialReliefMode::ParallaxOcclusion) {
            summary.RouteLabel = "Forward+POM";
        } else if (!route.EffectiveGeometryRoute.empty()) {
            summary.RouteLabel = "Forward+";
        } else {
            summary.RouteLabel = wantsTess ? "VisBuffer+Tess" : "Forward+";
        }

        if (cfg.Preset == MaterialPreviewPreset::MatchScene && hasMatchedSceneLights) {
            summary.IBLLabel = "IBL: Matched Scene";
        } else if (!cfg.CustomHDRIPath.empty()) {
            summary.IBLLabel = "IBL: Custom HDRI";
        } else if (cfg.Preset == MaterialPreviewPreset::OutdoorSky) {
            summary.IBLLabel = "IBL: Outdoor Sky";
        } else {
            summary.IBLLabel = "IBL: Studio HDRI";
        }

        if (wantsTess) {
            summary.ReliefLabel = "Relief: Tess";
        } else if (mat && (mat->ReliefMode == MaterialReliefMode::ParallaxOcclusion ||
                           (mat->ReliefMode == MaterialReliefMode::Auto && mat->UseHeightMap))) {
            summary.ReliefLabel = "Relief: POM";
        } else {
            summary.ReliefLabel = "Relief: None";
        }
        summary.MicroTriangles = microTriangles;
        return summary;
    }

} // namespace Kite
