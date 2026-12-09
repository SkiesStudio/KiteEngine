#pragma once

#include <Kite/CryptoHash.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    inline constexpr std::string_view kWaterOceanPassiveSection = "KitePlugin_6b6974652e77617465722f4f6365616e";
    inline constexpr std::string_view kWaterLakePassiveSection = "KitePlugin_6b6974652e77617465722f4c616b65";
    inline constexpr std::string_view kWaterVolumePassiveSection = "KitePlugin_6b6974652e77617465722f5761746572566f6c756d65";
    inline constexpr std::string_view kWaterBuoyancyPassiveSection = "KitePlugin_6b6974652e77617465722f42756f79616e6379";
    inline constexpr std::string_view kWaterWakePassiveSection = "KitePlugin_6b6974652e77617465722f57616b65456d6974746572";

    struct ParsedWaterOptics {
        std::array<float, 3> AbsorptionRGB{ 0.35f, 0.09f, 0.05f };
        std::array<float, 3> ScatterRGB{ 0.02f, 0.14f, 0.18f };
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
    };

    struct ParsedPassiveOceanWater {
        double SeaLevelY = 0.0;
        float SwellAmplitude = 0.85f;
        float SwellWavelength = 42.0f;
        float SwellSteepness = 0.55f;
        float Choppiness = 0.65f;
        float WindCoupling = 1.0f;
        float WindDirectionDeg = 35.0f;
        uint32_t WaveOctaves = 6u;
        float ClipmapRadiusMeters = 32768.0f;
        float ClipmapBaseCellMeters = 0.15f;
        uint32_t ClipmapRingCount = 10u;
        bool Visible = true;
        bool InfiniteHorizon = true;
        bool EnableFFT = true;
        bool EnableReflections = true;
        bool EnableCaustics = true;
        std::string MaterialPath;
        ParsedWaterOptics Optics{};
    };

    struct CookedLakeBoundaryVertex {
        float LocalX = 0.0f;
        float LocalZ = 0.0f;
        float ShoreSlopeWidth = 2.0f;
    };

    struct ParsedPassiveLakeWater {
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
        ParsedWaterOptics Optics{};
        std::vector<CookedLakeBoundaryVertex> BoundaryPoints;
    };

    struct ParsedPassiveWaterVolume {
        std::array<float, 3> HalfExtents{ 10.0f, 5.0f, 10.0f };
        std::array<float, 3> FlowVelocity{ 0.0f, 0.0f, 0.0f };
        float FluidDensity = 1000.0f;
        float LinearDrag = 1.1f;
        float AngularDrag = 0.8f;
        float TurbidityOverride = -1.0f;
        uint32_t Priority = 1u;
        std::string UnderwaterReverbPreset;
        bool AffectsBuoyancy = true;
        bool AffectsCameraUnderwater = true;
        bool EnableCurrentForce = false;
        bool Active = true;
    };

    struct CookedBuoyancyPontoon {
        std::array<float, 3> LocalOffset{ 0.0f, 0.0f, 0.0f };
        float Radius = 0.45f;
        float BuoyancyScale = 1.0f;
        float DragScale = 1.0f;
    };

    struct ParsedPassiveBuoyancy {
        uint64_t TargetWaterEntityUUID = 0ull;
        float FluidDensity = 1000.0f;
        float BuoyancyMultiplier = 1.0f;
        float LinearDragCoefficient = 1.6f;
        float AngularDragCoefficient = 1.4f;
        float KeelAlignmentStrength = 0.8f;
        float MaxSubmersionForce = 250000.0f;
        float SplashSpeedThreshold = 2.0f;
        bool EmitWakes = true;
        bool EnableCurrentDrag = true;
        std::vector<CookedBuoyancyPontoon> Pontoons;
    };

    struct ParsedPassiveWakeEmitter {
        uint64_t TargetWaterEntityUUID = 0ull;
        std::array<float, 3> LocalOffset{ 0.0f, 0.0f, 0.0f };
        float RadiusMeters = 1.25f;
        float ImpulseStrength = 1.0f;
        float KelvinWakeFactor = 0.75f;
        float TurbidityDeposit = 0.35f;
        float MinSpeedMetersPerSec = 0.2f;
        float EmissionIntervalSeconds = 0.016f;
        bool EmitContinuously = true;
        bool EmitOnWaterEntry = true;
    };

    struct WaterCookResult {
        bool Success = false;
        SHA256Digest ProductKey{};
        std::vector<uint8_t> CookedBytes;
        uint32_t BoundaryVertexCount = 0u;
        uint32_t TriangleCount = 0u;
        std::string ErrorMessage;
    };

    class WaterCooker {
    public:
        static constexpr uint32_t ProducerSchemaVersion = 1u;
        static constexpr uint32_t kWaterKtdcSchemaVersion = 1u;

        static bool ValidateOptics(const ParsedWaterOptics& optics, std::string* outReason = nullptr);

        static bool ParsePassiveOceanPayload(std::string_view payloadText, ParsedPassiveOceanWater& out);
        static bool ParsePassiveLakePayload(std::string_view payloadText, ParsedPassiveLakeWater& out);
        static bool ParsePassiveWaterVolumePayload(std::string_view payloadText, ParsedPassiveWaterVolume& out);
        static bool ParsePassiveBuoyancyPayload(std::string_view payloadText, ParsedPassiveBuoyancy& out);
        static bool ParsePassiveWakeEmitterPayload(std::string_view payloadText, ParsedPassiveWakeEmitter& out);

        static bool ValidateLakePolygon(const ParsedPassiveLakeWater& lake, std::string* outReason = nullptr);

        static SHA256Digest ComputeLakeWaterProductKey(uint64_t sceneUUID,
                                                       uint64_t entityUUID,
                                                       const ParsedPassiveLakeWater& lake,
                                                       const SHA256Digest& cookProfileHash);

        static SHA256Digest ComputeOceanWaterProductKey(uint64_t sceneUUID,
                                                        uint64_t entityUUID,
                                                        const ParsedPassiveOceanWater& ocean,
                                                        const SHA256Digest& cookProfileHash);

        static bool CookLakeWaterBinary(const ParsedPassiveLakeWater& lake,
                                        const SHA256Digest& productKey,
                                        WaterCookResult& outResult);

        static bool CookOceanWaterBinary(const ParsedPassiveOceanWater& ocean,
                                         const SHA256Digest& productKey,
                                         WaterCookResult& outResult);

        static bool ValidateCookedWaterBinary(std::span<const uint8_t> ktdcBytes,
                                            const SHA256Digest& expectedKey,
                                            std::string* outError = nullptr);
    };

} // namespace Kite
