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
inline constexpr std::uint32_t
    RuntimeService = 1,
    EditorService = 2,
    SimulationScaleServiceId = 3,
    PhysicsServiceId = 4,
    NavigationServiceId = 5,
    EnvironmentServiceId = 6,
    ProceduralGeometryServiceId = 7,
    EditorViewportToolServiceId = 8,
    WorldQueryServiceId = 9,
    PluginBusServiceId = 10,
    AssetIOServiceId = 11,
    EditorPanelServiceId = 12;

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
    bool (*SubmitParallelFor)(void* user, std::uint64_t owner, std::uint64_t sceneId,
                              std::uint32_t itemCount, std::uint32_t minRange,
                              void (*rangeWork)(std::uint32_t start, std::uint32_t end, std::uint32_t threadIndex, void* userData),
                              void* userData);
};
inline constexpr std::uint32_t kRuntimeServicesV1Size = static_cast<std::uint32_t>(offsetof(RuntimeServices, BatchGetTransforms));
inline constexpr std::uint32_t kRuntimeServicesV2Size = static_cast<std::uint32_t>(offsetof(RuntimeServices, SubmitParallelFor));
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
} // namespace Kite::SDK
