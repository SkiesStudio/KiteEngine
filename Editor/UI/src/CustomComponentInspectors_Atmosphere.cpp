#include "EntityInspectorInternal.hpp"

#include <Kite/AtmosphereMath.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/PlatformUtils.hpp>

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Kite {

    namespace {

        enum class PhysicalToDPreset : uint8_t {
            Dawn = 0,
            Noon,
            GoldenHour,
            Dusk,
            Midnight,
            Overcast,
            Mars
        };

        void SyncDirectionalSunForPreset(
            Scene* scene,
            float sunAzimuthDeg,
            float sunElevationDeg,
            float sunTempK,
            float sunIntensity,
            float sunAngleDeg,
            float moonAzimuthDeg,
            float moonElevationDeg,
            float moonIntensity)
        {
            if (!scene) return;
            auto view = scene->GetRegistry().view<DirectionalLightComponent>();
            for (auto handle : view) {
                auto& dlc = view.get<DirectionalLightComponent>(handle);
                if (!dlc.AtmosphereSunLight) continue;
                if (dlc.AtmosphereSunIndex == 0) {
                    dlc.Azimuth = sunAzimuthDeg;
                    dlc.Elevation = sunElevationDeg;
                    dlc.UseTemperature = true;
                    dlc.TemperatureK = sunTempK;
                    dlc.Intensity = sunIntensity;
                    dlc.SourceAngleDeg = sunAngleDeg;
                    if (dlc.DirectionMode == SunDirectionMode::TransformRotation) {
                        SceneHierarchyPanel::SyncDirectionalLightTransformFromAngles(Entity(handle, scene));
                    }
                } else if (dlc.AtmosphereSunIndex == 1) {
                    dlc.Azimuth = moonAzimuthDeg;
                    dlc.Elevation = moonElevationDeg;
                    dlc.Intensity = moonIntensity;
                    if (dlc.DirectionMode == SunDirectionMode::TransformRotation) {
                        SceneHierarchyPanel::SyncDirectionalLightTransformFromAngles(Entity(handle, scene));
                    }
                }
            }
        }

        void SyncCloudsForPreset(Scene* scene, bool enabled, float coverage, float density) {
            if (!scene) return;
            auto view = scene->GetRegistry().view<VolumetricCloudComponent>();
            for (auto handle : view) {
                auto& cc = view.get<VolumetricCloudComponent>(handle);
                cc.Enabled = enabled;
                cc.Coverage = coverage;
                cc.Density = density;
            }
        }

        void ApplyPhysicalTimeOfDayPreset(
            const InspectorDrawContext& ctx,
            SkyboxComponent& sbc,
            PhysicalToDPreset preset,
            const char* undoLabel)
        {
            if (ctx.BeginTransaction) {
                ctx.BeginTransaction(undoLabel, "", ctx.SelectedEntity);
            }

            sbc.Enabled = true;
            sbc.EnvironmentLighting = true;
            sbc.Type = SkyboxType::PhysicalAtmosphere;

            // Default Earth atmosphere baseline before preset overrides.
            sbc.PlanetRadiusKm = 6360.0f;
            sbc.AtmosphereHeightKm = 60.0f;
            sbc.RayleighScattering = glm::vec3(0.005802f, 0.013558f, 0.033100f);
            sbc.RayleighScaleHeightKm = 8.0f;
            sbc.MieScatteringCoeff = glm::vec3(0.003996f);
            sbc.MieAbsorptionCoeff = glm::vec3(0.000444f);
            sbc.MieScattering = 0.003996f;
            sbc.MieExtinction = 0.004440f;
            sbc.MieScaleHeightKm = 1.2f;
            sbc.MieAnisotropy = 0.80f;
            sbc.OzoneAbsorption = glm::vec3(0.000650f, 0.001881f, 0.000085f);
            sbc.OzoneCenterKm = 25.0f;
            sbc.OzoneWidthKm = 15.0f;
            sbc.GroundAlbedo = glm::vec3(0.30f, 0.30f, 0.30f);
            sbc.LowerHemisphereColor = glm::vec3(0.025f, 0.028f, 0.035f);
            sbc.LowerHemisphereIsSolidColor = false;
            sbc.AerialPerspectiveStartDistanceKm = 0.0f;

            switch (preset) {
                case PhysicalToDPreset::Dawn:
                    sbc.Intensity = 1.0f;
                    sbc.Exposure = 1.0f;
                    sbc.AtmosphericWeatherTurbidity = 1.15f;
                    sbc.AerialPerspectiveDistanceKm = 28.0f;
                    sbc.AerialPerspectiveIntensity = 1.1f;
                    if (sbc.SyncWithSun) {
                        SyncDirectionalSunForPreset(ctx.ScenePtr, 82.0f, 5.5f, 3400.0f, 0.95f, 0.53f, 260.0f, -20.0f, 0.15f);
                    } else {
                        sbc.CustomAzimuth = 82.0f;
                        sbc.CustomElevation = 5.5f;
                    }
                    SyncCloudsForPreset(ctx.ScenePtr, true, 0.42f, 0.040f);
                    break;

                case PhysicalToDPreset::Noon:
                    sbc.Intensity = 1.0f;
                    sbc.Exposure = 1.0f;
                    sbc.AtmosphericWeatherTurbidity = 0.90f;
                    sbc.AerialPerspectiveDistanceKm = 32.0f;
                    sbc.AerialPerspectiveIntensity = 1.0f;
                    if (sbc.SyncWithSun) {
                        SyncDirectionalSunForPreset(ctx.ScenePtr, 45.0f, 62.0f, 5900.0f, 1.0f, 0.53f, 225.0f, -35.0f, 0.15f);
                    } else {
                        sbc.CustomAzimuth = 45.0f;
                        sbc.CustomElevation = 62.0f;
                    }
                    SyncCloudsForPreset(ctx.ScenePtr, true, 0.35f, 0.038f);
                    break;

                case PhysicalToDPreset::GoldenHour:
                    sbc.MieScatteringCoeff = glm::vec3(0.0065f, 0.0046f, 0.0032f);
                    sbc.MieAbsorptionCoeff = glm::vec3(0.0005f, 0.0007f, 0.0010f);
                    sbc.MieScattering = 0.0065f;
                    sbc.MieExtinction = 0.0072f;
                    sbc.Intensity = 1.05f;
                    sbc.Exposure = 1.0f;
                    sbc.AtmosphericWeatherTurbidity = 1.35f;
                    sbc.AerialPerspectiveDistanceKm = 24.0f;
                    sbc.AerialPerspectiveIntensity = 1.25f;
                    if (sbc.SyncWithSun) {
                        SyncDirectionalSunForPreset(ctx.ScenePtr, 250.0f, 6.0f, 3600.0f, 1.0f, 0.85f, 70.0f, -15.0f, 0.18f);
                    } else {
                        sbc.CustomAzimuth = 250.0f;
                        sbc.CustomElevation = 6.0f;
                    }
                    SyncCloudsForPreset(ctx.ScenePtr, true, 0.48f, 0.045f);
                    break;

                case PhysicalToDPreset::Dusk:
                    sbc.Intensity = 0.95f;
                    sbc.Exposure = 1.0f;
                    sbc.AtmosphericWeatherTurbidity = 1.10f;
                    sbc.AerialPerspectiveDistanceKm = 28.0f;
                    sbc.AerialPerspectiveIntensity = 1.1f;
                    sbc.LowerHemisphereColor = glm::vec3(0.015f, 0.022f, 0.042f);
                    if (sbc.SyncWithSun) {
                        SyncDirectionalSunForPreset(ctx.ScenePtr, 278.0f, -2.0f, 2600.0f, 0.45f, 0.65f, 95.0f, 14.0f, 0.25f);
                    } else {
                        sbc.CustomAzimuth = 278.0f;
                        sbc.CustomElevation = -2.0f;
                    }
                    SyncCloudsForPreset(ctx.ScenePtr, true, 0.40f, 0.040f);
                    break;

                case PhysicalToDPreset::Midnight:
                    sbc.Intensity = 1.0f;
                    sbc.Exposure = 1.0f;
                    sbc.AtmosphericWeatherTurbidity = 0.70f;
                    sbc.AerialPerspectiveDistanceKm = 32.0f;
                    sbc.AerialPerspectiveIntensity = 0.75f;
                    sbc.LowerHemisphereColor = glm::vec3(0.008f, 0.012f, 0.022f);
                    if (sbc.SyncWithSun) {
                        SyncDirectionalSunForPreset(ctx.ScenePtr, 45.0f, -22.0f, 5500.0f, 0.0f, 0.53f, 200.0f, 28.0f, 0.55f);
                    } else {
                        sbc.CustomAzimuth = 45.0f;
                        sbc.CustomElevation = -22.0f;
                    }
                    SyncCloudsForPreset(ctx.ScenePtr, false, 0.15f, 0.025f);
                    break;

                case PhysicalToDPreset::Overcast:
                    sbc.MieScatteringCoeff = glm::vec3(0.0110f);
                    sbc.MieAbsorptionCoeff = glm::vec3(0.0018f);
                    sbc.MieScattering = 0.0110f;
                    sbc.MieExtinction = 0.0128f;
                    sbc.MieAnisotropy = 0.65f;
                    sbc.AtmosphericWeatherTurbidity = 2.40f;
                    sbc.AerialPerspectiveDistanceKm = 14.0f;
                    sbc.AerialPerspectiveIntensity = 1.35f;
                    if (sbc.SyncWithSun) {
                        SyncDirectionalSunForPreset(ctx.ScenePtr, 135.0f, 38.0f, 6800.0f, 0.45f, 4.0f, 315.0f, -30.0f, 0.08f);
                    } else {
                        sbc.CustomAzimuth = 135.0f;
                        sbc.CustomElevation = 38.0f;
                    }
                    SyncCloudsForPreset(ctx.ScenePtr, true, 0.85f, 0.068f);
                    break;

                case PhysicalToDPreset::Mars:
                    sbc.PlanetRadiusKm = 3390.0f;
                    sbc.AtmosphereHeightKm = 40.0f;
                    sbc.RayleighScattering = glm::vec3(0.0125f, 0.0070f, 0.0038f);
                    sbc.RayleighScaleHeightKm = 11.0f;
                    sbc.MieScatteringCoeff = glm::vec3(0.0240f, 0.0085f, 0.0025f);
                    sbc.MieAbsorptionCoeff = glm::vec3(0.0015f, 0.0045f, 0.0090f);
                    sbc.MieScattering = 0.0160f;
                    sbc.MieExtinction = 0.0200f;
                    sbc.MieScaleHeightKm = 4.5f;
                    sbc.MieAnisotropy = 0.72f;
                    sbc.OzoneAbsorption = glm::vec3(0.0f);
                    sbc.GroundAlbedo = glm::vec3(0.45f, 0.20f, 0.10f);
                    sbc.LowerHemisphereColor = glm::vec3(0.18f, 0.08f, 0.04f);
                    sbc.LowerHemisphereIsSolidColor = true;
                    sbc.AerialPerspectiveDistanceKm = 18.0f;
                    sbc.AerialPerspectiveIntensity = 1.4f;
                    sbc.AtmosphericWeatherTurbidity = 1.6f;
                    if (sbc.SyncWithSun) {
                        SyncDirectionalSunForPreset(ctx.ScenePtr, 160.0f, 32.0f, 5200.0f, 0.72f, 0.35f, 340.0f, -20.0f, 0.05f);
                    } else {
                        sbc.CustomAzimuth = 160.0f;
                        sbc.CustomElevation = 32.0f;
                    }
                    SyncCloudsForPreset(ctx.ScenePtr, false, 0.0f, 0.02f);
                    break;
            }

            if (ctx.CommitTransaction) {
                ctx.CommitTransaction(false);
            }
        }

    } // namespace

    void DrawSkyboxInspector(const InspectorDrawContext& ctx) {
        DrawCustomComponentCard<SkyboxComponent>("Skybox & Environment", ctx.SelectedEntity, [&](SkyboxComponent& sbc) {
            ImGui::Checkbox("Enable Skybox", &sbc.Enabled);
            ImGui::Checkbox("Environment Lighting", &sbc.EnvironmentLighting);
            const char* skyboxTypes[] = { "Procedural Atmospheric", "HDR Cubemap (IBL)", "Physical Atmosphere (Hillaire 2020)" };
            int currentType = static_cast<int>(sbc.Type);
            if (currentType < 0 || currentType > 2) {
                currentType = static_cast<int>(SkyboxType::PhysicalAtmosphere);
            }
            if (ImGui::Combo("Skybox Type", &currentType, skyboxTypes, IM_ARRAYSIZE(skyboxTypes))) {
                sbc.Type = static_cast<SkyboxType>(currentType);
            }

            if (sbc.Type == SkyboxType::HDRCubemap) {
                char hdrBuf[260]{};
                std::strncpy(hdrBuf, sbc.HDRPath.c_str(), sizeof(hdrBuf) - 1);
                if (ImGui::InputText("##HDRPath", hdrBuf, sizeof(hdrBuf))) sbc.HDRPath = hdrBuf;
                ImGui::SameLine();
                if (ImGui::Button("Browse...")) {
                    std::string selected = FileDialogs::OpenFile("Radiance HDR (*.hdr)\0*.hdr\0All Files (*.*)\0*.*\0");
                    if (!selected.empty()) sbc.HDRPath = selected;
                }
                ImGui::SliderFloat("Radiance / Intensity", &sbc.Intensity, 0.0f, 5.0f, "%.2f");
                ImGui::SliderFloat("Exposure", &sbc.Exposure, 0.1f, 5.0f, "%.2f");
                ImGui::SliderFloat("Environment Rotation", &sbc.EnvironmentRotation, -360.0f, 360.0f, "%.1f deg");
            } else if (sbc.Type == SkyboxType::PhysicalAtmosphere) {
                ImGui::SliderFloat("Radiance / Intensity", &sbc.Intensity, 0.0f, 5.0f, "%.2f");
                ImGui::SliderFloat("Exposure", &sbc.Exposure, 0.1f, 5.0f, "%.2f");
                ImGui::SliderFloat("Sun Disk Size (rad)", &sbc.PhysicalSunAngularRadius, 0.001f, 0.15f, "%.5f rad");
                ImGui::Checkbox("Sync with Directional Sun Light", &sbc.SyncWithSun);
                if (!sbc.SyncWithSun) {
                    ImGui::SliderFloat("Custom Sun Azimuth", &sbc.CustomAzimuth, 0.0f, 360.0f, "%.1f deg");
                    ImGui::SliderFloat("Custom Sun Elevation", &sbc.CustomElevation, -30.0f, 89.0f, "%.1f deg");
                }

                if (ImGui::CollapsingHeader("Time-of-Day & Planet Presets", ImGuiTreeNodeFlags_DefaultOpen)) {
                    if (ImGui::SmallButton("Dawn")) ApplyPhysicalTimeOfDayPreset(ctx, sbc, PhysicalToDPreset::Dawn, "Sky Preset: Dawn");
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Noon")) ApplyPhysicalTimeOfDayPreset(ctx, sbc, PhysicalToDPreset::Noon, "Sky Preset: Noon");
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Golden Hour")) ApplyPhysicalTimeOfDayPreset(ctx, sbc, PhysicalToDPreset::GoldenHour, "Sky Preset: Golden Hour");
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Dusk")) ApplyPhysicalTimeOfDayPreset(ctx, sbc, PhysicalToDPreset::Dusk, "Sky Preset: Dusk");
                    if (ImGui::SmallButton("Midnight")) ApplyPhysicalTimeOfDayPreset(ctx, sbc, PhysicalToDPreset::Midnight, "Sky Preset: Midnight");
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Overcast")) ApplyPhysicalTimeOfDayPreset(ctx, sbc, PhysicalToDPreset::Overcast, "Sky Preset: Overcast");
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Mars")) ApplyPhysicalTimeOfDayPreset(ctx, sbc, PhysicalToDPreset::Mars, "Sky Preset: Mars");
                }

                if (ImGui::CollapsingHeader("Atmospheric Media (Rayleigh, Mie & Ozone)", ImGuiTreeNodeFlags_DefaultOpen)) {
                    ImGui::DragFloat3("Rayleigh Scattering (1/km)", glm::value_ptr(sbc.RayleighScattering), 0.0005f, 0.0f, 0.25f, "%.5f");
                    ImGui::DragFloat("Rayleigh Scale Height (km)", &sbc.RayleighScaleHeightKm, 0.1f, 0.1f, 50.0f, "%.2f");
                    if (ImGui::DragFloat3("Mie Scattering (1/km)", glm::value_ptr(sbc.MieScatteringCoeff), 0.0002f, 0.0f, 0.25f, "%.5f")) {
                        sbc.MieScattering = (sbc.MieScatteringCoeff.x + sbc.MieScatteringCoeff.y + sbc.MieScatteringCoeff.z) / 3.0f;
                    }
                    if (ImGui::DragFloat3("Mie Absorption (1/km)", glm::value_ptr(sbc.MieAbsorptionCoeff), 0.0002f, 0.0f, 0.25f, "%.5f")) {
                        const float avgAbs = (sbc.MieAbsorptionCoeff.x + sbc.MieAbsorptionCoeff.y + sbc.MieAbsorptionCoeff.z) / 3.0f;
                        sbc.MieExtinction = sbc.MieScattering + avgAbs;
                    }
                    ImGui::DragFloat("Mie Scale Height (km)", &sbc.MieScaleHeightKm, 0.05f, 0.1f, 30.0f, "%.2f");
                    ImGui::SliderFloat("Mie Anisotropy (g)", &sbc.MieAnisotropy, -0.95f, 0.95f, "%.2f");
                    ImGui::DragFloat3("Ozone Absorption (1/km)", glm::value_ptr(sbc.OzoneAbsorption), 0.0001f, 0.0f, 0.05f, "%.5f");
                    ImGui::DragFloat("Ozone Center Altitude (km)", &sbc.OzoneCenterKm, 0.5f, 1.0f, 100.0f, "%.1f");
                    ImGui::DragFloat("Ozone Layer Width (km)", &sbc.OzoneWidthKm, 0.5f, 0.5f, 60.0f, "%.1f");
                }

                if (ImGui::CollapsingHeader("Planet, Horizon & Lower Hemisphere", ImGuiTreeNodeFlags_DefaultOpen)) {
                    ImGui::DragFloat("Planet Radius (km)", &sbc.PlanetRadiusKm, 10.0f, 100.0f, 20000.0f, "%.1f");
                    ImGui::DragFloat("Atmosphere Height (km)", &sbc.AtmosphereHeightKm, 1.0f, 5.0f, 500.0f, "%.1f");
                    ImGui::ColorEdit3("Ground Albedo", glm::value_ptr(sbc.GroundAlbedo));
                    ImGui::Checkbox("Solid Lower Hemisphere", &sbc.LowerHemisphereIsSolidColor);
                    ImGui::ColorEdit3("Lower Hemisphere Color", glm::value_ptr(sbc.LowerHemisphereColor));
                    ImGui::SliderFloat("Weather Turbidity", &sbc.AtmosphericWeatherTurbidity, 0.1f, 5.0f, "%.2f");
                }

                if (ImGui::CollapsingHeader("Aerial Perspective & Light Shafts", ImGuiTreeNodeFlags_DefaultOpen)) {
                    ImGui::DragFloat("Aerial Start Distance (km)", &sbc.AerialPerspectiveStartDistanceKm, 0.1f, 0.0f, 64.0f, "%.2f");
                    ImGui::DragFloat("Aerial Perspective Distance (km)", &sbc.AerialPerspectiveDistanceKm, 0.5f, 0.5f, 128.0f, "%.1f");
                    sbc.AerialPerspectiveStartDistanceKm = std::clamp(
                        sbc.AerialPerspectiveStartDistanceKm, 0.0f, std::max(0.0f, sbc.AerialPerspectiveDistanceKm - 0.1f));
                    ImGui::SliderFloat("Aerial Perspective Intensity", &sbc.AerialPerspectiveIntensity, 0.0f, 2.5f, "%.2f");
                }
            } else {
                ImGui::Checkbox("Hemisphere Ambient Lighting", &sbc.HemisphereAmbient);
                ImGui::ColorEdit3("Zenith Color", glm::value_ptr(sbc.ZenithColor));
                ImGui::ColorEdit3("Horizon Color", glm::value_ptr(sbc.HorizonColor));
                ImGui::ColorEdit3("Ground Color", glm::value_ptr(sbc.GroundColor));
                ImGui::SliderFloat("Turbidity (Haze)", &sbc.Turbidity, 0.2f, 4.0f, "%.2f");
                ImGui::SliderFloat("Sun Disk Size", &sbc.SunSize, 0.01f, 0.15f, "%.3f");
                ImGui::SliderFloat("Sun Glow (Corona)", &sbc.SunGlow, 0.02f, 0.80f, "%.2f");
                ImGui::Checkbox("Sync with Directional Sun Light", &sbc.SyncWithSun);
                if (!sbc.SyncWithSun) {
                    ImGui::SliderFloat("Custom Sun Azimuth", &sbc.CustomAzimuth, 0.0f, 360.0f, "%.1f deg");
                    ImGui::SliderFloat("Custom Sun Elevation", &sbc.CustomElevation, 1.0f, 89.0f, "%.1f deg");
                }
                if (ImGui::SmallButton("Clear Noon")) sbc.SetPresetNoon();
                ImGui::SameLine(); if (ImGui::SmallButton("Golden Sunset")) sbc.SetPresetSunset();
                ImGui::SameLine(); if (ImGui::SmallButton("Starry Night")) sbc.SetPresetNight();
                ImGui::SameLine(); if (ImGui::SmallButton("Overcast")) sbc.SetPresetOvercast();
                ImGui::SameLine(); if (ImGui::SmallButton("Mars Sky")) sbc.SetPresetAlienMars();
            }
        }, true, nullptr, true);
    }

    void CreatePhysicalSkyAndSunRig(Scene& scene, Entity& outSelectedSky) {
        Entity rigRoot = scene.CreateEntity("Physical Sky & Sun Rig");

        Entity skyEnt = scene.CreateEntity("Physical Sky");
        skyEnt.SetParent(rigRoot);
        auto& sky = skyEnt.AddComponent<SkyboxComponent>();
        sky.Enabled = true;
        sky.EnvironmentLighting = true;
        sky.Type = SkyboxType::PhysicalAtmosphere;
        sky.SyncWithSun = true;
        auto& clouds = skyEnt.AddComponent<VolumetricCloudComponent>();
        clouds.Enabled = true;
        clouds.Coverage = 0.45f;

        Entity sunEnt = scene.CreateEntity("Directional Sun");
        sunEnt.SetParent(rigRoot);
        auto& sun = sunEnt.AddComponent<DirectionalLightComponent>();
        sun.AtmosphereSunLight = true;
        sun.AtmosphereSunIndex = 0;
        sun.DirectionMode = SunDirectionMode::TransformRotation;
        sun.Azimuth = 45.0f;
        sun.Elevation = 48.0f;
        sun.UseTemperature = true;
        sun.TemperatureK = 5800.0f;
        sun.Intensity = 1.0f;
        sun.SourceAngleDeg = 0.53f;
        sun.CastShadows = true;
        sunEnt.GetComponent<TransformComponent>().Rotation = sun.GetRotationFromAngles();
        sunEnt.RecomputeWorldTransform();

        Entity moonEnt = scene.CreateEntity("Directional Moon");
        moonEnt.SetParent(rigRoot);
        auto& moon = moonEnt.AddComponent<DirectionalLightComponent>();
        moon.AtmosphereSunLight = true;
        moon.AtmosphereSunIndex = 1;
        moon.DirectionMode = SunDirectionMode::TransformRotation;
        moon.Azimuth = 225.0f;
        moon.Elevation = -28.0f;
        moon.UseTemperature = false;
        moon.Color = glm::vec3(0.72f, 0.80f, 0.96f);
        moon.Intensity = 0.25f;
        moon.SourceAngleDeg = 1.6f;
        moon.CastShadows = false;
        moonEnt.GetComponent<TransformComponent>().Rotation = moon.GetRotationFromAngles();
        moonEnt.RecomputeWorldTransform();

        outSelectedSky = skyEnt;
    }

} // namespace Kite
