#pragma once

#include <cstdint>
#include <type_traits>

#if defined(_WIN32)
#  if defined(KITE_WATER_RUNTIME_EXPORTS)
#    define KITE_WATER_C_API extern "C" __declspec(dllexport)
#  else
#    define KITE_WATER_C_API extern "C" __declspec(dllimport)
#  endif
#else
#  define KITE_WATER_C_API extern "C" __attribute__((visibility("default")))
#endif

namespace KiteWater {

inline constexpr std::uint32_t kWaterCompOcean = 0u;
inline constexpr std::uint32_t kWaterCompLake = 1u;
inline constexpr std::uint32_t kWaterCompVolume = 2u;
inline constexpr std::uint32_t kWaterCompBuoyancy = 3u;
inline constexpr std::uint32_t kWaterCompWakeEmitter = 4u;

inline constexpr std::uint32_t kWaterPresetCalmLake = 0u;
inline constexpr std::uint32_t kWaterPresetOpenOcean = 1u;
inline constexpr std::uint32_t kWaterPresetRapidRiver = 2u;
inline constexpr std::uint32_t kWaterPresetSwamp = 3u;

struct WaterOpticsPOD {
    float AbsorptionRGB[3];
    float ScatterRGB[3];
    float Turbidity;
    float SubsurfaceStrength;
    float IndexOfRefraction;
    float RefractionDistortion;
    float NormalStrength;
    float Roughness;
    float FoamDepthFadeMeters;
    float FoamCrestThreshold;
    float CausticsIntensity;
    float ShorelineWetnessHeight;
};
static_assert(std::is_standard_layout_v<WaterOpticsPOD> && std::is_trivially_copyable_v<WaterOpticsPOD>);

struct WaterOceanParamsPOD {
    double SeaLevelY;
    float SwellAmplitude;
    float SwellWavelength;
    float SwellSteepness;
    float Choppiness;
    float WindCoupling;
    float WindDirectionDeg;
    std::uint32_t WaveOctaves;
    float ClipmapRadiusMeters;
    float ClipmapBaseCellMeters;
    std::uint32_t ClipmapRingCount;
    std::uint8_t Visible;
    std::uint8_t InfiniteHorizon;
    std::uint8_t EnableFFT;
    std::uint8_t EnableReflections;
    std::uint8_t EnableCaustics;
    std::uint8_t Reserved[3];
    WaterOpticsPOD Optics;
    char MaterialPath[256];
};
static_assert(std::is_standard_layout_v<WaterOceanParamsPOD> && std::is_trivially_copyable_v<WaterOceanParamsPOD>);

struct WaterLakeParamsPOD {
    double ElevationY;
    float DepthMeters;
    float WaveAmplitude;
    float WaveWavelength;
    float WaveSteepness;
    float ShorelineWidth;
    float BasinCarveDepth;
    float BasinCarveBlendWidth;
    std::uint8_t CarveTerrainBasin;
    std::uint8_t ExportNavWater;
    std::uint8_t EnableReflections;
    std::uint8_t EnableCaustics;
    std::uint8_t Visible;
    std::uint8_t Reserved[3];
    WaterOpticsPOD Optics;
    char MaterialPath[256];
};
static_assert(std::is_standard_layout_v<WaterLakeParamsPOD> && std::is_trivially_copyable_v<WaterLakeParamsPOD>);

struct WaterVolumeParamsPOD {
    float HalfExtents[3];
    float FlowVelocity[3];
    float FluidDensity;
    float LinearDrag;
    float AngularDrag;
    float TurbidityOverride;
    std::uint32_t Priority;
    std::uint8_t AffectsBuoyancy;
    std::uint8_t AffectsCameraUnderwater;
    std::uint8_t EnableCurrentForce;
    std::uint8_t Active;
    char UnderwaterReverbPreset[128];
};
static_assert(std::is_standard_layout_v<WaterVolumeParamsPOD> && std::is_trivially_copyable_v<WaterVolumeParamsPOD>);

struct WaterBuoyancyParamsPOD {
    std::uint64_t TargetWaterEntityUUID;
    float FluidDensity;
    float BuoyancyMultiplier;
    float LinearDragCoefficient;
    float AngularDragCoefficient;
    float KeelAlignmentStrength;
    float MaxSubmersionForce;
    float SplashSpeedThreshold;
    std::uint8_t EmitWakes;
    std::uint8_t EnableCurrentDrag;
    std::uint8_t WasSubmerged;
    std::uint8_t Reserved;
    float LastSubmergedFraction;
    std::uint32_t LastSubmergedPontoonCount;
    double LastWaterHeight;
};
static_assert(std::is_standard_layout_v<WaterBuoyancyParamsPOD> && std::is_trivially_copyable_v<WaterBuoyancyParamsPOD>);

struct WaterWakeParamsPOD {
    std::uint64_t TargetWaterEntityUUID;
    float LocalOffset[3];
    float RadiusMeters;
    float ImpulseStrength;
    float KelvinWakeFactor;
    float TurbidityDeposit;
    float MinSpeedMetersPerSec;
    float EmissionIntervalSeconds;
    std::uint8_t EmitContinuously;
    std::uint8_t EmitOnWaterEntry;
    std::uint8_t WasSubmerged;
    std::uint8_t Reserved;
};
static_assert(std::is_standard_layout_v<WaterWakeParamsPOD> && std::is_trivially_copyable_v<WaterWakeParamsPOD>);

} // namespace KiteWater

KITE_WATER_C_API void kite_water_notify_modified(std::uint32_t kind, void* comp) noexcept;
KITE_WATER_C_API std::uint32_t kite_water_serialize_snapshot(std::uint32_t kind, const void* comp, char* outBuf, std::uint32_t cap) noexcept;
KITE_WATER_C_API bool kite_water_apply_snapshot(std::uint32_t kind, void* comp, const char* data, std::uint32_t len) noexcept;
KITE_WATER_C_API bool kite_water_apply_preset(std::uint32_t kind, void* comp, std::uint32_t presetIdx) noexcept;

KITE_WATER_C_API bool kite_water_ocean_get(const void* comp, KiteWater::WaterOceanParamsPOD* outParams) noexcept;
KITE_WATER_C_API bool kite_water_ocean_set(void* comp, const KiteWater::WaterOceanParamsPOD* params) noexcept;

KITE_WATER_C_API bool kite_water_lake_get(const void* comp, KiteWater::WaterLakeParamsPOD* outParams) noexcept;
KITE_WATER_C_API bool kite_water_lake_set(void* comp, const KiteWater::WaterLakeParamsPOD* params) noexcept;
KITE_WATER_C_API std::uint32_t kite_water_lake_get_point_count(const void* comp) noexcept;
KITE_WATER_C_API bool kite_water_lake_get_point(const void* comp, std::uint32_t idx, float* outXZ2, float* outShoreWidth) noexcept;
KITE_WATER_C_API bool kite_water_lake_set_point(void* comp, std::uint32_t idx, const float* xz2, float shoreWidth) noexcept;
KITE_WATER_C_API bool kite_water_lake_add_point(void* comp, float localX, float localZ, float shoreWidth) noexcept;
KITE_WATER_C_API bool kite_water_lake_remove_point(void* comp, std::uint32_t idx) noexcept;

KITE_WATER_C_API bool kite_water_volume_get(const void* comp, KiteWater::WaterVolumeParamsPOD* outParams) noexcept;
KITE_WATER_C_API bool kite_water_volume_set(void* comp, const KiteWater::WaterVolumeParamsPOD* params) noexcept;

KITE_WATER_C_API bool kite_water_buoyancy_get(const void* comp, KiteWater::WaterBuoyancyParamsPOD* outParams) noexcept;
KITE_WATER_C_API bool kite_water_buoyancy_set(void* comp, const KiteWater::WaterBuoyancyParamsPOD* params) noexcept;
KITE_WATER_C_API std::uint32_t kite_water_buoyancy_get_pontoon_count(const void* comp) noexcept;
KITE_WATER_C_API bool kite_water_buoyancy_get_pontoon(const void* comp, std::uint32_t idx, float* outOffset3, float* outRadius, float* outBuoyScale, float* outDragScale) noexcept;
KITE_WATER_C_API bool kite_water_buoyancy_set_pontoon(void* comp, std::uint32_t idx, const float* offset3, float radius, float buoyScale, float dragScale) noexcept;
KITE_WATER_C_API bool kite_water_buoyancy_add_pontoon(void* comp, const float* offset3, float radius) noexcept;
KITE_WATER_C_API bool kite_water_buoyancy_remove_pontoon(void* comp, std::uint32_t idx) noexcept;

KITE_WATER_C_API bool kite_water_wake_get(const void* comp, KiteWater::WaterWakeParamsPOD* outParams) noexcept;
KITE_WATER_C_API bool kite_water_wake_set(void* comp, const KiteWater::WaterWakeParamsPOD* params) noexcept;
KITE_WATER_C_API bool kite_water_emit_wake_pulse(std::uint64_t sceneId, double worldX, double worldY, double worldZ, float radiusMeters, float strength) noexcept;
