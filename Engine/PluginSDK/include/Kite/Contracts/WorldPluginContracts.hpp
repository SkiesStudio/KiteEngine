#pragma once
#include <Kite/SDK/CoreTypes.hpp>
#include <cstdint>
#include <type_traits>

namespace Kite::SDK::Contracts {

inline constexpr const char* kTerrainSurfaceInterfaceV1 = "kite.terrain.surface/v1";
inline constexpr const char* kTerrainWorldGridInterfaceV1 = "kite.terrain.worldgrid/v1";
inline constexpr const char* kTerrainFlowmapInterfaceV1 = "kite.terrain.flowmap/v1";
inline constexpr const char* kSplineCurveInterfaceV1 = "kite.spline.curve/v1";
inline constexpr const char* kSplineJunctionInterfaceV1 = "kite.spline.junction/v1";
inline constexpr const char* kWaterSurfaceInterfaceV1 = "kite.water.surface/v1";
inline constexpr const char* kTerrainBasinCarveInterfaceV1 = "kite.terrain.basin_carve/v1";
inline constexpr const char* kTerrainModifiedEventTopic = "world.terrain.modified";
inline constexpr const char* kTerrainDeformEventTopic = "world.terrain.deform";
inline constexpr const char* kSplineModifiedEventTopic = "world.spline.modified";
inline constexpr const char* kWaterModifiedEventTopic = "world.water.modified";
inline constexpr const char* kSplineFollowerEventTopic = "world.spline.follower.event";
inline constexpr const char* kFoliageExclusionCorridorTopic = "world.terrain.foliage_exclusion";

struct TerrainSurfaceSampleV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint8_t Found;
    std::uint8_t IsHole;
    std::uint8_t Reserved[2];
    float Height;
    float Normal[3];
    std::uint32_t DominantSurfaceTagId;
    std::uint32_t LayerIndices[4];
    float LayerWeights[4];
    float GroundAlbedoRGB[3];
};
static_assert(std::is_standard_layout_v<TerrainSurfaceSampleV1> &&
              std::is_trivially_copyable_v<TerrainSurfaceSampleV1>);

struct TerrainSurfaceInterfaceV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    void* User;
    bool (*SampleSurface)(void* user, std::uint64_t sceneId, float worldX, float worldZ,
        TerrainSurfaceSampleV1* outSample);
};
static_assert(std::is_standard_layout_v<TerrainSurfaceInterfaceV1> &&
              std::is_trivially_copyable_v<TerrainSurfaceInterfaceV1>);

struct TerrainFlowmapSampleV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint8_t Found;
    std::uint8_t Reserved[3];
    float FlowWeight;
    float DepositionWeight;
};
static_assert(std::is_standard_layout_v<TerrainFlowmapSampleV1> &&
              std::is_trivially_copyable_v<TerrainFlowmapSampleV1>);

struct TerrainFlowmapInterfaceV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    void* User;
    bool (*SampleFlowmap)(void* user, std::uint64_t sceneId, float worldX, float worldZ,
        TerrainFlowmapSampleV1* outSample);
};
static_assert(std::is_standard_layout_v<TerrainFlowmapInterfaceV1> &&
              std::is_trivially_copyable_v<TerrainFlowmapInterfaceV1>);

struct SplineSampleV1 {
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
};
static_assert(std::is_standard_layout_v<SplineSampleV1> &&
              std::is_trivially_copyable_v<SplineSampleV1>);

struct SplineCurveInterfaceV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    void* User;
    bool (*GetTotalLength)(void* user, std::uint64_t sceneId, std::uint64_t entityId, float* outLength);
    bool (*SampleAtDistance)(void* user, std::uint64_t sceneId, std::uint64_t entityId, float distance,
        SplineSampleV1* outSample);
    bool (*ClosestPoint)(void* user, std::uint64_t sceneId, std::uint64_t entityId, const float* worldPos3,
        SplineSampleV1* outSample);
    std::uint32_t (*ListSceneSplines)(void* user, std::uint64_t sceneId,
        std::uint64_t* outEntityIds, std::uint32_t maxCount);
};
static_assert(std::is_standard_layout_v<SplineCurveInterfaceV1> &&
              std::is_trivially_copyable_v<SplineCurveInterfaceV1>);

struct TerrainModifiedEventV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint64_t SceneId;
    float BoundsMin[3];
    float BoundsMax[3];
    std::uint32_t ModificationMask; // bit 0: heights, bit 1: holes, bit 2: splats
    std::uint32_t Reserved;
};
static_assert(std::is_standard_layout_v<TerrainModifiedEventV1> &&
              std::is_trivially_copyable_v<TerrainModifiedEventV1>);

struct TerrainDeformEventV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint64_t SceneId;
    double WorldPositionD[3];
    double PrevWorldPositionD[3];
    float RadiusMeters;
    float DepthDeltaMeters;
    float RimHeightMeters;
    float ScorchOrMudFactor;
    std::uint32_t Kind;  // 0 = Crater, 1 = WheelTrack, 2 = MudSink, 3 = Flatten
    std::uint32_t Flags; // TerrainDeformStampFlagsPOD bitmask
};
static_assert(std::is_standard_layout_v<TerrainDeformEventV1> &&
              std::is_trivially_copyable_v<TerrainDeformEventV1>);

struct SplineModifiedEventV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint64_t SceneId;
    std::uint64_t EntityId;
    float BoundsMin[3];
    float BoundsMax[3];
};
static_assert(std::is_standard_layout_v<SplineModifiedEventV1> &&
              std::is_trivially_copyable_v<SplineModifiedEventV1>);

struct SplineJunctionFootprintV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint8_t Valid;
    std::uint8_t Topology;
    std::uint8_t ArmCount;
    std::uint8_t Reserved;
    float Center[3];
    float Radius;
    float InnerIslandRadius;
    float FilletRadius;
    std::uint32_t SurfaceTagId;
    float ArmDirsXZ[8][2];
    float ArmWidths[8];
    std::uint64_t ArmSplineUUIDs[8];
};
static_assert(std::is_standard_layout_v<SplineJunctionFootprintV1> &&
              std::is_trivially_copyable_v<SplineJunctionFootprintV1>);

struct SplineJunctionInterfaceV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    void* User;
    std::uint32_t (*ListSceneJunctions)(void* user, std::uint64_t sceneId,
        std::uint64_t* outEntityIds, std::uint32_t maxCount);
    bool (*GetJunctionFootprint)(void* user, std::uint64_t sceneId, std::uint64_t junctionEntityId,
        SplineJunctionFootprintV1* outFootprint);
};
static_assert(std::is_standard_layout_v<SplineJunctionInterfaceV1> &&
              std::is_trivially_copyable_v<SplineJunctionInterfaceV1>);

struct SplineFollowerEventV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint64_t SceneId;
    std::uint64_t FollowerEntityId;
    std::uint64_t TargetSplineEntityId;
    std::uint32_t EventKind; // 1 = ReachedEnd, 2 = Looped, 3 = PingPongBounced
    float NormalizedProgress;
    float Distance;
};
static_assert(std::is_standard_layout_v<SplineFollowerEventV1> &&
              std::is_trivially_copyable_v<SplineFollowerEventV1>);

struct TerrainWorldGridInterfaceV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    void* User;
    bool (*SampleSurfaceD)(void* user, std::uint64_t sceneId, double worldX, double worldZ,
        TerrainSurfaceSampleV1* outSample);
    std::uint32_t (*GetResidentTileCount)(void* user, std::uint64_t sceneId);
    bool (*GetTileOriginD)(void* user, std::uint64_t sceneId, std::int32_t tileX, std::int32_t tileZ,
        double* outOriginXZ2);
};
static_assert(std::is_standard_layout_v<TerrainWorldGridInterfaceV1> &&
              std::is_trivially_copyable_v<TerrainWorldGridInterfaceV1>);

struct FoliageExclusionCorridorV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint64_t SceneId;
    std::uint64_t SourceEntityId;
    float HalfWidthMeters;
    float VerticalClearanceMeters;
    float BoundsMin[3];
    float BoundsMax[3];
};
static_assert(std::is_standard_layout_v<FoliageExclusionCorridorV1> &&
              std::is_trivially_copyable_v<FoliageExclusionCorridorV1>);

struct WaterSurfaceSampleV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint8_t Found;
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
    std::uint64_t WaterEntityUUID;
};
static_assert(std::is_standard_layout_v<WaterSurfaceSampleV1> &&
              std::is_trivially_copyable_v<WaterSurfaceSampleV1>);

struct WaterSurfaceInterfaceV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    void* User;
    bool (*SampleWaterSurface)(void* user, std::uint64_t sceneId, double worldX, double worldZ,
        WaterSurfaceSampleV1* outSample);
};
static_assert(std::is_standard_layout_v<WaterSurfaceInterfaceV1> &&
              std::is_trivially_copyable_v<WaterSurfaceInterfaceV1>);

struct WaterModifiedEventV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint64_t SceneId;
    std::uint64_t EntityId;
    float BoundsMin[3];
    float BoundsMax[3];
    std::uint32_t ModificationMask; // bit 0: surface/waves, bit 1: basin/carve, bit 2: optics, bit 3: removed
    std::uint32_t Reserved;
};
static_assert(std::is_standard_layout_v<WaterModifiedEventV1> &&
              std::is_trivially_copyable_v<WaterModifiedEventV1>);

struct WaterBasinPolygonPointV1 {
    float LocalX;
    float LocalZ;
    float ShoreSlopeWidth;
};
static_assert(std::is_standard_layout_v<WaterBasinPolygonPointV1> &&
              std::is_trivially_copyable_v<WaterBasinPolygonPointV1>);

struct WaterBasinCarveRequestV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint64_t SceneId;
    std::uint64_t WaterEntityId;
    double WorldCenterXZ[2];
    double WaterSurfaceY;
    float BasinDepthMeters;
    float DefaultBlendWidth;
    const WaterBasinPolygonPointV1* Points;
    std::uint32_t PointCount;
    std::uint32_t Flags; // bit 0: force re-carve even if locked/unchanged
};
static_assert(std::is_standard_layout_v<WaterBasinCarveRequestV1> &&
              std::is_trivially_copyable_v<WaterBasinCarveRequestV1>);

struct TerrainBasinCarveInterfaceV1 {
    std::uint32_t StructSize;
    std::uint32_t Version;
    void* User;
    bool (*CarveLakeBasin)(void* user, const WaterBasinCarveRequestV1* request);
};
static_assert(std::is_standard_layout_v<TerrainBasinCarveInterfaceV1> &&
              std::is_trivially_copyable_v<TerrainBasinCarveInterfaceV1>);

} // namespace Kite::SDK::Contracts
