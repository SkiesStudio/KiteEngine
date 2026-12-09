#pragma once
#include <Kite/Export.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <functional>
#include <string>

namespace Kite {

    struct TerrainSurfaceSample {
        bool Valid = false;
        bool IsHole = false;
        float Height = 0.0f;
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
        uint32_t SurfaceTagId = 0u;
        uint32_t DominantLayerIndex = 0u;
    };

    struct SplineQuerySample {
        bool Valid = false;
        bool ClosedLoop = false;
        glm::vec3 Position{ 0.0f };
        glm::vec3 Tangent{ 0.0f, 0.0f, 1.0f };
        glm::vec3 Up{ 0.0f, 1.0f, 0.0f };
        glm::vec3 Right{ 1.0f, 0.0f, 0.0f };
        float Distance = 0.0f;
        float Width = 0.0f;
        float RollDeg = 0.0f;
        uint32_t SurfaceTagId = 0u;
        float Param = 0.0f;
        float HeightScale = 1.0f;
        glm::quat Orientation{ 1.0f, 0.0f, 0.0f, 0.0f };
    };

    struct SplineControlPointQuery {
        bool Valid = false;
        glm::vec3 Position{ 0.0f };
        glm::vec3 TangentIn{ 0.0f };
        glm::vec3 TangentOut{ 0.0f };
        float Width = 8.0f;
        float RollDeg = 0.0f;
        uint32_t TangentMode = 0u;
        float HeightScale = 1.0f;
    };

    struct FoliageFellResult {
        bool Felled = false;
        bool HasSpawnedEntity = false;
        bool MissingPrefabWarning = false;
        uint64_t SpawnedEntityUUID = 0ull;
        glm::vec3 WorldPosition{ 0.0f };
        glm::quat WorldRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        float Scale = 1.0f;
        int32_t CellX = 0;
        int32_t CellZ = 0;
        uint32_t InstanceIndex = 0u;
        std::string SpeciesId;
        std::string DynamicPrefabPath;
    };

    struct WaterSurfaceSample {
        bool Valid = false;
        uint8_t BodyKind = 0u; // 0 = Ocean, 1 = Lake, 2 = River, 3 = Volume
        uint32_t Flags = 0u;
        double SurfaceHeightD = 0.0;
        float WaterDepth = 0.0f;
        float FluidDensity = 1000.0f;
        float Turbidity = 0.18f;
        float ShoreDistanceMeters = 1000.0f;
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
        glm::vec3 FlowVelocity{ 0.0f };
        glm::vec3 WaveVelocity{ 0.0f };
        uint64_t WaterEntityUUID = 0ull;
    };

    class WorldQueryRegistry {
    public:
        using TerrainSurfaceProviderFn = std::function<bool(
            uint64_t sceneId, float worldX, float worldZ, TerrainSurfaceSample& outSample)>;
        using TerrainSurfaceProviderDFn = std::function<bool(
            uint64_t sceneId, double worldX, double worldZ, TerrainSurfaceSample& outSample)>;
        using SplineAtDistanceFn = std::function<bool(
            uint64_t sceneId, uint64_t entityUuid, float distance, SplineQuerySample& outSample)>;
        using SplineClosestPointFn = std::function<bool(
            uint64_t sceneId, uint64_t entityUuid, const glm::vec3& worldPos, SplineQuerySample& outSample)>;
        using FoliageFellProviderFn = std::function<bool(
            uint64_t sceneId, const glm::vec3& worldPos, float searchRadius, FoliageFellResult& outResult)>;
        using WaterSurfaceProviderDFn = std::function<bool(
            uint64_t sceneId, double worldX, double worldZ, WaterSurfaceSample& outSample)>;
        using WaterSurfaceBatchProviderDFn = std::function<uint32_t(
            uint64_t sceneId, const double* worldXZ2, uint32_t count, WaterSurfaceSample* outSamples)>;

        struct SplineExtendedCallbacks {
            std::function<bool(uint64_t sceneId, uint64_t entityUuid, float& outLen)> GetLength;
            std::function<bool(uint64_t sceneId, uint64_t entityUuid, float t01, SplineQuerySample& outSample)> SampleAtParam;
            std::function<bool(uint64_t sceneId, uint64_t entityUuid, uint32_t& outCount)> GetPointCount;
            std::function<bool(uint64_t sceneId, uint64_t entityUuid, uint32_t index, SplineControlPointQuery& outPt)> GetControlPoint;
            std::function<bool(uint64_t sceneId, uint64_t entityUuid, uint32_t attrIdx, float dist, float& outVal)> SampleAttribute;
            std::function<bool(uint64_t sceneId, uint64_t entityUuid)> ClearPoints;
            std::function<bool(uint64_t sceneId, uint64_t entityUuid, const glm::vec3& localPos, float width, float rollDeg)> AddPoint;
            std::function<bool(uint64_t sceneId, uint64_t entityUuid, uint32_t index, const glm::vec3& localPos, float width, float rollDeg)> SetPoint;
            std::function<bool(uint64_t sceneId, uint64_t entityUuid)> RebuildSpline;
        };

        KITE_API static bool RegisterTerrainSurfaceProvider(uint64_t ownerId, uint64_t providerId,
                                                            TerrainSurfaceProviderFn fn);
        KITE_API static bool RegisterTerrainSurfaceProviderD(uint64_t ownerId, uint64_t providerId,
                                                             TerrainSurfaceProviderDFn fn);
        KITE_API static bool UnregisterTerrainSurfaceProvider(uint64_t ownerId, uint64_t providerId);
        KITE_API static bool RegisterSplineCurveProvider(uint64_t ownerId, uint64_t providerId,
                                                         SplineAtDistanceFn atDistFn,
                                                         SplineClosestPointFn closestFn);
        KITE_API static bool UnregisterSplineCurveProvider(uint64_t ownerId, uint64_t providerId);
        KITE_API static bool RegisterFoliageInteractionProvider(uint64_t ownerId, uint64_t providerId,
                                                                FoliageFellProviderFn fn);
        KITE_API static bool UnregisterFoliageInteractionProvider(uint64_t ownerId, uint64_t providerId);
        KITE_API static bool RegisterSplineExtendedProvider(uint64_t ownerId, uint64_t providerId,
                                                            SplineExtendedCallbacks callbacks);
        KITE_API static bool UnregisterSplineExtendedProvider(uint64_t ownerId, uint64_t providerId);
        KITE_API static bool RegisterWaterSurfaceProviderD(uint64_t ownerId, uint64_t providerId,
                                                           WaterSurfaceProviderDFn fn,
                                                           WaterSurfaceBatchProviderDFn batchFn = nullptr);
        KITE_API static bool UnregisterWaterSurfaceProvider(uint64_t ownerId, uint64_t providerId);
        KITE_API static void UnregisterAllProvidersForOwner(uint64_t ownerId);

        [[nodiscard]] KITE_API static TerrainSurfaceSample SampleTerrainSurface(
            uint64_t sceneId, float worldX, float worldZ);
        [[nodiscard]] KITE_API static TerrainSurfaceSample SampleTerrainSurfaceD(
            uint64_t sceneId, double worldX, double worldZ);
        [[nodiscard]] KITE_API static SplineQuerySample SampleSplineAtDistance(
            uint64_t sceneId, uint64_t entityUuid, float distance);
        [[nodiscard]] KITE_API static SplineQuerySample ClosestPointOnSpline(
            uint64_t sceneId, uint64_t entityUuid, const glm::vec3& worldPos);
        [[nodiscard]] KITE_API static float GetSplineLength(uint64_t sceneId, uint64_t entityUuid);
        [[nodiscard]] KITE_API static SplineQuerySample SampleSplineAtParam(
            uint64_t sceneId, uint64_t entityUuid, float t01);
        [[nodiscard]] KITE_API static uint32_t GetSplinePointCount(uint64_t sceneId, uint64_t entityUuid);
        [[nodiscard]] KITE_API static SplineControlPointQuery GetSplineControlPoint(
            uint64_t sceneId, uint64_t entityUuid, uint32_t index);
        [[nodiscard]] KITE_API static float SampleSplineAttribute(
            uint64_t sceneId, uint64_t entityUuid, uint32_t attrIndex, float distance, float defaultValue = 0.0f);
        KITE_API static bool ClearSplinePoints(uint64_t sceneId, uint64_t entityUuid);
        KITE_API static bool AddSplinePoint(uint64_t sceneId, uint64_t entityUuid,
                                            const glm::vec3& localPos, float width = -1.0f, float rollDeg = 0.0f);
        KITE_API static bool SetSplinePoint(uint64_t sceneId, uint64_t entityUuid, uint32_t index,
                                            const glm::vec3& localPos, float width = -1.0f, float rollDeg = 0.0f);
        KITE_API static bool RebuildSpline(uint64_t sceneId, uint64_t entityUuid);
        [[nodiscard]] KITE_API static FoliageFellResult FellFoliageInstance(
            uint64_t sceneId, const glm::vec3& worldPos, float searchRadius = 2.0f);
        [[nodiscard]] KITE_API static WaterSurfaceSample SampleWaterSurfaceD(
            uint64_t sceneId, double worldX, double worldZ);
        KITE_API static uint32_t BatchSampleWaterSurfaceD(
            uint64_t sceneId, const double* worldXZ2, uint32_t count, WaterSurfaceSample* outSamples);
    };

} // namespace Kite
