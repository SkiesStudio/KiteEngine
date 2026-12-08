#pragma once
#include <Kite/AtmosphereMath.hpp>
#include <Kite/RenderWorld.hpp>
#include <algorithm>
#include <cmath>
namespace Kite {
    // Ordinary views have no implicit lighting. Private previews author their
    // own lights in their private world rather than changing this policy.
    struct SceneLighting {
        glm::vec3 SunDirection{0.45f,1.0f,0.65f}, SunColor{1.0f};
        float SunIntensity=0, AmbientIntensity=0;
        glm::vec3 AmbientColor{0.22f,0.25f,0.32f};
        bool Environment=false, EnvironmentLighting=false;
        bool HasAtmosphereSkySun=false;
        glm::vec3 AtmosphereSkySunDirection{0.45f,1.0f,0.65f}, AtmosphereSkySunColor{1.0f};
        float AtmosphereSkySunIntensity=0.0f;
        bool HasAtmosphereMoon=false;
        glm::vec3 AtmosphereMoonDirection{-0.45f,-0.5f,-0.65f}, AtmosphereMoonColor{0.78f,0.85f,1.0f};
        float AtmosphereMoonIntensity=0.0f;
        float AtmosphereMoonAngularRadius=0.00454f;
    };
    inline SceneLighting ResolveSceneLighting(const RenderWorld& world) {
        SceneLighting result;
        if(world.DirectionalLight) {
            result.SunDirection=world.DirectionalLight->Direction;
            result.SunColor=ResolveEffectiveDirectionalColor(*world.DirectionalLight);
            result.SunIntensity=std::max(0.0f,world.DirectionalLight->Intensity);
            result.AmbientIntensity=std::max(0.0f,world.DirectionalLight->AmbientIntensity);
        }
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
        if (!skySun && world.DirectionalLight) {
            skySun = &*world.DirectionalLight;
        }
        if (skySun) {
            result.HasAtmosphereSkySun = true;
            result.AtmosphereSkySunDirection = skySun->Direction;
            result.AtmosphereSkySunColor = ResolveEffectiveDirectionalColor(*skySun);
            result.AtmosphereSkySunIntensity = std::max(0.0f, skySun->Intensity);
        }
        const RenderDirectionalLight* skyMoon = nullptr;
        if (world.DirectionalLight && world.DirectionalLight->AtmosphereSunLight &&
            world.DirectionalLight->AtmosphereSunIndex == 1) {
            skyMoon = &*world.DirectionalLight;
        } else {
            for (const auto& extra : world.AdditionalDirectionalLights) {
                if (extra.AtmosphereSunLight && extra.AtmosphereSunIndex == 1) {
                    skyMoon = &extra;
                    break;
                }
            }
        }
        if (skyMoon) {
            const float moonLenSq = glm::dot(skyMoon->Direction, skyMoon->Direction);
            result.HasAtmosphereMoon = true;
            result.AtmosphereMoonDirection = (moonLenSq > 1e-8f)
                ? (skyMoon->Direction / std::sqrt(moonLenSq))
                : glm::vec3(-0.45f, 0.5f, -0.65f);
            result.AtmosphereMoonColor = ResolveEffectiveDirectionalColor(*skyMoon);
            result.AtmosphereMoonIntensity = std::max(0.0f, skyMoon->Intensity);
            result.AtmosphereMoonAngularRadius = std::clamp(skyMoon->SolarAngularRadius, 0.001f, 0.25f);
        }
        result.Environment=world.Skybox.Authored&&world.Skybox.Enabled;
        result.EnvironmentLighting=result.Environment&&world.Skybox.EnvironmentLighting;
        if(result.Environment) {
            if(result.EnvironmentLighting) {
                result.AmbientIntensity=std::isfinite(world.Skybox.Intensity)?std::max(0.0f,world.Skybox.Intensity):0;
                if(world.Skybox.Type==1) {
                    const double exposure=std::isfinite(world.Skybox.Exposure)?std::max(0.0f,world.Skybox.Exposure):0;
                    const double intensity=result.AmbientIntensity*exposure;
                    result.AmbientIntensity=intensity<=1e12?static_cast<float>(intensity):0;
                }
                if(world.Skybox.Type==2) {
                    const glm::vec3 rawDir = result.HasAtmosphereSkySun
                        ? result.AtmosphereSkySunDirection
                        : (glm::dot(result.SunDirection, result.SunDirection) > 1e-6f
                            ? result.SunDirection
                            : glm::vec3(world.Skybox.SunDirection));
                    const glm::vec3 sd = glm::dot(rawDir, rawDir) > 1e-6f
                        ? glm::normalize(rawDir)
                        : glm::vec3(0.0f, 1.0f, 0.0f);
                    const float elev = sd.y;
                    const float dayT = std::clamp(elev * 3.0f + 0.5f, 0.0f, 1.0f);
                    const float horizonT = std::clamp(1.0f - std::abs(elev) * 4.0f, 0.0f, 1.0f);
                    const glm::vec3 dayTint(0.28f, 0.42f, 0.65f);
                    const glm::vec3 twilightTint(0.45f, 0.28f, 0.22f);
                    const glm::vec3 nightTint(0.02f, 0.03f, 0.06f);
                    result.AmbientColor = glm::mix(nightTint, glm::mix(dayTint, twilightTint, horizonT * 0.5f), dayT);
                } else {
                    result.AmbientColor=(glm::vec3(world.Skybox.ZenithColor)+glm::vec3(world.Skybox.HorizonColor)+glm::vec3(world.Skybox.GroundColor))/3.0f;
                }
            }
        }
        // Match the native lux-to-radiance convention for artist and physical inputs.
        result.SunIntensity=(result.SunIntensity>100.0f?result.SunIntensity:result.SunIntensity*100000.0f)*0.000035f;
        return result;
    }
}
