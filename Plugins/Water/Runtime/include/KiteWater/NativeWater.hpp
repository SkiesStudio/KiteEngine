#pragma once

#include <Kite/PluginSDK.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace KiteWater {

enum class WaterBodyKind : std::uint32_t {
    Ocean = 0u,
    Lake = 1u,
    River = 2u,
    Volume = 3u
};

struct WaterOpticalSettings {
    std::array<float, 3> AbsorptionRGB{0.35f, 0.09f, 0.05f};
    std::array<float, 3> ScatterRGB{0.02f, 0.14f, 0.18f};
    float Turbidity = 0.18f;
    float SubsurfaceStrength = 0.65f;
    float IndexOfRefraction = 1.333f;
    float RefractionDistortion = 0.35f;
    float NormalStrength = 1.0f;
    float Roughness = 0.04f;
    float FoamDepthFadeMeters = 1.2f;
    float FoamCrestThreshold = 0.55f;
    float CausticsIntensity = 1.0f;
    float ShorelineWetnessHeight = 0.45f;

    bool Valid() const noexcept;
};

struct NativeOceanWater {
    double SeaLevelY = 0.0;
    float SwellAmplitude = 0.85f;
    float SwellWavelength = 42.0f;
    float SwellSteepness = 0.55f;
    float Choppiness = 0.65f;
    float WindCoupling = 1.0f;
    float WindDirectionDeg = 35.0f;
    std::uint32_t WaveOctaves = 6u;
    float ClipmapRadiusMeters = 32768.0f;
    float ClipmapBaseCellMeters = 0.15f;
    std::uint32_t ClipmapRingCount = 10u;
    bool Visible = true;
    bool InfiniteHorizon = true;
    bool EnableFFT = true;
    bool EnableReflections = true;
    bool EnableCaustics = true;
    std::string MaterialPath;
    WaterOpticalSettings Optics{};

    // Transient runtime fields (never serialized)
    std::uint64_t SceneId = 0ull;
    std::uint64_t EntityId = 0ull;
    bool Running = false;
    bool GeometryDirty = true;
    std::uint64_t ContentRevision = 1ull;
    std::uint64_t ClipmapProxyId = 0ull;
    std::uint64_t RendererWaterId = 0ull;
    std::uint64_t BuiltClipmapRevision = 0ull;
    double LastClipmapSnapOriginD[2]{0.0, 0.0};
    bool HasClipmapOrigin = false;

    bool Valid() const noexcept;
    bool Read(const std::string& text);
    std::string Write() const;
    void RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count) noexcept;
};

struct LakeBoundaryPoint {
    float LocalX = 0.0f;
    float LocalZ = 0.0f;
    float ShoreSlopeWidth = 2.0f;
};

struct NativeLakeWater {
    double ElevationY = 0.0;
    float DepthMeters = 12.0f;
    float WaveAmplitude = 0.20f;
    float WaveWavelength = 8.0f;
    float WaveSteepness = 0.35f;
    float ShorelineWidth = 1.5f;
    bool CarveTerrainBasin = true;
    float BasinCarveDepth = 10.0f;
    float BasinCarveBlendWidth = 6.0f;
    bool ExportNavWater = true;
    bool EnableReflections = true;
    bool EnableCaustics = true;
    bool Visible = true;
    std::string MaterialPath;
    std::string SurfaceTag = "Water";
    WaterOpticalSettings Optics{};
    std::vector<LakeBoundaryPoint> BoundaryPoints{
        {-25.0f, -25.0f, 2.0f},
        { 25.0f, -25.0f, 2.0f},
        { 25.0f,  25.0f, 2.0f},
        {-25.0f,  25.0f, 2.0f}
    };

    // Transient runtime fields (never serialized)
    std::uint64_t SceneId = 0ull;
    std::uint64_t EntityId = 0ull;
    bool Running = false;
    bool GeometryDirty = true;
    std::uint64_t ContentRevision = 1ull;
    std::uint64_t RenderProxyId = 0ull;
    std::uint64_t RendererWaterId = 0ull;
    std::uint64_t BakedBasinCarveRevision = 0ull;
    std::uint64_t BuiltMeshRevision = 0ull;
    double WorldElevationY = 0.0;
    std::array<double, 2> WorldCenterXZ{0.0, 0.0};

    bool Valid() const noexcept;
    bool Read(const std::string& text);
    std::string Write() const;
    void RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count) noexcept;
};

struct NativeWaterVolume {
    std::array<float, 3> HalfExtents{10.0f, 5.0f, 10.0f};
    std::array<float, 3> FlowVelocity{0.0f, 0.0f, 0.0f};
    float FluidDensity = 1000.0f;
    float LinearDrag = 1.1f;
    float AngularDrag = 0.8f;
    float TurbidityOverride = -1.0f;
    std::uint32_t Priority = 1u;
    std::string UnderwaterReverbPreset = "UnderwaterDefault";
    bool AffectsBuoyancy = true;
    bool AffectsCameraUnderwater = true;
    bool EnableCurrentForce = false;
    bool Active = true;

    // Transient runtime fields (never serialized)
    std::uint64_t SceneId = 0ull;
    std::uint64_t EntityId = 0ull;
    bool Running = false;
    std::uint64_t ContentRevision = 1ull;
    std::uint64_t RendererWaterId = 0ull;
    std::array<double, 3> WorldCenterD{0.0, 0.0, 0.0};
    std::array<float, 4> WorldRotation{1.0f, 0.0f, 0.0f, 0.0f};

    bool Valid() const noexcept;
    bool Read(const std::string& text);
    std::string Write() const;
    void RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count) noexcept;
};

struct BuoyancyPontoon {
    std::array<float, 3> LocalOffset{0.0f, 0.0f, 0.0f};
    float Radius = 0.45f;
    float BuoyancyScale = 1.0f;
    float DragScale = 1.0f;
};

struct NativeBuoyancyComponent {
    std::uint64_t TargetWaterEntityUUID = 0ull; // 0 = spatial query across River > Lake > Ocean
    float FluidDensity = 1000.0f;
    float BuoyancyMultiplier = 1.0f;
    float LinearDragCoefficient = 1.6f;
    float AngularDragCoefficient = 1.4f;
    float KeelAlignmentStrength = 0.8f;
    float MaxSubmersionForce = 250000.0f;
    float SplashSpeedThreshold = 2.0f;
    bool EmitWakes = true;
    bool EnableCurrentDrag = true;
    std::vector<BuoyancyPontoon> Pontoons{
        {{-1.0f, -0.25f,  1.6f}, 0.45f, 1.0f, 1.0f},
        {{ 1.0f, -0.25f,  1.6f}, 0.45f, 1.0f, 1.0f},
        {{-1.0f, -0.25f, -1.6f}, 0.45f, 1.0f, 1.0f},
        {{ 1.0f, -0.25f, -1.6f}, 0.45f, 1.0f, 1.0f}
    };

    // Transient runtime fields (never serialized)
    std::uint64_t SceneId = 0ull;
    std::uint64_t EntityId = 0ull;
    bool Running = false;
    std::uint64_t ContentRevision = 1ull;
    std::uint64_t RendererWaterId = 0ull;
    float LastSubmergedFraction = 0.0f;
    std::uint32_t LastSubmergedPontoonCount = 0u;
    double LastWaterHeight = 0.0;
    bool WasSubmerged = false;

    bool Valid() const noexcept;
    bool Read(const std::string& text);
    std::string Write() const;
    void RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count) noexcept;
};

struct NativeWakeEmitterComponent {
    std::uint64_t TargetWaterEntityUUID = 0ull; // 0 = auto water spatial lookup
    std::array<float, 3> LocalOffset{0.0f, 0.0f, 0.0f};
    float RadiusMeters = 1.25f;
    float ImpulseStrength = 1.0f;
    float KelvinWakeFactor = 0.75f;
    float TurbidityDeposit = 0.35f;
    float MinSpeedMetersPerSec = 0.2f;
    float EmissionIntervalSeconds = 0.016f;
    bool EmitContinuously = true;
    bool EmitOnWaterEntry = true;

    // Transient runtime fields (never serialized)
    std::uint64_t SceneId = 0ull;
    std::uint64_t EntityId = 0ull;
    bool Running = false;
    std::uint64_t ContentRevision = 1ull;
    std::uint64_t RendererWaterId = 0ull;
    float AccumulatorSeconds = 0.0f;
    bool WasSubmerged = false;
    bool HasLastPosition = false;
    std::array<double, 3> LastPositionD{0.0, 0.0, 0.0};
    std::uint32_t PendingBurstCount = 0u;

    bool Valid() const noexcept;
    bool Read(const std::string& text);
    std::string Write() const;
    void RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count) noexcept;
};

} // namespace KiteWater
