#include <KiteFoliage/FoliagePhysicsPool.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <algorithm>
#include <cmath>

namespace KiteFoliage {
namespace {

struct CandidateTrunk {
    FoliageColliderSlotKey Key{};
    float DistSq = 0.0f;
    float CenterPos[3]{0.0f, 0.0f, 0.0f};
    float Radius = 0.35f;
    float HalfHeight = 2.0f;
};

bool IsInstanceMaskedVisible(const FoliageCellSpeciesGroup& g, std::size_t idx) noexcept {
    if (idx >= g.Instances.size()) return false;
    const auto& inst = g.Instances[idx];
    if ((inst.DensityAndMaskFlags & 1u) == 0u) return false;
    if (g.VisibilityBitmask.empty()) return true;
    const std::size_t word = idx / 64u;
    const std::size_t bit = idx % 64u;
    if (word >= g.VisibilityBitmask.size()) return true;
    return ((g.VisibilityBitmask[word] >> bit) & 1ull) != 0ull;
}

const FoliageSpeciesRuntimeDesc* FindSpeciesDesc(const NativeFoliageVolume& volume,
                                                 const std::string& speciesId) noexcept {
    for (const auto& s : volume.SpeciesPalette) {
        if (s.SpeciesId == speciesId) return &s;
    }
    return nullptr;
}

std::uint64_t SpawnCylinderMeshFallback(const Kite::SDK::PhysicsService* physics,
                                        std::uint64_t owner,
                                        std::uint64_t sceneId,
                                        const float centerPos[3],
                                        float radius,
                                        float halfHeight) {
    if (!physics || !physics->CreateStaticMeshBody) return 0ull;
    constexpr int kSides = 8;
    std::vector<float> verts;
    std::vector<std::uint32_t> indices;
    verts.reserve((kSides * 2) * 3);
    for (int i = 0; i < kSides; ++i) {
        const float a = (static_cast<float>(i) / kSides) * 6.2831853f;
        const float x = std::cos(a) * radius;
        const float z = std::sin(a) * radius;
        verts.push_back(x); verts.push_back(-halfHeight); verts.push_back(z);
        verts.push_back(x); verts.push_back(halfHeight);  verts.push_back(z);
    }
    for (int i = 0; i < kSides; ++i) {
        const std::uint32_t i0 = static_cast<std::uint32_t>(i * 2);
        const std::uint32_t i1 = static_cast<std::uint32_t>(i * 2 + 1);
        const std::uint32_t j0 = static_cast<std::uint32_t>(((i + 1) % kSides) * 2);
        const std::uint32_t j1 = static_cast<std::uint32_t>(((i + 1) % kSides) * 2 + 1);
        indices.push_back(i0); indices.push_back(i1); indices.push_back(j1);
        indices.push_back(i0); indices.push_back(j1); indices.push_back(j0);
    }
    Kite::SDK::StaticMeshBodyDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    desc.Position[0] = centerPos[0];
    desc.Position[1] = centerPos[1];
    desc.Position[2] = centerPos[2];
    desc.RotationWxyz[0] = 1.0f;
    desc.VerticesXYZ = verts.data();
    desc.VertexCount = static_cast<std::uint32_t>(verts.size() / 3u);
    desc.Indices = indices.data();
    desc.IndexCount = static_cast<std::uint32_t>(indices.size());
    desc.ActiveEdgeCosThreshold = 0.9659258f;
    desc.Friction = 0.6f;
    desc.Restitution = 0.0f;
    std::uint64_t bodyId = 0ull;
    if (physics->CreateStaticMeshBody(physics->User, owner, sceneId, &desc, &bodyId) == Kite::SDK::PhysicsStatus::Ok) {
        return bodyId;
    }
    return 0ull;
}

} // namespace

void FoliagePhysicsPool::Update(const NativeFoliageVolume& volume,
                                const Kite::SDK::PhysicsService* physics,
                                std::uint64_t owner,
                                float observerX,
                                float observerY,
                                float observerZ) {
    const std::uint32_t cap = std::max<std::uint32_t>(1u, volume.MaxActiveTrunkColliders);
    Stats.PoolCapacity = cap;
    Stats.PoolSaturated = false;
    Stats.EligibleTrunkCount = 0u;

    if (!physics || owner == 0ull || volume.SceneId == 0ull) {
        Stats.ActiveColliderCount = static_cast<std::uint32_t>(ActiveEntries.size());
        return;
    }

    const float activeRadius = std::clamp(volume.TrunkCollisionRadiusMeters, 30.0f, 50.0f);
    const float radiusSq = activeRadius * activeRadius;

    std::vector<CandidateTrunk> candidates;
    for (const auto& cell : volume.Cells) {
        if (!cell.Resident && volume.EnableStreaming) continue;
        for (const auto& g : cell.Species) {
            const auto* desc = FindSpeciesDesc(volume, g.SpeciesId);
            if (!desc || !desc->EnableTrunkCollider) continue;

            const float baseRadius = std::max(0.08f, desc->TrunkColliderRadius);
            const float baseHalfH = std::max(0.25f, 0.5f * desc->TrunkColliderHeight);

            for (std::uint32_t i = 0u; i < static_cast<std::uint32_t>(g.Instances.size()); ++i) {
                if (!IsInstanceMaskedVisible(g, i)) continue;
                const auto& inst = g.Instances[i];
                const float px = inst.TransformRow0[3];
                const float py = inst.TransformRow1[3];
                const float pz = inst.TransformRow2[3];
                const float dx = px - observerX;
                const float dy = py - observerY;
                const float dz = pz - observerZ;
                const float distSq = dx * dx + dy * dy + dz * dz;
                if (distSq > radiusSq) continue;

                const float scale = std::clamp(inst.ScaleBias, 0.25f, 4.0f);
                CandidateTrunk cand{};
                cand.Key = {cell.CellX, cell.CellZ, g.SpeciesId, i};
                cand.DistSq = distSq;
                cand.CenterPos[0] = px;
                cand.CenterPos[1] = py + baseHalfH * scale;
                cand.CenterPos[2] = pz;
                cand.Radius = baseRadius * scale;
                cand.HalfHeight = baseHalfH * scale;
                candidates.push_back(std::move(cand));
            }
        }
    }

    Stats.EligibleTrunkCount = static_cast<std::uint32_t>(candidates.size());
    if (candidates.size() > cap) {
        Stats.PoolSaturated = true;
        std::nth_element(candidates.begin(),
                         candidates.begin() + static_cast<std::ptrdiff_t>(cap),
                         candidates.end(),
                         [](const CandidateTrunk& a, const CandidateTrunk& b) { return a.DistSq < b.DistSq; });
        candidates.resize(cap);
    }

    // Destroy bodies whose instance keys are no longer in the selected target set
    for (auto it = ActiveEntries.begin(); it != ActiveEntries.end();) {
        const bool keep = std::any_of(candidates.begin(), candidates.end(),
                                      [&](const CandidateTrunk& c) { return c.Key == it->Key; });
        if (!keep) {
            if (physics->DestroyPluginBody && it->BodyId != 0ull) {
                physics->DestroyPluginBody(physics->User, owner, volume.SceneId, it->BodyId);
            }
            it = ActiveEntries.erase(it);
        } else {
            ++it;
        }
    }

    // Create bodies for newly entering trunks
    const bool hasPrimitiveApi =
        (physics->StructSize >= sizeof(Kite::SDK::PhysicsService) && physics->CreateStaticPrimitiveBody != nullptr);

    for (const auto& cand : candidates) {
        if (ActiveEntries.size() >= cap) break;
        const bool alreadyActive = std::any_of(ActiveEntries.begin(), ActiveEntries.end(),
                                               [&](const FoliageColliderPoolEntry& e) { return e.Key == cand.Key; });
        if (alreadyActive) continue;

        std::uint64_t bodyId = 0ull;
        if (hasPrimitiveApi) {
            Kite::SDK::StaticPrimitiveBodyDescPOD desc{};
            desc.StructSize = sizeof(desc);
            desc.Version = Kite::SDK::Version;
            desc.Shape = Kite::SDK::StaticPrimitiveShape::Cylinder;
            desc.Position[0] = cand.CenterPos[0];
            desc.Position[1] = cand.CenterPos[1];
            desc.Position[2] = cand.CenterPos[2];
            desc.RotationWxyz[0] = 1.0f;
            desc.Radius = cand.Radius;
            desc.HalfHeight = cand.HalfHeight;
            desc.Friction = 0.6f;
            desc.Restitution = 0.0f;
            if (physics->CreateStaticPrimitiveBody(
                    physics->User, owner, volume.SceneId, &desc, &bodyId) != Kite::SDK::PhysicsStatus::Ok) {
                bodyId = 0ull;
            }
        } else {
            bodyId = SpawnCylinderMeshFallback(
                physics, owner, volume.SceneId, cand.CenterPos, cand.Radius, cand.HalfHeight);
        }

        if (bodyId != 0ull) {
            ActiveEntries.push_back({cand.Key, bodyId});
        }
    }

    Stats.ActiveColliderCount = static_cast<std::uint32_t>(ActiveEntries.size());
}

bool FoliagePhysicsPool::ReleaseInstanceCollider(std::int32_t cellX,
                                                 std::int32_t cellZ,
                                                 const std::string& speciesId,
                                                 std::uint32_t instanceIndex,
                                                 const Kite::SDK::PhysicsService* physics,
                                                 std::uint64_t owner,
                                                 std::uint64_t sceneId) {
    FoliageColliderSlotKey target{cellX, cellZ, speciesId, instanceIndex};
    for (auto it = ActiveEntries.begin(); it != ActiveEntries.end(); ++it) {
        if (it->Key == target) {
            if (physics && physics->DestroyPluginBody && owner != 0ull && sceneId != 0ull && it->BodyId != 0ull) {
                physics->DestroyPluginBody(physics->User, owner, sceneId, it->BodyId);
            }
            ActiveEntries.erase(it);
            Stats.ActiveColliderCount = static_cast<std::uint32_t>(ActiveEntries.size());
            return true;
        }
    }
    return false;
}

void FoliagePhysicsPool::ClearAll(const Kite::SDK::PhysicsService* physics,
                                  std::uint64_t owner,
                                  std::uint64_t sceneId) {
    if (physics && physics->DestroyPluginBody && owner != 0ull && sceneId != 0ull) {
        for (const auto& entry : ActiveEntries) {
            if (entry.BodyId != 0ull) {
                physics->DestroyPluginBody(physics->User, owner, sceneId, entry.BodyId);
            }
        }
    }
    ActiveEntries.clear();
    Stats.ActiveColliderCount = 0u;
    Stats.EligibleTrunkCount = 0u;
    Stats.PoolSaturated = false;
}

void FoliagePhysicsPool::EmitNavMeshTrunkObstacles(const NativeFoliageVolume& volume,
                                                     const float* clipMin3,
                                                     const float* clipMax3,
                                                     Kite::SDK::NavWalkableEmitFn emit,
                                                     void* emitUser) {
    if (!emit || !clipMin3 || !clipMax3 || volume.SceneId == 0ull) return;
    std::vector<Kite::SDK::NavModifierVolumePOD> modifiers;
    for (const auto& cell : volume.Cells) {
        if (!cell.Resident && volume.EnableStreaming) continue;
        if (cell.BoundsMax[0] < clipMin3[0] || cell.BoundsMin[0] > clipMax3[0] ||
            cell.BoundsMax[2] < clipMin3[2] || cell.BoundsMin[2] > clipMax3[2]) {
            continue;
        }
        for (const auto& g : cell.Species) {
            const auto* desc = FindSpeciesDesc(volume, g.SpeciesId);
            if (!desc || !desc->EnableNavObstacle) continue;
            const float radius = std::max(0.1f, desc->TrunkColliderRadius);
            const float height = std::max(0.5f, desc->TrunkColliderHeight);
            for (std::uint32_t i = 0u; i < static_cast<std::uint32_t>(g.Instances.size()); ++i) {
                if (!IsInstanceMaskedVisible(g, i)) continue;
                const auto& inst = g.Instances[i];
                const float px = inst.TransformRow0[3];
                const float py = inst.TransformRow1[3];
                const float pz = inst.TransformRow2[3];
                const float scale = std::clamp(inst.ScaleBias, 0.25f, 4.0f);
                const float rScaled = radius * scale;
                if (px + rScaled < clipMin3[0] || px - rScaled > clipMax3[0] ||
                    pz + rScaled < clipMin3[2] || pz - rScaled > clipMax3[2]) {
                    continue;
                }
                Kite::SDK::NavModifierVolumePOD mod{};
                mod.StructSize = sizeof(mod);
                mod.Version = Kite::SDK::Version;
                mod.Shape = 1u; // Cylinder trunk obstacle
                mod.AreaId = 0u; // Unwalkable
                mod.Priority = 10;
                mod.AgentTypeMask = 0xFFFFFFFFu;
                mod.Center[0] = px;
                mod.Center[1] = py + 0.5f * height * scale;
                mod.Center[2] = pz;
                mod.Radius = rScaled;
                mod.Height = height * scale;
                modifiers.push_back(mod);
            }
        }
    }

    if (modifiers.empty()) return;
    Kite::SDK::NavTriangleChunkPOD chunk{};
    chunk.StructSize = sizeof(chunk);
    chunk.Version = Kite::SDK::Version;
    chunk.Modifiers = modifiers.data();
    chunk.ModifierCount = static_cast<std::uint32_t>(modifiers.size());
    emit(emitUser, &chunk);
}

} // namespace KiteFoliage
