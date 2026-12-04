#pragma once
#include <Kite/PluginABI.hpp>
#include <cstddef>
#include <cstdint>
#include <type_traits>

// Supported plugin SDK: borrowed opaque handles and POD function tables. Plugins
// import the shared hosts and never link Engine, EnTT, Jolt, enkiTS or ImGui code.
// Host services validate owner/scene handles and run on the Engine owner thread;
// work callbacks are the sole exception and may only touch their owned job data.
// Callback implementations contain exceptions. The host also guards each call.
namespace Kite::SDK {
inline constexpr std::uint32_t Version = 1;
inline constexpr std::uint32_t RuntimeService = 1, EditorService = 2, SimulationScaleServiceId = 3, PhysicsServiceId = 4, NavigationServiceId = 5, EnvironmentServiceId = 6;
enum class ServiceAddress : std::uint32_t { Project, Jobs, Physics, Renderer, Components };
enum class Phase : std::uint32_t { Frame, FixedControls, PostPhysics, Animation, Late };
struct EntityRef { std::uint64_t Scene; std::uint64_t Entity; };
struct EntityRemap { std::uint64_t Source; std::uint64_t Destination; };
struct Transform {
    float Position[3];
    float Rotation[4]; // w, x, y, z
    float Scale[3];
};
struct DebugLineDesc {
    float From[3];
    float To[3];
    float Color[4];
    std::uint8_t DepthTest;
    std::uint8_t Reserved[3];
};
static_assert(std::is_standard_layout_v<DebugLineDesc> && std::is_trivially_copyable_v<DebugLineDesc>);
using TextSink = bool (*)(void*, const char*, std::uint32_t);
struct ComponentType {
    std::uint32_t StructSize;
    const char* TypeId; // plugin-id/local-name, persistent authored identity
    std::uint32_t Schema;
    bool Required;
    bool ContainsEntityReferences;
    void* User;
    // Ownership transfers only when RegisterComponent succeeds. The descriptor
    // destroys this context after its last value/scene pin, before code unload.
    // A transferred context must not also be owned by register_resource.
    void (*DestroyUser)(void*);
    void* (*Create)(void*, EntityRef, const char*, std::uint32_t);
    void (*Destroy)(void*, void*);
    bool (*Serialize)(void*, const void*, TextSink, void* sinkUser);
    void* (*Clone)(void*, const void*, EntityRef destination, const EntityRemap*, std::uint32_t);
    void (*Start)(void*, void*, EntityRef);
    void (*Stop)(void*, void*, EntityRef);
    void (*Update)(void*, void*, EntityRef, Phase, float);
    void (*UpdateBatch)(void* user, void* const* instances, const EntityRef* entities, std::uint32_t count, Phase phase, float dt);
};
inline constexpr std::uint32_t kComponentTypeV1Size = static_cast<std::uint32_t>(offsetof(ComponentType, UpdateBatch));
static_assert(std::is_standard_layout_v<ComponentType> && std::is_trivially_copyable_v<ComponentType>);
struct RuntimeServices {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SdkFingerprint;
    void* User;
    const void* (*Address)(void*, std::uint64_t owner, ServiceAddress, std::uint64_t scene);
    bool (*RegisterComponent)(void*, std::uint64_t owner, const ComponentType*);
    bool (*GetTransform)(void*, std::uint64_t owner, EntityRef, Transform*);
    bool (*SetTransform)(void*, std::uint64_t owner, EntityRef, const Transform*);
    bool (*GetLinearVelocity)(void*, std::uint64_t owner, EntityRef, float* out3);
    bool (*SetLinearVelocity)(void*, std::uint64_t owner, EntityRef, const float* velocity3);
    bool (*SetComponent)(void*, std::uint64_t owner, EntityRef, const char* typeId, const char* payload, std::uint32_t bytes);
    void* (*GetComponent)(void*, std::uint64_t owner, EntityRef, const char* typeId);
    bool (*RemoveComponent)(void*, std::uint64_t owner, EntityRef, const char* typeId);
    bool (*SubmitJob)(void*, std::uint64_t owner, std::uint64_t scene,
                      void (*work)(void*), void (*complete)(void*), void* data, void (*destroy)(void*));
    bool (*DebugLine)(void*, std::uint64_t owner, std::uint64_t scene, const float* from3, const float* to3, const float* color4);
    void (*Log)(void*, std::uint64_t owner, const char*);
    std::uint32_t (*BatchGetTransforms)(void* user, std::uint64_t owner, const EntityRef* entities, Transform* outTransforms, std::uint32_t count);
    std::uint32_t (*BatchSetTransforms)(void* user, std::uint64_t owner, const EntityRef* entities, const Transform* transforms, std::uint32_t count);
    std::uint32_t (*BatchGetLinearVelocities)(void* user, std::uint64_t owner, const EntityRef* entities, float* outVelocities3, std::uint32_t count);
    bool (*SubmitDebugLines)(void* user, std::uint64_t owner, std::uint64_t sceneId, const char* channel, const DebugLineDesc* lines, std::uint32_t count);
};
inline constexpr std::uint32_t kRuntimeServicesV1Size = static_cast<std::uint32_t>(offsetof(RuntimeServices, BatchGetTransforms));
static_assert(std::is_standard_layout_v<RuntimeServices> && std::is_trivially_copyable_v<RuntimeServices>);
using InspectorDraw = void (*)(void* user, EntityRef entity, void* component);
struct EditorServices {
    std::uint32_t StructSize;
    std::uint32_t Version;
    void* User;
    const void* (*Context)(void*);
    bool (*RegisterInspector)(void*, std::uint64_t owner, const char* typeId, InspectorDraw, void* user);
    void (*Text)(void*, const char*);
    bool (*DragFloat)(void*, const char* label, float* value, float speed);
    bool (*Button)(void*, const char*);
};
enum class SimulationScaleStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    UnsupportedVersion = 2,
    WrongThread = 3,
    InactiveScope = 4,
    SceneMismatchOrReloaded = 5,
    StaleEntity = 6
};
enum class SimulationTier : std::uint8_t { Full = 0, Near = 1, Far = 2, Dormant = 3 };
enum class SimulationActivityState : std::uint8_t { Active = 0, Throttled = 1, Dormant = 2, Inactive = 3 };
enum class SimulationTierReason : std::uint8_t {
    NoPolicy = 0,
    OptedOut = 1,
    AuthoredPin = 2,
    ProtectedWork = 3,
    NoObserver = 4,
    AuthoredOverride = 5,
    Distance = 6,
    Inactive = 7,
    ExplicitWake = 8
};
struct SimulationScaleQueryResult {
    std::uint32_t StructSize;
    std::uint32_t Version;
    SimulationScaleStatus Status;
    SimulationTier Tier;
    SimulationActivityState ActivityState;
    SimulationTierReason Reason;
    std::uint8_t Reserved;
    std::uint32_t IntervalTicks;
    std::uint32_t MaxDeferralTicks;
    std::int32_t Priority;
    std::uint64_t CommittedTick;
    std::uint64_t SinceTick;
};
struct SimulationScaleService {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SdkFingerprint;
    void* User;
    SimulationScaleStatus (*QueryEntity)(void* user, std::uint64_t owner, EntityRef entity, SimulationScaleQueryResult* outResult);
};
static_assert(std::is_standard_layout_v<SimulationScaleQueryResult> && std::is_trivially_copyable_v<SimulationScaleQueryResult>);
static_assert(std::is_standard_layout_v<SimulationScaleService> && std::is_trivially_copyable_v<SimulationScaleService>);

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
};
static_assert(std::is_standard_layout_v<PhysicsRayHitPOD> && std::is_trivially_copyable_v<PhysicsRayHitPOD>);
static_assert(std::is_standard_layout_v<PhysicsService> && std::is_trivially_copyable_v<PhysicsService>);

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
};
static_assert(std::is_standard_layout_v<NavQueryFilterPOD> && std::is_trivially_copyable_v<NavQueryFilterPOD>);
static_assert(std::is_standard_layout_v<NavRaycastHitPOD> && std::is_trivially_copyable_v<NavRaycastHitPOD>);
static_assert(std::is_standard_layout_v<NavPointSamplePOD> && std::is_trivially_copyable_v<NavPointSamplePOD>);
static_assert(std::is_standard_layout_v<NavAgentStatePOD> && std::is_trivially_copyable_v<NavAgentStatePOD>);
static_assert(std::is_standard_layout_v<NavModifierVolumePOD> && std::is_trivially_copyable_v<NavModifierVolumePOD>);
static_assert(std::is_standard_layout_v<NavTriangleChunkPOD> && std::is_trivially_copyable_v<NavTriangleChunkPOD>);
static_assert(std::is_standard_layout_v<NavigationService> && std::is_trivially_copyable_v<NavigationService>);

enum class EnvironmentStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    InvalidScene = 2,
    InactiveScope = 3,
    WrongThread = 4,
    NotReady = 5
};

struct WindSamplePOD {
    float Velocity[3];
    float Direction[3];
    float Speed;
    std::uint32_t Reserved;
};

struct WeatherWindOverridePOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    float Direction[3];
    float BaseSpeed;
    float GustStrength;
    float GustFrequency;
    float TurbulenceStrength;
    float TurbulenceFrequency;
    std::uint8_t Enabled;
    std::uint8_t Reserved[3];
};

struct EnvironmentService {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SdkFingerprint;
    void* User;
    EnvironmentStatus (*SampleWind)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                    const float* worldPos3, std::uint32_t layerMask,
                                    WindSamplePOD* outSample);
    std::uint32_t (*BatchSampleWind)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                       const float* positionsXYZ, float* outVelocitiesXYZ,
                                       std::uint32_t count, std::uint32_t layerMask);
    EnvironmentStatus (*SetWeatherWindOverride)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                const WeatherWindOverridePOD* desc);
    EnvironmentStatus (*ClearWeatherWindOverride)(void* user, std::uint64_t owner, std::uint64_t sceneId);
};
static_assert(std::is_standard_layout_v<WindSamplePOD> && std::is_trivially_copyable_v<WindSamplePOD>);
static_assert(std::is_standard_layout_v<WeatherWindOverridePOD> && std::is_trivially_copyable_v<WeatherWindOverridePOD>);
static_assert(std::is_standard_layout_v<EnvironmentService> && std::is_trivially_copyable_v<EnvironmentService>);
}

#if defined(_WIN32)
#if defined(KITE_STATIC_RUNTIME)
#define KITE_RUNTIME_HOST_API
#elif defined(KITE_RUNTIME_HOST_EXPORTS)
#define KITE_RUNTIME_HOST_API __declspec(dllexport)
#else
#define KITE_RUNTIME_HOST_API __declspec(dllimport)
#endif
#if defined(KITE_EDITOR_HOST_EXPORTS)
#define KITE_EDITOR_HOST_API __declspec(dllexport)
#else
#define KITE_EDITOR_HOST_API __declspec(dllimport)
#endif
#if defined(KITE_STATIC_RUNTIME)
#define KITE_PLUGIN_EXPORT extern "C"
#else
#define KITE_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#endif
#else
#define KITE_RUNTIME_HOST_API __attribute__((visibility("default")))
#define KITE_EDITOR_HOST_API __attribute__((visibility("default")))
#define KITE_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#endif
extern "C" {
KITE_RUNTIME_HOST_API const Kite::SDK::RuntimeServices* KiteRuntimeHost_GetV1() noexcept;
KITE_RUNTIME_HOST_API const char* KiteRuntimeHost_SdkFingerprint() noexcept;
KITE_RUNTIME_HOST_API const char* KiteRuntimeHost_ToolchainFingerprint() noexcept;
KITE_RUNTIME_HOST_API bool KiteRuntimeHost_BindV1(const Kite::SDK::RuntimeServices*) noexcept;
KITE_RUNTIME_HOST_API bool KiteRuntimeHost_UnbindV1(void* user) noexcept;
KITE_EDITOR_HOST_API const Kite::SDK::EditorServices* KiteEditorHost_GetV1() noexcept;
KITE_EDITOR_HOST_API const char* KiteEditorHost_SdkFingerprint() noexcept;
KITE_EDITOR_HOST_API bool KiteEditorHost_BindV1(const Kite::SDK::EditorServices*) noexcept;
KITE_EDITOR_HOST_API bool KiteEditorHost_UnbindV1(void* user) noexcept;
}

// Build helpers provide these exact identities; there is no guessed fallback.
#if defined(KITE_PLUGIN_SDK_FINGERPRINT) && defined(KITE_PLUGIN_TOOLCHAIN_FINGERPRINT) && defined(KITE_PLUGIN_BUILD_CONFIGURATION)
#define KITE_PLUGIN_DESCRIPTOR(pluginId, moduleId) \
    KITE_PLUGIN_EXPORT const Kite::PluginRuntime::PluginDescriptor* kite_plugin_get_descriptor() noexcept { \
        static const Kite::PluginRuntime::PluginDescriptor descriptor{sizeof(Kite::PluginRuntime::PluginDescriptor), \
            Kite::PluginRuntime::kPluginAbiVersion, pluginId, moduleId, KITE_PLUGIN_BUILD_CONFIGURATION, \
            KITE_PLUGIN_SDK_FINGERPRINT, KITE_PLUGIN_TOOLCHAIN_FINGERPRINT}; return &descriptor; }
#endif
