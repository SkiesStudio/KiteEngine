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
};
static_assert(std::is_standard_layout_v<WorldSplineSamplePOD> &&
              std::is_trivially_copyable_v<WorldSplineSamplePOD>);

using WorldTerrainQueryFn = bool (*)(void* providerUser, std::uint64_t sceneId,
    float worldX, float worldZ, WorldTerrainSamplePOD* outSample);
using WorldSplineDistanceFn = bool (*)(void* providerUser, std::uint64_t sceneId,
    std::uint64_t entityId, float distance, WorldSplineSamplePOD* outSample);
using WorldSplineClosestFn = bool (*)(void* providerUser, std::uint64_t sceneId,
    std::uint64_t entityId, const float* worldPos3, WorldSplineSamplePOD* outSample);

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
};
static_assert(std::is_standard_layout_v<WorldQueryService> &&
              std::is_trivially_copyable_v<WorldQueryService>);

} // namespace Kite::SDK
