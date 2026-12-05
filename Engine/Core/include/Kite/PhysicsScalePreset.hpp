#pragma once
#include <Kite/Types.hpp>

#include <string_view>

namespace Kite {

    enum class PhysicsWorldScalePreset : u8 {
        Standard = 0,
        Large = 1,
        OpenWorld = 2,
        Custom = 3
    };

    struct PhysicsScaleBudget {
        u32 MaxBodies = 10240;
        u32 MaxBodyPairs = 65536;
        u32 MaxContactConstraints = 20480;
        u32 TempAllocatorSizeMB = 32;
    };

    inline constexpr PhysicsScaleBudget GetPhysicsScaleBudget(PhysicsWorldScalePreset preset) noexcept {
        switch (preset) {
            case PhysicsWorldScalePreset::Standard:
                return PhysicsScaleBudget{ 10240u, 65536u, 20480u, 32u };
            case PhysicsWorldScalePreset::Large:
                return PhysicsScaleBudget{ 32768u, 131072u, 40960u, 64u };
            case PhysicsWorldScalePreset::OpenWorld:
                return PhysicsScaleBudget{ 65536u, 262144u, 65536u, 96u };
            case PhysicsWorldScalePreset::Custom:
            default:
                return PhysicsScaleBudget{ 10240u, 65536u, 20480u, 32u };
        }
    }

    inline constexpr const char* PhysicsScalePresetToString(PhysicsWorldScalePreset preset) noexcept {
        switch (preset) {
            case PhysicsWorldScalePreset::Standard:  return "Standard";
            case PhysicsWorldScalePreset::Large:     return "Large";
            case PhysicsWorldScalePreset::OpenWorld: return "OpenWorld";
            case PhysicsWorldScalePreset::Custom:    return "Custom";
            default:                                 return "Standard";
        }
    }

    inline PhysicsWorldScalePreset PhysicsScalePresetFromString(std::string_view text) noexcept {
        if (text == "Large")     return PhysicsWorldScalePreset::Large;
        if (text == "OpenWorld") return PhysicsWorldScalePreset::OpenWorld;
        if (text == "Custom")    return PhysicsWorldScalePreset::Custom;
        return PhysicsWorldScalePreset::Standard;
    }

} // namespace Kite
