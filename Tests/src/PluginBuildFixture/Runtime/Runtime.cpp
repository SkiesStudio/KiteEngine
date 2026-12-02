#include <Kite/PluginSDK.hpp>
#include "Value.hpp"
#include <memory>
#include <string>
#include <sstream>
#include <iomanip>
#include <chrono>
#include <thread>
#include <stdexcept>
#ifdef KITE_FIXTURE_COMPILE_FAILURE
#error Intentional external plugin compiler failure
#endif
namespace {
int live = 0;
int components = 0, completed = 0, jobsDestroyed = 0, contexts = 0, totalStarts = 0, totalStops = 0;
std::uint64_t startupScene = 0;
bool failStartup = false;
int workAccess = 0;
bool workOnOwner = false;
std::thread::id ownerThread;
bool completionAccess = false;
int dependencyStops = 0;
const Kite::SDK::RuntimeServices* services = nullptr;
const Kite::SDK::SimulationScaleService* simScaleService = nullptr;
const Kite::SDK::PhysicsService* physicsService = nullptr;
bool oversizeSimScaleRejected = false;
bool oversizePhysicsRejected = false;
std::uint64_t owner = 0;
struct Mover {
    std::string Label = "Native mover with nested data";
    float Speed = 2;
    std::uint64_t Reference = 0;
    std::uint64_t ReferenceAtStart = 0;
    bool PhysicsAtStart = false;
    int ObservedBase = -1;
    int Starts = 0, Stops = 0, Phases[5]{};
    Mover() { ++components; }
    Mover(const Mover& other) : Label(other.Label), Speed(other.Speed), Reference(other.Reference) { ++components; }
    ~Mover() { --components; }
};
struct Context { std::string Name = "owned descriptor context"; Context() { ++contexts; } ~Context() { --contexts; } };
void DestroyContext(void* pointer) { if (services) services->Log(services->User, owner, "destroy context"); delete static_cast<Context*>(pointer); }
void* Create(void* context, Kite::SDK::EntityRef, const char* text, std::uint32_t size) {
    if (!context || static_cast<Context*>(context)->Name.empty()) return nullptr;
    auto value = std::make_unique<Mover>();
    if (size) { std::istringstream input(std::string(text, size)); if (!(input >> value->Speed >> value->Reference >> std::quoted(value->Label))) return nullptr; }
    return value.release();
}
void DestroyMover(void* context, void* data) { if (!context || static_cast<Context*>(context)->Name.empty()) std::terminate(); if (services) services->Log(services->User, owner, "destroy value"); delete static_cast<Mover*>(data); }
bool Serialize(void*, const void* data, Kite::SDK::TextSink sink, void* user) {
    const auto& value = *static_cast<const Mover*>(data); std::ostringstream text;
    text << std::setprecision(9) << value.Speed << ' ' << value.Reference << ' ' << std::quoted(value.Label);
    const auto bytes = text.str(); return sink(user, bytes.data(), static_cast<std::uint32_t>(bytes.size()));
}
void* Clone(void*, const void* data, Kite::SDK::EntityRef, const Kite::SDK::EntityRemap* remap, std::uint32_t count) {
    auto value = std::make_unique<Mover>(*static_cast<const Mover*>(data));
    if (value->Label == "fail-clone") return nullptr;
    for (std::uint32_t i = 0; i < count; ++i) if (value->Reference == remap[i].Source) { value->Reference = remap[i].Destination; break; }
    return value.release();
}
void Start(void*, void* data, Kite::SDK::EntityRef entity) {
    auto& value = *static_cast<Mover*>(data); ++value.Starts; ++totalStarts; value.ReferenceAtStart = value.Reference;
    float velocity[3]{}; value.PhysicsAtStart = services->GetLinearVelocity(services->User, owner, entity, velocity);
    if (value.Label == "throw-start") throw std::runtime_error("fixture Start failed");
}
void Stop(void*, void* data, Kite::SDK::EntityRef entity) {
    ++static_cast<Mover*>(data)->Stops; ++totalStops;
    const auto* base = static_cast<const FixtureBase*>(services->GetComponent(services->User, owner, entity, "custom.plugin/ZBase"));
    if (base) dependencyStops += base->Started ? 1 : -1000;
}
void Update(void*, void* data, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float dt) {
    auto& value = *static_cast<Mover*>(data); ++value.Phases[static_cast<int>(phase)];
    if (value.Label == "throw-update") throw std::runtime_error("fixture Update failed");
    if (phase == Kite::SDK::Phase::Frame) {
        Kite::SDK::Transform transform{};
        if (services->GetTransform(services->User, owner, entity, &transform)) { transform.Position[0] += value.Speed * dt; services->SetTransform(services->User, owner, entity, &transform); }
    }
    if (phase == Kite::SDK::Phase::FixedControls) {
        const auto* base = static_cast<const FixtureBase*>(services->GetComponent(services->User, owner, entity, "custom.plugin/ZBase"));
        value.ObservedBase = base ? base->Value : -1;
        float velocity[]{value.Speed, 0, 0}; services->SetLinearVelocity(services->User, owner, entity, velocity);
    }
    if (phase == Kite::SDK::Phase::Late) { const float from[]{0, 0, 0}, to[]{value.Speed, 1, 0}, color[]{1, 0, 0, 1}; services->DebugLine(services->User, owner, entity.Scene, from, to, color); }
}
struct Counter {
    std::string Name = "nontrivial project-owned payload";
    Counter() { ++live; }
    ~Counter() { --live; }
};
void Destroy(void* value) { delete static_cast<Counter*>(value); }
}
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    try {
        if (!host || host->struct_size != sizeof(*host) || host->abi_version != Kite::PluginRuntime::kPluginAbiVersion) return false;
        owner = host->owner_id;
        ownerThread = std::this_thread::get_id();
        services = static_cast<const Kite::SDK::RuntimeServices*>(host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        simScaleService = static_cast<const Kite::SDK::SimulationScaleService*>(
            host->get_service(host->user_data, Kite::SDK::SimulationScaleServiceId, sizeof(Kite::SDK::SimulationScaleService)));
        oversizeSimScaleRejected =
            host->get_service(host->user_data, Kite::SDK::SimulationScaleServiceId,
                              sizeof(Kite::SDK::SimulationScaleService) + 8u) == nullptr;
        physicsService = static_cast<const Kite::SDK::PhysicsService*>(
            host->get_service(host->user_data, Kite::SDK::PhysicsServiceId, sizeof(Kite::SDK::PhysicsService)));
        oversizePhysicsRejected =
            host->get_service(host->user_data, Kite::SDK::PhysicsServiceId,
                              sizeof(Kite::SDK::PhysicsService) + 8u) == nullptr;
        if (services) {
            auto context = std::make_unique<Context>();
            const Kite::SDK::ComponentType mover{sizeof(mover), "custom.plugin/Mover", 1, true, true, context.get(), DestroyContext,
                Create, DestroyMover, Serialize, Clone, Start, Stop, Update};
            if (!services->RegisterComponent(services->User, owner, &mover)) return false;
            context.release();
            if (startupScene) {
                if (!services->SetComponent(services->User, owner, {startupScene, 100}, "custom.plugin/Mover", nullptr, 0)) return false;
                if (failStartup) return false;
            }
        }
        auto object = std::make_unique<Counter>();
        const auto id = std::string(KITE_PLUGIN_ID) + "/counter";
        if (!host->register_resource(host->user_data, id.c_str(), object.get(), Destroy)) return false;
        object.release(); return true;
    } catch (...) { return false; }
}
KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {}
KITE_PLUGIN_EXPORT int kite_fixture_live() noexcept { return live; }
KITE_PLUGIN_EXPORT int kite_fixture_value() noexcept { return 7; }
KITE_PLUGIN_EXPORT int kite_fixture_shared_value() noexcept { return SharedValue; }
KITE_PLUGIN_EXPORT const void* kite_fixture_runtime_table() noexcept { return KiteRuntimeHost_GetV1(); }
KITE_PLUGIN_EXPORT int kite_fixture_components() noexcept { return components; }
KITE_PLUGIN_EXPORT int kite_fixture_contexts() noexcept { return contexts; }
KITE_PLUGIN_EXPORT int kite_fixture_total_starts() noexcept { return totalStarts; }
KITE_PLUGIN_EXPORT int kite_fixture_total_stops() noexcept { return totalStops; }
KITE_PLUGIN_EXPORT int kite_fixture_dependency_stops() noexcept { return dependencyStops; }
KITE_PLUGIN_EXPORT int kite_fixture_observed_base(const void* data) noexcept { return static_cast<const Mover*>(data)->ObservedBase; }
KITE_PLUGIN_EXPORT void kite_fixture_startup(std::uint64_t scene, bool fail) noexcept { startupScene = scene; failStartup = fail; }
KITE_PLUGIN_EXPORT float* kite_fixture_speed(void* data) noexcept { return &static_cast<Mover*>(data)->Speed; }
KITE_PLUGIN_EXPORT std::uint64_t kite_fixture_reference(const void* data) noexcept { return static_cast<const Mover*>(data)->Reference; }
KITE_PLUGIN_EXPORT int kite_fixture_starts(const void* data) noexcept { return static_cast<const Mover*>(data)->Starts; }
KITE_PLUGIN_EXPORT int kite_fixture_stops(const void* data) noexcept { return static_cast<const Mover*>(data)->Stops; }
KITE_PLUGIN_EXPORT std::uint64_t kite_fixture_start_reference(const void* data) noexcept { return static_cast<const Mover*>(data)->ReferenceAtStart; }
KITE_PLUGIN_EXPORT bool kite_fixture_start_physics(const void* data) noexcept { return static_cast<const Mover*>(data)->PhysicsAtStart; }
KITE_PLUGIN_EXPORT int kite_fixture_phase(const void* data, int phase) noexcept { return phase >= 0 && phase < 5 ? static_cast<const Mover*>(data)->Phases[phase] : -1; }
KITE_PLUGIN_EXPORT bool kite_fixture_submit(std::uint64_t scene) noexcept {
    try {
        if (!services) return false;
        auto data = std::make_unique<std::string>("nontrivial job data");
        if (!services->SubmitJob(services->User, owner, scene,
            [](void*) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); },
            [](void*) { ++completed; }, data.get(), [](void* pointer) { delete static_cast<std::string*>(pointer); ++jobsDestroyed; })) return false;
        data.release(); return true;
    } catch (...) { return false; }
}
KITE_PLUGIN_EXPORT int kite_fixture_completed() noexcept { return completed; }
KITE_PLUGIN_EXPORT int kite_fixture_jobs_destroyed() noexcept { return jobsDestroyed; }
KITE_PLUGIN_EXPORT bool kite_fixture_submit_mutator(std::uint64_t scene, std::uint64_t entity) noexcept {
    try {
        auto data = std::make_unique<Kite::SDK::EntityRef>(Kite::SDK::EntityRef{scene, entity});
        if (!services->SubmitJob(services->User, owner, scene, [](void* data) {
            const auto ref = *static_cast<Kite::SDK::EntityRef*>(data); workOnOwner = std::this_thread::get_id() == ownerThread;
            Kite::SDK::Transform transform{{999,0,0},{1,0,0,0},{1,1,1}};
            if (services->GetTransform(services->User, owner, ref, &transform)) workAccess |= 1;
            if (services->SetTransform(services->User, owner, ref, &transform)) workAccess |= 2;
            if (services->GetComponent(services->User, owner, ref, "custom.plugin/Mover")) workAccess |= 4;
            float velocity[]{999,0,0}; if (services->SetLinearVelocity(services->User, owner, ref, velocity)) workAccess |= 8;
        }, [](void* data) {
            const auto ref = *static_cast<Kite::SDK::EntityRef*>(data); Kite::SDK::Transform transform{};
            completionAccess = services->GetTransform(services->User, owner, ref, &transform) && services->SetTransform(services->User, owner, ref, &transform);
        }, data.get(), [](void* data) { delete static_cast<Kite::SDK::EntityRef*>(data); })) return false;
        data.release(); return true;
    } catch (...) { return false; }
}
KITE_PLUGIN_EXPORT int kite_fixture_work_access() noexcept { return workAccess; }
KITE_PLUGIN_EXPORT bool kite_fixture_work_on_owner() noexcept { return workOnOwner; }
KITE_PLUGIN_EXPORT bool kite_fixture_completion_access() noexcept { return completionAccess; }
KITE_PLUGIN_EXPORT bool kite_fixture_sim_scale_available() noexcept {
    return simScaleService != nullptr &&
           simScaleService->StructSize == sizeof(Kite::SDK::SimulationScaleService) &&
           simScaleService->Version == Kite::SDK::Version &&
           simScaleService->QueryEntity != nullptr &&
           oversizeSimScaleRejected;
}
KITE_PLUGIN_EXPORT std::uint32_t kite_fixture_query_sim_scale(
    std::uint64_t scene, std::uint64_t entity,
    std::uint32_t reqSize, std::uint32_t reqVersion,
    Kite::SDK::SimulationScaleQueryResult* outResult) noexcept {
    if (!simScaleService || !simScaleService->QueryEntity) return 999u;
    if (outResult) {
        *outResult = {};
        outResult->StructSize = reqSize;
        outResult->Version = reqVersion;
    }
    return static_cast<std::uint32_t>(simScaleService->QueryEntity(simScaleService->User, owner, {scene, entity}, outResult));
}
KITE_PLUGIN_EXPORT std::uint32_t kite_fixture_query_sim_scale_off_thread(std::uint64_t scene, std::uint64_t entity) noexcept {
    if (!simScaleService || !simScaleService->QueryEntity) return 999u;
    std::uint32_t status = 999u;
    std::thread worker([&]() {
        Kite::SDK::SimulationScaleQueryResult res{};
        res.StructSize = sizeof(res);
        res.Version = Kite::SDK::Version;
        status = static_cast<std::uint32_t>(simScaleService->QueryEntity(simScaleService->User, owner, {scene, entity}, &res));
    });
    worker.join();
    return status;
}
KITE_PLUGIN_EXPORT bool kite_fixture_physics_available() noexcept {
    return physicsService != nullptr &&
           physicsService->StructSize == sizeof(Kite::SDK::PhysicsService) &&
           physicsService->Version == Kite::SDK::Version &&
           physicsService->AddForce != nullptr &&
           physicsService->AddForceAtPosition != nullptr &&
           physicsService->AddTorque != nullptr &&
           physicsService->AddImpulse != nullptr &&
           physicsService->AddImpulseAtPosition != nullptr &&
           physicsService->AddAngularImpulse != nullptr &&
           physicsService->MoveKinematic != nullptr &&
           physicsService->GetLinearVelocity != nullptr &&
           physicsService->SetLinearVelocity != nullptr &&
           physicsService->GetAngularVelocity != nullptr &&
           physicsService->SetAngularVelocity != nullptr &&
           physicsService->CastRay != nullptr &&
           physicsService->SphereCast != nullptr &&
           physicsService->OverlapSphere != nullptr &&
           oversizePhysicsRejected;
}
KITE_PLUGIN_EXPORT std::uint32_t kite_fixture_physics_add_impulse(
    std::uint64_t scene, std::uint64_t entity, float ix, float iy, float iz) noexcept {
    if (!physicsService || !physicsService->AddImpulse) return 999u;
    const float impulse[3]{ ix, iy, iz };
    return static_cast<std::uint32_t>(
        physicsService->AddImpulse(physicsService->User, owner, {scene, entity}, impulse));
}
KITE_PLUGIN_EXPORT std::uint32_t kite_fixture_physics_exercise_motions(
    std::uint64_t scene, std::uint64_t entity) noexcept {
    if (!physicsService) return 999u;
    const float f3[3]{ 0.0f, 12.0f, 0.0f };
    const float p3[3]{ 0.0f, 1.0f, 0.0f };
    const float t3[3]{ 0.0f, 5.0f, 0.0f };
    const float imp3[3]{ 1.0f, 0.0f, 0.0f };
    auto s = physicsService->AddForce(physicsService->User, owner, {scene, entity}, f3);
    if (s != Kite::SDK::PhysicsStatus::Ok) return static_cast<std::uint32_t>(s);
    s = physicsService->AddForceAtPosition(physicsService->User, owner, {scene, entity}, f3, p3);
    if (s != Kite::SDK::PhysicsStatus::Ok) return static_cast<std::uint32_t>(s);
    s = physicsService->AddTorque(physicsService->User, owner, {scene, entity}, t3);
    if (s != Kite::SDK::PhysicsStatus::Ok) return static_cast<std::uint32_t>(s);
    s = physicsService->AddImpulseAtPosition(physicsService->User, owner, {scene, entity}, imp3, p3);
    if (s != Kite::SDK::PhysicsStatus::Ok) return static_cast<std::uint32_t>(s);
    s = physicsService->AddAngularImpulse(physicsService->User, owner, {scene, entity}, t3);
    if (s != Kite::SDK::PhysicsStatus::Ok) return static_cast<std::uint32_t>(s);
    float angVel[3]{};
    s = physicsService->GetAngularVelocity(physicsService->User, owner, {scene, entity}, angVel);
    if (s != Kite::SDK::PhysicsStatus::Ok) return static_cast<std::uint32_t>(s);
    return static_cast<std::uint32_t>(physicsService->SetAngularVelocity(physicsService->User, owner, {scene, entity}, angVel));
}
KITE_PLUGIN_EXPORT std::uint32_t kite_fixture_physics_move_kinematic(
    std::uint64_t scene, std::uint64_t entity, float px, float py, float pz, float dt) noexcept {
    if (!physicsService || !physicsService->MoveKinematic) return 999u;
    const float pos[3]{ px, py, pz };
    const float quat[4]{ 1.0f, 0.0f, 0.0f, 0.0f };
    return static_cast<std::uint32_t>(
        physicsService->MoveKinematic(physicsService->User, owner, {scene, entity}, pos, quat, dt));
}
KITE_PLUGIN_EXPORT std::uint32_t kite_fixture_physics_get_linear_vel(
    std::uint64_t scene, std::uint64_t entity, float* outVel3) noexcept {
    if (!physicsService || !physicsService->GetLinearVelocity) return 999u;
    return static_cast<std::uint32_t>(
        physicsService->GetLinearVelocity(physicsService->User, owner, {scene, entity}, outVel3));
}
KITE_PLUGIN_EXPORT std::uint32_t kite_fixture_physics_cast_ray(
    std::uint64_t scene,
    float ox, float oy, float oz,
    float dx, float dy, float dz,
    float maxDistance,
    std::uint64_t ignoreEntity,
    std::uint32_t hitStructSize,
    std::uint32_t hitVersion,
    Kite::SDK::PhysicsRayHitPOD* outHit,
    bool* outHasHit) noexcept {
    if (!physicsService || !physicsService->CastRay) return 999u;
    const float orig[3]{ ox, oy, oz };
    const float dir[3]{ dx, dy, dz };
    if (outHit) {
        *outHit = {};
        outHit->StructSize = hitStructSize;
        outHit->Version = hitVersion;
    }
    return static_cast<std::uint32_t>(physicsService->CastRay(
        physicsService->User, owner, scene, orig, dir, maxDistance, 0xFFFFFFFFu, true,
        {scene, ignoreEntity}, outHit, outHasHit));
}
KITE_PLUGIN_EXPORT std::uint32_t kite_fixture_physics_sphere_cast(
    std::uint64_t scene,
    float ox, float oy, float oz,
    float radius,
    float dx, float dy, float dz,
    float maxDistance,
    std::uint64_t ignoreEntity,
    Kite::SDK::PhysicsRayHitPOD* outHit,
    bool* outHasHit) noexcept {
    if (!physicsService || !physicsService->SphereCast) return 999u;
    const float orig[3]{ ox, oy, oz };
    const float dir[3]{ dx, dy, dz };
    if (outHit) {
        *outHit = {};
        outHit->StructSize = sizeof(Kite::SDK::PhysicsRayHitPOD);
        outHit->Version = Kite::SDK::Version;
    }
    return static_cast<std::uint32_t>(physicsService->SphereCast(
        physicsService->User, owner, scene, orig, radius, dir, maxDistance, 0xFFFFFFFFu, true,
        {scene, ignoreEntity}, outHit, outHasHit));
}
KITE_PLUGIN_EXPORT std::uint32_t kite_fixture_physics_overlap_sphere(
    std::uint64_t scene,
    float cx, float cy, float cz,
    float radius,
    Kite::SDK::EntityRef* outEntities,
    std::uint32_t maxEntities,
    std::uint32_t* outCount) noexcept {
    if (!physicsService || !physicsService->OverlapSphere) return 999u;
    const float center[3]{ cx, cy, cz };
    return static_cast<std::uint32_t>(physicsService->OverlapSphere(
        physicsService->User, owner, scene, center, radius, 0xFFFFFFFFu, true,
        outEntities, maxEntities, outCount));
}
KITE_PLUGIN_EXPORT std::uint32_t kite_fixture_physics_off_thread(
    std::uint64_t scene, std::uint64_t entity) noexcept {
    if (!physicsService || !physicsService->AddImpulse) return 999u;
    std::uint32_t status = 999u;
    std::thread worker([&]() {
        const float imp[3]{ 1.0f, 0.0f, 0.0f };
        status = static_cast<std::uint32_t>(
            physicsService->AddImpulse(physicsService->User, owner, {scene, entity}, imp));
    });
    worker.join();
    return status;
}
