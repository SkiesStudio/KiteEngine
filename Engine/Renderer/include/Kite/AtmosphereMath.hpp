#pragma once

#include <Kite/RenderWorld.hpp>
#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>

namespace Kite {

    inline glm::vec3 KelvinToLinearRGB(float temperatureK) noexcept {
        const float k = std::isfinite(temperatureK) ? std::clamp(temperatureK, 1500.0f, 15000.0f) : 6500.0f;
        const float t = k * 0.01f;
        float rSrgb = 1.0f;
        float gSrgb = 1.0f;
        float bSrgb = 1.0f;
        if (t <= 66.0f) {
            rSrgb = 1.0f;
            gSrgb = std::clamp((99.4708025861f * std::log((std::max)(t, 1.0f)) - 161.1195681661f) / 255.0f, 0.0f, 1.0f);
            if (t <= 19.0f) {
                bSrgb = 0.0f;
            } else {
                bSrgb = std::clamp((138.5177312231f * std::log((std::max)(t - 10.0f, 1.0f)) - 305.0447927307f) / 255.0f, 0.0f, 1.0f);
            }
        } else {
            rSrgb = std::clamp((329.698727446f * std::pow(t - 60.0f, -0.1332047592f)) / 255.0f, 0.0f, 1.0f);
            gSrgb = std::clamp((288.1221695283f * std::pow(t - 60.0f, -0.0755148492f)) / 255.0f, 0.0f, 1.0f);
            bSrgb = 1.0f;
        }
        auto srgbToLinear = [](float c) noexcept {
            return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
        };
        glm::vec3 lin(srgbToLinear(rSrgb), srgbToLinear(gSrgb), srgbToLinear(bSrgb));
        const float luma = glm::dot(lin, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        if (std::isfinite(luma) && luma > 1e-5f) {
            lin /= luma;
        }
        return glm::max(lin, glm::vec3(0.0f));
    }

    inline glm::vec3 ResolveEffectiveDirectionalColor(const RenderDirectionalLight& light) noexcept {
        glm::vec3 c(
            (std::isfinite(light.Color.r) && light.Color.r > 0.0f) ? light.Color.r : 0.0f,
            (std::isfinite(light.Color.g) && light.Color.g > 0.0f) ? light.Color.g : 0.0f,
            (std::isfinite(light.Color.b) && light.Color.b > 0.0f) ? light.Color.b : 0.0f);
        if (light.UseTemperature) {
            c *= KelvinToLinearRGB(light.TemperatureK);
        }
        return c;
    }

    inline float ComputeAtmosphereHorizonFade(const RenderSkyboxData& sky,
                                              const glm::vec3& sunDirToLight,
                                              float cameraAltitudeMeters = 50.0f) noexcept {
        const float groundR = (std::max)(sky.PlanetRadiusKm, 100.0f);
        const float atmoHeight = (std::max)(sky.AtmosphereHeightKm, 5.0f);
        const float camAltKm = std::clamp(
            (std::max)(cameraAltitudeMeters, 0.0f) * 0.001f + 0.05f,
            0.002f,
            (std::max)(1.0f, atmoHeight - 0.5f));
        const float r = groundR + camAltKm;
        const float cosHorizon = std::clamp(groundR / (std::max)(r, groundR), 0.0f, 1.0f);
        const float horizonMu = -std::sqrt((std::max)(0.0f, 1.0f - cosHorizon * cosHorizon));

        const float lenSq = glm::dot(sunDirToLight, sunDirToLight);
        const float mu = (std::isfinite(lenSq) && lenSq > 1e-12f)
            ? std::clamp(sunDirToLight.y / std::sqrt(lenSq), -1.0f, 1.0f)
            : 1.0f;

        const float edge0 = horizonMu - 0.045f;
        const float edge1 = horizonMu + 0.025f;
        const float t = std::clamp((mu - edge0) / (std::max)(edge1 - edge0, 1e-5f), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    // Dual-linear Bruneton / Hillaire ozone tent profile peaking at ozoneCenterKm with half-width ozoneWidthKm.
    inline float SampleOzoneDensity(float altitudeKm, float ozoneCenterKm, float ozoneWidthKm) noexcept {
        const float h = (std::max)(altitudeKm, 0.0f);
        const float center = (std::max)(ozoneCenterKm, 1.0f);
        const float width = (std::max)(ozoneWidthKm, 0.5f);
        const float ramp = (h < center)
            ? (h - (center - width)) / width
            : ((center + width) - h) / width;
        return std::clamp(ramp, 0.0f, 1.0f);
    }

    // Resolves effective chromatic Mie scattering + extinction coefficients while preserving legacy scalar overrides.
    inline void ResolveEffectiveMieCoefficients(const RenderSkyboxData& sky,
                                                glm::vec3& outMieScatter,
                                                glm::vec3& outMieExtinction) noexcept {
        constexpr glm::vec3 kDefaultMieScatter{ 0.003996f, 0.003996f, 0.003996f };
        constexpr glm::vec3 kDefaultMieAbsorption{ 0.000444f, 0.000444f, 0.000444f };
        constexpr float kDefaultLegacyScatter = 0.003996f;
        constexpr float kDefaultLegacyExt = 0.004440f;

        const bool hasChromaticScatter =
            std::abs(sky.MieScatteringCoeff.x - kDefaultMieScatter.x) > 1e-6f ||
            std::abs(sky.MieScatteringCoeff.y - kDefaultMieScatter.y) > 1e-6f ||
            std::abs(sky.MieScatteringCoeff.z - kDefaultMieScatter.z) > 1e-6f;
        const bool hasChromaticAbs =
            std::abs(sky.MieAbsorptionCoeff.x - kDefaultMieAbsorption.x) > 1e-6f ||
            std::abs(sky.MieAbsorptionCoeff.y - kDefaultMieAbsorption.y) > 1e-6f ||
            std::abs(sky.MieAbsorptionCoeff.z - kDefaultMieAbsorption.z) > 1e-6f;
        const bool hasLegacyOverride =
            std::abs(sky.MieScattering - kDefaultLegacyScatter) > 1e-6f ||
            std::abs(sky.MieExtinction - kDefaultLegacyExt) > 1e-6f;

        if (hasChromaticScatter || hasChromaticAbs || !hasLegacyOverride) {
            outMieScatter = glm::max(sky.MieScatteringCoeff, glm::vec3(0.0f));
            const glm::vec3 mieAbs = glm::max(sky.MieAbsorptionCoeff, glm::vec3(0.0f));
            outMieExtinction = outMieScatter + mieAbs;
        } else {
            const float legacyScatter = (std::max)(sky.MieScattering, 0.0f);
            const float legacyExt = (std::max)(sky.MieExtinction, legacyScatter);
            outMieScatter = glm::vec3(legacyScatter);
            outMieExtinction = glm::vec3(legacyExt);
        }
    }

    // Analytical midpoint quadrature mirroring PhysicalAtmosphere.hlsl CSTransmittanceLUT.
    inline glm::vec3 ComputeAtmosphericSunTransmittance(const RenderSkyboxData& sky,
                                                       const glm::vec3& sunDirToLight,
                                                       float cameraAltitudeMeters = 50.0f) noexcept {
        const float horizonFade = ComputeAtmosphereHorizonFade(sky, sunDirToLight, cameraAltitudeMeters);
        if (horizonFade <= 0.0f) {
            return glm::vec3(0.0f);
        }

        const float groundR = (std::max)(sky.PlanetRadiusKm, 100.0f);
        const float atmoHeight = (std::max)(sky.AtmosphereHeightKm, 5.0f);
        const float topR = groundR + atmoHeight;
        const float camAltKm = std::clamp(
            (std::max)(cameraAltitudeMeters, 0.0f) * 0.001f + 0.05f,
            0.002f,
            (std::max)(1.0f, atmoHeight - 0.5f));
        const float r = groundR + camAltKm;

        const float lenSq = glm::dot(sunDirToLight, sunDirToLight);
        const float muRaw = (std::isfinite(lenSq) && lenSq > 1e-12f)
            ? std::clamp(sunDirToLight.y / std::sqrt(lenSq), -1.0f, 1.0f)
            : 1.0f;
        const float cosHorizon = std::clamp(groundR / (std::max)(r, groundR), 0.0f, 1.0f);
        const float horizonMu = -std::sqrt((std::max)(0.0f, 1.0f - cosHorizon * cosHorizon));
        // Clamp grazing optical-depth sample slightly above exact planet grazing to match LUT horizon twilight blend.
        const float mu = (std::max)(muRaw, horizonMu + 0.002f);

        const float sinZenith = std::sqrt((std::max)(0.0f, 1.0f - mu * mu));
        const float disc = r * r * (mu * mu - 1.0f) + topR * topR;
        const float pathLen = (std::max)(-r * mu + std::sqrt((std::max)(disc, 0.0f)), 0.0f);
        if (pathLen <= 1e-5f) {
            return glm::vec3(horizonFade);
        }

        const float turb = std::clamp(
            sky.AtmosphericWeatherTurbidity * (std::max)(sky.Turbidity, 0.1f),
            0.05f,
            10.0f);
        const glm::vec3 rayleighSigma = glm::max(sky.RayleighScattering, glm::vec3(0.0f));
        const float invHR = 1.0f / (std::max)(sky.RayleighScaleHeightKm, 0.05f);
        glm::vec3 mieScatterBase(0.0f);
        glm::vec3 mieExtBase(0.0f);
        ResolveEffectiveMieCoefficients(sky, mieScatterBase, mieExtBase);
        const float invHM = 1.0f / (std::max)(sky.MieScaleHeightKm, 0.05f);
        const glm::vec3 ozoneAbsBase = glm::max(sky.OzoneAbsorption, glm::vec3(0.0f));

        constexpr uint32_t kSteps = 40u;
        const float dt = pathLen / static_cast<float>(kSteps);
        glm::vec3 opticalDepth(0.0f);
        for (uint32_t i = 0u; i < kSteps; ++i) {
            const float s = (static_cast<float>(i) + 0.5f) * dt;
            const float px = sinZenith * s;
            const float py = r + mu * s;
            const float h = (std::max)(std::sqrt(px * px + py * py) - groundR, 0.0f);

            const float densityR = std::exp(-h * invHR);
            const float densityM = std::exp(-h * invHM) * turb;
            const float densityO = SampleOzoneDensity(h, sky.OzoneCenterKm, sky.OzoneWidthKm);

            const glm::vec3 ext =
                rayleighSigma * densityR +
                mieExtBase * densityM +
                ozoneAbsBase * densityO;
            opticalDepth += ext * dt;
        }

        return glm::exp(-opticalDepth) * horizonFade;
    }

} // namespace Kite
