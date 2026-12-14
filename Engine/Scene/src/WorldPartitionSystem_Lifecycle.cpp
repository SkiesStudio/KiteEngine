#include "WorldStreamInternal.hpp"
#include <Kite/Profiler.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/Components.hpp>
#include <Kite/WorldPartitionComponents.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/SceneAudioBridge.hpp>
#include <algorithm>
#include <chrono>

namespace Kite {
using Session = std::shared_ptr<WorldStream>;

WorldStream& WorldStream::Attach(Scene& scene) {
    auto& ctx = scene.GetRegistry().ctx();
    if (auto* current = Get(scene)) return *current;
    auto& session = ctx.emplace<Session>(std::make_shared<WorldStream>());
    session->m->Owner = &scene;
    return *session;
}

WorldStream* WorldStream::Get(Scene& scene) {
    auto* ptr = scene.GetRegistry().ctx().find<Session>();
    return ptr ? ptr->get() : nullptr;
}

void WorldStream::Detach(Scene& scene) {
    if (auto* stream = Get(scene)) {
        stream->Stop();
        stream->m->Owner = nullptr;
        scene.GetRegistry().ctx().erase<Session>();
    }
}

bool WorldStream::Ready(WorldCellKey key, bool render) const {
    auto it = m->Slots.find(key);
    return it != m->Slots.end() && it->second.Status.State == WorldState::Resident &&
        (!render || !m->Services.RenderReady || m->Services.RenderReady(key, it->second.Status.Generation));
}

namespace {
    SHA256Digest SurfaceStamp(Entity e) {
        if (!e || !e.HasComponent<TransformComponent>() || !e.HasComponent<MeshInstance3D>()) return {};
        auto& t = e.GetComponent<TransformComponent>();
        auto& m = e.GetComponent<MeshInstance3D>();
        auto pos = t.GetWorldTranslationD();
        SHA256Hasher hash;
        hash.Update(&pos,sizeof(pos));
        hash.Update(&t.WorldMatrix,sizeof(t.WorldMatrix));
        hash.UpdateLengthFramed(m.AssetPath);
        hash.Update(&m.Color1,sizeof(m.Color1));
        hash.UpdateU32(m.PatternMode);
        hash.UpdateU32(uint32_t(m.HLODParticipation));
        hash.UpdateU32(m.WorldPartitionLayer);
        hash.UpdateU32(m.LightChannelMask);
        hash.Update(&m.MaxWPOExtent,sizeof(float));
        hash.Update(&m.MaxDrawDistance,sizeof(float));
        hash.Update(&m.MinScreenSizePx,sizeof(float));
        hash.UpdateU64(reinterpret_cast<uintptr_t>(m.RHIMaterialAsset.get()));
        hash.UpdateU64(reinterpret_cast<uintptr_t>(m.Source.get()));
        const bool hasMat = e.HasComponent<MaterialComponent>();
        hash.UpdateU32(hasMat ? 1u : 0u);
        if (hasMat) {
            const auto& mat = e.GetComponent<MaterialComponent>();
            hash.UpdateU64(uint64_t(mat.MaterialHandle));
            hash.UpdateLengthFramed(mat.AssetPath);
            hash.UpdateU32(uint32_t(mat.SurfaceType));
            hash.UpdateU32(uint32_t(mat.CullMode));
            hash.Update(&mat.AlbedoColor, sizeof(mat.AlbedoColor));
            hash.Update(&mat.Roughness, sizeof(mat.Roughness));
            hash.Update(&mat.Metallic, sizeof(mat.Metallic));
            hash.Update(&mat.AOStrength, sizeof(mat.AOStrength));
            hash.Update(&mat.NormalStrength, sizeof(mat.NormalStrength));
            hash.UpdateLengthFramed(mat.AlbedoPath);
            hash.UpdateLengthFramed(mat.NormalPath);
            hash.UpdateLengthFramed(mat.ORMPath);
            hash.UpdateLengthFramed(mat.HeightPath);
            hash.UpdateU32(uint32_t(mat.ReliefMode));
            hash.Update(&mat.HeightScale, sizeof(mat.HeightScale));
            hash.Update(&mat.DisplacementMagnitude, sizeof(mat.DisplacementMagnitude));
            hash.Update(&mat.DisplacementCenter, sizeof(mat.DisplacementCenter));
            hash.UpdateU32(mat.UseMaterialGraph ? 1u : 0u);
            hash.UpdateU64(mat.GraphInstance.Overrides.size());
            for (const auto& [name, val] : mat.GraphInstance.Overrides) {
                hash.UpdateLengthFramed(name);
                hash.UpdateU32(uint32_t(val.Type));
                hash.UpdateU64(val.Components.size());
                for (float c : val.Components) hash.Update(&c, sizeof(c));
            }
            hash.UpdateU64(mat.GraphInstance.TextureOverrides.size());
            for (const auto& [name, texPath] : mat.GraphInstance.TextureOverrides) {
                hash.UpdateLengthFramed(name);
                hash.UpdateLengthFramed(texPath);
            }
            hash.UpdateU32(mat.IsDynamicMaterialInstance ? 1u : 0u);
            hash.UpdateU64(mat.DynamicInstanceId);
            hash.UpdateU64(reinterpret_cast<uintptr_t>(mat.RHIMaterialAsset.get()));
        }
        return hash.Finalize();
    }
}

std::shared_ptr<const WorldProxyInput> WorldStream::ProxyFor(uint64_t id) const {
    if (m->ProxyMembers.empty() || !m->ProxyMembers.contains(id)) return {};
    auto it = m->Owners.find(id);
    if (it == m->Owners.end() || !Ready(it->second,false) || m->Journal.contains(id)) return {};
    auto& slot = m->Slots.at(it->second);
    if (!slot.Proxy || !m->Plan.Layers().at(it->second.Layer).Enabled) return {};
    auto original = slot.Proxy->Authored.find(id);
    if (original == slot.Proxy->Authored.end() || original->second.IsZero() ||
        original->second != SurfaceStamp(Resolve(m->Plan.Manifest().Document.WorldUUID,id))) return {};
    return slot.Proxy;
}

Entity WorldStream::Resolve(uint64_t world, uint64_t entity) const {
    if (!m->Owner || m->Plan.Manifest().Document.WorldUUID != world) return {};
    auto it = m->Owners.find(entity);
    if (it != m->Owners.end() && !Ready(it->second, false)) return {};
    return m->Owner->GetEntityByUUID(UUID(entity));
}

bool WorldStream::Impl::Prepare(WorldCellKey key, Slot& slot) {
    KITE_PROFILE_SCOPE_CAT("WorldPartition::Prepare", "World");
    if (!Overlay(key, slot)) {
        Fail(key, WorldFailure::Save, "Invalid saved hierarchy");
        return false;
    }
    std::map<uint64_t, Group> groups;
    const auto& records = slot.Records.Entities;
    for (auto& [id, record] : records) {
        if (Owners.contains(id) || Owner->GetEntityByUUID(UUID(id))) {
            Fail(key, WorldFailure::Duplicate, "Conflicting UUID " + std::to_string(id));
            return false;
        }
        auto root = id;
        while (records.at(root).Parent) root = records.at(root).Parent;
        groups[root].Ids.push_back(id);
    }
    for (auto& [root, group] : groups) {
        if (group.Ids.size() > std::min(Plan.Limits().Spawn, Plan.Limits().Teardown)) {
            Fail(key, WorldFailure::Budget, "Indivisible hierarchy exceeds mutation budget");
            return false;
        }
        slot.Groups.push_back(std::move(group));
    }
    for (auto& [id, record] : records) Owners.emplace(id, key);
    if (slot.Proxy) {
        for (const auto& [authoredId, _] : slot.Proxy->Authored) ProxyMembers.insert(authoredId);
    }
    slot.Status.State = slot.Groups.empty() ? WorldState::Resident : WorldState::Activating;
    return true;
}

bool WorldStream::Impl::Publish(WorldCellKey key, Slot& slot, Group& group, bool& outPhysicsChanged) {
    KITE_PROFILE_SCOPE_CAT("WorldPartition::Publish", "World");
    SceneData stage;
    size_t textBytes = slot.Records.Header.size();
    for (auto id : group.Ids) textBytes += slot.Records.Entities.at(id).Text.size();
    std::string text;
    text.reserve(textBytes);
    text.append(slot.Records.Header);
    for (auto id : group.Ids) text.append(slot.Records.Entities.at(id).Text);
    if (!SceneSerializer(&stage).DeserializeFromString(text) ||
        stage.GetRegistry().view<IDComponent>().size() != group.Ids.size()) return false;
    auto& live = Owner->GetRegistry();
    auto& data = stage.GetRegistry();
    std::unordered_map<UUID, entt::entity> handles;
    std::unordered_map<uint64_t, uint64_t> remap;
    for (auto id : group.Ids) {
        auto src = stage.GetEntityByUUID(UUID(id));
        if (!src || Owner->GetEntityByUUID(UUID(id))) return false;
        group.Persistent |= Plan.Layers().at(key.Layer).SavePolicy == WorldSavePolicy::Persistent ||
            Journal.contains(id) || (src.HasComponent<WorldPartitionGroupComponent>() &&
            src.GetComponent<WorldPartitionGroupComponent>().SavePolicy == WorldSavePolicy::Persistent);
        if (Services.Prepare) {
            WorldRelease release;
            bool ok = Services.Prepare(key, slot.Status.Generation, src, release);
            if (release) group.Receipts.push_back(std::move(release));
            if (!ok) return false;
        }
        remap.emplace(id, id);
    }
    // No callbacks into simulation or frame extraction between these passes.
    for (auto id : group.Ids) {
        auto src = stage.GetEntityByUUID(UUID(id));
        auto entity = Owner->CreateEntityWithUUID(UUID(id), src.GetComponent<TagComponent>().Tag);
        if (!entity) return false;
        group.Handles[id] = entity;
        handles.emplace(UUID(id), entity);
    }
    for (auto id : group.Ids) {
        auto src = stage.GetEntityByUUID(UUID(id));
        auto dst = Owner->GetEntityByUUID(UUID(id));
        ComponentCodecRegistry::Get().CopyAllComponents({live, dst, data, src, handles});
        if (!Owner->CopyExtensions(dst, src, remap)) return false;
        if (auto* sections = stage.GetPassiveSections(src); sections && !Owner->HasPassiveSections(dst))
            for (auto& section : *sections) Owner->StorePassiveSection(dst, section.SectionName, section.Lines);
    }
    for (auto id : group.Ids) {
        auto parent = slot.Records.Entities.at(id).Parent;
        if (!parent) continue;
        auto entity = Owner->GetEntityByUUID(UUID(id));
        auto& h = live.get<HierarchyComponent>(entity);
        const auto& from = stage.GetEntityByUUID(UUID(id)).GetComponent<HierarchyComponent>();
        h.InheritScale = from.InheritScale;
        h.InheritTransform = from.InheritTransform;
        entity.SetParent(Owner->GetEntityByUUID(UUID(parent)), false);
        if (h.Parent != group.Handles.at(parent)) return false;
    }
    // UUID order can link a descendant before its ancestors. Once all links
    // exist, each leaf refreshes its whole path, including a standalone root.
    // The normal fixed phase still reconciles scene-wide topology changes.
    for (auto [id, entity] : group.Handles) {
        auto* h = live.try_get<HierarchyComponent>(entity);
        if (!h || h->Children.empty()) Owner->RecomputeWorldTransform(entity);
        if (!h || h->Parent == entt::null) Owner->PropagateEntityState(UUID(id));
    }
    Owner->OnCommandsApplied();
    for (auto [id, entity] : group.Handles) {
        if (auto* body = live.try_get<RigidBody3D>(entity); body && Owner->IsRuntimeActive()) {
            auto* physics = Owner->GetPhysicsScene();
            if (!physics) return false;
            if (body->RuntimeBodyID.IsInvalid()) {
                ScenePhysicsBridge::CreateBodyForEntity(*Owner, entity, physics);
                outPhysicsChanged = true;
            }
            if (body->RuntimeBodyID.IsInvalid() || !physics->IsBodyAlive(body->RuntimeBodyID)) return false;
        }
        if (Owner->IsRuntimeActive()) SceneAudioBridge::SyncEntityState(*Owner, entity);
        if (slot.Proxy && !group.Persistent && live.all_of<MeshInstance3D>(entity)) {
            auto member = slot.Proxy->Authored.find(id);
            if (member != slot.Proxy->Authored.end())
                member->second = SurfaceStamp(Owner->GetEntityByUUID(UUID(id)));
        }
    }
    return true;
}

void WorldStream::Impl::Remove(Group& group, bool& outPhysicsChanged) {
    KITE_PROFILE_SCOPE_CAT("WorldPartition::Remove", "World");
    for (auto it = group.Receipts.rbegin(); it != group.Receipts.rend(); ++it) (*it)();
    group.Receipts.clear();
    // Gameplay can parent independent actors to a streamed entity. Detach them
    // before removing any member, even if a UUID was recycled in the meantime.
    auto& live = Owner->GetRegistry();
    for (auto [id, handle] : group.Handles) {
        auto entity = Owner->GetEntityByUUID(UUID(id));
        if (!entity || entt::entity(entity) != handle) continue;
        if (live.all_of<RigidBody3D>(handle)) outPhysicsChanged = true;
        if (!entity.HasComponent<HierarchyComponent>()) continue;
        for (auto child : entity.GetChildren()) {
            const auto it = group.Handles.find(uint64_t(child.GetComponent<IDComponent>().ID));
            if (it == group.Handles.end() || it->second != entt::entity(child)) child.Unparent();
        }
    }
    // Scene destroys descendants recursively. Only destroy original handles,
    // never a new occupant that has acquired the same persistent ID.
    for (auto [id, handle] : group.Handles) {
        auto entity = Owner->GetEntityByUUID(UUID(id));
        if (entity && entt::entity(entity) == handle) Owner->DestroyEntity(entity);
    }
    group.Handles.clear();
}

void WorldStream::Impl::Rollback(Slot& slot) {
    bool dummyPhysicsChanged = false;
    for (auto it = slot.Groups.rbegin(); it != slot.Groups.rend(); ++it) Remove(*it, dummyPhysicsChanged);
    if (slot.Status.State != WorldState::Staged)
        for (auto& group : slot.Groups) for (auto id : group.Ids) Owners.erase(id);
    if (slot.Proxy) {
        for (const auto& [authoredId, _] : slot.Proxy->Authored) ProxyMembers.erase(authoredId);
    }
    slot.Groups.clear();
    slot.Published = 0;
}

void WorldStream::Impl::Mutate(std::chrono::steady_clock::time_point pumpStart) {
    KITE_PROFILE_SCOPE_CAT("WorldPartition::Mutate", "World");
    if (!Owner->CanMutate()) return;
    using Clock = std::chrono::steady_clock;
    const uint64_t capUs = std::min<uint64_t>(Plan.Limits().MutationMicros, 1500ull);
    const auto deadline = pumpStart + std::chrono::microseconds(capUs);
    auto canStartAnotherGroup = [&](bool anyChanged) {
        const auto now = Clock::now();
        if (now >= deadline) return false;
        if (anyChanged && (now + std::chrono::microseconds(LastGroupMutationMicros) >= deadline)) return false;
        return true;
    };
    auto updateCost = [&](Clock::time_point groupStart) {
        const uint64_t elapsedUs = static_cast<uint64_t>(
            std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - groupStart).count()));
        LastGroupMutationMicros = std::clamp<uint64_t>((LastGroupMutationMicros * 3ull + elapsedUs) / 4ull, 50ull, 1200ull);
    };
    auto spawn = Plan.Limits().Spawn, teardown = Plan.Limits().Teardown;
    auto cells = Plan.Manifest().Document.Streaming.MaxActivationsPerTick;
    bool changed = false;
    bool physicsChanged = false;
    for (auto it = Slots.begin(); it != Slots.end();) {
        auto& [key, slot] = *it++;
        if (slot.Status.State != WorldState::Retiring) continue;
        while (slot.Published && canStartAnotherGroup(changed)) {
            auto& group = slot.Groups[slot.Published - 1];
            if (group.Ids.size() > teardown) break;
            teardown -= uint32_t(group.Ids.size());
            const auto groupStart = Clock::now();
            Remove(group, physicsChanged);
            updateCost(groupStart);
            --slot.Published;
            changed = true;
        }
        if (!slot.Published) {
            Rollback(slot);
            Plan.Release(key);
            Slots.erase(key);
        }
    }
    for (auto& [key, slot] : Slots) {
        if (!cells || !spawn || !canStartAnotherGroup(changed)) break;
        if (slot.Status.State == WorldState::Staged && !Prepare(key, slot)) continue;
        if (slot.Status.State != WorldState::Activating) continue;
        --cells;
        while (slot.Published < slot.Groups.size() && canStartAnotherGroup(changed)) {
            auto& group = slot.Groups[slot.Published];
            if (group.Ids.size() > spawn) break;
            spawn -= uint32_t(group.Ids.size());
            const auto groupStart = Clock::now();
            bool ok = false;
            try { ok = Publish(key, slot, group, physicsChanged); }
            catch (const std::exception& error) { slot.Status.Reason = error.what(); }
            updateCost(groupStart);
            changed = true;
            if (!ok) {
                Fail(key, WorldFailure::Registration, slot.Status.Reason.empty() ?
                     "Failed to bind or register group" : slot.Status.Reason);
                break;
            }
            slot.Status.Prepared += group.Ids.size();
            if (++slot.Published == slot.Groups.size()) slot.Status.State = WorldState::Resident;
        }
    }
    if (changed) {
        if (Owner->IsRuntimeActive()) SceneNavigationBridge::SyncDynamicObstacles(*Owner, 0);
        if (physicsChanged) {
            if (auto* physics = Owner->GetPhysicsScene()) physics->OptimizeBroadPhase();
        }
    }
}
}
