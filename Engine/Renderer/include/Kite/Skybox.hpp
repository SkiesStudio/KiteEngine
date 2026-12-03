#pragma once
#include <Kite/Types.hpp>
#include <glm/glm.hpp>
#include <string>

namespace Kite {

    enum class SkyboxMode {
        ProceduralAtmospheric = 0,
        HDRCubemap = 1
    };

    struct SkyboxSpecification {
        SkyboxMode Mode = SkyboxMode::ProceduralAtmospheric;
        std::string HDRPath;
        float HDRIntensity = 1.0f;

        glm::vec3 ZenithColor{ 0.18f, 0.42f, 0.78f };    // Deep sky blue at zenith
        glm::vec3 HorizonColor{ 0.70f, 0.82f, 0.95f };   // Soft atmospheric haze at horizon
        glm::vec3 GroundColor{ 0.18f, 0.16f, 0.14f };    // Sub-horizon ground terrain
        glm::vec3 SunDirection{ 0.45f, 0.80f, 0.40f };   // Direction vector towards sun
        glm::vec3 SunColor{ 1.0f, 0.96f, 0.88f };        // Sun light radiance color
        float SunSize = 0.045f;                           // Angular disk radius of sun
        float SunGlow = 0.16f;                            // Forward Mie scattering halo falloff
        float Turbidity = 1.0f;                           // Atmospheric thickness / haze
        float Exposure = 1.0f;                            // Photometric exposure multiplier
        float EnvironmentRotation = 0.0f;                 // Authored HDRI rotation around world +Y (degrees)
        int ToneMappingMode = 0;                          // 0: ACES, 1: Reinhard, 2: Uncharted 2, 3: Linear
        float Gamma = 2.2f;                               // Display gamma exponent
    };

}
