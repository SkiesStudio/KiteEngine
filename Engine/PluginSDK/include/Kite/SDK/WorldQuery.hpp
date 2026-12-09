#pragma once
#include <Kite/SDK/CoreTypes.hpp>
#include <cstdint>
#include <type_traits>

namespace Kite::SDK {

enum class WorldQueryStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    UnsupportedVersion = 2,
    WrongThread = 3,
    InactiveScope = 4,
    NotFound = 5
};

struct WorldTerrainSamplePOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint8_t Valid;
    std::uint8_t IsHole;
    std::uint8_t Reserved[2];
    float Height;
    float Normal[3];
    std::uint32_t SurfaceTagId;
    std::uint32_t DominantLayerIndex;
};
static_assert(std::is_standard_layout_v<WorldTerrainSamplePOD> &&
              std::is_trivially_copyable_v<WorldTerrainSamplePOD>);

struct WorldSplineSamplePOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint8_t Valid;
    std::uint8_t ClosedLoop;
    std::uint8_t Reserved[2];
    float Position[3];
    float Tangent[3];
    float Up[3];
    float Right[3];
    float Distance;
    float Width;
    float RollDeg;
    std::uint32_t SurfaceTagId;
    float Param;
    float HeightScale;
    float OrientationWxyz[4];
};
inline constexpr std::uint32_t kWorldSplineSamplePODV1Size =
    static_cast<std::uint32_t>(offsetof(WorldSplineSamplePOD, Param));
static_assert(std::is_standard_layout_v<WorldSplineSamplePOD> &&
              std::is_trivially_copyable_v<WorldSplineSamplePOD>);

struct WorldSplineControlPointPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    float Position[3];
    float TangentIn[3];
    float TangentOut[3];
    float Width;
    float RollDeg;
    std::uint32_t TangentMode;
    float HeightScale;
};
static_assert(std::is_standard_layout_v<WorldSplineControlPointPOD> &&
              std::is_trivially_copyable_v<WorldSplineControlPointPOD>);

struct WorldSplineExtendedProviderPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    void* ProviderUser;
    bool (*GetLength)(void* user, std::uint64_t sceneId, std::uint64_t entityId, float* outLength);
    bool (*SampleAtParam)(void* user, std::uint64_t sceneId, std::uint64_t entityId, float t01, WorldSplineSamplePOD* outSample);
    bool (*GetPointCount)(void* user, std::uint64_t sceneId, std::uint64_t entityId, std::uint32_t* outCount);
    bool (*GetControlPoint)(void* user, std::uint64_t sceneId, std::uint64_t entityId, std::uint32_t index, WorldSplineControlPointPOD* outPoint);
    bool (*SampleAttribute)(void* user, std::uint64_t sceneId, std::uint64_t entityId, std::uint32_t attrIndex, float distance, float* outValue);
    bool (*ClearPoints)(void* user, std::uint64_t sceneId, std::uint64_t entityId);
    bool (*AddPoint)(void* user, std::uint64_t sceneId, std::uint64_t entityId, const float* localPos3, float width, float rollDeg);
    bool (*SetPoint)(void* user, std::uint64_t sceneId, std::uint64_t entityId, std::uint32_t index, const float* localPos3, float width, float rollDeg);
    bool (*RebuildSpline)(void* user, std::uint64_t sceneId, std::uint64_t entityId);
};
static_assert(std::is_standard_layout_v<WorldSplineExtendedProviderPOD> &&
              std::is_trivially_copyable_v<WorldSplineExtendedProviderPOD>);

using WorldTerrainQueryFn = bool (*)(void* providerUser, std::uint64_t sceneId,
    float worldX, float worldZ, WorldTerrainSamplePOD* outSample);
using WorldTerrainQueryDFn = bool (*)(void* providerUser, std::uint64_t sceneId,
    double worldX, double worldZ, WorldTerrainSamplePOD* outSample);
using WorldSplineDistanceFn = bool (*)(void* providerUser, std::uint64_t sceneId,
    std::uint64_t entityId, float distance, WorldSplineSamplePOD* outSample);
using WorldSplineClosestFn = bool (*)(void* providerUser, std::uint64_t sceneId,
    std::uint64_t entityId, const float* worldPos3, WorldSplineSamplePOD* outSample);

struct WorldFoliageFellResultPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint8_t Felled;
    std::uint8_t HasSpawnedEntity;
    std::uint8_t MissingPrefabWarning;
    std::uint8_t Reserved;
    EntityRef SpawnedEntity;
    float WorldPosition[3];
    float WorldRotationWxyz[4];
    float Scale;
    std::int32_t CellX;
    std::int32_t CellZ;
    std::uint32_t InstanceIndex;
    char SpeciesId[64];
    char DynamicPrefabPath[256];
};
static_assert(std::is_standard_layout_v<WorldFoliageFellResultPOD> &&
              std::is_trivially_copyable_v<WorldFoliageFellResultPOD>);

using WorldFoliageFellFn = bool (*)(void* providerUser, std::uint64_t sceneId,
    const float* worldPos3, float searchRadius, WorldFoliageFellResultPOD* outResult);

struct WorldWaterSamplePOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint8_t Valid;
    std::uint8_t BodyKind; // 0 = Ocean, 1 = Lake, 2 = River, 3 = Volume
    std::uint8_t Reserved[2];
    std::uint32_t Flags;
    double SurfaceHeightD;
    float WaterDepth;
    float FluidDensity;
    float Turbidity;
    float ShoreDistanceMeters;
    float Normal[3];
    float FlowVelocity[3];
    float WaveVelocity[3];
    std::uint32_t Reserved1;
    std::uint64_t WaterEntityUUID;
};
static_assert(std::is_standard_layout_v<WorldWaterSamplePOD> &&
              std::is_trivially_copyable_v<WorldWaterSamplePOD>);

using WorldWaterQueryDFn = bool (*)(void* providerUser, std::uint64_t sceneId,
    double worldX, double worldZ, WorldWaterSamplePOD* outSample);
using WorldWaterBatchQueryDFn = std::uint32_t (*)(void* providerUser, std::uint64_t sceneId,
    const double* worldXZ2, std::uint32_t count, WorldWaterSamplePOD* outSamples);

struct WorldQueryService {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SdkFingerprint;
    void* User;
    WorldQueryStatus (*RegisterTerrainSurfaceProvider)(void* user, std::uint64_t owner, std::uint64_t providerId,
        WorldTerrainQueryFn fn, void* providerUser);
    WorldQueryStatus (*UnregisterTerrainSurfaceProvider)(void* user, std::uint64_t owner, std::uint64_t providerId);
    WorldQueryStatus (*RegisterSplineCurveProvider)(void* user, std::uint64_t owner, std::uint64_t providerId,
        WorldSplineDistanceFn atDistFn, WorldSplineClosestFn closestFn, void* providerUser);
    WorldQueryStatus (*UnregisterSplineCurveProvider)(void* user, std::uint64_t owner, std::uint64_t providerId);
    WorldQueryStatus (*SampleTerrainSurface)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        float worldX, float worldZ, WorldTerrainSamplePOD* outSample);
    WorldQueryStatus (*SampleSplineAtDistance)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t entityId, float distance, WorldSplineSamplePOD* outSample);
    WorldQueryStatus (*ClosestPointOnSpline)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t entityId, const float* worldPos3, WorldSplineSamplePOD* outSample);
    WorldQueryStatus (*RegisterFoliageInteractionProvider)(void* user, std::uint64_t owner, std::uint64_t providerId,
        WorldFoliageFellFn fn, void* providerUser);
    WorldQueryStatus (*UnregisterFoliageInteractionProvider)(void* user, std::uint64_t owner, std::uint64_t providerId);
    WorldQueryStatus (*FellFoliageInstance)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        const float* worldPos3, float searchRadius, WorldFoliageFellResultPOD* outResult);
    WorldQueryStatus (*RegisterSplineExtendedProvider)(void* user, std::uint64_t owner, std::uint64_t providerId,
        const WorldSplineExtendedProviderPOD* callbacks);
    WorldQueryStatus (*UnregisterSplineExtendedProvider)(void* user, std::uint64_t owner, std::uint64_t providerId);
    WorldQueryStatus (*GetSplineLength)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t entityId, float* outLength);
    WorldQueryStatus (*SampleSplineAtParam)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t entityId, float t01, WorldSplineSamplePOD* outSample);
    WorldQueryStatus (*GetSplinePointCount)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t entityId, std::uint32_t* outCount);
    WorldQueryStatus (*GetSplineControlPoint)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t entityId, std::uint32_t index, WorldSplineControlPointPOD* outPoint);
    WorldQueryStatus (*SampleSplineAttribute)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t entityId, std::uint32_t attrIndex, float distance, float* outValue);
    WorldQueryStatus (*ClearSplinePoints)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t entityId);
    WorldQueryStatus (*AddSplinePoint)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t entityId, const float* localPos3, float width, float rollDeg);
    WorldQueryStatus (*SetSplinePoint)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t entityId, std::uint32_t index, const float* localPos3, float width, float rollDeg);
    WorldQueryStatus (*RebuildSpline)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t entityId);
    WorldQueryStatus (*GetWorldOriginD)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        double* outOriginXYZ3);
    WorldQueryStatus (*SampleTerrainSurfaceD)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        double worldX, double worldZ, WorldTerrainSamplePOD* outSample);
    WorldQueryStatus (*RegisterTerrainSurfaceProviderD)(void* user, std::uint64_t owner, std::uint64_t providerId,
        WorldTerrainQueryDFn fn, void* providerUser);
    WorldQueryStatus (*RegisterWaterSurfaceProviderD)(void* user, std::uint64_t owner, std::uint64_t providerId,
        WorldWaterQueryDFn fn, WorldWaterBatchQueryDFn batchFn, void* providerUser);
    WorldQueryStatus (*UnregisterWaterSurfaceProvider)(void* user, std::uint64_t owner, std::uint64_t providerId);
    WorldQueryStatus (*SampleWaterSurfaceD)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        double worldX, double worldZ, WorldWaterSamplePOD* outSample);
    WorldQueryStatus (*BatchSampleWaterSurfaceD)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        const double* worldXZ2, std::uint32_t count, WorldWaterSamplePOD* outSamples);
};
inline constexpr std::uint32_t kWorldQueryServiceV1Size =
    static_cast<std::uint32_t>(offsetof(WorldQueryService, RegisterFoliageInteractionProvider));
inline constexpr std::uint32_t kWorldQueryServiceV2Size =
    static_cast<std::uint32_t>(offsetof(WorldQueryService, RegisterSplineExtendedProvider));
inline constexpr std::uint32_t kWorldQueryServiceV3Size =
    static_cast<std::uint32_t>(offsetof(WorldQueryService, GetWorldOriginD));
inline constexpr std::uint32_t kWorldQueryServiceV4Size =
    static_cast<std::uint32_t>(sizeof(WorldQueryService));
static_assert(std::is_standard_layout_v<WorldQueryService> &&
              std::is_trivially_copyable_v<WorldQueryService>);

} // namespace Kite::SDK
