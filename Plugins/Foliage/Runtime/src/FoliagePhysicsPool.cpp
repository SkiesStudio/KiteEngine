#include <KiteFoliage/FoliagePhysicsPool.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace KiteFoliage {
namespace {

struct CandidateTrunk {
    FoliageColliderSlotKey Key{};
    float DistSq = 0.0f;
    float CenterPos[3]{0.0f, 0.0f, 0.0f};
    float RotationWxyz[4]{1.0f, 0.0f, 0.0f, 0.0f};
    float Radius = 0.35f;
    float HalfHeight = 2.0f;
};

struct SlotKeyHash {
    std::size_t operator()(const FoliageColliderSlotKey& k) const noexcept {
        std::size_t h = std::hash<std::int32_t>{}(k.CellX);
        h ^= std::hash<std::int32_t>{}(k.CellZ) + 0x9e3779b9u + (h << 6u) + (h >> 2u);
        h ^= std::hash<std::string>{}(k.SpeciesId) + 0x9e3779b9u + (h << 6u) + (h >> 2u);
        h ^= std::hash<std::uint32_t>{}(k.InstanceIndex) + 0x9e3779b9u + (h << 6u) + (h >> 2u);
        return h;
    }
};

void ExtractOrientedQuaternion(const Kite::SDK::FoliageInstancePOD& inst, float outWxyz[4]) noexcept {
    // Extract orthonormal 3x3 rotation columns from TransformRow0..2
    float c0[3]{inst.TransformRow0[0], inst.TransformRow1[0], inst.TransformRow2[0]};
    float c1[3]{inst.TransformRow0[1], inst.TransformRow1[1], inst.TransformRow2[1]};
    float c2[3]{inst.TransformRow0[2], inst.TransformRow1[2], inst.TransformRow2[2]};
    auto norm = [](float v[3]) {
        const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (len > 1e-5f) {
            v[0] /= len; v[1] /= len; v[2] /= len;
            return true;
        }
        return false;
    };
    if (!norm(c0) || !norm(c1) || !norm(c2)) {
        outWxyz[0] = 1.0f; outWxyz[1] = 0.0f; outWxyz[2] = 0.0f; outWxyz[3] = 0.0f;
        return;
    }

    const float m00 = c0[0], m01 = c1[0], m02 = c2[0];
    const float m10 = c0[1], m11 = c1[1], m12 = c2[1];
    const float m20 = c0[2], m21 = c1[2], m22 = c2[2];
    const float trace = m00 + m11 + m22;
    float qw = 1.0f, qx = 0.0f, qy = 0.0f, qz = 0.0f;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        qw = 0.25f * s;
        qx = (m21 - m12) / s;
        qy = (m02 - m20) / s;
        qz = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        qw = (m21 - m12) / s;
        qx = 0.25f * s;
        qy = (m01 + m10) / s;
        qz = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        qw = (m02 - m20) / s;
        qx = (m01 + m10) / s;
        qy = 0.25f * s;
        qz = (m12 + m21) / s;
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        qw = (m10 - m01) / s;
        qx = (m02 + m20) / s;
        qy = (m12 + m21) / s;
        qz = 0.25f * s;
    }
    const float qLen = std::sqrt(qw * qw + qx * qx + qy * qy + qz * qz);
    if (qLen > 1e-6f) {
        outWxyz[0] = qw / qLen;
        outWxyz[1] = qx / qLen;
        outWxyz[2] = qy / qLen;
        outWxyz[3] = qz / qLen;
    } else {
        outWxyz[0] = 1.0f; outWxyz[1] = 0.0f; outWxyz[2] = 0.0f; outWxyz[3] = 0.0f;
    }
}

bool IsInstanceMaskedVisible(const FoliageCellSpeciesGroup& g, std::size_t idx) noexcept {
    if (idx >= g.Instances.size()) {
        return false;
    }
    const auto& inst = g.Instances[idx];
    if ((inst.DensityAndMaskFlags & kFoliageInstanceFlagActive) == 0u) {
        return false;
    }
    if (g.VisibilityBitmask.empty()) {
        return true;
    }
    const std::size_t word = idx / 64u;
    const std::size_t bit = idx % 64u;
    if (word >= g.VisibilityBitmask.size()) {
        return true;
    }
    return ((g.VisibilityBitmask[word] >> bit) & 1ull) != 0ull;
}

const FoliageSpeciesRuntimeDesc* FindSpeciesDesc(const NativeFoliageVolume& volume,
                                                 const std::string& speciesId) noexcept {
    for (const auto& s : volume.SpeciesPalette) {
        if (s.SpeciesId == speciesId) {
            return &s;
        }
    }
    return nullptr;
}

std::uint64_t SpawnCylinderMeshFallback(const Kite::SDK::PhysicsService* physics,
                                        std::uint64_t owner,
                                        std::uint64_t sceneId,
                                        const float centerPos[3],
                                        const float rotationWxyz[4],
                                        float radius,
                                        float halfHeight) {
    if (!physics || !physics->CreateStaticMeshBody) {
        return 0ull;
    }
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
    desc.RotationWxyz[0] = rotationWxyz[0];
    desc.RotationWxyz[1] = rotationWxyz[1];
    desc.RotationWxyz[2] = rotationWxyz[2];
    desc.RotationWxyz[3] = rotationWxyz[3];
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

    std::unordered_map<std::string, const FoliageSpeciesRuntimeDesc*> speciesMap;
    speciesMap.reserve(volume.SpeciesPalette.size());
    for (const auto& sp : volume.SpeciesPalette) {
        if (sp.EnableTrunkCollider) {
            speciesMap[sp.SpeciesId] = &sp;
        }
    }

    std::vector<CandidateTrunk> candidates;
    if (!speciesMap.empty()) {
        for (const auto& cell : volume.Cells) {
            if (!cell.Resident && volume.EnableStreaming) {
                continue;
            }
            const float cx = std::clamp(observerX, cell.BoundsMin[0], cell.BoundsMax[0]);
            const float cz = std::clamp(observerZ, cell.BoundsMin[2], cell.BoundsMax[2]);
            const float bdx = observerX - cx;
            const float bdz = observerZ - cz;
            if (bdx * bdx + bdz * bdz > radiusSq) {
                continue;
            }

            for (const auto& g : cell.Species) {
                const auto it = speciesMap.find(g.SpeciesId);
                if (it == speciesMap.end()) {
                    continue;
                }
                const auto* desc = it->second;
                const float baseRadius = std::max(0.08f, desc->TrunkColliderRadius);
                const float baseHalfH = std::max(0.25f, 0.5f * desc->TrunkColliderHeight);

                for (std::uint32_t i = 0u; i < static_cast<std::uint32_t>(g.Instances.size()); ++i) {
                    if (!IsInstanceMaskedVisible(g, i)) {
                        continue;
                    }
                    const auto& inst = g.Instances[i];
                    const float px = inst.TransformRow0[3];
                    const float py = inst.TransformRow1[3];
                    const float pz = inst.TransformRow2[3];
                    const float dx = px - observerX;
                    const float dy = py - observerY;
                    const float dz = pz - observerZ;
                    const float distSq = dx * dx + dy * dy + dz * dz;
                    if (distSq > radiusSq) {
                        continue;
                    }

                    const float scale = std::clamp(inst.ScaleBias, 0.25f, 4.0f);
                    const float upLenSq =
                        inst.TransformRow0[1] * inst.TransformRow0[1] +
                        inst.TransformRow1[1] * inst.TransformRow1[1] +
                        inst.TransformRow2[1] * inst.TransformRow2[1];
                    const float upInv = (upLenSq > 1e-6f) ? (1.0f / std::sqrt(upLenSq)) : 1.0f;
                    const float upY[3]{
                        inst.TransformRow0[1] * upInv,
                        inst.TransformRow1[1] * upInv,
                        inst.TransformRow2[1] * upInv
                    };

                    CandidateTrunk cand{};
                    cand.Key = {cell.CellX, cell.CellZ, g.SpeciesId, i};
                    cand.DistSq = distSq;
                    cand.CenterPos[0] = px + upY[0] * baseHalfH * scale;
                    cand.CenterPos[1] = py + upY[1] * baseHalfH * scale;
                    cand.CenterPos[2] = pz + upY[2] * baseHalfH * scale;
                    ExtractOrientedQuaternion(inst, cand.RotationWxyz);
                    cand.Radius = baseRadius * scale;
                    cand.HalfHeight = baseHalfH * scale;
                    candidates.push_back(std::move(cand));
                }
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

    // O(1) hash-set eviction & insertion
    std::unordered_set<FoliageColliderSlotKey, SlotKeyHash> targetSet;
    targetSet.reserve(candidates.size() * 2u + 8u);
    for (const auto& c : candidates) {
        targetSet.insert(c.Key);
    }

    std::unordered_set<FoliageColliderSlotKey, SlotKeyHash> activeSet;
    activeSet.reserve(ActiveEntries.size() * 2u + 8u);
    for (std::size_t idx = ActiveEntries.size(); idx > 0u; --idx) {
        auto& entry = ActiveEntries[idx - 1u];
        if (targetSet.find(entry.Key) == targetSet.end()) {
            if (physics->DestroyPluginBody && entry.BodyId != 0ull) {
                physics->DestroyPluginBody(physics->User, owner, volume.SceneId, entry.BodyId);
            }
            ActiveEntries[idx - 1u] = std::move(ActiveEntries.back());
            ActiveEntries.pop_back();
        } else {
            activeSet.insert(entry.Key);
        }
    }

    const bool hasPrimitiveApi =
        (physics->StructSize >= sizeof(Kite::SDK::PhysicsService) && physics->CreateStaticPrimitiveBody != nullptr);

    for (const auto& cand : candidates) {
        if (ActiveEntries.size() >= cap) {
            break;
        }
        if (activeSet.find(cand.Key) != activeSet.end()) {
            continue;
        }

        std::uint64_t bodyId = 0ull;
        if (hasPrimitiveApi) {
            Kite::SDK::StaticPrimitiveBodyDescPOD desc{};
            desc.StructSize = sizeof(desc);
            desc.Version = Kite::SDK::Version;
            desc.Shape = Kite::SDK::StaticPrimitiveShape::Cylinder;
            desc.Position[0] = cand.CenterPos[0];
            desc.Position[1] = cand.CenterPos[1];
            desc.Position[2] = cand.CenterPos[2];
            desc.RotationWxyz[0] = cand.RotationWxyz[0];
            desc.RotationWxyz[1] = cand.RotationWxyz[1];
            desc.RotationWxyz[2] = cand.RotationWxyz[2];
            desc.RotationWxyz[3] = cand.RotationWxyz[3];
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
                physics, owner, volume.SceneId, cand.CenterPos, cand.RotationWxyz, cand.Radius, cand.HalfHeight);
        }

        if (bodyId != 0ull) {
            activeSet.insert(cand.Key);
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
    if (!emit || !clipMin3 || !clipMax3 || volume.SceneId == 0ull) {
        return;
    }
    std::vector<Kite::SDK::NavModifierVolumePOD> modifiers;
    for (const auto& cell : volume.Cells) {
        if (!cell.Resident && volume.EnableStreaming) {
            continue;
        }
        if (cell.BoundsMax[0] < clipMin3[0] || cell.BoundsMin[0] > clipMax3[0] ||
            cell.BoundsMax[2] < clipMin3[2] || cell.BoundsMin[2] > clipMax3[2]) {
            continue;
        }
        for (const auto& g : cell.Species) {
            const auto* desc = FindSpeciesDesc(volume, g.SpeciesId);
            if (!desc || !desc->EnableNavObstacle) {
                continue;
            }
            const float radius = std::max(0.1f, desc->TrunkColliderRadius);
            const float height = std::max(0.5f, desc->TrunkColliderHeight);
            for (std::uint32_t i = 0u; i < static_cast<std::uint32_t>(g.Instances.size()); ++i) {
                if (!IsInstanceMaskedVisible(g, i)) {
                    continue;
                }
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
                mod.Shape = 1u;
                mod.AreaId = 0u;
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

    if (modifiers.empty()) {
        return;
    }
    Kite::SDK::NavTriangleChunkPOD chunk{};
    chunk.StructSize = sizeof(chunk);
    chunk.Version = Kite::SDK::Version;
    chunk.Modifiers = modifiers.data();
    chunk.ModifierCount = static_cast<std::uint32_t>(modifiers.size());
    emit(emitUser, &chunk);
}

} // namespace KiteFoliage
