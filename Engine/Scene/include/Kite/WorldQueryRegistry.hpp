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

    class WorldQueryRegistry {
    public:
        using TerrainSurfaceProviderFn = std::function<bool(
            uint64_t sceneId, float worldX, float worldZ, TerrainSurfaceSample& outSample)>;
        using SplineAtDistanceFn = std::function<bool(
            uint64_t sceneId, uint64_t entityUuid, float distance, SplineQuerySample& outSample)>;
        using SplineClosestPointFn = std::function<bool(
            uint64_t sceneId, uint64_t entityUuid, const glm::vec3& worldPos, SplineQuerySample& outSample)>;
        using FoliageFellProviderFn = std::function<bool(
            uint64_t sceneId, const glm::vec3& worldPos, float searchRadius, FoliageFellResult& outResult)>;

        KITE_API static bool RegisterTerrainSurfaceProvider(uint64_t ownerId, uint64_t providerId,
                                                            TerrainSurfaceProviderFn fn);
        KITE_API static bool UnregisterTerrainSurfaceProvider(uint64_t ownerId, uint64_t providerId);
        KITE_API static bool RegisterSplineCurveProvider(uint64_t ownerId, uint64_t providerId,
                                                         SplineAtDistanceFn atDistFn,
                                                         SplineClosestPointFn closestFn);
        KITE_API static bool UnregisterSplineCurveProvider(uint64_t ownerId, uint64_t providerId);
        KITE_API static bool RegisterFoliageInteractionProvider(uint64_t ownerId, uint64_t providerId,
                                                                FoliageFellProviderFn fn);
        KITE_API static bool UnregisterFoliageInteractionProvider(uint64_t ownerId, uint64_t providerId);
        KITE_API static void UnregisterAllProvidersForOwner(uint64_t ownerId);

        [[nodiscard]] KITE_API static TerrainSurfaceSample SampleTerrainSurface(
            uint64_t sceneId, float worldX, float worldZ);
        [[nodiscard]] KITE_API static SplineQuerySample SampleSplineAtDistance(
            uint64_t sceneId, uint64_t entityUuid, float distance);
        [[nodiscard]] KITE_API static SplineQuerySample ClosestPointOnSpline(
            uint64_t sceneId, uint64_t entityUuid, const glm::vec3& worldPos);
        [[nodiscard]] KITE_API static FoliageFellResult FellFoliageInstance(
            uint64_t sceneId, const glm::vec3& worldPos, float searchRadius = 2.0f);
    };

} // namespace Kite
