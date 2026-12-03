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
#include <cstring>
#include <map>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <vector>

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
inline const std::string& ExtensionKeyString() {
    static const std::string kKey(ExtensionKey);
    return kKey;
}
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
struct TypeBucket {
    std::shared_ptr<NativeType> Type;
    std::vector<void*> Instances;
    std::vector<SDK::EntityRef> Entities;
    std::vector<entt::entity> Handles;
    std::size_t ActiveCount = 0;
    std::unordered_map<entt::entity, std::uint32_t> EntityToSlot;
    ~TypeBucket() {
        while (!Instances.empty()) {
            const std::size_t idx = Instances.size() - 1;
            const bool wasStarted = idx < ActiveCount;
            void* data = Instances.back();
            const SDK::EntityRef ref = Entities.back();
            Instances.pop_back();
            Entities.pop_back();
            Handles.pop_back();
            if (wasStarted) --ActiveCount;
            if (wasStarted && Type && Type->Hooks.Stop) {
                Checked([&] { Type->Hooks.Stop(Type->Hooks.User, data, ref); return true; });
            }
            if (data && Type && Type->Hooks.Destroy) {
                Checked([&] { Type->Hooks.Destroy(Type->Hooks.User, data); return true; });
            }
        }
    }
};
struct StoredDebugLine {
    std::array<float, 3> From, To;
    std::array<float, 4> Color;
    std::uint16_t ChannelIndex = 0;
    bool DepthTest = true;
};
struct OwnerDebugBucket {
    std::shared_ptr<void> CodeLease;
    std::vector<std::string> Channels;
    std::vector<StoredDebugLine> Lines;
};
// EnTT owns one host-compiled wrapper pool storing non-owning TypeBucket*
// pointers for O(k) per-entity access; PluginScene owns the SoA TypeBuckets.
struct NativeComponents { std::vector<TypeBucket*> Buckets; };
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
    struct ActiveBatchContext {
        PluginScene* Scene = nullptr;
        const TypeBucket* Bucket = nullptr;
        const SDK::EntityRef* Entities = nullptr;
        std::uint32_t Count = 0u;
    } ActiveBatch{};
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
        if (!Jobs.empty()) {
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
    std::unordered_map<std::string, std::unique_ptr<TypeBucket>> Buckets;
    mutable std::vector<TypeBucket*> OrderedBuckets;
    mutable bool OrderDirty = true;
    std::unordered_map<std::uint64_t, OwnerDebugBucket> DebugBuckets;
    bool Running = false, Faulted = false;
    unsigned Transactions = 0;
    PluginScene(SceneData& scene, std::shared_ptr<PluginServiceSession::State> state) : Scene(scene), State(std::move(state)) {}
    ~PluginScene() override {
        CallbackScope callback(State->CallbackDepth);
        Buckets.clear();
        OrderedBuckets.clear();
        DebugBuckets.clear();
    }
    SDK::EntityRef Ref(Entity entity) const { return {Scene.GetInstanceId(), static_cast<std::uint64_t>(entity.GetUUID())}; }
    void EnsureOrderedBuckets() const {
        if (!OrderDirty) return;
        OrderedBuckets.clear();
        OrderedBuckets.reserve(Buckets.size());
        for (const auto& [id, bucket] : Buckets) {
            (void)id;
            if (bucket) OrderedBuckets.push_back(bucket.get());
        }
        // The session admits modules in resolved dependency order. Execute a
        // whole owner's phase before its dependents, independent of EnTT's
        // entity iteration order or the spelling of component type IDs.
        std::sort(OrderedBuckets.begin(), OrderedBuckets.end(), [](const TypeBucket* a, const TypeBucket* b) {
            return std::tie(a->Type->Owner, a->Type->Id) < std::tie(b->Type->Owner, b->Type->Id);
        });
        OrderDirty = false;
    }
    void SwapSlots(TypeBucket& bucket, std::uint32_t a, std::uint32_t b) {
        if (a == b) return;
        std::swap(bucket.Instances[a], bucket.Instances[b]);
        std::swap(bucket.Entities[a], bucket.Entities[b]);
        std::swap(bucket.Handles[a], bucket.Handles[b]);
        bucket.EntityToSlot[bucket.Handles[a]] = a;
        bucket.EntityToSlot[bucket.Handles[b]] = b;
    }
    std::uint32_t AddSlot(TypeBucket& bucket, Entity entity, const SDK::EntityRef& ref, void* data) {
        const auto handle = static_cast<entt::entity>(entity);
        const auto slot = static_cast<std::uint32_t>(bucket.Instances.size());
        bucket.Instances.push_back(data);
        bucket.Entities.push_back(ref);
        bucket.Handles.push_back(handle);
        bucket.EntityToSlot.emplace(handle, slot);
        auto& nc = Scene.GetRegistry().get_or_emplace<NativeComponents>(entity);
        if (std::find(nc.Buckets.begin(), nc.Buckets.end(), &bucket) == nc.Buckets.end()) {
            nc.Buckets.push_back(&bucket);
        }
        return slot;
    }
    void StartSlot(TypeBucket& bucket, std::uint32_t slot) {
        if (slot < bucket.ActiveCount || !bucket.Type->Active || !State->Access(bucket.Type->Owner)) return;
        const auto activeIndex = static_cast<std::uint32_t>(bucket.ActiveCount);
        SwapSlots(bucket, slot, activeIndex);
        ++bucket.ActiveCount;
        if (bucket.Type->Hooks.Start && !Checked([&] {
                bucket.Type->Hooks.Start(bucket.Type->Hooks.User, bucket.Instances[activeIndex], bucket.Entities[activeIndex]);
                return true;
            })) {
            Faulted = true;
        }
    }
    bool RemoveSlot(TypeBucket& bucket, entt::entity handle, bool invokeStopAndDestroy) {
        const auto found = bucket.EntityToSlot.find(handle);
        if (found == bucket.EntityToSlot.end()) return false;
        const std::uint32_t slot = found->second;
        void* data = bucket.Instances[slot];
        const SDK::EntityRef ref = bucket.Entities[slot];
        const bool wasStarted = slot < bucket.ActiveCount;
        const std::size_t lastIdx = bucket.Instances.size() - 1;
        if (wasStarted) {
            const std::size_t lastActive = bucket.ActiveCount - 1;
            if (slot != lastActive) {
                SwapSlots(bucket, slot, static_cast<std::uint32_t>(lastActive));
            }
            --bucket.ActiveCount;
            if (lastActive != lastIdx) {
                SwapSlots(bucket, static_cast<std::uint32_t>(lastActive), static_cast<std::uint32_t>(lastIdx));
            }
        } else {
            if (slot != lastIdx) {
                SwapSlots(bucket, slot, static_cast<std::uint32_t>(lastIdx));
            }
        }
        bucket.Instances.pop_back();
        bucket.Entities.pop_back();
        bucket.Handles.pop_back();
        bucket.EntityToSlot.erase(handle);
        if (Scene.GetRegistry().valid(handle) && Scene.GetRegistry().all_of<NativeComponents>(handle)) {
            auto& nc = Scene.GetRegistry().get<NativeComponents>(handle);
            std::erase(nc.Buckets, &bucket);
        }
        if (invokeStopAndDestroy) {
            if (wasStarted && bucket.Type->Hooks.Stop) {
                Checked([&] { bucket.Type->Hooks.Stop(bucket.Type->Hooks.User, data, ref); return true; });
            }
            if (data) {
                Checked([&] { bucket.Type->Hooks.Destroy(bucket.Type->Hooks.User, data); return true; });
            }
        }
        return true;
    }
    std::pair<TypeBucket*, std::uint32_t> FindData(Entity entity, const std::string& id) const {
        if (!entity || !entity.HasComponent<NativeComponents>()) return {nullptr, 0u};
        const auto bIt = Buckets.find(id);
        if (bIt == Buckets.end() || !bIt->second) return {nullptr, 0u};
        const auto sIt = bIt->second->EntityToSlot.find(static_cast<entt::entity>(entity));
        if (sIt == bIt->second->EntityToSlot.end()) return {nullptr, 0u};
        return {bIt->second.get(), sIt->second};
    }
    bool Set(std::uint64_t owner, Entity entity, const std::string& id, const std::string& text) {
        if (!State->Access(owner) || State->CallbackDepth || !Scene.CanMutate() || !entity) return false;
        const auto found = State->Types.find(id);
        if (found == State->Types.end() || found->second->Owner != owner || !found->second->Active) return false;
        const auto& type = found->second;
        const SDK::EntityRef ref = Ref(entity);
        void* createdData = nullptr;
        {
            CallbackScope callback(State->CallbackDepth);
            if (!Checked([&] {
                    createdData = type->Hooks.Create(type->Hooks.User, ref, text.data(), static_cast<std::uint32_t>(text.size()));
                    return createdData != nullptr;
                }) ||
                !State->Access(owner) || !type->Active || !entity) {
                if (createdData) {
                    Checked([&] { type->Hooks.Destroy(type->Hooks.User, createdData); return true; });
                }
                return false;
            }
        }
        TypePins.emplace(id, type);
        auto bIt = Buckets.find(id);
        if (bIt == Buckets.end()) {
            auto bucket = std::make_unique<TypeBucket>();
            bucket->Type = type;
            bIt = Buckets.emplace(id, std::move(bucket)).first;
            OrderDirty = true;
        }
        TypeBucket& bucket = *bIt->second;
        const auto handle = static_cast<entt::entity>(entity);
        if (bucket.EntityToSlot.contains(handle)) {
            CallbackScope callback(State->CallbackDepth);
            RemoveSlot(bucket, handle, /*invokeStopAndDestroy=*/true);
        }
        const std::uint32_t slot = AddSlot(bucket, entity, ref, createdData);
        if (Running && !Transactions) {
            CallbackScope callback(State->CallbackDepth);
            StartSlot(bucket, slot);
        }
        return true;
    }
    bool Remove(std::uint64_t owner, Entity entity, const std::string& id) {
        if (!State->Access(owner) || State->CallbackDepth || !Scene.CanMutate()) return false;
        const auto [bucket, slot] = FindData(entity, id);
        (void)slot;
        if (!bucket || bucket->Type->Owner != owner) return false;
        CallbackScope callback(State->CallbackDepth);
        return RemoveSlot(*bucket, static_cast<entt::entity>(entity), /*invokeStopAndDestroy=*/true);
    }
    void Destroy(Entity entity) override {
        if (entity.HasComponent<NativeComponents>()) {
            CallbackScope callback(State->CallbackDepth);
            const auto bucketsCopy = entity.GetComponent<NativeComponents>().Buckets;
            const auto handle = static_cast<entt::entity>(entity);
            for (TypeBucket* bucket : bucketsCopy) {
                if (bucket) RemoveSlot(*bucket, handle, /*invokeStopAndDestroy=*/true);
            }
            if (Scene.GetRegistry().valid(handle) && Scene.GetRegistry().all_of<NativeComponents>(handle)) {
                Scene.GetRegistry().remove<NativeComponents>(entity);
            }
        }
    }
    void Clear() override {
        Running = false;
        DebugBuckets.clear();
        CallbackScope callback(State->CallbackDepth);
        EnsureOrderedBuckets();
        for (auto it = OrderedBuckets.rbegin(); it != OrderedBuckets.rend(); ++it) {
            TypeBucket* bucket = *it;
            while (!bucket->Handles.empty()) {
                RemoveSlot(*bucket, bucket->Handles.back(), /*invokeStopAndDestroy=*/true);
            }
        }
        Buckets.clear();
        OrderedBuckets.clear();
        OrderDirty = true;
        Scene.GetRegistry().clear<NativeComponents>();
        Faulted = false;
    }
    void RollbackOwner(std::uint64_t owner) {
        CallbackScope callback(State->CallbackDepth);
        std::erase_if(Buckets, [&](const auto& item) {
            TypeBucket* bucket = item.second.get();
            if (!bucket || bucket->Type->Owner != owner) return false;
            while (!bucket->Handles.empty()) {
                RemoveSlot(*bucket, bucket->Handles.back(), /*invokeStopAndDestroy=*/true);
            }
            return true;
        });
        OrderDirty = true;
        std::erase_if(TypePins, [&](const auto& item) { return item.second->Owner == owner; });
        DebugBuckets.erase(owner);
    }
    bool CanCopy(Entity entity) const override {
        if (!entity.HasComponent<NativeComponents>()) return true;
        for (const TypeBucket* bucket : entity.GetComponent<NativeComponents>().Buckets)
            if (!bucket || !bucket->Type->Active || !State->Access(bucket->Type->Owner)) return false;
        return true;
    }
    bool Copy(Entity destination, const SceneExtension& extension, Entity source,
              const std::unordered_map<std::uint64_t, std::uint64_t>& remap) override {
        const auto* other = dynamic_cast<const PluginScene*>(&extension);
        if (!other || !CanCopy(source) || !Scene.CanMutate()) return false;
        if (!source.HasComponent<NativeComponents>()) return true;
        std::vector<SDK::EntityRemap> mapping;
        mapping.reserve(remap.size());
        for (const auto& [from, to] : remap) mapping.push_back({from, to});
        const auto sourceBuckets = source.GetComponent<NativeComponents>().Buckets;
        const auto sourceHandle = static_cast<entt::entity>(source);
        const SDK::EntityRef destRef = Ref(destination);
        for (TypeBucket* srcBucket : sourceBuckets) {
            const auto slotIt = srcBucket->EntityToSlot.find(sourceHandle);
            if (slotIt == srcBucket->EntityToSlot.end()) continue;
            void* srcData = srcBucket->Instances[slotIt->second];
            const auto& type = srcBucket->Type;
            void* clonedData = nullptr;
            {
                CallbackScope callback(State->CallbackDepth);
                if (!Checked([&] {
                        clonedData = type->Hooks.Clone(type->Hooks.User, srcData, destRef, mapping.data(), static_cast<std::uint32_t>(mapping.size()));
                        return clonedData != nullptr;
                    }) ||
                    !type->Active || !State->Access(type->Owner) || !destination) {
                    if (clonedData) {
                        Checked([&] { type->Hooks.Destroy(type->Hooks.User, clonedData); return true; });
                    }
                    return false;
                }
            }
            TypePins.emplace(type->Id, type);
            auto dstIt = Buckets.find(type->Id);
            if (dstIt == Buckets.end()) {
                auto b = std::make_unique<TypeBucket>();
                b->Type = type;
                dstIt = Buckets.emplace(type->Id, std::move(b)).first;
                OrderDirty = true;
            }
            TypeBucket& dstBucket = *dstIt->second;
            const auto destHandle = static_cast<entt::entity>(destination);
            if (dstBucket.EntityToSlot.contains(destHandle)) {
                CallbackScope callback(State->CallbackDepth);
                RemoveSlot(dstBucket, destHandle, /*invokeStopAndDestroy=*/true);
            }
            const std::uint32_t slot = AddSlot(dstBucket, destination, destRef, clonedData);
            if (Running && !Transactions && type->Active && State->Access(type->Owner)) {
                CallbackScope callback(State->CallbackDepth);
                StartSlot(dstBucket, slot);
            }
        }
        return true;
    }
    bool Serialize(Entity entity, std::ostream& output) const override {
        if (!entity.HasComponent<NativeComponents>()) return true;
        auto buckets = entity.GetComponent<NativeComponents>().Buckets;
        std::sort(buckets.begin(), buckets.end(), [](const TypeBucket* a, const TypeBucket* b) {
            return a->Type->Id < b->Type->Id;
        });
        const auto handle = static_cast<entt::entity>(entity);
        CallbackScope callback(State->CallbackDepth);
        for (const TypeBucket* bucket : buckets) {
            if (!bucket->Type->Active || !State->Access(bucket->Type->Owner)) return false;
            const auto slotIt = bucket->EntityToSlot.find(handle);
            if (slotIt == bucket->EntityToSlot.end()) continue;
            void* data = bucket->Instances[slotIt->second];
            ExtensionDocument document{bucket->Type->Id, bucket->Type->Hooks.Schema, bucket->Type->Hooks.Required, bucket->Type->Hooks.ContainsEntityReferences};
            if (!Checked([&] { return bucket->Type->Hooks.Serialize(bucket->Type->Hooks.User, data,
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
        for (const auto& [id, bucket] : Buckets) {
            (void)id;
            if (bucket && !bucket->Instances.empty() && (!bucket->Type->Active || !State->Access(bucket->Type->Owner))) ready = false;
        }
        for (auto entity : Scene.GetRegistry().view<PassiveExtensionComponent>())
            for (const auto& section : Scene.GetRegistry().get<PassiveExtensionComponent>(entity).Sections) {
                ExtensionDocument document;
                if (ParseExtensionDocument(section.SectionName, section.Lines, document) && State->Types.contains(document.TypeId)) ready = false;
            }
        if (!ready) errors.push_back("Native plugin data is inactive, incompatible or faulted");
        return ready;
    }
    void StartBucketTail(TypeBucket& bucket) {
        if (bucket.ActiveCount >= bucket.Instances.size() || !bucket.Type->Active || !State->Access(bucket.Type->Owner)) return;
        for (std::size_t i = bucket.ActiveCount; i < bucket.Instances.size(); ++i) {
            std::size_t minIdx = i;
            for (std::size_t j = i + 1; j < bucket.Instances.size(); ++j) {
                if (bucket.Entities[j].Entity < bucket.Entities[minIdx].Entity) minIdx = j;
            }
            if (minIdx != i) SwapSlots(bucket, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(minIdx));
        }
        while (bucket.ActiveCount < bucket.Instances.size()) {
            StartSlot(bucket, static_cast<std::uint32_t>(bucket.ActiveCount));
            if (Faulted) break;
        }
    }
    void Start() override {
        if (Running) return;
        Running = true;
        EnsureOrderedBuckets();
        CallbackScope callback(State->CallbackDepth);
        for (TypeBucket* bucket : OrderedBuckets) {
            StartBucketTail(*bucket);
            if (Faulted) break;
        }
    }
    void Stop() override {
        Running = false;
        DebugBuckets.clear();
        EnsureOrderedBuckets();
        CallbackScope callback(State->CallbackDepth);
        for (auto it = OrderedBuckets.rbegin(); it != OrderedBuckets.rend(); ++it) {
            TypeBucket* bucket = *it;
            while (bucket->ActiveCount > 0) {
                const std::size_t idx = --bucket->ActiveCount;
                if (bucket->Type->Hooks.Stop && !Checked([&] {
                        bucket->Type->Hooks.Stop(bucket->Type->Hooks.User, bucket->Instances[idx], bucket->Entities[idx]);
                        return true;
                    })) {
                    Faulted = true;
                }
            }
        }
    }
    void Update(ExtensionPhase phase, float dt) override {
        if (!Running || Faulted) return;
        if (phase == ExtensionPhase::Frame) {
            for (auto& [owner, bucket] : DebugBuckets) {
                (void)owner;
                bucket.Lines.clear();
            }
        }
        State->Drain();
        EnsureOrderedBuckets();
        CallbackScope callback(State->CallbackDepth);
        for (TypeBucket* bucket : OrderedBuckets) {
            if (bucket->ActiveCount == 0 || !bucket->Type->Active || !State->Access(bucket->Type->Owner)) continue;
            const auto& hooks = bucket->Type->Hooks;
            void* const* instances = bucket->Instances.data();
            const SDK::EntityRef* entities = bucket->Entities.data();
            const std::size_t count = bucket->ActiveCount;
            if (hooks.UpdateBatch) {
                struct ActiveBatchGuard {
                    PluginServiceSession::State::ActiveBatchContext& Slot;
                    PluginServiceSession::State::ActiveBatchContext Saved;
                    ~ActiveBatchGuard() { Slot = Saved; }
                } batchGuard{State->ActiveBatch, State->ActiveBatch};
                State->ActiveBatch = {this, bucket, entities, static_cast<std::uint32_t>(count)};
                if (!Checked([&] {
                        hooks.UpdateBatch(hooks.User, instances, entities, static_cast<std::uint32_t>(count), static_cast<SDK::Phase>(phase), dt);
                        return true;
                    })) {
                    Faulted = true;
                    return;
                }
            } else if (hooks.Update) {
                for (std::size_t i = 0; i < count; ++i) {
                    if (!Checked([&] { hooks.Update(hooks.User, instances[i], entities[i], static_cast<SDK::Phase>(phase), dt); return true; })) {
                        Faulted = true;
                        return;
                    }
                }
            }
        }
    }
    std::uint16_t InternDebugChannel(OwnerDebugBucket& bucket, const char* channel) {
        const std::string_view sv = channel ? std::string_view(channel) : std::string_view{};
        for (std::size_t i = 0; i < bucket.Channels.size(); ++i) {
            if (bucket.Channels[i] == sv) return static_cast<std::uint16_t>(i);
        }
        bucket.Channels.emplace_back(sv);
        return static_cast<std::uint16_t>(bucket.Channels.size() - 1);
    }
    void ExtractDebug(std::vector<ExtensionDebugLine>& output) const override {
        for (const auto& [owner, bucket] : DebugBuckets) {
            if (!State->Access(owner) || !bucket.CodeLease) continue;
            for (const auto& line : bucket.Lines) {
                ExtensionDebugLine out;
                out.CodeLease = bucket.CodeLease;
                out.From = line.From;
                out.To = line.To;
                out.Color = line.Color;
                if (line.ChannelIndex < bucket.Channels.size()) {
                    out.Channel = bucket.Channels[line.ChannelIndex];
                }
                out.DepthTest = line.DepthTest;
                output.push_back(std::move(out));
            }
        }
    }
    void BeginTransaction() override { ++Transactions; }
    bool EndTransaction(bool commit) override {
        if (!Transactions) return false;
        --Transactions;
        if (commit && !Transactions && Running) {
            EnsureOrderedBuckets();
            CallbackScope callback(State->CallbackDepth);
            for (TypeBucket* bucket : OrderedBuckets) {
                StartBucketTail(*bucket);
                if (Faulted) break;
            }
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
    return entity ? std::dynamic_pointer_cast<PluginScene>(entity.GetSceneData()->GetExtension(ExtensionKeyString())) : nullptr;
}
bool OwnsType(PluginServiceSession::State& state, std::uint64_t caller, std::uint64_t typeOwner) {
    const auto callerId = Registry::PluginIdFor(state.Registrations, caller);
    return !callerId.empty() && callerId == Registry::PluginIdFor(state.Registrations, typeOwner);
}
bool RegisterType(PluginServiceSession::State& state, std::uint64_t owner, const SDK::ComponentType* hooks) {
    if (!hooks ||
        (hooks->StructSize != SDK::kComponentTypeV1Size && hooks->StructSize != sizeof(*hooks)) ||
        !hooks->TypeId || !hooks->Schema || (hooks->User && !hooks->DestroyUser) || !hooks->Create || !hooks->Destroy || !hooks->Serialize || !hooks->Clone || state.CallbackDepth) return false;
    const std::string id = hooks->TypeId;
    const auto plugin = Registry::PluginIdFor(state.Registrations, owner);
    if (plugin.empty() || !id.starts_with(plugin + "/") || id.size() <= plugin.size() + 1 || state.Types.contains(id)) return false;
    const auto context = state.EnsureOwner(owner); if (!context) return false;
    auto type = std::make_shared<NativeType>(); type->Code = context->Code; type->Id = id;
    type->Hooks = {};
    std::memcpy(&type->Hooks, hooks, hooks->StructSize);
    type->Hooks.TypeId = type->Id.c_str(); type->Owner = owner;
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

bool SubmitDebugLinesImpl(void* user,
                          std::uint64_t owner,
                          std::uint64_t sceneId,
                          const char* channel,
                          const SDK::DebugLineDesc* lines,
                          std::uint32_t count) {
    return Checked([&] {
        auto* state = Access(user, owner);
        if (!state || sceneId == 0u) return false;
        PluginScene* pool = nullptr;
        std::shared_ptr<PluginScene> ownedPool;
        if (state->ActiveBatch.Scene && state->ActiveBatch.Scene->Scene.GetInstanceId() == sceneId) {
            pool = state->ActiveBatch.Scene;
        } else {
            auto* scene = SceneData::FindInstance(sceneId);
            if (!scene) return false;
            ownedPool = std::dynamic_pointer_cast<PluginScene>(scene->GetExtension(ExtensionKeyString()));
            pool = ownedPool.get();
        }
        if (!pool) return false;
        if (count == 0u) return true;
        if (!lines) return false;
        auto& bucket = pool->DebugBuckets[owner];
        if (!bucket.CodeLease) {
            bucket.CodeLease = Registry::LeaseFor(state->Registrations, owner);
            if (!bucket.CodeLease) return false;
        }
        constexpr std::size_t kMaxOwnerDebugLines = 65536u;
        if (bucket.Lines.size() >= kMaxOwnerDebugLines) return false;
        const std::uint16_t channelIndex = pool->InternDebugChannel(bucket, channel);
        const std::size_t avail = kMaxOwnerDebugLines - bucket.Lines.size();
        const std::size_t toAppend = std::min<std::size_t>(avail, count);
        for (std::size_t i = 0; i < toAppend; ++i) {
            const SDK::DebugLineDesc& src = lines[i];
            for (std::size_t k = 0; k < 3; ++k) {
                if (!std::isfinite(src.From[k]) || !std::isfinite(src.To[k])) return false;
            }
            for (std::size_t k = 0; k < 4; ++k) {
                if (!std::isfinite(src.Color[k])) return false;
            }
        }
        for (std::size_t i = 0; i < toAppend; ++i) {
            const SDK::DebugLineDesc& src = lines[i];
            StoredDebugLine dst{};
            for (std::size_t k = 0; k < 3; ++k) {
                dst.From[k] = src.From[k];
                dst.To[k] = src.To[k];
            }
            for (std::size_t k = 0; k < 4; ++k) {
                dst.Color[k] = std::clamp(src.Color[k], 0.0f, 1.0f);
            }
            dst.ChannelIndex = channelIndex;
            dst.DepthTest = src.DepthTest != 0u;
            bucket.Lines.push_back(dst);
        }
        return true;
    });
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
        case SDK::ServiceAddress::Renderer: return scene ? scene->GetExtension(ExtensionKeyString()).get() : nullptr;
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
        try { auto* state = Access(user, owner); if (!state || !id) return nullptr; auto entity = Find(ref); auto pool = Pool(entity); const auto [bucket, slot] = pool ? pool->FindData(entity, id) : std::pair<TypeBucket*, std::uint32_t>{nullptr, 0u};
            return bucket && OwnsType(*state, owner, bucket->Type->Owner) && bucket->Type->Active ? bucket->Instances[slot] : nullptr; } catch (...) { return nullptr; }
    };
    api.RemoveComponent = [](void* user, std::uint64_t owner, SDK::EntityRef ref, const char* id) -> bool {
        return Checked([&] { auto* state = Access(user, owner); if (!state || !id) return false; auto entity = Find(ref); auto pool = Pool(entity);
            const auto [bucket, slot] = pool ? pool->FindData(entity, id) : std::pair<TypeBucket*, std::uint32_t>{nullptr, 0u};
            (void)slot;
            return bucket && OwnsType(*state, owner, bucket->Type->Owner) && pool->Remove(bucket->Type->Owner, entity, id); });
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
        if (!from || !to || !color) return false;
        SDK::DebugLineDesc desc{};
        std::memcpy(desc.From, from, sizeof(desc.From));
        std::memcpy(desc.To, to, sizeof(desc.To));
        std::memcpy(desc.Color, color, sizeof(desc.Color));
        desc.DepthTest = 1u;
        return SubmitDebugLinesImpl(user, owner, sceneId, "", &desc, 1u);
    };
    api.Log = [](void* user, std::uint64_t owner, const char* text) { Checked([&] { if (Access(user, owner) && text) KITE_INFO("[Plugin {0}] {1}", owner, text); return true; }); };
    api.BatchGetTransforms = [](void* user, std::uint64_t owner, const SDK::EntityRef* entities, SDK::Transform* outTransforms, std::uint32_t count) -> std::uint32_t {
        std::uint32_t readCount = 0u;
        Checked([&] {
            auto* state = Access(user, owner);
            if (!state || (!entities && count) || (!outTransforms && count)) return false;
            if (state->ActiveBatch.Scene && state->ActiveBatch.Bucket &&
                state->ActiveBatch.Entities == entities && count <= state->ActiveBatch.Count) {
                const SceneData& scene = state->ActiveBatch.Scene->Scene;
                const entt::entity* handles = state->ActiveBatch.Bucket->Handles.data();
                const auto* pool = scene.GetRegistry().storage<TransformComponent>();
                for (std::uint32_t i = 0; i < count; ++i) {
                    const entt::entity handle = handles[i];
                    if (pool && pool->contains(handle)) {
                        const auto& value = pool->get(handle);
                        outTransforms[i] = {
                            {value.Translation.x, value.Translation.y, value.Translation.z},
                            {value.Rotation.w, value.Rotation.x, value.Rotation.y, value.Rotation.z},
                            {value.Scale.x, value.Scale.y, value.Scale.z}
                        };
                        ++readCount;
                    } else {
                        outTransforms[i] = {{0.f, 0.f, 0.f}, {1.f, 0.f, 0.f, 0.f}, {1.f, 1.f, 1.f}};
                    }
                }
                return true;
            }
            std::uint64_t cachedSceneId = 0u;
            const SceneData* cachedScene = nullptr;
            decltype(cachedScene->GetRegistry().storage<TransformComponent>()) cachedPool = nullptr;
            for (std::uint32_t i = 0; i < count; ++i) {
                outTransforms[i] = {{0.f, 0.f, 0.f}, {1.f, 0.f, 0.f, 0.f}, {1.f, 1.f, 1.f}};
                const SDK::EntityRef& ref = entities[i];
                if (ref.Scene == 0u || ref.Entity == 0u) continue;
                if (ref.Scene != cachedSceneId) {
                    cachedSceneId = ref.Scene;
                    cachedScene = SceneData::FindInstance(ref.Scene);
                    cachedPool = cachedScene ? cachedScene->GetRegistry().storage<TransformComponent>() : nullptr;
                }
                if (!cachedScene || !cachedPool) continue;
                const entt::entity handle = cachedScene->FindEntityHandleByUUID(UUID(ref.Entity));
                if (handle == entt::null || !cachedPool->contains(handle)) continue;
                const auto& value = cachedPool->get(handle);
                outTransforms[i] = {
                    {value.Translation.x, value.Translation.y, value.Translation.z},
                    {value.Rotation.w, value.Rotation.x, value.Rotation.y, value.Rotation.z},
                    {value.Scale.x, value.Scale.y, value.Scale.z}
                };
                ++readCount;
            }
            return true;
        });
        return readCount;
    };
    api.BatchSetTransforms = [](void* user, std::uint64_t owner, const SDK::EntityRef* entities, const SDK::Transform* transforms, std::uint32_t count) -> std::uint32_t {
        std::uint32_t writtenCount = 0u;
        Checked([&] {
            auto* state = Access(user, owner);
            if (!state || (!entities && count) || (!transforms && count)) return false;
            if (state->ActiveBatch.Scene && state->ActiveBatch.Bucket &&
                state->ActiveBatch.Entities == entities && count <= state->ActiveBatch.Count) {
                SceneData& scene = state->ActiveBatch.Scene->Scene;
                if (!scene.IsOwnerThread()) return false;
                auto& pool = scene.GetRegistry().storage<TransformComponent>();
                const entt::entity* handles = state->ActiveBatch.Bucket->Handles.data();
                bool anyModified = false;
                for (std::uint32_t i = 0; i < count; ++i) {
                    const SDK::Transform& input = transforms[i];
                    if (!std::isfinite(input.Position[0]) || !std::isfinite(input.Position[1]) || !std::isfinite(input.Position[2]) ||
                        !std::isfinite(input.Rotation[0]) || !std::isfinite(input.Rotation[1]) || !std::isfinite(input.Rotation[2]) || !std::isfinite(input.Rotation[3]) ||
                        !std::isfinite(input.Scale[0]) || !std::isfinite(input.Scale[1]) || !std::isfinite(input.Scale[2])) {
                        continue;
                    }
                    const entt::entity handle = handles[i];
                    if (!pool.contains(handle)) continue;
                    auto& tr = pool.get(handle);
                    const glm::vec3 pos{input.Position[0], input.Position[1], input.Position[2]};
                    const glm::quat rot{input.Rotation[0], input.Rotation[1], input.Rotation[2], input.Rotation[3]};
                    const glm::vec3 scl{input.Scale[0], input.Scale[1], input.Scale[2]};
                    if (tr.Translation != pos || tr.Rotation != rot || tr.Scale != scl) {
                        tr.Translation = pos;
                        tr.Rotation = rot;
                        tr.Scale = scl;
                        anyModified = true;
                    }
                    ++writtenCount;
                }
                if (anyModified) {
                    scene.MarkTransformsDirtyBatch(handles, count);
                }
                return true;
            }
            std::uint64_t cachedSceneId = 0u;
            SceneData* cachedScene = nullptr;
            for (std::uint32_t i = 0; i < count; ++i) {
                const SDK::EntityRef& ref = entities[i];
                const SDK::Transform& input = transforms[i];
                if (ref.Scene == 0u || ref.Entity == 0u) continue;
                bool finite = true;
                for (float v : input.Position) if (!std::isfinite(v)) { finite = false; break; }
                if (finite) for (float v : input.Rotation) if (!std::isfinite(v)) { finite = false; break; }
                if (finite) for (float v : input.Scale) if (!std::isfinite(v)) { finite = false; break; }
                if (!finite) continue;
                if (ref.Scene != cachedSceneId) {
                    cachedSceneId = ref.Scene;
                    cachedScene = SceneData::FindInstance(ref.Scene);
                }
                if (!cachedScene) continue;
                Entity entity = cachedScene->GetEntityByUUID(UUID(ref.Entity));
                if (!entity || !entity.HasComponent<TransformComponent>()) continue;
                if (cachedScene->SetLocalTransform(entity,
                        {input.Position[0], input.Position[1], input.Position[2]},
                        {input.Rotation[0], input.Rotation[1], input.Rotation[2], input.Rotation[3]},
                        {input.Scale[0], input.Scale[1], input.Scale[2]})) {
                    ++writtenCount;
                }
            }
            return true;
        });
        return writtenCount;
    };
    api.BatchGetLinearVelocities = [](void* user, std::uint64_t owner, const SDK::EntityRef* entities, float* outVelocities3, std::uint32_t count) -> std::uint32_t {
        std::uint32_t readCount = 0u;
        Checked([&] {
            auto* state = Access(user, owner);
            if (!state || (!entities && count) || (!outVelocities3 && count)) return false;
            if (state->ActiveBatch.Scene && state->ActiveBatch.Bucket &&
                state->ActiveBatch.Entities == entities && count <= state->ActiveBatch.Count) {
                const SceneData& scene = state->ActiveBatch.Scene->Scene;
                const Scene* runtimeScene = scene.GetRuntimeScene();
                PhysicsScene* physics = runtimeScene ? const_cast<Scene*>(runtimeScene)->GetPhysicsScene() : nullptr;
                const auto* rbPool = physics ? scene.GetRegistry().storage<RigidBody3D>() : nullptr;
                const entt::entity* handles = state->ActiveBatch.Bucket->Handles.data();
                for (std::uint32_t i = 0; i < count; ++i) {
                    float* dst = outVelocities3 + static_cast<std::size_t>(i) * 3u;
                    dst[0] = 0.0f; dst[1] = 0.0f; dst[2] = 0.0f;
                    const entt::entity handle = handles[i];
                    if (!rbPool || !rbPool->contains(handle)) continue;
                    const auto body = rbPool->get(handle).RuntimeBodyID;
                    if (!physics->IsBodyValid(body)) continue;
                    const glm::vec3 vel = physics->GetLinearVelocity(body);
                    dst[0] = vel.x; dst[1] = vel.y; dst[2] = vel.z;
                    ++readCount;
                }
                return true;
            }
            std::uint64_t cachedSceneId = 0u;
            const SceneData* cachedScene = nullptr;
            PhysicsScene* cachedPhysics = nullptr;
            decltype(cachedScene->GetRegistry().storage<RigidBody3D>()) cachedRbPool = nullptr;
            for (std::uint32_t i = 0; i < count; ++i) {
                float* dst = outVelocities3 + static_cast<std::size_t>(i) * 3u;
                dst[0] = 0.0f; dst[1] = 0.0f; dst[2] = 0.0f;
                const SDK::EntityRef& ref = entities[i];
                if (ref.Scene == 0u || ref.Entity == 0u) continue;
                if (ref.Scene != cachedSceneId) {
                    cachedSceneId = ref.Scene;
                    cachedScene = SceneData::FindInstance(ref.Scene);
                    const Scene* runtimeScene = cachedScene ? cachedScene->GetRuntimeScene() : nullptr;
                    cachedPhysics = runtimeScene ? const_cast<Scene*>(runtimeScene)->GetPhysicsScene() : nullptr;
                    cachedRbPool = (cachedScene && cachedPhysics) ? cachedScene->GetRegistry().storage<RigidBody3D>() : nullptr;
                }
                if (!cachedScene || !cachedPhysics || !cachedRbPool) continue;
                const entt::entity handle = cachedScene->FindEntityHandleByUUID(UUID(ref.Entity));
                if (handle == entt::null || !cachedRbPool->contains(handle)) continue;
                const auto body = cachedRbPool->get(handle).RuntimeBodyID;
                if (!cachedPhysics->IsBodyValid(body)) continue;
                const glm::vec3 vel = cachedPhysics->GetLinearVelocity(body);
                dst[0] = vel.x; dst[1] = vel.y; dst[2] = vel.z;
                ++readCount;
            }
            return true;
        });
        return readCount;
    };
    api.SubmitDebugLines = SubmitDebugLinesImpl;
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
    if (!SceneExtensionRegistry::Register(ExtensionKeyString(), [state = m_State](SceneData& scene) {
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
    SceneExtensionRegistry::Unregister(ExtensionKeyString());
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
