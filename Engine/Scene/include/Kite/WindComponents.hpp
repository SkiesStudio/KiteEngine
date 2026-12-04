#pragma once
#include <glm/glm.hpp>
#include <cstdint>

namespace Kite {

    /// Scene-wide deterministic wind baseline (Tier-1 PureReflected).
    struct GlobalWindComponent {
        glm::vec3 Direction{1.0f, 0.0f, 0.0f};
        float BaseSpeed = 2.0f;
        float TurbulenceStrength = 0.5f;
        float TurbulenceFrequency = 0.75f;
        float GustStrength = 1.5f;
        float GustFrequency = 0.25f;
        bool Enabled = true;
    };

    enum class WindZoneShape : uint32_t {
        Directional = 0,
        Spherical = 1,
        Box = 2
    };

    enum class WindZoneMode : uint32_t {
        Additive = 0,
        Override = 1,
        Vortex = 2
    };

    enum class WindFalloff : uint32_t {
        None = 0,
        Linear = 1,
        InverseSquare = 2
    };

    /// Localized spatial wind zone (Tier-1 PureReflected with uint32_t enum storage).
    struct WindZoneComponent {
        uint32_t Shape = static_cast<uint32_t>(WindZoneShape::Spherical);
        uint32_t Mode = static_cast<uint32_t>(WindZoneMode::Additive);
        uint32_t Falloff = static_cast<uint32_t>(WindFalloff::Linear);
        glm::vec3 Direction{1.0f, 0.0f, 0.0f};
        float Strength = 5.0f;
        float Radius = 10.0f;
        glm::vec3 HalfExtents{5.0f};
        float Turbulence = 0.3f;
        float GustFrequency = 0.4f;
        float GustAmplitude = 0.5f;
        int32_t Priority = 0;
        uint32_t AffectLayerMask = 0xFFFFFFFFu;
        bool Enabled = true;
    };

} // namespace Kite
