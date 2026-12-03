#include <Kite/PluginServices.hpp>
#include "PluginSDKConfig.hpp"
#include <Kite/Scene.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneSignificance.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ExtensionDocument.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Project.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <algorithm>
#include <cmath>
#include <map>
#include <sstream>
#include <tuple>

namespace Kite {
bool ValidatePluginAssetDocument(const std::filesystem::path& path, std::string& error) {
    try {
        std::vector<std::string> errors;
        if (PrefabSerializer::IsPrefabFile(path)) {
            Scene preview;
            if (!PrefabSerializer::Deserialize(path, &preview) || !preview.ExtensionsReady(errors)) {
                error = errors.empty() ? "Prefab plugin data could not be instantiated" : errors.front(); return false;
            }
            return true;
        }
        SceneData preview;
        if (!SceneDataDocument::Deserialize(FileSystem::ReadTextFile(path), preview) || !preview.ExtensionsReady(errors)) {
            error = errors.empty() ? "Scene plugin data could not be read" : errors.front(); return false;
        }
        return true;
    } catch (const std::exception& exception) { error = exception.what(); return false; }
}
namespace {
using Registry = PluginRuntime::RegistrationRegistry;
constexpr const char* ExtensionKey = "kite.native.plugins";
template<class F> bool Checked(F&& operation) noexcept { try { return operation(); } catch (...) { return false; } }
struct CallbackScope { int& Depth; explicit CallbackScope(int& depth) : Depth(depth) { ++Depth; } ~CallbackScope() { --Depth; } };
struct NativeType {
    std::shared_ptr<void> Code;
    SDK::ComponentType Hooks{};
    std::string Id;
    std::uint64_t Owner = 0;
    bool Active = true;
    bool OwnsUser = false;
    ~NativeType() { if (OwnsUser && Hooks.User && Hooks.DestroyUser) Checked([&] { Hooks.DestroyUser(Hooks.User); return true; }); }
};
struct Payload {
    std::shared_ptr<NativeType> Type;
    SDK::EntityRef Entity{};
    entt::entity Handle = entt::null;
    void* Data = nullptr;
    bool Started = false;
    ~Payload() {
        if (Started && Type->Hooks.Stop) Checked([&] { Type->Hooks.Stop(Type->Hooks.User, Data, Entity); return true; });
        if (Data) Checked([&] { Type->Hooks.Destroy(Type->Hooks.User, Data); return true; });
    }
};
// EnTT owns one host-compiled wrapper pool. No plugin instantiates an EnTT pool
// or places a DLL vtable in the registry. Each scene additionally pins every
// descriptor it has used, including after the last visible value is removed.
struct NativeComponents { std::map<std::string, std::shared_ptr<Payload>> Values; };
struct OwnerContext {
    std::shared_ptr<void> Code;
    OperationOwner Completions;
    bool Active = true;
    bool Initialized = false;
};
struct PluginJob {
    std::shared_ptr<void> Code;
    JobHandle Handle;
    std::uint64_t Owner = 0, Scene = 0;
    bool Posted = false;
    std::atomic<bool> Succeeded{false};
    void (*Complete)(void*) = nullptr;
    void (*Destroy)(void*) = nullptr;
    void* Data = nullptr;
    ~PluginJob() { if (Destroy) Checked([&] { Destroy(Data); return true; }); }
};
class PluginScene;
}

struct PluginServiceSession::State : std::enable_shared_from_this<State> {
    std::shared_ptr<Registry::State> Registrations;
    const std::thread::id Thread = std::this_thread::get_id();
    bool Alive = false;
    bool AcceptJobs = true;
    int CallbackDepth = 0;
    std::map<std::string, std::shared_ptr<NativeType>> Types;
    std::map<std::uint64_t, std::shared_ptr<OwnerContext>> Owners;
    std::map<std::uint64_t, std::unique_ptr<PluginJob>> Jobs;
    std::uint64_t NextJob = 1;
    const SDK::EditorServices* EditorServices = nullptr;
    std::shared_ptr<void> EditorLifetime;
    SDK::SimulationScaleService SimScaleService{};
    SDK::PhysicsService PhysicsApi{};
    std::vector<std::weak_ptr<SceneExtension>> Scenes;
    bool Access(std::uint64_t owner) const {
        return Thread == std::this_thread::get_id() && JobSystem::GetActiveTaskDepth() == 0 && Alive && Registry::OwnerIsActive(Registrations, owner);
    }
    void StopOwner(std::uint64_t owner);
    std::shared_ptr<OwnerContext> EnsureOwner(std::uint64_t owner) {
        if (!Access(owner)) return {};
        const auto found = Owners.find(owner); if (found != Owners.end()) return found->second;
        auto context = std::make_shared<OwnerContext>();
        context->Code = Registry::LeaseFor(Registrations, owner); if (!context->Code) return {};
        struct Token { std::weak_ptr<State> Session; std::uint64_t Owner; };
        auto token = std::make_unique<Token>(Token{weak_from_this(), owner});
        const auto id = "kite.native.owner/" + std::to_string(owner);
        Owners.emplace(owner, context);
        bool registered = false;
        try { registered = Registry::RegisterFor(Registrations, owner, id.c_str(), token.get(), [](void* value) {
            std::unique_ptr<Token> token(static_cast<Token*>(value));
            if (auto state = token->Session.lock()) state->StopOwner(token->Owner);
        }); } catch (...) { Owners.erase(owner); throw; }
        if (!registered) { Owners.erase(owner); return {}; }
        token.release(); return context;
    }
    void Drain() {
        if (Thread != std::this_thread::get_id()) return;
        // Use the Engine's scheduler and owner-token completion queue; the
        // session keeps job data/code until work has finished and the owner
        // completion has either run or been explicitly invalidated/drained.
        std::vector<std::uint64_t> ready;
        for (auto& [id, job] : Jobs) if (!job->Posted && job->Handle.IsComplete()) ready.push_back(id);
        for (auto id : ready) {
            auto found = Jobs.find(id); if (found == Jobs.end()) continue;
            auto& job = *found->second;
            job.Handle.Wait(); job.Posted = true;
            auto context = Owners.find(job.Owner);
            if (context == Owners.end() || !Access(job.Owner)) { Jobs.erase(found); continue; }
            const auto posted = JobSystem::PostToMainThread(context->second->Completions.GetToken(), [weak = weak_from_this(), id] {
                auto state = weak.lock(); if (!state) return;
                const auto found = state->Jobs.find(id); if (found == state->Jobs.end()) return;
                auto job = std::move(found->second); state->Jobs.erase(found);
                if (state->Access(job->Owner) && job->Succeeded && SceneData::FindInstance(job->Scene) && job->Complete)
                    Checked([&] { job->Complete(job->Data); return true; });
            });
            if (posted != PostResult::Success) Jobs.erase(id);
        }
        PluginRuntime::NativePlugin::CollectRetiredModules();
    }
};

namespace {
class PluginScene final : public SceneExtension {
public:
    SceneData& Scene;
    std::shared_ptr<PluginServiceSession::State> State;
    std::map<std::string, std::shared_ptr<NativeType>> TypePins;
    std::map<std::uint64_t, std::vector<ExtensionDebugLine>> DebugLines;
    bool Running = false, Faulted = false;
    unsigned Transactions = 0;
    PluginScene(SceneData& scene, std::shared_ptr<PluginServiceSession::State> state) : Scene(scene), State(std::move(state)) {}
    ~PluginScene() override = default;
    SDK::EntityRef Ref(Entity entity) const { return {Scene.GetInstanceId(), static_cast<std::uint64_t>(entity.GetUUID())}; }
    std::vector<std::shared_ptr<Payload>> Snapshot() const {
        std::vector<std::shared_ptr<Payload>> values;
        for (auto entity : Scene.GetRegistry().view<NativeComponents>())
            for (const auto& [id, payload] : Scene.GetRegistry().get<NativeComponents>(entity).Values) values.push_back(payload);
        // The session admits modules in resolved dependency order. Execute a
        // whole owner's phase before its dependents, independent of EnTT's
        // entity iteration order or the spelling of component type IDs.
        std::sort(values.begin(), values.end(), [](const auto& a, const auto& b) {
            return std::tie(a->Type->Owner, a->Type->Id, a->Entity.Entity) < std::tie(b->Type->Owner, b->Type->Id, b->Entity.Entity);
        });
        return values;
    }
    std::shared_ptr<Payload> Find(Entity entity, const std::string& id) const {
        if (!entity || !entity.HasComponent<NativeComponents>()) return {};
        const auto& values = entity.GetComponent<NativeComponents>().Values;
        const auto found = values.find(id); return found == values.end() ? nullptr : found->second;
    }
    void Publish(Entity entity, const std::string& id, std::shared_ptr<Payload> payload) {
        TypePins.emplace(id, payload->Type);
        auto& values = Scene.GetRegistry().get_or_emplace<NativeComponents>(entity).Values;
        auto previous = values.extract(id);
        values.emplace(id, std::move(payload));
    }
    bool Set(std::uint64_t owner, Entity entity, const std::string& id, const std::string& text) {
        if (!State->Access(owner) || State->CallbackDepth || !Scene.CanMutate() || !entity) return false;
        const auto found = State->Types.find(id);
        if (found == State->Types.end() || found->second->Owner != owner || !found->second->Active) return false;
        auto payload = std::make_shared<Payload>(); payload->Type = found->second; payload->Entity = Ref(entity); payload->Handle = entity;
        CallbackScope callback(State->CallbackDepth);
        if (!Checked([&] { payload->Data = payload->Type->Hooks.Create(payload->Type->Hooks.User, payload->Entity, text.data(), static_cast<std::uint32_t>(text.size())); return payload->Data != nullptr; }) ||
            !State->Access(owner) || !payload->Type->Active || !entity) return false;
        Publish(entity, id, payload);
        if (Running && !Transactions) StartValue(payload);
        return true;
    }
    bool Remove(std::uint64_t owner, Entity entity, const std::string& id) {
        if (!State->Access(owner) || State->CallbackDepth || !Scene.CanMutate()) return false;
        const auto value = Find(entity, id); if (!value || value->Type->Owner != owner) return false;
        entity.GetComponent<NativeComponents>().Values.erase(id); return true;
    }
    void Destroy(Entity entity) override {
        if (entity.HasComponent<NativeComponents>()) {
            CallbackScope callback(State->CallbackDepth);
            auto values = Snapshot();
            std::erase_if(values, [&](const auto& value) { return value->Handle != static_cast<entt::entity>(entity); });
            Release(std::move(values));
            Scene.GetRegistry().remove<NativeComponents>(entity);
        }
    }
    void Release(std::vector<std::shared_ptr<Payload>> values) {
        while (!values.empty()) {
            auto value = std::move(values.back()); values.pop_back();
            if (Scene.GetRegistry().valid(value->Handle) && Scene.GetRegistry().all_of<NativeComponents>(value->Handle)) {
                auto& entries = Scene.GetRegistry().get<NativeComponents>(value->Handle).Values;
                const auto found = entries.find(value->Type->Id);
                if (found != entries.end() && found->second == value) entries.erase(found);
            }
            value.reset();
        }
    }
    void Clear() override {
        Running = false;
        DebugLines.clear();
        CallbackScope callback(State->CallbackDepth);
        Release(Snapshot());
        Scene.GetRegistry().clear<NativeComponents>();
        Faulted = false;
    }
    void RollbackOwner(std::uint64_t owner) {
        CallbackScope callback(State->CallbackDepth);
        auto values = Snapshot(); std::erase_if(values, [&](const auto& value) { return value->Type->Owner != owner; });
        Release(std::move(values));
        std::erase_if(TypePins, [&](const auto& item) { return item.second->Owner == owner; });
        DebugLines.erase(owner);
    }
    bool CanCopy(Entity entity) const override {
        if (!entity.HasComponent<NativeComponents>()) return true;
        for (const auto& [id, payload] : entity.GetComponent<NativeComponents>().Values)
            if (!payload->Type->Active || !State->Access(payload->Type->Owner)) return false;
        return true;
    }
    bool Copy(Entity destination, const SceneExtension& extension, Entity source,
              const std::unordered_map<std::uint64_t, std::uint64_t>& remap) override {
        const auto* other = dynamic_cast<const PluginScene*>(&extension);
        if (!other || !CanCopy(source) || !Scene.CanMutate()) return false;
        if (!source.HasComponent<NativeComponents>()) return true;
        std::vector<SDK::EntityRemap> mapping;
        for (const auto& [from, to] : remap) mapping.push_back({from, to});
        std::vector<std::shared_ptr<Payload>> sources;
        for (const auto& [id, payload] : source.GetComponent<NativeComponents>().Values) sources.push_back(payload);
        CallbackScope callback(State->CallbackDepth);
        for (const auto& value : sources) {
            auto clone = std::make_shared<Payload>(); clone->Type = value->Type; clone->Entity = Ref(destination); clone->Handle = destination;
            if (!Checked([&] { clone->Data = value->Type->Hooks.Clone(value->Type->Hooks.User, value->Data, clone->Entity, mapping.data(), static_cast<std::uint32_t>(mapping.size())); return clone->Data != nullptr; }) ||
                !clone->Type->Active || !State->Access(clone->Type->Owner) || !destination) return false;
            Publish(destination, clone->Type->Id, clone);
            if (Running && !Transactions) StartValue(clone);
        }
        return true;
    }
    bool Serialize(Entity entity, std::ostream& output) const override {
        if (!entity.HasComponent<NativeComponents>()) return true;
        auto values = entity.GetComponent<NativeComponents>().Values;
        CallbackScope callback(State->CallbackDepth);
        for (const auto& [id, value] : values) {
            if (!value->Type->Active || !State->Access(value->Type->Owner)) return false;
            ExtensionDocument document{id, value->Type->Hooks.Schema, value->Type->Hooks.Required, value->Type->Hooks.ContainsEntityReferences};
            if (!Checked([&] { return value->Type->Hooks.Serialize(value->Type->Hooks.User, value->Data,
                [](void* sink, const char* bytes, std::uint32_t count) -> bool {
                    return Checked([&] { if (!bytes && count) return false; if (count) static_cast<std::string*>(sink)->append(bytes, count); return true; });
                }, &document.Payload); })) return false;
            WriteExtensionDocument(output, document);
        }
        return true;
    }
    bool Deserialize(Entity entity, const std::string& section, const std::vector<std::string>& lines) override {
        ExtensionDocument document;
        if (!ParseExtensionDocument(section, lines, document)) return false;
        const auto type = State->Types.find(document.TypeId);
        if (type == State->Types.end()) return false;
        const auto& hooks = type->second->Hooks;
        if (document.Schema != hooks.Schema || document.Required != hooks.Required || document.EntityReferences != hooks.ContainsEntityReferences) return false;
        return Set(type->second->Owner, entity, document.TypeId, document.Payload);
    }
    bool Ready(std::vector<std::string>& errors) const override {
        bool ready = !Faulted;
        for (const auto& value : Snapshot()) if (!value->Type->Active || !State->Access(value->Type->Owner)) ready = false;
        for (auto entity : Scene.GetRegistry().view<PassiveExtensionComponent>())
            for (const auto& section : Scene.GetRegistry().get<PassiveExtensionComponent>(entity).Sections) {
                ExtensionDocument document;
                if (ParseExtensionDocument(section.SectionName, section.Lines, document) && State->Types.contains(document.TypeId)) ready = false;
            }
        if (!ready) errors.push_back("Native plugin data is inactive, incompatible or faulted");
        return ready;
    }
    void StartValue(const std::shared_ptr<Payload>& value) {
        if (value->Started || !value->Type->Active || !State->Access(value->Type->Owner)) return;
        value->Started = true;
        if (value->Type->Hooks.Start && !Checked([&] { value->Type->Hooks.Start(value->Type->Hooks.User, value->Data, value->Entity); return true; })) Faulted = true;
    }
    void Start() override {
        if (Running) return;
        Running = true;
        CallbackScope callback(State->CallbackDepth);
        for (const auto& value : Snapshot()) { StartValue(value); if (Faulted) break; }
    }
    void Stop() override {
        Running = false;
        DebugLines.clear();
        CallbackScope callback(State->CallbackDepth);
        const auto values = Snapshot();
        for (auto it = values.rbegin(); it != values.rend(); ++it) if (const auto& value = *it; value->Started) {
            value->Started = false;
            if (value->Type->Hooks.Stop && !Checked([&] { value->Type->Hooks.Stop(value->Type->Hooks.User, value->Data, value->Entity); return true; })) Faulted = true;
        }
    }
    void Update(ExtensionPhase phase, float dt) override {
        if (!Running || Faulted) return;
        if (phase == ExtensionPhase::Frame) DebugLines.clear();
        State->Drain();
        CallbackScope callback(State->CallbackDepth);
        for (const auto& value : Snapshot()) {
            if (!value->Started || !value->Type->Active || !State->Access(value->Type->Owner) || !value->Type->Hooks.Update) continue;
            if (!Checked([&] { value->Type->Hooks.Update(value->Type->Hooks.User, value->Data, value->Entity, static_cast<SDK::Phase>(phase), dt); return true; })) { Faulted = true; break; }
        }
    }
    void ExtractDebug(std::vector<ExtensionDebugLine>& output) const override {
        for (const auto& [owner, lines] : DebugLines) if (State->Access(owner)) output.insert(output.end(), lines.begin(), lines.end());
    }
    void BeginTransaction() override { ++Transactions; }
    bool EndTransaction(bool commit) override {
        if (!Transactions) return false;
        --Transactions;
        if (commit && !Transactions && Running) {
            CallbackScope callback(State->CallbackDepth);
            for (const auto& value : Snapshot()) { StartValue(value); if (Faulted) break; }
        }
        return !Faulted;
    }
};
PluginServiceSession::State* Access(void* user, std::uint64_t owner) {
    auto* state = static_cast<PluginServiceSession::State*>(user); return state && state->Access(owner) ? state : nullptr;
}

} // namespace
void PluginServiceSession::State::StopOwner(std::uint64_t owner) {
    const auto found = Owners.find(owner);
    const bool initialized = found != Owners.end() && found->second->Initialized;
    if (found != Owners.end()) { found->second->Active = false; found->second->Completions.Invalidate(); }
    for (auto& [id, type] : Types) if (type->Owner == owner) type->Active = false;
    for (;;) {
        const auto it = std::find_if(Jobs.begin(), Jobs.end(), [&](const auto& entry) { return entry.second->Owner == owner; });
        if (it == Jobs.end()) break;
        auto job = std::move(it->second); Jobs.erase(it); job->Handle.Cancel(); job->Handle.Wait();
    }
    if (!initialized) {
        const auto scenes = Scenes;
        for (const auto& weak : scenes) if (auto scene = std::dynamic_pointer_cast<PluginScene>(weak.lock())) scene->RollbackOwner(owner);
    }
    Owners.erase(owner);
}
namespace {
Entity Find(SDK::EntityRef ref) {
    auto* scene = SceneData::FindInstance(ref.Scene); return scene ? scene->GetEntityByUUID(UUID(ref.Entity)) : Entity{};
}
std::shared_ptr<PluginScene> Pool(Entity entity) {
    return entity ? std::dynamic_pointer_cast<PluginScene>(entity.GetSceneData()->GetExtension(ExtensionKey)) : nullptr;
}
bool OwnsType(PluginServiceSession::State& state, std::uint64_t caller, std::uint64_t typeOwner) {
    const auto callerId = Registry::PluginIdFor(state.Registrations, caller);
    return !callerId.empty() && callerId == Registry::PluginIdFor(state.Registrations, typeOwner);
}
bool RegisterType(PluginServiceSession::State& state, std::uint64_t owner, const SDK::ComponentType* hooks) {
    if (!hooks || hooks->StructSize != sizeof(*hooks) || !hooks->TypeId || !hooks->Schema || (hooks->User && !hooks->DestroyUser) || !hooks->Create || !hooks->Destroy || !hooks->Serialize || !hooks->Clone || state.CallbackDepth) return false;
    const std::string id = hooks->TypeId;
    const auto plugin = Registry::PluginIdFor(state.Registrations, owner);
    if (plugin.empty() || !id.starts_with(plugin + "/") || id.size() <= plugin.size() + 1 || state.Types.contains(id)) return false;
    const auto context = state.EnsureOwner(owner); if (!context) return false;
    auto type = std::make_shared<NativeType>(); type->Code = context->Code; type->Id = id; type->Hooks = *hooks; type->Hooks.TypeId = type->Id.c_str(); type->Owner = owner;
    struct Token { std::weak_ptr<PluginServiceSession::State> State; std::shared_ptr<NativeType> Type; };
    auto token = std::make_unique<Token>(Token{state.weak_from_this(), type});
    state.Types.emplace(id, type);
    bool registered = false;
    try { registered = Registry::RegisterFor(state.Registrations, owner, ("kite.native.type/" + id).c_str(), token.get(), [](void* value) {
        std::unique_ptr<Token> token(static_cast<Token*>(value)); token->Type->Active = false;
        if (auto state = token->State.lock()) { const auto found = state->Types.find(token->Type->Id); if (found != state->Types.end() && found->second == token->Type) state->Types.erase(found); }
    }); } catch (...) { state.Types.erase(id); throw; }
    if (!registered) { state.Types.erase(id); return false; }
    type->OwnsUser = true; token.release(); return true;
}

bool IsFiniteFloat3(const float* p) {
    return p && std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

bool IsFiniteQuat4(const float* q) {
    return q && std::isfinite(q[0]) && std::isfinite(q[1]) && std::isfinite(q[2]) && std::isfinite(q[3]) &&
           (q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]) > 1e-8f;
}

SDK::PhysicsStatus ValidatePhysicsSceneCall(void* user,
                                            std::uint64_t owner,
                                            std::uint64_t sceneId,
                                            SceneData*& outSceneData,
                                            Scene*& outRuntimeScene,
                                            PhysicsScene*& outPhysics) {
    outSceneData = nullptr;
    outRuntimeScene = nullptr;
    outPhysics = nullptr;
    auto* state = static_cast<PluginServiceSession::State*>(user);
    if (!state) return SDK::PhysicsStatus::InactiveScope;
    if (state->Thread != std::this_thread::get_id() || JobSystem::GetActiveTaskDepth() != 0)
        return SDK::PhysicsStatus::WrongThread;
    if (!state->Alive || !Registry::OwnerIsActive(state->Registrations, owner))
        return SDK::PhysicsStatus::InactiveScope;
    outSceneData = SceneData::FindInstance(sceneId);
    outRuntimeScene = outSceneData ? outSceneData->GetRuntimeScene() : nullptr;
    if (!outSceneData || !outRuntimeScene)
        return SDK::PhysicsStatus::SceneMismatchOrReloaded;
    outPhysics = outRuntimeScene->GetPhysicsScene();
    if (!outPhysics)
        return SDK::PhysicsStatus::NoBody;
    return SDK::PhysicsStatus::Ok;
}

SDK::PhysicsStatus ValidatePhysicsBodyCall(void* user,
                                           std::uint64_t owner,
                                           SDK::EntityRef ref,
                                           PhysicsScene*& outPhysics,
                                           PhysicsBodyHandle& outBody,
                                           bool requireMovable = false) {
    SceneData* sceneData = nullptr;
    Scene* runtimeScene = nullptr;
    const auto status = ValidatePhysicsSceneCall(user, owner, ref.Scene, sceneData, runtimeScene, outPhysics);
    if (status != SDK::PhysicsStatus::Ok) return status;
    Entity entity = ref.Entity ? sceneData->GetEntityByUUID(UUID(ref.Entity)) : Entity{};
    if (!entity) return SDK::PhysicsStatus::StaleEntity;
    if (!entity.HasComponent<RigidBody3D>()) return SDK::PhysicsStatus::NoBody;
    const auto& rb = entity.GetComponent<RigidBody3D>();
    outBody = rb.RuntimeBodyID;
    if (outBody.IsInvalid() || !outPhysics->IsBodyAlive(outBody))
        return SDK::PhysicsStatus::NoBody;
    if (requireMovable && rb.MotionType == BodyMotionType::Static)
        return SDK::PhysicsStatus::InvalidArgument;
    return SDK::PhysicsStatus::Ok;
}

void FillRayHitPOD(std::uint64_t sceneId, SceneData& sceneData, const RayCastHit& src, SDK::PhysicsRayHitPOD& dst) {
    dst = {};
    dst.StructSize = sizeof(SDK::PhysicsRayHitPOD);
    dst.Version = SDK::Version;
    const Entity hitEntity = ScenePhysicsBridge::FindEntityByBodyID(sceneData, src.HitBodyID);
    dst.HitEntity = hitEntity ? SDK::EntityRef{ sceneId, static_cast<std::uint64_t>(hitEntity.GetUUID()) }
                              : SDK::EntityRef{ 0, 0 };
    dst.Position[0] = src.Position.x;
    dst.Position[1] = src.Position.y;
    dst.Position[2] = src.Position.z;
    dst.Normal[0] = src.Normal.x;
    dst.Normal[1] = src.Normal.y;
    dst.Normal[2] = src.Normal.z;
    dst.Distance = src.Distance;
    dst.SubShapeIndex = src.SubShapeIndex;
    dst.SurfaceTagId = src.SurfaceTagId;
    dst.IsTrigger = src.IsTrigger ? 1u : 0u;
}

PhysicsQueryFilter BuildPhysicsQueryFilter(SceneData& sceneData,
                                           std::uint64_t sceneId,
                                           std::uint32_t layerMask,
                                           bool ignoreTriggers,
                                           SDK::EntityRef ignoreEntity,
                                           PhysicsBodyHandle& outIgnoreHandle) {
    outIgnoreHandle = {};
    if (ignoreEntity.Scene == sceneId && ignoreEntity.Entity != 0) {
        if (Entity ignoreEnt = sceneData.GetEntityByUUID(UUID(ignoreEntity.Entity));
            ignoreEnt && ignoreEnt.HasComponent<RigidBody3D>()) {
            outIgnoreHandle = ignoreEnt.GetComponent<RigidBody3D>().RuntimeBodyID;
        }
    }
    PhysicsQueryFilter filter;
    filter.LayerMask = layerMask;
    filter.TriggerMode = ignoreTriggers ? QueryTriggerMode::Ignore : QueryTriggerMode::Include;
    if (outIgnoreHandle.IsValid()) {
        filter.IgnoreBodies = std::span<const PhysicsBodyHandle>(&outIgnoreHandle, 1);
    }
    return filter;
}
}

PluginServiceSession::PluginServiceSession(Registry& registry) : m_State(std::make_shared<State>()) { m_State->Registrations = registry.GetState(); }
PluginServiceSession::~PluginServiceSession() { Stop(); }
bool PluginServiceSession::Bind(std::string& error) {
    error.clear();
    if (m_State->Alive || m_State->Thread != std::this_thread::get_id()) { error = "Native services require one owner-thread session"; return false; }
    SDK::RuntimeServices api{};
    api.StructSize = sizeof(api); api.Version = SDK::Version; api.SdkFingerprint = KITE_PLUGIN_SDK_FINGERPRINT; api.User = m_State.get();
    api.Address = [](void* user, std::uint64_t owner, SDK::ServiceAddress service, std::uint64_t sceneId) -> const void* {
        auto* state = Access(user, owner); if (!state) return nullptr;
        auto* scene = SceneData::FindInstance(sceneId);
        switch (service) {
        case SDK::ServiceAddress::Project: return Project::GetActive().get();
        case SDK::ServiceAddress::Jobs: return JobSystem::GetScheduler();
        case SDK::ServiceAddress::Physics: return scene && scene->GetRuntimeScene() ? scene->GetRuntimeScene()->GetPhysicsScene() : nullptr;
        case SDK::ServiceAddress::Renderer: return scene ? scene->GetExtension(ExtensionKey).get() : nullptr;
        case SDK::ServiceAddress::Components: return scene ? &scene->GetRegistry() : nullptr;
        } return nullptr;
    };
    api.RegisterComponent = [](void* user, std::uint64_t owner, const SDK::ComponentType* type) -> bool {
        return Checked([&] { auto* state = Access(user, owner); return state && RegisterType(*state, owner, type); });
    };
    api.GetTransform = [](void* user, std::uint64_t owner, SDK::EntityRef ref, SDK::Transform* output) -> bool {
        return Checked([&] { if (!Access(user, owner) || !output) return false; auto entity = Find(ref); if (!entity || !entity.HasComponent<TransformComponent>()) return false;
            const auto& value = entity.GetComponent<TransformComponent>();
            *output = {{value.Translation.x, value.Translation.y, value.Translation.z}, {value.Rotation.w, value.Rotation.x, value.Rotation.y, value.Rotation.z}, {value.Scale.x, value.Scale.y, value.Scale.z}}; return true; });
    };
    api.SetTransform = [](void* user, std::uint64_t owner, SDK::EntityRef ref, const SDK::Transform* input) -> bool {
        return Checked([&] { if (!Access(user, owner) || !input) return false; auto entity = Find(ref); if (!entity || !entity.HasComponent<TransformComponent>()) return false;
            for (float v : input->Position) if (!std::isfinite(v)) return false;
            for (float v : input->Rotation) if (!std::isfinite(v)) return false;
            for (float v : input->Scale) if (!std::isfinite(v)) return false;
            return entity.GetSceneData()->SetLocalTransform(entity,
                {input->Position[0], input->Position[1], input->Position[2]},
                {input->Rotation[0], input->Rotation[1], input->Rotation[2], input->Rotation[3]},
                {input->Scale[0], input->Scale[1], input->Scale[2]}); });
    };
    api.GetLinearVelocity = [](void* user, std::uint64_t owner, SDK::EntityRef ref, float* output) -> bool {
        return Checked([&] { if (!Access(user, owner) || !output) return false; auto entity = Find(ref);
            auto* scene = entity.GetScene(); auto* physics = scene ? scene->GetPhysicsScene() : nullptr;
            if (!physics || !entity.HasComponent<RigidBody3D>()) return false;
            const auto body = entity.GetComponent<RigidBody3D>().RuntimeBodyID; if (!physics->IsBodyValid(body)) return false;
            const auto velocity = physics->GetLinearVelocity(body); output[0] = velocity.x; output[1] = velocity.y; output[2] = velocity.z; return true; });
    };
    api.SetLinearVelocity = [](void* user, std::uint64_t owner, SDK::EntityRef ref, const float* input) -> bool {
        return Checked([&] { if (!Access(user, owner) || !input || !std::isfinite(input[0]) || !std::isfinite(input[1]) || !std::isfinite(input[2])) return false; auto entity = Find(ref);
            auto* scene = entity.GetScene(); auto* physics = scene ? scene->GetPhysicsScene() : nullptr;
            if (!physics || !entity.HasComponent<RigidBody3D>()) return false;
            const auto body = entity.GetComponent<RigidBody3D>().RuntimeBodyID; if (!physics->IsBodyValid(body)) return false;
            physics->SetLinearVelocity(body, {input[0], input[1], input[2]}); return true; });
    };
    api.SetComponent = [](void* user, std::uint64_t owner, SDK::EntityRef ref, const char* id, const char* payload, std::uint32_t bytes) -> bool {
        return Checked([&] { auto* state = Access(user, owner); if (!state || !id || (!payload && bytes)) return false; auto entity = Find(ref); auto pool = Pool(entity);
            const auto type = state->Types.find(id);
            return pool && type != state->Types.end() && OwnsType(*state, owner, type->second->Owner) &&
                pool->Set(type->second->Owner, entity, id, bytes ? std::string(payload, bytes) : std::string{}); });
    };
    api.GetComponent = [](void* user, std::uint64_t owner, SDK::EntityRef ref, const char* id) -> void* {
        try { auto* state = Access(user, owner); if (!state || !id) return nullptr; auto entity = Find(ref); auto pool = Pool(entity); const auto value = pool ? pool->Find(entity, id) : nullptr;
            return value && OwnsType(*state, owner, value->Type->Owner) && value->Type->Active ? value->Data : nullptr; } catch (...) { return nullptr; }
    };
    api.RemoveComponent = [](void* user, std::uint64_t owner, SDK::EntityRef ref, const char* id) -> bool {
        return Checked([&] { auto* state = Access(user, owner); if (!state || !id) return false; auto entity = Find(ref); auto pool = Pool(entity);
            const auto value = pool ? pool->Find(entity, id) : nullptr;
            return value && OwnsType(*state, owner, value->Type->Owner) && pool->Remove(value->Type->Owner, entity, id); });
    };
    api.SubmitJob = [](void* user, std::uint64_t owner, std::uint64_t scene, void (*work)(void*), void (*complete)(void*), void* data, void (*destroy)(void*)) -> bool {
        return Checked([&] { auto* state = Access(user, owner); if (!state || !work || !destroy || !SceneData::FindInstance(scene) || !JobSystem::IsInitialized()) return false;
            if (!state->AcceptJobs) return false;
            auto context = state->EnsureOwner(owner); if (!context) return false;
            auto job = std::make_unique<PluginJob>(); job->Code = context->Code; job->Owner = owner; job->Scene = scene; job->Data = data; job->Complete = complete;
            auto* pending = job.get();
            const auto id = state->NextJob++; state->Jobs.emplace(id, std::move(job));
            try { pending->Handle = JobSystem::Dispatch([pending, work] { pending->Succeeded = Checked([&] { work(pending->Data); return true; }); }); }
            catch (...) { state->Jobs.erase(id); throw; }
            if (!pending->Handle.IsValid()) { state->Jobs.erase(id); return false; }
            pending->Destroy = destroy; return true; });
    };
    api.DebugLine = [](void* user, std::uint64_t owner, std::uint64_t sceneId, const float* from, const float* to, const float* color) -> bool {
        return Checked([&] {
            auto* state = Access(user, owner); auto* scene = state ? SceneData::FindInstance(sceneId) : nullptr;
            if (!scene || !from || !to || !color) return false;
            auto pool = std::dynamic_pointer_cast<PluginScene>(scene->GetExtension(ExtensionKey)); if (!pool) return false;
            auto& lines = pool->DebugLines[owner]; if (lines.size() >= 4096) return false;
            ExtensionDebugLine line; line.CodeLease = Registry::LeaseFor(state->Registrations, owner); if (!line.CodeLease) return false;
            for (std::size_t i = 0; i < 3; ++i) { if (!std::isfinite(from[i]) || !std::isfinite(to[i])) return false; line.From[i] = from[i]; line.To[i] = to[i]; }
            for (std::size_t i = 0; i < 4; ++i) { if (!std::isfinite(color[i])) return false; line.Color[i] = std::clamp(color[i], 0.0f, 1.0f); }
            lines.push_back(std::move(line)); return true;
        });
    };
    api.Log = [](void* user, std::uint64_t owner, const char* text) { Checked([&] { if (Access(user, owner) && text) KITE_INFO("[Plugin {0}] {1}", owner, text); return true; }); };
    m_State->SimScaleService = {};
    m_State->SimScaleService.StructSize = sizeof(SDK::SimulationScaleService);
    m_State->SimScaleService.Version = SDK::Version;
    m_State->SimScaleService.SdkFingerprint = KITE_PLUGIN_SDK_FINGERPRINT;
    m_State->SimScaleService.User = m_State.get();
    m_State->SimScaleService.QueryEntity = [](void* user, std::uint64_t owner, SDK::EntityRef ref, SDK::SimulationScaleQueryResult* out) -> SDK::SimulationScaleStatus {
        if (!out) return SDK::SimulationScaleStatus::InvalidArgument;
        if ((out->Version != 0 && out->Version != SDK::Version) ||
            (out->StructSize != 0 && out->StructSize < sizeof(SDK::SimulationScaleQueryResult))) {
            out->Status = SDK::SimulationScaleStatus::UnsupportedVersion;
            return SDK::SimulationScaleStatus::UnsupportedVersion;
        }
        *out = {};
        out->StructSize = sizeof(*out);
        out->Version = SDK::Version;
        auto* state = static_cast<PluginServiceSession::State*>(user);
        if (!state) {
            out->Status = SDK::SimulationScaleStatus::InactiveScope;
            return SDK::SimulationScaleStatus::InactiveScope;
        }
        if (state->Thread != std::this_thread::get_id() || JobSystem::GetActiveTaskDepth() != 0) {
            out->Status = SDK::SimulationScaleStatus::WrongThread;
            return SDK::SimulationScaleStatus::WrongThread;
        }
        if (!state->Alive || !Registry::OwnerIsActive(state->Registrations, owner)) {
            out->Status = SDK::SimulationScaleStatus::InactiveScope;
            return SDK::SimulationScaleStatus::InactiveScope;
        }
        SceneData* sceneData = SceneData::FindInstance(ref.Scene);
        Scene* runtimeScene = sceneData ? sceneData->GetRuntimeScene() : nullptr;
        if (!sceneData || !runtimeScene) {
            out->Status = SDK::SimulationScaleStatus::SceneMismatchOrReloaded;
            return SDK::SimulationScaleStatus::SceneMismatchOrReloaded;
        }
        Entity entity = ref.Entity ? sceneData->GetEntityByUUID(UUID(ref.Entity)) : Entity{};
        if (!entity) {
            out->Status = SDK::SimulationScaleStatus::StaleEntity;
            return SDK::SimulationScaleStatus::StaleEntity;
        }
        const SimulationDecision decision = runtimeScene->GetSimulationDecision(entity);
        auto mapTier = [](SimulationTier tier) -> SDK::SimulationTier {
            switch (tier) {
            case SimulationTier::Full: return SDK::SimulationTier::Full;
            case SimulationTier::Near: return SDK::SimulationTier::Near;
            case SimulationTier::Far: return SDK::SimulationTier::Far;
            case SimulationTier::Dormant: return SDK::SimulationTier::Dormant;
            }
            return SDK::SimulationTier::Full;
        };
        auto mapReason = [](SimulationTierReason reason) -> SDK::SimulationTierReason {
            switch (reason) {
            case SimulationTierReason::NoPolicy: return SDK::SimulationTierReason::NoPolicy;
            case SimulationTierReason::OptedOut: return SDK::SimulationTierReason::OptedOut;
            case SimulationTierReason::AuthoredPin: return SDK::SimulationTierReason::AuthoredPin;
            case SimulationTierReason::ProtectedWork: return SDK::SimulationTierReason::ProtectedWork;
            case SimulationTierReason::NoObserver: return SDK::SimulationTierReason::NoObserver;
            case SimulationTierReason::AuthoredOverride: return SDK::SimulationTierReason::AuthoredOverride;
            case SimulationTierReason::Distance: return SDK::SimulationTierReason::Distance;
            case SimulationTierReason::Inactive: return SDK::SimulationTierReason::Inactive;
            case SimulationTierReason::ExplicitWake: return SDK::SimulationTierReason::ExplicitWake;
            }
            return SDK::SimulationTierReason::NoPolicy;
        };
        out->Tier = mapTier(decision.Tier);
        out->Reason = mapReason(decision.Reason);
        if (decision.Reason == SimulationTierReason::Inactive) {
            out->ActivityState = SDK::SimulationActivityState::Inactive;
        } else if (decision.Tier == SimulationTier::Dormant) {
            out->ActivityState = SDK::SimulationActivityState::Dormant;
        } else if (decision.IntervalTicks > 1) {
            out->ActivityState = SDK::SimulationActivityState::Throttled;
        } else {
            out->ActivityState = SDK::SimulationActivityState::Active;
        }
        out->IntervalTicks = decision.IntervalTicks;
        out->MaxDeferralTicks = decision.MaxDeferralTicks;
        out->Priority = decision.Priority;
        out->CommittedTick = runtimeScene->GetLastCommittedTickId();
        out->SinceTick = decision.SinceTick;
        out->Status = SDK::SimulationScaleStatus::Ok;
        return SDK::SimulationScaleStatus::Ok;
    };
    m_State->PhysicsApi = {};
    m_State->PhysicsApi.StructSize = sizeof(SDK::PhysicsService);
    m_State->PhysicsApi.Version = SDK::Version;
    m_State->PhysicsApi.SdkFingerprint = KITE_PLUGIN_SDK_FINGERPRINT;
    m_State->PhysicsApi.User = m_State.get();
    m_State->PhysicsApi.AddForce = [](void* user, std::uint64_t owner, SDK::EntityRef entity, const float* force3) -> SDK::PhysicsStatus {
        if (!IsFiniteFloat3(force3)) return SDK::PhysicsStatus::InvalidArgument;
        PhysicsScene* physics = nullptr; PhysicsBodyHandle body{};
        const auto s = ValidatePhysicsBodyCall(user, owner, entity, physics, body);
        if (s != SDK::PhysicsStatus::Ok) return s;
        physics->AddForce(body, { force3[0], force3[1], force3[2] });
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.AddForceAtPosition = [](void* user, std::uint64_t owner, SDK::EntityRef entity, const float* force3, const float* worldPos3) -> SDK::PhysicsStatus {
        if (!IsFiniteFloat3(force3) || !IsFiniteFloat3(worldPos3)) return SDK::PhysicsStatus::InvalidArgument;
        PhysicsScene* physics = nullptr; PhysicsBodyHandle body{};
        const auto s = ValidatePhysicsBodyCall(user, owner, entity, physics, body);
        if (s != SDK::PhysicsStatus::Ok) return s;
        physics->AddForceAtPosition(body, { force3[0], force3[1], force3[2] }, { worldPos3[0], worldPos3[1], worldPos3[2] });
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.AddTorque = [](void* user, std::uint64_t owner, SDK::EntityRef entity, const float* torque3) -> SDK::PhysicsStatus {
        if (!IsFiniteFloat3(torque3)) return SDK::PhysicsStatus::InvalidArgument;
        PhysicsScene* physics = nullptr; PhysicsBodyHandle body{};
        const auto s = ValidatePhysicsBodyCall(user, owner, entity, physics, body);
        if (s != SDK::PhysicsStatus::Ok) return s;
        physics->AddTorque(body, { torque3[0], torque3[1], torque3[2] });
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.AddImpulse = [](void* user, std::uint64_t owner, SDK::EntityRef entity, const float* impulse3) -> SDK::PhysicsStatus {
        if (!IsFiniteFloat3(impulse3)) return SDK::PhysicsStatus::InvalidArgument;
        PhysicsScene* physics = nullptr; PhysicsBodyHandle body{};
        const auto s = ValidatePhysicsBodyCall(user, owner, entity, physics, body);
        if (s != SDK::PhysicsStatus::Ok) return s;
        physics->AddLinearImpulse(body, { impulse3[0], impulse3[1], impulse3[2] });
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.AddImpulseAtPosition = [](void* user, std::uint64_t owner, SDK::EntityRef entity, const float* impulse3, const float* worldPos3) -> SDK::PhysicsStatus {
        if (!IsFiniteFloat3(impulse3) || !IsFiniteFloat3(worldPos3)) return SDK::PhysicsStatus::InvalidArgument;
        PhysicsScene* physics = nullptr; PhysicsBodyHandle body{};
        const auto s = ValidatePhysicsBodyCall(user, owner, entity, physics, body);
        if (s != SDK::PhysicsStatus::Ok) return s;
        physics->AddImpulseAtPosition(body, { impulse3[0], impulse3[1], impulse3[2] }, { worldPos3[0], worldPos3[1], worldPos3[2] });
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.AddAngularImpulse = [](void* user, std::uint64_t owner, SDK::EntityRef entity, const float* angularImpulse3) -> SDK::PhysicsStatus {
        if (!IsFiniteFloat3(angularImpulse3)) return SDK::PhysicsStatus::InvalidArgument;
        PhysicsScene* physics = nullptr; PhysicsBodyHandle body{};
        const auto s = ValidatePhysicsBodyCall(user, owner, entity, physics, body);
        if (s != SDK::PhysicsStatus::Ok) return s;
        physics->AddAngularImpulse(body, { angularImpulse3[0], angularImpulse3[1], angularImpulse3[2] });
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.MoveKinematic = [](void* user, std::uint64_t owner, SDK::EntityRef entity, const float* targetPos3, const float* targetRotWxyz4, float deltaTime) -> SDK::PhysicsStatus {
        if (!IsFiniteFloat3(targetPos3) || !IsFiniteQuat4(targetRotWxyz4) || !std::isfinite(deltaTime) || deltaTime <= 0.0f)
            return SDK::PhysicsStatus::InvalidArgument;
        PhysicsScene* physics = nullptr; PhysicsBodyHandle body{};
        const auto s = ValidatePhysicsBodyCall(user, owner, entity, physics, body, /*requireMovable=*/true);
        if (s != SDK::PhysicsStatus::Ok) return s;
        const glm::quat rot(targetRotWxyz4[0], targetRotWxyz4[1], targetRotWxyz4[2], targetRotWxyz4[3]);
        physics->MoveKinematic(body, { targetPos3[0], targetPos3[1], targetPos3[2] }, rot, deltaTime);
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.GetLinearVelocity = [](void* user, std::uint64_t owner, SDK::EntityRef entity, float* outVel3) -> SDK::PhysicsStatus {
        if (!outVel3) return SDK::PhysicsStatus::InvalidArgument;
        PhysicsScene* physics = nullptr; PhysicsBodyHandle body{};
        const auto s = ValidatePhysicsBodyCall(user, owner, entity, physics, body);
        if (s != SDK::PhysicsStatus::Ok) return s;
        const glm::vec3 vel = physics->GetLinearVelocity(body);
        outVel3[0] = vel.x; outVel3[1] = vel.y; outVel3[2] = vel.z;
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.SetLinearVelocity = [](void* user, std::uint64_t owner, SDK::EntityRef entity, const float* vel3) -> SDK::PhysicsStatus {
        if (!IsFiniteFloat3(vel3)) return SDK::PhysicsStatus::InvalidArgument;
        PhysicsScene* physics = nullptr; PhysicsBodyHandle body{};
        const auto s = ValidatePhysicsBodyCall(user, owner, entity, physics, body);
        if (s != SDK::PhysicsStatus::Ok) return s;
        physics->SetLinearVelocity(body, { vel3[0], vel3[1], vel3[2] });
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.GetAngularVelocity = [](void* user, std::uint64_t owner, SDK::EntityRef entity, float* outVel3) -> SDK::PhysicsStatus {
        if (!outVel3) return SDK::PhysicsStatus::InvalidArgument;
        PhysicsScene* physics = nullptr; PhysicsBodyHandle body{};
        const auto s = ValidatePhysicsBodyCall(user, owner, entity, physics, body);
        if (s != SDK::PhysicsStatus::Ok) return s;
        const glm::vec3 vel = physics->GetAngularVelocity(body);
        outVel3[0] = vel.x; outVel3[1] = vel.y; outVel3[2] = vel.z;
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.SetAngularVelocity = [](void* user, std::uint64_t owner, SDK::EntityRef entity, const float* vel3) -> SDK::PhysicsStatus {
        if (!IsFiniteFloat3(vel3)) return SDK::PhysicsStatus::InvalidArgument;
        PhysicsScene* physics = nullptr; PhysicsBodyHandle body{};
        const auto s = ValidatePhysicsBodyCall(user, owner, entity, physics, body);
        if (s != SDK::PhysicsStatus::Ok) return s;
        physics->SetAngularVelocity(body, { vel3[0], vel3[1], vel3[2] });
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.CastRay = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                      const float* origin3, const float* dir3, float maxDistance,
                                      std::uint32_t layerMask, bool ignoreTriggers,
                                      SDK::EntityRef ignoreEntity, SDK::PhysicsRayHitPOD* outHit, bool* outHasHit) -> SDK::PhysicsStatus {
        if (!IsFiniteFloat3(origin3) || !IsFiniteFloat3(dir3) || !std::isfinite(maxDistance) || maxDistance <= 0.0f || !outHasHit)
            return SDK::PhysicsStatus::InvalidArgument;
        if (outHit && ((outHit->Version != 0 && outHit->Version != SDK::Version) ||
                       (outHit->StructSize != 0 && outHit->StructSize < sizeof(SDK::PhysicsRayHitPOD)))) {
            return SDK::PhysicsStatus::UnsupportedVersion;
        }
        *outHasHit = false;
        SceneData* sceneData = nullptr; Scene* runtimeScene = nullptr; PhysicsScene* physics = nullptr;
        const auto s = ValidatePhysicsSceneCall(user, owner, sceneId, sceneData, runtimeScene, physics);
        if (s != SDK::PhysicsStatus::Ok) return s;
        PhysicsBodyHandle ignoreBodyHandle{};
        const PhysicsQueryFilter filter = BuildPhysicsQueryFilter(
            *sceneData, sceneId, layerMask, ignoreTriggers, ignoreEntity, ignoreBodyHandle);
        RayCastHit hit;
        const bool hasHit = physics->CastRay(
            { origin3[0], origin3[1], origin3[2] },
            { dir3[0], dir3[1], dir3[2] },
            maxDistance, hit, filter);
        *outHasHit = hasHit;
        if (hasHit && outHit) {
            FillRayHitPOD(sceneId, *sceneData, hit, *outHit);
        }
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.SphereCast = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                         const float* origin3, float radius, const float* dir3, float maxDistance,
                                         std::uint32_t layerMask, bool ignoreTriggers,
                                         SDK::EntityRef ignoreEntity, SDK::PhysicsRayHitPOD* outHit, bool* outHasHit) -> SDK::PhysicsStatus {
        if (!IsFiniteFloat3(origin3) || !IsFiniteFloat3(dir3) || !std::isfinite(radius) || radius <= 0.0f ||
            !std::isfinite(maxDistance) || maxDistance <= 0.0f || !outHasHit)
            return SDK::PhysicsStatus::InvalidArgument;
        if (outHit && ((outHit->Version != 0 && outHit->Version != SDK::Version) ||
                       (outHit->StructSize != 0 && outHit->StructSize < sizeof(SDK::PhysicsRayHitPOD)))) {
            return SDK::PhysicsStatus::UnsupportedVersion;
        }
        *outHasHit = false;
        SceneData* sceneData = nullptr; Scene* runtimeScene = nullptr; PhysicsScene* physics = nullptr;
        const auto s = ValidatePhysicsSceneCall(user, owner, sceneId, sceneData, runtimeScene, physics);
        if (s != SDK::PhysicsStatus::Ok) return s;
        PhysicsBodyHandle ignoreBodyHandle{};
        const PhysicsQueryFilter filter = BuildPhysicsQueryFilter(
            *sceneData, sceneId, layerMask, ignoreTriggers, ignoreEntity, ignoreBodyHandle);
        RayCastHit hit;
        const bool hasHit = physics->SphereCast(
            { origin3[0], origin3[1], origin3[2] }, radius,
            { dir3[0], dir3[1], dir3[2] },
            maxDistance, hit, filter);
        *outHasHit = hasHit;
        if (hasHit && outHit) {
            FillRayHitPOD(sceneId, *sceneData, hit, *outHit);
        }
        return SDK::PhysicsStatus::Ok;
    };
    m_State->PhysicsApi.OverlapSphere = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                            const float* center3, float radius,
                                            std::uint32_t layerMask, bool ignoreTriggers,
                                            SDK::EntityRef* outEntities, std::uint32_t maxEntities, std::uint32_t* outCount) -> SDK::PhysicsStatus {
        if (!IsFiniteFloat3(center3) || !std::isfinite(radius) || radius <= 0.0f || !outCount ||
            (maxEntities > 0 && !outEntities)) {
            return SDK::PhysicsStatus::InvalidArgument;
        }
        *outCount = 0;
        SceneData* sceneData = nullptr; Scene* runtimeScene = nullptr; PhysicsScene* physics = nullptr;
        const auto s = ValidatePhysicsSceneCall(user, owner, sceneId, sceneData, runtimeScene, physics);
        if (s != SDK::PhysicsStatus::Ok) return s;
        PhysicsQueryFilter filter;
        filter.LayerMask = layerMask;
        filter.TriggerMode = ignoreTriggers ? QueryTriggerMode::Ignore : QueryTriggerMode::Include;
        std::vector<PhysicsOverlapHit> hits;
        physics->OverlapSphere({ center3[0], center3[1], center3[2] }, radius, hits, filter);
        std::vector<std::uint64_t> uuids;
        uuids.reserve(hits.size());
        for (const PhysicsOverlapHit& overlapHit : hits) {
            if (const Entity hitEnt = ScenePhysicsBridge::FindEntityByBodyID(*sceneData, overlapHit.Body)) {
                uuids.push_back(static_cast<std::uint64_t>(hitEnt.GetUUID()));
            }
        }
        std::sort(uuids.begin(), uuids.end());
        uuids.erase(std::unique(uuids.begin(), uuids.end()), uuids.end());
        *outCount = static_cast<std::uint32_t>(uuids.size());
        const std::uint32_t toWrite = std::min<std::uint32_t>(maxEntities, *outCount);
        for (std::uint32_t i = 0; i < toWrite; ++i) {
            outEntities[i] = SDK::EntityRef{ sceneId, uuids[i] };
        }
        return SDK::PhysicsStatus::Ok;
    };
    if (!KiteRuntimeHost_BindV1(&api)) { error = "Could not bind the canonical Runtime host"; return false; }
    m_State->Alive = true;
    if (!SceneExtensionRegistry::Register(ExtensionKey, [state = m_State](SceneData& scene) {
        std::erase_if(state->Scenes, [](const auto& scene) { return scene.expired(); });
        auto extension = std::make_shared<PluginScene>(scene, state); state->Scenes.push_back(extension); return extension;
    })) {
        m_State->Alive = false; KiteRuntimeHost_UnbindV1(m_State.get()); error = "Could not attach native services to existing scenes"; return false;
    }
    return true;
}
void PluginServiceSession::Attach(PluginRuntime::LoadRequest& request) const {
    request.ServiceUser = m_State.get(); request.ServiceLifetime = m_State;
    request.OwnerInitialized = [](void* user, std::uint64_t owner, bool succeeded) {
        auto* state = static_cast<State*>(user);
        const auto found = state->Owners.find(owner); if (found != state->Owners.end()) found->second->Initialized = succeeded;
    };
    request.GetService = [](void* user, std::uint64_t owner, std::uint32_t service, std::uint32_t size) -> const void* {
        auto* state = Access(user, owner); if (!state) return nullptr;
        if (service == SDK::RuntimeService && size <= sizeof(SDK::RuntimeServices)) return KiteRuntimeHost_GetV1();
        if (service == SDK::EditorService && state->EditorServices && size <= sizeof(SDK::EditorServices)) return state->EditorServices;
        if (service == SDK::SimulationScaleServiceId && size <= sizeof(SDK::SimulationScaleService)) return &state->SimScaleService;
        if (service == SDK::PhysicsServiceId && size <= sizeof(SDK::PhysicsService)) return &state->PhysicsApi;
        return nullptr;
    };
}
void PluginServiceSession::Drain() { m_State->Drain(); }
void PluginServiceSession::Quiesce() {
    if (!m_State || m_State->Thread != std::this_thread::get_id()) return;
    m_State->AcceptJobs = false;
    for (auto& [id, owner] : m_State->Owners) owner->Completions.Invalidate();
    while (!m_State->Jobs.empty()) {
        auto job = std::move(m_State->Jobs.begin()->second);
        m_State->Jobs.erase(m_State->Jobs.begin());
        job->Handle.Cancel(); job->Handle.Wait();
    }
}
void PluginServiceSession::ResumeJobs() {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id() || m_State->AcceptJobs) return;
    for (auto& [id, owner] : m_State->Owners) owner->Completions.Reset();
    m_State->AcceptJobs = true;
}
void PluginServiceSession::RehydrateScenes() {
    if (!m_State->Alive || m_State->Thread != std::this_thread::get_id()) return;
    const auto scenes = m_State->Scenes;
    for (const auto& weak : scenes) {
        const auto scene = std::dynamic_pointer_cast<PluginScene>(weak.lock());
        if (!scene || !scene->Scene.CanMutate()) continue;
        std::vector<entt::entity> entities;
        for (auto entity : scene->Scene.GetRegistry().view<PassiveExtensionComponent>()) entities.push_back(entity);
        for (auto id : entities) {
            Entity entity{id, &scene->Scene}; if (!entity || !entity.HasComponent<PassiveExtensionComponent>()) continue;
            const auto sections = entity.GetComponent<PassiveExtensionComponent>().Sections;
            std::vector<UnknownComponentSection> retained;
            for (const auto& section : sections) if (!scene->Deserialize(entity, section.SectionName, section.Lines)) retained.push_back(section);
            if (retained.empty()) entity.RemoveComponent<PassiveExtensionComponent>();
            else entity.GetComponent<PassiveExtensionComponent>().Sections = std::move(retained);
        }
    }
}
void PluginServiceSession::Stop() {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id()) return;
    m_State->Alive = false;
    m_State->EditorServices = nullptr; m_State->EditorLifetime.reset();
    m_State->SimScaleService = {};
    m_State->PhysicsApi = {};
    SceneExtensionRegistry::Unregister(ExtensionKey);
    while (!m_State->Owners.empty()) m_State->StopOwner(m_State->Owners.begin()->first);
    for (auto& [id, type] : m_State->Types) type->Active = false;
    KiteRuntimeHost_UnbindV1(m_State.get());
    PluginRuntime::NativePlugin::CollectRetiredModules();
}
const SDK::RuntimeServices& PluginServiceSession::Services() const { return *KiteRuntimeHost_GetV1(); }
void PluginServiceSession::SetEditorServices(const SDK::EditorServices* services, std::shared_ptr<void> lifetime) {
    if (m_State->Thread != std::this_thread::get_id()) return;
    m_State->EditorServices = services; m_State->EditorLifetime = std::move(lifetime);
}
}
