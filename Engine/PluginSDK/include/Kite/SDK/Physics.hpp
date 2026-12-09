#pragma once
#include <Kite/SDK/CoreTypes.hpp>
#include <cstdint>
#include <type_traits>

namespace Kite::SDK {
enum class PhysicsStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    UnsupportedVersion = 2,
    WrongThread = 3,
    InactiveScope = 4,
    SceneMismatchOrReloaded = 5,
    StaleEntity = 6,
    NoBody = 7
};

struct PhysicsRayHitPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    EntityRef HitEntity;
    float Position[3];
    float Normal[3];
    float Distance;
    std::uint32_t SubShapeIndex;
    std::uint32_t SurfaceTagId;
    std::uint8_t IsTrigger;
    std::uint8_t Reserved[3];
};

struct StaticHeightFieldBodyDescPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    float Position[3];
    float Scale[3];
    std::uint32_t SampleCount;
    float MinHeight;
    float MaxHeight;
    float ActiveEdgeCosThreshold;
    const float* Heights;
    std::uint32_t HeightSampleCount;
    const std::uint8_t* HoleMask;
    std::uint32_t HoleQuadCount;
    const std::uint8_t* MaterialIndices;
    std::uint32_t MaterialQuadCount;
    const std::uint32_t* SurfaceTagIds;
    std::uint32_t SurfaceTagCount;
    float Friction;
    float Restitution;
    std::uint8_t LayerIndex;
    std::uint8_t Reserved[3];
    std::uint64_t UserData;
};

struct StaticMeshBodyDescPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    float Position[3];
    float RotationWxyz[4];
    const float* VerticesXYZ;
    std::uint32_t VertexCount;
    const std::uint32_t* Indices;
    std::uint32_t IndexCount;
    const std::uint32_t* PerTriangleSurfaceTagIds;
    std::uint32_t TriangleTagCount;
    float ActiveEdgeCosThreshold;
    float Friction;
    float Restitution;
    std::uint8_t LayerIndex;
    std::uint8_t IsTrigger;
    std::uint8_t Reserved[2];
    std::uint64_t UserData;
};

enum class StaticPrimitiveShape : std::uint32_t {
    Capsule = 0,
    Cylinder = 1
};

struct StaticPrimitiveBodyDescPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    StaticPrimitiveShape Shape;
    std::uint32_t Reserved0;
    float Position[3];
    float RotationWxyz[4];
    float Radius;
    float HalfHeight;
    float Friction;
    float Restitution;
    std::uint8_t LayerIndex;
    std::uint8_t IsTrigger;
    std::uint8_t Reserved1[2];
    std::uint64_t UserData;
};

struct CookedStaticBodyDescPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* AuthoredRef;
    const char* ShapeKindTag;
    float Position[3];
    float RotationWxyz[4];
    float Scale[3];
    float Friction;
    float Restitution;
    std::uint8_t LayerIndex;
    std::uint8_t Reserved[3];
    std::uint64_t UserData;
};

struct PhysicsService {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SdkFingerprint;
    void* User;
    PhysicsStatus (*AddForce)(void* user, std::uint64_t owner, EntityRef entity, const float* force3);
    PhysicsStatus (*AddForceAtPosition)(void* user, std::uint64_t owner, EntityRef entity, const float* force3, const float* worldPosition3);
    PhysicsStatus (*AddTorque)(void* user, std::uint64_t owner, EntityRef entity, const float* torque3);
    PhysicsStatus (*AddImpulse)(void* user, std::uint64_t owner, EntityRef entity, const float* impulse3);
    PhysicsStatus (*AddImpulseAtPosition)(void* user, std::uint64_t owner, EntityRef entity, const float* impulse3, const float* worldPosition3);
    PhysicsStatus (*AddAngularImpulse)(void* user, std::uint64_t owner, EntityRef entity, const float* angularImpulse3);
    PhysicsStatus (*MoveKinematic)(void* user, std::uint64_t owner, EntityRef entity, const float* targetPosition3, const float* targetRotationWxyz4, float deltaTime);
    PhysicsStatus (*GetLinearVelocity)(void* user, std::uint64_t owner, EntityRef entity, float* outVelocity3);
    PhysicsStatus (*SetLinearVelocity)(void* user, std::uint64_t owner, EntityRef entity, const float* velocity3);
    PhysicsStatus (*GetAngularVelocity)(void* user, std::uint64_t owner, EntityRef entity, float* outVelocity3);
    PhysicsStatus (*SetAngularVelocity)(void* user, std::uint64_t owner, EntityRef entity, const float* velocity3);
    PhysicsStatus (*CastRay)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                             const float* origin3, const float* direction3, float maxDistance,
                             std::uint32_t layerMask, bool ignoreTriggers,
                             EntityRef ignoreEntity, PhysicsRayHitPOD* outHit, bool* outHasHit);
    PhysicsStatus (*SphereCast)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                const float* origin3, float radius, const float* direction3, float maxDistance,
                                std::uint32_t layerMask, bool ignoreTriggers,
                                EntityRef ignoreEntity, PhysicsRayHitPOD* outHit, bool* outHasHit);
    PhysicsStatus (*OverlapSphere)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                   const float* center3, float radius,
                                   std::uint32_t layerMask, bool ignoreTriggers,
                                   EntityRef* outEntities, std::uint32_t maxEntities, std::uint32_t* outCount);
    PhysicsStatus (*CreateStaticHeightFieldBody)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                 const StaticHeightFieldBodyDescPOD* desc, std::uint64_t* outBodyId);
    PhysicsStatus (*UpdateStaticHeightFieldRegion)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                   std::uint64_t bodyId, const StaticHeightFieldBodyDescPOD* desc,
                                                   std::uint32_t startX, std::uint32_t startZ,
                                                   std::uint32_t sizeX, std::uint32_t sizeZ);
    PhysicsStatus (*CreateStaticMeshBody)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                          const StaticMeshBodyDescPOD* desc, std::uint64_t* outBodyId);
    PhysicsStatus (*DestroyPluginBody)(void* user, std::uint64_t owner, std::uint64_t sceneId, std::uint64_t bodyId);
    PhysicsStatus (*CreateStaticPrimitiveBody)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                               const StaticPrimitiveBodyDescPOD* desc, std::uint64_t* outBodyId);
    PhysicsStatus (*CreateCookedStaticBody)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                            const CookedStaticBodyDescPOD* desc, std::uint64_t* outBodyId);
    PhysicsStatus (*QueueAsyncStaticHeightFieldRegion)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                        std::uint64_t bodyId, const StaticHeightFieldBodyDescPOD* desc,
                                                        std::uint32_t startX, std::uint32_t startZ,
                                                        std::uint32_t sizeX, std::uint32_t sizeZ);
    PhysicsStatus (*PumpAsyncHeightFieldPatches)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                 std::uint32_t maxApplyPerStep, bool waitForInFlight,
                                                 std::uint32_t* outAppliedCount, std::uint32_t* outPendingCount);
};
inline constexpr std::uint32_t kPhysicsServiceV1Size = static_cast<std::uint32_t>(offsetof(PhysicsService, CreateStaticHeightFieldBody));
static_assert(std::is_standard_layout_v<PhysicsRayHitPOD> && std::is_trivially_copyable_v<PhysicsRayHitPOD>);
static_assert(std::is_standard_layout_v<StaticHeightFieldBodyDescPOD> && std::is_trivially_copyable_v<StaticHeightFieldBodyDescPOD>);
static_assert(std::is_standard_layout_v<StaticMeshBodyDescPOD> && std::is_trivially_copyable_v<StaticMeshBodyDescPOD>);
static_assert(std::is_standard_layout_v<StaticPrimitiveBodyDescPOD> && std::is_trivially_copyable_v<StaticPrimitiveBodyDescPOD>);
static_assert(std::is_standard_layout_v<CookedStaticBodyDescPOD> && std::is_trivially_copyable_v<CookedStaticBodyDescPOD>);
static_assert(std::is_standard_layout_v<PhysicsService> && std::is_trivially_copyable_v<PhysicsService>);
} // namespace Kite::SDK
