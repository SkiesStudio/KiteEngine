#pragma once
#include <Kite/SDK/CoreTypes.hpp>
#include <cstdint>
#include <type_traits>

namespace Kite::SDK {
enum class EnvironmentStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    InvalidScene = 2,
    InactiveScope = 3,
    WrongThread = 4,
    NotReady = 5
};

struct WindSamplePOD {
    float Velocity[3];
    float Direction[3];
    float Speed;
    std::uint32_t Reserved;
};

struct WeatherWindOverridePOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    float Direction[3];
    float BaseSpeed;
    float GustStrength;
    float GustFrequency;
    float TurbulenceStrength;
    float TurbulenceFrequency;
    std::uint8_t Enabled;
    std::uint8_t Reserved[3];
};

struct EnvironmentService {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SdkFingerprint;
    void* User;
    EnvironmentStatus (*SampleWind)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                    const float* worldPos3, std::uint32_t layerMask,
                                    WindSamplePOD* outSample);
    std::uint32_t (*BatchSampleWind)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                       const float* positionsXYZ, float* outVelocitiesXYZ,
                                       std::uint32_t count, std::uint32_t layerMask);
    EnvironmentStatus (*SetWeatherWindOverride)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                const WeatherWindOverridePOD* desc);
    EnvironmentStatus (*ClearWeatherWindOverride)(void* user, std::uint64_t owner, std::uint64_t sceneId);
};
static_assert(std::is_standard_layout_v<WindSamplePOD> && std::is_trivially_copyable_v<WindSamplePOD>);
static_assert(std::is_standard_layout_v<WeatherWindOverridePOD> && std::is_trivially_copyable_v<WeatherWindOverridePOD>);
static_assert(std::is_standard_layout_v<EnvironmentService> && std::is_trivially_copyable_v<EnvironmentService>);
} // namespace Kite::SDK
