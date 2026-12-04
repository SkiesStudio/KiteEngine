#pragma once
#include <Kite/SDK/CoreTypes.hpp>
#include <cstdint>
#include <type_traits>

namespace Kite::SDK {
enum class NavStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    WrongThread = 2,
    InactiveScope = 3,
    SceneMismatchOrReloaded = 4,
    Unavailable = 5,
    StaleEntity = 6,
    NoAgent = 7,
    UnsupportedVersion = 8
};

struct NavQueryFilterPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint16_t IncludeFlags;
    std::uint16_t ExcludeFlags;
    float AreaCosts[64];
};

struct NavRaycastHitPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint8_t Hit;
    std::uint8_t Reserved[3];
    float T;
    float HitPoint[3];
    float HitNormal[3];
    std::uint64_t HitPolyRef;
};

struct NavPointSamplePOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint8_t Valid;
    std::uint8_t AreaId;
    std::uint8_t Reserved[2];
    float Position[3];
    std::uint64_t PolyRef;
};

struct NavAgentStatePOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint8_t Active;
    std::uint8_t HasTarget;
    std::uint8_t OnOffMeshLink;
    std::uint8_t TargetState;
    float Position[3];
    float Velocity[3];
    float DesiredVelocity[3];
    float TargetPosition[3];
    float DistanceToTarget;
};

struct NavModifierVolumePOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint32_t Shape;
    std::uint32_t AreaId;
    std::int32_t Priority;
    std::uint32_t AgentTypeMask;
    float Center[3];
    float HalfExtents[3];
    float YawRadians;
    float Radius;
    float Height;
};

struct NavTriangleChunkPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const float* VerticesXYZ;
    std::uint32_t VertexCount;
    const std::uint32_t* Indices;
    std::uint32_t IndexCount;
    const std::uint32_t* PerTriangleSurfaceTags;
    const std::uint8_t* PerTriangleAreaOverrides;
    std::uint32_t TriangleCount;
    const NavModifierVolumePOD* Modifiers;
    std::uint32_t ModifierCount;
};

using NavWalkableEmitFn = bool (*)(void* emitUser, const NavTriangleChunkPOD* chunk);
using NavWalkableProviderFn = void (*)(
    void* providerUser,
    std::uint64_t sceneId,
    const float* clipMin3,
    const float* clipMax3,
    NavWalkableEmitFn emit,
    void* emitUser);

struct NavigationService {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SdkFingerprint;
    void* User;
    NavStatus (*FindPath)(void* user, std::uint64_t owner, std::uint64_t sceneId, std::uint32_t agentTypeId,
                          const float* start3, const float* end3, const NavQueryFilterPOD* filter, const float* halfExtents3,
                          float* outPointsXYZ, std::uint32_t maxPoints, std::uint32_t* outPointCount, std::uint32_t* outPathStatus);
    NavStatus (*Raycast)(void* user, std::uint64_t owner, std::uint64_t sceneId, std::uint32_t agentTypeId,
                         const float* start3, const float* end3, const NavQueryFilterPOD* filter, const float* halfExtents3,
                         NavRaycastHitPOD* outHit);
    NavStatus (*FindNearestPoint)(void* user, std::uint64_t owner, std::uint64_t sceneId, std::uint32_t agentTypeId,
                                  const float* point3, const NavQueryFilterPOD* filter, const float* halfExtents3,
                                  NavPointSamplePOD* outSample);
    NavStatus (*FindRandomPoint)(void* user, std::uint64_t owner, std::uint64_t sceneId, std::uint32_t agentTypeId,
                                 const NavQueryFilterPOD* filter, std::uint32_t seed, NavPointSamplePOD* outSample);
    NavStatus (*SetAgentDestination)(void* user, std::uint64_t owner, EntityRef entity, const float* target3);
    NavStatus (*StopAgent)(void* user, std::uint64_t owner, EntityRef entity);
    NavStatus (*GetAgentState)(void* user, std::uint64_t owner, EntityRef entity, NavAgentStatePOD* outState);
    std::uint32_t (*BatchSetAgentDestinations)(void* user, std::uint64_t owner, const EntityRef* entities,
                                               const float* targetsXYZ, std::uint32_t count);
    std::uint32_t (*BatchStopAgents)(void* user, std::uint64_t owner, const EntityRef* entities, std::uint32_t count);
    std::uint32_t (*BatchGetAgentStates)(void* user, std::uint64_t owner, const EntityRef* entities,
                                         NavAgentStatePOD* outStates, std::uint32_t count);
    NavStatus (*RegisterWalkableGeometryProvider)(void* user, std::uint64_t owner, std::uint64_t providerId,
                                                  NavWalkableProviderFn fn, void* providerUser);
    NavStatus (*UnregisterWalkableGeometryProvider)(void* user, std::uint64_t owner, std::uint64_t providerId);
    NavStatus (*InvalidateWalkableBounds)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                          const float* boundsMin3, const float* boundsMax3);
};
inline constexpr std::uint32_t kNavigationServiceV1Size = static_cast<std::uint32_t>(offsetof(NavigationService, InvalidateWalkableBounds));
static_assert(std::is_standard_layout_v<NavQueryFilterPOD> && std::is_trivially_copyable_v<NavQueryFilterPOD>);
static_assert(std::is_standard_layout_v<NavRaycastHitPOD> && std::is_trivially_copyable_v<NavRaycastHitPOD>);
static_assert(std::is_standard_layout_v<NavPointSamplePOD> && std::is_trivially_copyable_v<NavPointSamplePOD>);
static_assert(std::is_standard_layout_v<NavAgentStatePOD> && std::is_trivially_copyable_v<NavAgentStatePOD>);
static_assert(std::is_standard_layout_v<NavModifierVolumePOD> && std::is_trivially_copyable_v<NavModifierVolumePOD>);
static_assert(std::is_standard_layout_v<NavTriangleChunkPOD> && std::is_trivially_copyable_v<NavTriangleChunkPOD>);
static_assert(std::is_standard_layout_v<NavigationService> && std::is_trivially_copyable_v<NavigationService>);
} // namespace Kite::SDK
