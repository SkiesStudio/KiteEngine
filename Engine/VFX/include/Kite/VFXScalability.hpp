#pragma once

#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/VFXCommon.hpp>
#include <Kite/VFXSchemaTypes.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <array>
#include <cstdint>
#include <string>

namespace Kite {

    struct VFXSignificanceThresholds {
        float MediumDistance = 25.0f;
        float LowDistance = 60.0f;
        float MaxDistance = 120.0f;
        float HighSpawnScale = 1.0f;
        float MediumSpawnScale = 0.75f;
        float LowSpawnScale = 0.40f;
        uint32_t HighTickDivisor = 1u;
        uint32_t MediumTickDivisor = 2u;
        uint32_t LowTickDivisor = 4u;

        bool operator==(const VFXSignificanceThresholds&) const = default;
    };

    struct VFXSceneBudget {
        uint32_t MaxActiveInstances = 256u;
        uint32_t MaxActiveParticles = 200000u;
        uint32_t MaxCollisionQueriesPerTick = 2048u;
        uint32_t MaxEventsPerTick = 2000u;
        uint32_t MaxSpawnsPerTick = 8000u;
        uint32_t MaxPooledIdlePerAsset = 32u;
        VFXQualityLevel QualityLevel = VFXQualityLevel::High;

        bool operator==(const VFXSceneBudget&) const = default;
    };

    struct VFXFrustumPlanes {
        std::array<glm::vec4, 6> Planes{}; // Left, Right, Bottom, Top, Near, Far

        static VFXFrustumPlanes FromViewProjection(const glm::mat4& viewProj, bool zeroToOneDepth = true);
        bool IntersectsAABB(const glm::vec3& minB, const glm::vec3& maxB) const;
    };

    struct VFXSignificanceObserver {
        bool Valid = false;
        glm::vec3 CameraPosition{0.0f};
        VFXFrustumPlanes Frustum{};
        bool HasFrustum = false;
    };

    struct VFXSignificanceDecision {
        VFXSignificanceTier Tier = VFXSignificanceTier::High;
        uint32_t TickDivisor = 1u;
        float EffectiveSpawnScale = 1.0f;
        bool FrustumCulled = false;
        bool DistanceCulled = false;
        bool ShouldRender = true;
        bool ShouldSimulate = true;
        bool ShouldEmit = true;

        bool operator==(const VFXSignificanceDecision&) const = default;
    };

    struct VFXBoundsResult {
        glm::vec3 Min{0.0f};
        glm::vec3 Max{0.0f};
        bool Valid = false;
    };

    namespace VFXBounds {
        bool ValidateLocalBounds(const glm::vec3& minB, const glm::vec3& maxB);
        VFXBoundsResult ComputeConservativeLocalBounds(const ParticleEffectDefinition& def);
        VFXBoundsResult TransformAABBToWorld(
            const glm::vec3& localMin,
            const glm::vec3& localMax,
            const glm::vec3& pos,
            const glm::quat& rot,
            const glm::vec3& scale);
        float DistancePointToAABB(const glm::vec3& point, const glm::vec3& minB, const glm::vec3& maxB);
    } // namespace VFXBounds

    namespace VFXScalability {
        float ResolveQualityMultiplier(const VFXQualityScaling& scaling, VFXQualityLevel level);
        VFXSignificanceDecision EvaluateSignificance(
            VFXSignificancePolicy policy,
            VFXOffscreenPolicy offscreenPolicy,
            const VFXQualityScaling& qualityScaling,
            VFXQualityLevel qualityLevel,
            const VFXSignificanceThresholds& thresholds,
            const VFXSignificanceObserver& observer,
            const glm::vec3& worldMin,
            const glm::vec3& worldMax,
            float componentMaxRenderDistance,
            uint32_t currentAliveParticles);
    } // namespace VFXScalability

    struct VFXRuntimeTelemetry {
        VFXExecutionRoute RequestedRoute = VFXExecutionRoute::Auto;
        VFXExecutionRoute EffectiveRoute = VFXExecutionRoute::CPU;
        std::string FallbackOrFailureReason;
        uint32_t ActiveInstances = 0;
        uint32_t PooledIdleInstances = 0;
        uint32_t CulledInstances = 0;
        uint32_t AuthoritativeInstances = 0;
        uint32_t HighTierInstances = 0;
        uint32_t MediumTierInstances = 0;
        uint32_t LowTierInstances = 0;
        uint32_t AliveParticles = 0;
        uint64_t SpawnedThisTick = 0;
        uint64_t DroppedSpawns = 0;
        uint64_t DroppedInstances = 0;
        uint64_t EvictedInstances = 0;
        uint64_t CollisionQueriesUsed = 0;
        uint64_t DroppedCollisionQueries = 0;
        uint64_t EventsDispatched = 0;
        uint64_t DroppedEvents = 0;
        double CpuTickMicroseconds = 0.0;
        double GpuSimMicroseconds = 0.0;
        double GpuSortMicroseconds = 0.0;
        double GpuRenderMicroseconds = 0.0;
        uint64_t CpuPoolBytes = 0;
        uint64_t GpuPoolBytes = 0;
        uint64_t CpuSteadyStateAllocs = 0;
    };

    struct VFXInstanceTelemetry {
        VFXInstanceHandle Handle{};
        VFXExecutionRoute RequestedRoute = VFXExecutionRoute::Auto;
        VFXExecutionRoute EffectiveRoute = VFXExecutionRoute::CPU;
        std::string FallbackOrFailureReason;
        VFXSignificancePolicy Policy = VFXSignificancePolicy::Cosmetic;
        VFXSignificanceTier Tier = VFXSignificanceTier::High;
        bool FrustumCulled = false;
        bool DistanceCulled = false;
        bool IsPooledTransient = false;
        glm::vec3 WorldBoundsMin{0.0f};
        glm::vec3 WorldBoundsMax{0.0f};
        uint32_t AliveParticles = 0;
        uint64_t SpawnedThisTick = 0;
        uint64_t DroppedSpawns = 0;
        uint64_t CollisionQueriesUsed = 0;
        uint64_t DroppedCollisionQueries = 0;
        uint64_t EventsDispatched = 0;
        uint64_t DroppedEvents = 0;
        uint64_t CpuPoolBytes = 0;
        uint64_t GpuPoolBytes = 0;
    };

} // namespace Kite
