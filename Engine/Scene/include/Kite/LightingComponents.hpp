#pragma once

#include <Kite/LocalShadowSettings.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace Kite {

    enum class SunDirectionMode : int32_t {
        AzimuthElevation = 0,
        TransformRotation = 1
    };

    struct DirectionalLightComponent {
        glm::vec3 Color{ 1.0f, 0.98f, 0.92f }; // Sunlight warm tint
        // Dimensionless multiplier: 1.0 maps to the 100,000 lx sun reference.
        float Intensity = 1.0f;
        float AmbientIntensity = 0.28f;
        bool UseTemperature = false;
        float TemperatureK = 6500.0f;         // Correlated color temperature [1500..15000 K]
        float SourceAngleDeg = 0.53f;         // Full solar angular diameter (degrees; 0.53 deg = Earth sun)
        bool AtmosphereSunLight = true;       // Couple illuminance & tint with PhysicalAtmosphere TransmittanceLUT
        int AtmosphereSunIndex = 0;           // 0: Primary Sun, 1: Secondary / Moon
        SunDirectionMode DirectionMode = SunDirectionMode::AzimuthElevation;
        float Azimuth = 45.0f;    // Compass angle (0..360 deg)
        float Elevation = 50.0f;  // Sun altitude angle (-90..90 deg)
        bool CastShadows = true;

        // Cascaded Soft Shadows & Shadow Map Precision (4 Cascades, PCF 5x5, Slope Bias)
        float ShadowOrthoSize = 25.0f;       // Half-extent of shadow coverage (legacy fallback)
        float ShadowBias = 0.0012f;          // Base depth bias against shadow acne (default 0.0012)
        float ShadowSlopeBias = 0.0020f;     // Slope-scaled depth bias multiplier
        float ShadowNormalBias = 0.0150f;    // Normal offset bias factor against shadow acne
        float ShadowFilterRadius = 2.0f;     // 5x5 PCF kernel penumbra spread multiplier (default 2.0)
        int ShadowQuality = 1;               // 0: 1024 Medium, 1: 2048 High (Default), 2: 4096 Ultra
        float CascadeSplitLambda = 0.85f;    // PSSM logarithmic-linear split factor (0.0: linear, 1.0: logarithmic)
        float MaxShadowDistance = 150.0f;    // Maximum shadow distance in meters

        // Post-Processing & Photometric Tone Mapping (Phase 11: Sub-step 3.2)
        float Exposure = 1.0f;
        int ToneMappingMode = 0;  // 0: ACES Filmic, 1: Reinhard, 2: Uncharted 2, 3: Linear Bypass
        float Gamma = 2.2f;
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        std::string CookieTexturePath;
        float CookieScale = 20.0f;

        DirectionalLightComponent() = default;
        DirectionalLightComponent(const glm::vec3& color, float intensity = 1.0f, float ambient = 0.28f, float azimuth = 45.0f, float elevation = 50.0f, bool castShadows = true,
                                  float exposure = 1.0f, int toneMapping = 0, float gamma = 2.2f)
            : Color(color), Intensity(intensity), AmbientIntensity(ambient), Azimuth(azimuth), Elevation(elevation), CastShadows(castShadows),
              Exposure(exposure), ToneMappingMode(toneMapping), Gamma(gamma) {}

        float GetSolarAngularRadiusRad() const {
            return glm::radians(std::clamp(SourceAngleDeg, 0.0f, 15.0f) * 0.5f);
        }

        static glm::vec3 DirectionFromAzimuthElevation(float azDeg, float elDeg) {
            const float radAz = glm::radians(azDeg);
            const float radEl = glm::radians(std::clamp(elDeg, -90.0f, 90.0f));
            return glm::normalize(glm::vec3(
                std::cos(radEl) * std::sin(radAz),
                std::sin(radEl),
                std::cos(radEl) * std::cos(radAz)
            ));
        }

        // Zero-roll world/local rotation whose +Z axis points toward the light source.
        static glm::quat RotationFromAzimuthElevation(float azDeg, float elDeg) {
            const float radAz = glm::radians(azDeg);
            const float radEl = glm::radians(std::clamp(elDeg, -90.0f, 90.0f));
            return glm::normalize(
                glm::angleAxis(radAz, glm::vec3(0.0f, 1.0f, 0.0f)) *
                glm::angleAxis(-radEl, glm::vec3(1.0f, 0.0f, 0.0f))
            );
        }

        static void DirectionToAzimuthElevation(const glm::vec3& dirTowardLight,
                                                float& inOutAzDeg,
                                                float& outElDeg) {
            const float len = glm::length(dirTowardLight);
            const glm::vec3 d = (len > 1e-6f) ? (dirTowardLight / len) : glm::vec3(0.0f, 1.0f, 0.0f);
            outElDeg = glm::degrees(std::asin(std::clamp(d.y, -1.0f, 1.0f)));
            const float horiz = std::hypot(d.x, d.z);
            if (horiz > 1e-4f) {
                float az = glm::degrees(std::atan2(d.x, d.z));
                if (az < 0.0f) {
                    az += 360.0f;
                }
                inOutAzDeg = az;
            }
        }

        glm::quat GetRotationFromAngles() const {
            return RotationFromAzimuthElevation(Azimuth, Elevation);
        }

        // Calculate unit vector pointing toward the sun light source
        glm::vec3 GetDirection() const {
            return DirectionFromAzimuthElevation(Azimuth, Elevation);
        }
    };

    struct PointLightComponent {
        LocalShadowSettings Shadows;
        glm::vec3 Color{ 1.0f, 1.0f, 1.0f };
        // Dimensionless multiplier of the local scene-linear calibration.
        float Intensity = 1.0f;
        float Radius = 10.0f;
        float Falloff = 1.0f;
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        std::string IESProfilePath;

        PointLightComponent() = default;
        PointLightComponent(const glm::vec3& color, float intensity = 1.0f, float radius = 10.0f, float falloff = 1.0f)
            : Color(color), Intensity(intensity), Radius(radius), Falloff(falloff) {}
    };

    struct SpotLightComponent {
        LocalShadowSettings Shadows;
        glm::vec3 Color{ 1.0f, 0.98f, 0.92f };
        // Dimensionless multiplier of the local scene-linear calibration.
        float Intensity = 8.0f;
        float Range = 35.0f;
        float InnerConeAngle = 18.0f; // degrees
        float OuterConeAngle = 32.0f; // degrees
        bool Enabled = true;
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        std::string IESProfilePath;
        std::string CookieTexturePath;

        SpotLightComponent() = default;
        SpotLightComponent(const glm::vec3& color, float intensity = 8.0f, float range = 35.0f,
                           float innerAngle = 18.0f, float outerAngle = 32.0f, bool enabled = true)
            : Color(color), Intensity(intensity), Range(range),
              InnerConeAngle(innerAngle), OuterConeAngle(outerAngle), Enabled(enabled) {}
    };

    enum class ProbeShape {
        Box = 0,
        Sphere = 1
    };

    struct ReflectionProbeComponent {
        bool Enabled = true;
        ProbeShape Shape = ProbeShape::Box;
        glm::vec3 BoxExtents{ 10.0f, 10.0f, 10.0f };
        float Radius = 10.0f;
        glm::vec3 BoxOffset{ 0.0f, 0.0f, 0.0f };
        float Intensity = 1.0f;
        std::string CubemapPath;
        bool ParallaxCorrected = true;
        bool DynamicCapture = false;
        uint32_t CaptureResolution = 128;
        bool CaptureShadows = true;
        float CaptureNearPlane = 0.1f;
        float CaptureFarPlane = 100.0f;
        ReflectionProbeCaptureMode CaptureMode = ReflectionProbeCaptureMode::Automatic;
        ReflectionProbeStorageMode StorageMode = ReflectionProbeStorageMode::Auto;
        float BlendDistance = 0.0f;

        ReflectionProbeComponent() = default;
        ReflectionProbeComponent(const glm::vec3& extents, float intensity = 1.0f, bool parallax = true)
            : BoxExtents(extents), Intensity(intensity), ParallaxCorrected(parallax) {}
    };

    struct PlanarReflectionComponent {
        bool Enabled = true;
        glm::vec2 HalfExtents{ 5.0f, 5.0f };
        float ResolutionScale = 0.5f;
        float ClipPlaneOffset = 0.0f;
        float EdgeFadeDistance = 0.15f;
        float MaxRoughness = 0.45f;
        float Intensity = 1.0f;
        float CaptureNearPlane = 0.1f;
        float CaptureFarPlane = 1000.0f;
        bool CaptureShadows = true;
        bool CaptureSkybox = true;
        bool ClipToExtents = true;
        PlanarReflectionCaptureMode CaptureMode = PlanarReflectionCaptureMode::Automatic;
    };

    struct RectLightComponent {
        bool Enabled = true;
        AreaLightShape Shape = AreaLightShape::Rectangle;
        AreaLightShadowPolicy ShadowPolicy = AreaLightShadowPolicy::UnshadowedAnalyticLTC;
        LocalShadowSettings Shadows{ false, 0.001f, 0.004f, 0.015f, 1.5f, 0.05f };
        glm::vec3 Color{ 1.0f, 1.0f, 1.0f };
        float Intensity = 10.0f;
        float Width = 2.0f;
        float Height = 1.0f;
        float Range = 20.0f;
        bool TwoSided = false;
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        std::string CookieTexturePath;

        RectLightComponent() = default;
        RectLightComponent(const glm::vec3& color, float intensity = 10.0f, float width = 2.0f, float height = 1.0f, float range = 20.0f, AreaLightShape shape = AreaLightShape::Rectangle)
            : Shape(shape), Color(color), Intensity(intensity), Width(width), Height(height), Range(range) {}
    };

    struct VolumetricFogComponent {
        bool Enabled = true;
        float Density = 0.02f;
        float HeightFalloff = 0.1f;
        float ScatteringAsymmetry = 0.7f; // Henyey-Greenstein g (-1 to 1)
        glm::vec3 Color{ 0.8f, 0.85f, 0.9f };
        float MaxDistance = 100.0f;
        float Intensity = 1.0f;

        VolumetricFogComponent() = default;
        VolumetricFogComponent(float density, const glm::vec3& color, float maxDist = 100.0f)
            : Density(density), Color(color), MaxDistance(maxDist) {}
    };

    struct DDGIProbeGridComponent {
        bool Enabled = true;
        glm::ivec3 GridDimensions{ 16, 8, 16 };
        glm::vec3 GridSpacing{ 2.0f, 2.0f, 2.0f };
        glm::vec3 GridOrigin{ 0.0f, 0.0f, 0.0f };
        float EnergyMultiplier = 1.0f;
        int RaysPerProbe = 128;
        float UpdateFraction = 0.25f;
        int MaxProbesPerFrame = 8;
        float Hysteresis = 0.90f;
        float ViewBias = 0.15f;
        float NormalBias = 0.08f;
        int CascadeCount = 3;
        float CascadeSpacingScale = 3.0f;
        bool FollowCamera = true;
        float CascadeBlendFraction = 0.15f;
        bool EnableProbeRelocation = true;
        bool EnableProbeClassification = true;
        float RelocationMinFrontfaceDist = 0.25f;
        float RelocationMaxOffsetFraction = 0.45f;
        bool UseCoarseLODCapture = true;
        DDGIBackendMode BackendMode = DDGIBackendMode::RasterCapture;

        DDGIProbeGridComponent() = default;
        DDGIProbeGridComponent(const glm::ivec3& dims, const glm::vec3& spacing)
            : GridDimensions(dims), GridSpacing(spacing) {}
    };

    enum class SkyboxType {
        ProceduralAtmospheric = 0,
        HDRCubemap = 1,
        PhysicalAtmosphere = 2
    };

    struct SkyboxComponent {

        bool Enabled = true;
        // A SkyLight/IBL-style contribution must be explicitly enabled. Enabled
        // controls background visibility; EnvironmentLighting controls authored
        // environment contribution to material lighting independently.
        bool EnvironmentLighting = false;
        SkyboxType Type = SkyboxType::PhysicalAtmosphere;
        // HDRPath is authored identity only; decoding/bake interpretation is a
        // renderer contract and must not rewrite this path or its authored data.
        std::string HDRPath;
        float Intensity = 1.0f;
        float Exposure = 1.0f;
        // Authored HDR environment rotation in degrees around world +Y. This
        // is independent from CustomAzimuth/CustomElevation, which control the
        // procedural sun only.
        float EnvironmentRotation = 0.0f;

        glm::vec3 ZenithColor{ 0.18f, 0.42f, 0.78f };    // Deep sky blue at zenith
        glm::vec3 HorizonColor{ 0.70f, 0.82f, 0.95f };   // Soft atmospheric haze at horizon
        glm::vec3 GroundColor{ 0.18f, 0.16f, 0.14f };    // Warm terrain ground floor
        float SunSize = 0.045f;                           // Angular disk radius
        float SunGlow = 0.16f;                            // Forward Mie scattering halo
        float Turbidity = 1.0f;                           // Atmospheric thickness / haze
        bool SyncWithSun = true;                          // Dynamically bind to primary directional sun
        float CustomAzimuth = 45.0f;                      // Custom sun heading if not synced
        float CustomElevation = 50.0f;                    // Custom sun altitude if not synced
        bool HemisphereAmbient = true;                    // Enable atmospheric hemisphere ambient irradiance

        // Hillaire 2020 Physical Sky Atmosphere parameters (Earth defaults, units in km where noted)
        float PhysicalSunAngularRadius = 0.00462512f; // Physical solar angular radius (rad, ~0.53 deg diameter)
        float PlanetRadiusKm = 6360.0f;
        float AtmosphereHeightKm = 100.0f;
        glm::vec3 RayleighScattering{ 0.005802f, 0.013558f, 0.033100f };
        float RayleighScaleHeightKm = 8.0f;
        float MieScattering = 0.003996f;
        float MieExtinction = 0.004440f;
        glm::vec3 MieScatteringCoeff{ 0.003996f, 0.003996f, 0.003996f };
        glm::vec3 MieAbsorptionCoeff{ 0.000444f, 0.000444f, 0.000444f };
        float MieScaleHeightKm = 1.2f;
        float MieAnisotropy = 0.8f;
        glm::vec3 OzoneAbsorption{ 0.000650f, 0.001881f, 0.000085f };
        float OzoneCenterKm = 25.0f;
        float OzoneWidthKm = 15.0f;
        glm::vec3 GroundAlbedo{ 0.3f, 0.3f, 0.3f };
        glm::vec3 LowerHemisphereColor{ 0.025f, 0.028f, 0.035f };
        bool LowerHemisphereIsSolidColor = false;
        float AerialPerspectiveDistanceKm = 32.0f;
        float AerialPerspectiveStartDistanceKm = 0.0f;
        float AerialPerspectiveIntensity = 1.0f;
        float AtmosphericWeatherTurbidity = 1.0f;

        SkyboxComponent() = default;

        void SetHDR(const std::string& path) {
            HDRPath = path;
            Type = SkyboxType::HDRCubemap;
        }

        void SetProcedural() {
            Type = SkyboxType::ProceduralAtmospheric;
        }

        void SetPhysicalAtmosphere() {
            Type = SkyboxType::PhysicalAtmosphere;
        }

        void SetPresetNoon() {
            ZenithColor = glm::vec3(0.18f, 0.42f, 0.78f);
            HorizonColor = glm::vec3(0.70f, 0.82f, 0.95f);
            GroundColor = glm::vec3(0.18f, 0.16f, 0.14f);
            SunSize = 0.045f;
            SunGlow = 0.16f;
            Turbidity = 1.0f;
        }

        void SetPresetSunset() {
            ZenithColor = glm::vec3(0.12f, 0.18f, 0.42f);
            HorizonColor = glm::vec3(0.95f, 0.45f, 0.18f);
            GroundColor = glm::vec3(0.12f, 0.08f, 0.06f);
            SunSize = 0.060f;
            SunGlow = 0.35f;
            Turbidity = 1.5f;
        }

        void SetPresetNight() {
            ZenithColor = glm::vec3(0.012f, 0.020f, 0.055f);
            HorizonColor = glm::vec3(0.035f, 0.045f, 0.080f);
            GroundColor = glm::vec3(0.010f, 0.010f, 0.015f);
            SunSize = 0.030f;
            SunGlow = 0.08f;
            Turbidity = 0.8f;
        }

        void SetPresetOvercast() {
            ZenithColor = glm::vec3(0.60f, 0.65f, 0.70f);
            HorizonColor = glm::vec3(0.75f, 0.78f, 0.82f);
            GroundColor = glm::vec3(0.25f, 0.25f, 0.25f);
            SunSize = 0.050f;
            SunGlow = 0.50f;
            Turbidity = 2.2f;
        }

        void SetPresetAlienMars() {
            ZenithColor = glm::vec3(0.65f, 0.22f, 0.12f);
            HorizonColor = glm::vec3(0.85f, 0.45f, 0.25f);
            GroundColor = glm::vec3(0.35f, 0.10f, 0.05f);
            SunSize = 0.035f;
            SunGlow = 0.25f;
            Turbidity = 1.8f;
        }
    };

    struct VolumetricCloudComponent {
        bool Enabled = true;
        float BottomAltitudeKm = 1.5f;
        float TopAltitudeKm = 5.0f;
        float Coverage = 0.52f;
        float Density = 0.045f;
        float DetailErosion = 0.35f;
        float SilverLiningIntensity = 0.8f;
        float SilverLiningSpread = 0.6f;
        float MultiScatterContribution = 0.5f;
        float WindSpeedScale = 1.0f;
        float ShadowExtentMeters = 8000.0f;
        float ShadowIntensity = 0.85f;
        float TemporalBlendFactor = 0.88f;
        uint32_t MaxRaymarchSteps = 48u;
        glm::vec3 Albedo{ 1.0f, 1.0f, 1.0f };
    };

} // namespace Kite
