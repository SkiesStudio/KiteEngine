#include <Kite/SceneExtraction.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Components.hpp>
#include <Kite/LightingComponents.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

#include "SceneExtractionInternal.hpp"

namespace Kite::Detail::SceneExtract {

    void ExtractDirectionalLights(const Scene& scene,
                                  bool isGameplayView,
                                  const PresentationMotionResolver& motionResolver,
                                  RenderWorld& world) {
        const auto& registry = scene.GetRegistry();
        auto dirLightView = registry.view<DirectionalLightComponent>();
        std::vector<RenderDirectionalLight> extractedDirs;
        for (auto entity : dirLightView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& dl = dirLightView.get<DirectionalLightComponent>(entity);
            RenderDirectionalLight rdl;
            rdl.Color = dl.Color;
            rdl.Intensity = dl.Intensity;
            rdl.AmbientIntensity = dl.AmbientIntensity;
            rdl.SolarAngularRadius = dl.GetSolarAngularRadiusRad();
            rdl.UseTemperature = dl.UseTemperature;
            rdl.TemperatureK = std::clamp(dl.TemperatureK, 1500.0f, 15000.0f);
            rdl.AtmosphereSunLight = dl.AtmosphereSunLight;
            rdl.AtmosphereSunIndex = std::clamp(dl.AtmosphereSunIndex, 0, 1);
            rdl.CastsShadows = dl.CastShadows;
            rdl.ShadowQuality = dl.ShadowQuality;
            rdl.ShadowBias = dl.ShadowBias;
            rdl.ShadowSlopeBias = dl.ShadowSlopeBias;
            rdl.ShadowNormalBias = dl.ShadowNormalBias;
            rdl.ShadowFilterRadius = dl.ShadowFilterRadius;
            rdl.MaxShadowDistance = dl.MaxShadowDistance;
            rdl.CascadeSplitLambda = dl.CascadeSplitLambda;
            rdl.Exposure = dl.Exposure;
            rdl.Gamma = dl.Gamma;
            rdl.ToneMappingMode = dl.ToneMappingMode;
            rdl.LightChannelMask = dl.LightChannelMask;
            rdl.CookieTexturePath = dl.CookieTexturePath;
            rdl.CookieScale = dl.CookieScale;

            if (dl.DirectionMode == SunDirectionMode::TransformRotation && registry.all_of<TransformComponent>(entity)) {
                const glm::mat4 worldMat = motionResolver.ResolveWorld(entity);
                const glm::vec3 rotDir = glm::mat3(worldMat) * glm::vec3(0.0f, 0.0f, 1.0f);
                const float lenSq = glm::dot(rotDir, rotDir);
                rdl.Direction = (lenSq > 1e-8f) ? (rotDir / std::sqrt(lenSq)) : glm::vec3(0.0f, 1.0f, 0.0f);
            } else {
                rdl.Direction = dl.GetDirection();
            }
            extractedDirs.push_back(std::move(rdl));
        }

        if (extractedDirs.empty()) {
            return;
        }

        // Prefer AtmosphereSunIndex == 0 unless it is well below horizon while Moon (Index 1) is active above horizon.
        std::stable_sort(extractedDirs.begin(), extractedDirs.end(),
            [](const RenderDirectionalLight& a, const RenderDirectionalLight& b) {
                const int keyA = a.AtmosphereSunLight ? a.AtmosphereSunIndex : 100;
                const int keyB = b.AtmosphereSunLight ? b.AtmosphereSunIndex : 100;
                return keyA < keyB;
            });

        size_t primaryIdx = 0u;
        const auto& first = extractedDirs[0];
        if (first.AtmosphereSunLight && first.AtmosphereSunIndex == 0 && first.Direction.y < -0.04f) {
            for (size_t i = 1u; i < extractedDirs.size(); ++i) {
                if (extractedDirs[i].AtmosphereSunLight && extractedDirs[i].AtmosphereSunIndex == 1 &&
                    extractedDirs[i].Intensity > 0.0f && extractedDirs[i].Direction.y > first.Direction.y) {
                    primaryIdx = i;
                    break;
                }
            }
        }
        world.DirectionalLight = extractedDirs[primaryIdx];
        for (size_t i = 0u; i < extractedDirs.size(); ++i) {
            if (i != primaryIdx) {
                world.AdditionalDirectionalLights.push_back(extractedDirs[i]);
            }
        }
    }

    void ExtractSkybox(const Scene& scene,
                       bool isGameplayView,
                       RenderWorld& world) {
        const auto& registry = scene.GetRegistry();
        auto skyboxView = registry.view<SkyboxComponent>();
        for (auto entity : skyboxView) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            const auto& sc = skyboxView.get<SkyboxComponent>(entity);
            world.Skybox.Authored = true;
            world.Skybox.EnvironmentLighting = sc.EnvironmentLighting;
            world.Skybox.SyncWithSun = sc.SyncWithSun;
            world.Skybox.CustomAzimuth = sc.CustomAzimuth;
            world.Skybox.CustomElevation = sc.CustomElevation;
            world.Skybox.Enabled = sc.Enabled;
            world.Skybox.HemisphereAmbient = sc.HemisphereAmbient;
            world.Skybox.Type = static_cast<int>(sc.Type);
            world.Skybox.HDRPath = sc.HDRPath;
            world.Skybox.Intensity = sc.Intensity;
            world.Skybox.Exposure = sc.Exposure;
            world.Skybox.EnvironmentRotation = sc.EnvironmentRotation;
            world.Skybox.SunSize = sc.SunSize;
            world.Skybox.SunGlow = sc.SunGlow;
            world.Skybox.Turbidity = sc.Turbidity;
            world.Skybox.ZenithColor = glm::vec4(sc.ZenithColor, 1.0f);
            world.Skybox.HorizonColor = glm::vec4(sc.HorizonColor, 1.0f);
            world.Skybox.GroundColor = glm::vec4(sc.GroundColor, 1.0f);
            world.Skybox.PhysicalSunAngularRadius = sc.PhysicalSunAngularRadius;
            world.Skybox.PlanetRadiusKm = sc.PlanetRadiusKm;
            world.Skybox.AtmosphereHeightKm = sc.AtmosphereHeightKm;
            world.Skybox.RayleighScattering = sc.RayleighScattering;
            world.Skybox.RayleighScaleHeightKm = sc.RayleighScaleHeightKm;
            world.Skybox.MieScattering = sc.MieScattering;
            world.Skybox.MieExtinction = sc.MieExtinction;
            world.Skybox.MieScatteringCoeff = sc.MieScatteringCoeff;
            world.Skybox.MieAbsorptionCoeff = sc.MieAbsorptionCoeff;
            world.Skybox.MieScaleHeightKm = sc.MieScaleHeightKm;
            world.Skybox.MieAnisotropy = sc.MieAnisotropy;
            world.Skybox.OzoneAbsorption = sc.OzoneAbsorption;
            world.Skybox.OzoneCenterKm = sc.OzoneCenterKm;
            world.Skybox.OzoneWidthKm = sc.OzoneWidthKm;
            world.Skybox.GroundAlbedo = sc.GroundAlbedo;
            world.Skybox.LowerHemisphereColor = sc.LowerHemisphereColor;
            world.Skybox.LowerHemisphereIsSolidColor = sc.LowerHemisphereIsSolidColor;
            world.Skybox.AerialPerspectiveDistanceKm = sc.AerialPerspectiveDistanceKm;
            world.Skybox.AerialPerspectiveStartDistanceKm = sc.AerialPerspectiveStartDistanceKm;
            world.Skybox.AerialPerspectiveIntensity = sc.AerialPerspectiveIntensity;
            world.Skybox.AtmosphericWeatherTurbidity = sc.AtmosphericWeatherTurbidity;

            const RenderDirectionalLight* skySun = nullptr;
            if (world.DirectionalLight && world.DirectionalLight->AtmosphereSunLight &&
                world.DirectionalLight->AtmosphereSunIndex == 0) {
                skySun = &*world.DirectionalLight;
            } else {
                for (const auto& extra : world.AdditionalDirectionalLights) {
                    if (extra.AtmosphereSunLight && extra.AtmosphereSunIndex == 0) {
                        skySun = &extra;
                        break;
                    }
                }
            }
            if (!skySun && world.DirectionalLight.has_value()) {
                skySun = &*world.DirectionalLight;
            }
            if (skySun != nullptr) {
                world.Skybox.SunDirection = glm::vec4(skySun->Direction, 0.0f);
                world.Skybox.SunColor = glm::vec4(skySun->Color * skySun->Intensity, 1.0f);
            } else {
                world.Skybox.SunColor = glm::vec4(0.0f);
            }
            if (!sc.SyncWithSun) {
                const float azimuth = glm::radians(sc.CustomAzimuth);
                const float elevation = glm::radians(sc.CustomElevation);
                world.Skybox.SunDirection = glm::vec4(
                    std::cos(elevation) * std::sin(azimuth),
                    std::sin(elevation),
                    std::cos(elevation) * std::cos(azimuth),
                    0.0f);
            }
            break;
        }
    }

} // namespace Kite::Detail::SceneExtract
