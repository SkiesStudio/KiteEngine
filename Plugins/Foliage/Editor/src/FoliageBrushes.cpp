#include <KiteFoliageEditor/FoliageBrushes.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace KiteFoliageEditor {
namespace {

std::uint32_t HashMix(std::uint32_t x) noexcept {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float HashFloat01(std::uint32_t h) noexcept {
    return static_cast<float>(h & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

Kite::SDK::FoliageInstancePOD MakePlacedInstance(float wx,
                                                 float wy,
                                                 float wz,
                                                 float yawRad,
                                                 float scale,
                                                 std::uint32_t seed) noexcept {
    Kite::SDK::FoliageInstancePOD inst{};
    const float c = std::cos(yawRad) * scale;
    const float s = std::sin(yawRad) * scale;
    inst.TransformRow0[0] = c;
    inst.TransformRow0[1] = 0.0f;
    inst.TransformRow0[2] = -s;
    inst.TransformRow0[3] = wx;
    inst.TransformRow1[0] = 0.0f;
    inst.TransformRow1[1] = scale;
    inst.TransformRow1[2] = 0.0f;
    inst.TransformRow1[3] = wy;
    inst.TransformRow2[0] = s;
    inst.TransformRow2[1] = 0.0f;
    inst.TransformRow2[2] = c;
    inst.TransformRow2[3] = wz;
    inst.Seed = seed;
    inst.GroundColorTintRGBA8 = 0xFFFFFFFFu;
    inst.ScaleBias = scale;
    inst.DensityAndMaskFlags = 1u;
    return inst;
}

void ScaleInstanceLinear(Kite::SDK::FoliageInstancePOD& inst, float ratio) noexcept {
    if (!(ratio > 0.0f)) return;
    for (int i = 0; i < 3; ++i) {
        inst.TransformRow0[i] *= ratio;
        inst.TransformRow1[i] *= ratio;
        inst.TransformRow2[i] *= ratio;
    }
    inst.ScaleBias = std::clamp(inst.ScaleBias * ratio, 0.1f, 10.0f);
}

void EnsureCellBoundsIncludePoint(KiteFoliage::FoliageSpatialCell& cell, float x, float y, float z) noexcept {
    cell.BoundsMin[0] = std::min(cell.BoundsMin[0], x);
    cell.BoundsMin[1] = std::min(cell.BoundsMin[1], y);
    cell.BoundsMin[2] = std::min(cell.BoundsMin[2], z);
    cell.BoundsMax[0] = std::max(cell.BoundsMax[0], x);
    cell.BoundsMax[1] = std::max(cell.BoundsMax[1], y + 4.0f);
    cell.BoundsMax[2] = std::max(cell.BoundsMax[2], z);
}

KiteFoliage::FoliageSpatialCell* FindOrCreateCell(KiteFoliage::NativeFoliageVolume& vol,
                                                  std::int32_t cellX,
                                                  std::int32_t cellZ) {
    for (auto& c : vol.Cells) {
        if (c.CellX == cellX && c.CellZ == cellZ) {
            c.Resident = true;
            return &c;
        }
    }
    KiteFoliage::FoliageSpatialCell cell{};
    cell.CellX = cellX;
    cell.CellZ = cellZ;
    cell.CellSizeMeters = std::max(vol.CellSizeMeters, 8.0f);
    const float originX = static_cast<float>(cellX) * cell.CellSizeMeters;
    const float originZ = static_cast<float>(cellZ) * cell.CellSizeMeters;
    cell.BoundsMin = {originX, 0.0f, originZ};
    cell.BoundsMax = {originX + cell.CellSizeMeters, 32.0f, originZ + cell.CellSizeMeters};
    cell.Resident = true;
    vol.Cells.push_back(std::move(cell));
    return &vol.Cells.back();
}

const KiteFoliage::FoliageSpeciesRuntimeDesc* ResolveTargetSpecies(const KiteFoliage::NativeFoliageVolume& vol,
                                                                   const std::string& filterId) {
    if (!filterId.empty()) {
        for (const auto& sp : vol.SpeciesPalette) {
            if (sp.SpeciesId == filterId) return &sp;
        }
    }
    if (!vol.SpeciesPalette.empty()) return &vol.SpeciesPalette.front();
    return nullptr;
}

KiteFoliage::FoliageCellSpeciesGroup* FindOrCreateSpeciesGroup(KiteFoliage::FoliageSpatialCell& cell,
                                                               const KiteFoliage::FoliageSpeciesRuntimeDesc* tmpl,
                                                               const std::string& fallbackId) {
    const std::string targetId = tmpl ? tmpl->SpeciesId : (fallbackId.empty() ? std::string("DefaultSpecies") : fallbackId);
    for (auto& g : cell.Species) {
        if (g.SpeciesId == targetId) return &g;
    }
    KiteFoliage::FoliageCellSpeciesGroup group{};
    group.SpeciesId = targetId;
    if (tmpl) {
        group.MaterialPath = tmpl->MaterialPath;
        group.MeshPaths = tmpl->MeshPaths;
        group.LODDistances = tmpl->LODDistances;
        group.LODCount = tmpl->LODCount;
        group.ShadowPolicy = tmpl->ShadowPolicy;
        group.CullDistance = tmpl->CullDistance;
        group.ScaleToZeroStart = tmpl->ScaleToZeroStart;
        group.DitherTransitionWidth = tmpl->DitherTransitionWidth;
        group.SpecHash = tmpl->SpecHash;
    }
    cell.Species.push_back(std::move(group));
    return &cell.Species.back();
}

void SyncVisibilityBitmaskSize(KiteFoliage::FoliageCellSpeciesGroup& g) {
    const std::size_t n = g.Instances.size();
    const std::size_t words = (n + 63u) / 64u;
    g.VisibilityBitmask.assign(words, ~0ull);
}

KiteFoliage::FoliageCellSpeciesGroup* FindSpeciesGroup(KiteFoliage::NativeFoliageVolume& vol,
                                                       std::int32_t cellX,
                                                       std::int32_t cellZ,
                                                       const std::string& speciesId) {
    for (auto& c : vol.Cells) {
        if (c.CellX != cellX || c.CellZ != cellZ) continue;
        for (auto& g : c.Species) {
            if (g.SpeciesId == speciesId) return &g;
        }
    }
    return nullptr;
}

bool Dist2DInside(const Kite::SDK::FoliageInstancePOD& inst, float wx, float wz, float rSq) noexcept {
    const float dx = inst.TransformRow0[3] - wx;
    const float dz = inst.TransformRow2[3] - wz;
    return (dx * dx + dz * dz) <= rSq;
}

} // namespace

std::size_t FoliageStrokeDelta::EstimatedBytes() const noexcept {
    std::size_t total = sizeof(*this);
    total += Modified.size() * sizeof(FoliageBrushModifiedRecord);
    for (const auto& m : Modified) total += m.SpeciesId.capacity();
    total += Removed.size() * sizeof(FoliageBrushInstanceRecord);
    for (const auto& r : Removed) total += r.SpeciesId.capacity();
    total += Added.size() * sizeof(FoliageBrushInstanceRecord);
    for (const auto& a : Added) total += a.SpeciesId.capacity();
    return total;
}

bool FoliageStrokeDelta::ApplyBefore(KiteFoliage::NativeFoliageVolume& volume) const {
    if (IsEmpty()) return false;
    // 1. Undo Added in reverse order
    for (auto it = Added.rbegin(); it != Added.rend(); ++it) {
        if (auto* g = FindSpeciesGroup(volume, it->CellX, it->CellZ, it->SpeciesId)) {
            if (it->InstanceIndex < g->Instances.size()) {
                g->Instances.erase(g->Instances.begin() + static_cast<std::ptrdiff_t>(it->InstanceIndex));
                SyncVisibilityBitmaskSize(*g);
            }
        }
    }
    // 2. Restore Removed in forward (ascending) order
    for (const auto& r : Removed) {
        auto* cell = FindOrCreateCell(volume, r.CellX, r.CellZ);
        if (!cell) continue;
        const auto* tmpl = ResolveTargetSpecies(volume, r.SpeciesId);
        auto* g = FindOrCreateSpeciesGroup(*cell, tmpl, r.SpeciesId);
        const std::size_t idx = std::min<std::size_t>(r.InstanceIndex, g->Instances.size());
        g->Instances.insert(g->Instances.begin() + static_cast<std::ptrdiff_t>(idx), r.Instance);
        SyncVisibilityBitmaskSize(*g);
    }
    // 3. Revert Modified
    for (const auto& m : Modified) {
        if (auto* g = FindSpeciesGroup(volume, m.CellX, m.CellZ, m.SpeciesId)) {
            if (m.InstanceIndex < g->Instances.size()) {
                g->Instances[m.InstanceIndex] = m.Before;
            }
        }
    }
    return true;
}

bool FoliageStrokeDelta::ApplyAfter(KiteFoliage::NativeFoliageVolume& volume) const {
    if (IsEmpty()) return false;
    // 1. Apply Modified
    for (const auto& m : Modified) {
        if (auto* g = FindSpeciesGroup(volume, m.CellX, m.CellZ, m.SpeciesId)) {
            if (m.InstanceIndex < g->Instances.size()) {
                g->Instances[m.InstanceIndex] = m.After;
            }
        }
    }
    // 2. Remove Removed in reverse order
    for (auto it = Removed.rbegin(); it != Removed.rend(); ++it) {
        if (auto* g = FindSpeciesGroup(volume, it->CellX, it->CellZ, it->SpeciesId)) {
            if (it->InstanceIndex < g->Instances.size()) {
                g->Instances.erase(g->Instances.begin() + static_cast<std::ptrdiff_t>(it->InstanceIndex));
                SyncVisibilityBitmaskSize(*g);
            }
        }
    }
    // 3. Insert Added in forward (ascending) order
    for (const auto& a : Added) {
        auto* cell = FindOrCreateCell(volume, a.CellX, a.CellZ);
        if (!cell) continue;
        const auto* tmpl = ResolveTargetSpecies(volume, a.SpeciesId);
        auto* g = FindOrCreateSpeciesGroup(*cell, tmpl, a.SpeciesId);
        const std::size_t idx = std::min<std::size_t>(a.InstanceIndex, g->Instances.size());
        g->Instances.insert(g->Instances.begin() + static_cast<std::ptrdiff_t>(idx), a.Instance);
        EnsureCellBoundsIncludePoint(*cell, a.Instance.TransformRow0[3], a.Instance.TransformRow1[3], a.Instance.TransformRow2[3]);
        SyncVisibilityBitmaskSize(*g);
    }
    return true;
}

std::uint32_t FoliageBrushes::ApplyStroke(KiteFoliage::NativeFoliageVolume& volume,
                                          const FoliageBrushSettings& settings,
                                          float worldX,
                                          float worldY,
                                          float worldZ,
                                          FoliageStrokeDelta* outDelta) {
    if (outDelta) *outDelta = {};
    const float cellSize = std::max(volume.CellSizeMeters, 8.0f);
    const float radius = std::max(0.25f, settings.RadiusMeters);
    const float rSq = radius * radius;
    const KiteFoliage::FoliageSpeciesRuntimeDesc* targetTmpl = ResolveTargetSpecies(volume, settings.SpeciesFilterId);
    const std::string targetSpeciesId =
        targetTmpl ? targetTmpl->SpeciesId : (settings.SpeciesFilterId.empty() ? std::string("DefaultSpecies") : settings.SpeciesFilterId);

    auto worldToCell = [&](float v) -> std::int32_t {
        return static_cast<std::int32_t>(std::floor(v / cellSize));
    };

    auto appendWithSpacingCheck = [&](float px, float py, float pz, std::uint32_t instSeed, float scale, float minSpacing) -> bool {
        if (outDelta && outDelta->EstimatedBytes() + sizeof(FoliageBrushInstanceRecord) + targetSpeciesId.size() >= FoliageStrokeDelta::kMaxStrokeBytes) {
            return false;
        }
        const float minSq = minSpacing * minSpacing;
        if (minSq > 0.0f) {
            for (const auto& cell : volume.Cells) {
                for (const auto& g : cell.Species) {
                    if (g.SpeciesId != targetSpeciesId) continue;
                    for (const auto& existing : g.Instances) {
                        const float dx = existing.TransformRow0[3] - px;
                        const float dz = existing.TransformRow2[3] - pz;
                        if (dx * dx + dz * dz < minSq) return false;
                    }
                }
            }
        }
        const std::int32_t cx = worldToCell(px);
        const std::int32_t cz = worldToCell(pz);
        auto* cell = FindOrCreateCell(volume, cx, cz);
        auto* g = FindOrCreateSpeciesGroup(*cell, targetTmpl, targetSpeciesId);
        const float yaw = HashFloat01(HashMix(instSeed ^ 0xA511E9B3u)) * 6.2831853f;
        const auto inst = MakePlacedInstance(px, py, pz, yaw, scale, instSeed);
        const std::uint32_t idx = static_cast<std::uint32_t>(g->Instances.size());
        g->Instances.push_back(inst);
        EnsureCellBoundsIncludePoint(*cell, px, py, pz);
        SyncVisibilityBitmaskSize(*g);
        if (outDelta) {
            outDelta->Added.push_back({cx, cz, g->SpeciesId, idx, inst});
        }
        return true;
    };

    std::uint32_t affected = 0u;
    switch (settings.Mode) {
        case FoliageBrushMode::SinglePlace: {
            const float scale = std::clamp(settings.ScaleMultiplier, 0.1f, 10.0f);
            if (appendWithSpacingCheck(worldX, worldY, worldZ, settings.Seed != 0u ? settings.Seed : 1u, scale, 0.0f)) {
                ++affected;
            }
            return affected;
        }
        case FoliageBrushMode::Paint: {
            const float minSpacing = std::max(0.25f,
                targetTmpl ? std::max(settings.MinSpacingMeters, targetTmpl->MinSpacingMeters) : settings.MinSpacingMeters);
            const float area = 3.14159265f * rSq;
            const std::uint32_t attempts = std::clamp(
                static_cast<std::uint32_t>(std::ceil(area * std::max(0.05f, settings.Density) * 0.25f)), 4u, 256u);
            for (std::uint32_t i = 0u; i < attempts; ++i) {
                const std::uint32_t h0 = HashMix(settings.Seed ^ (i * 0x9E3779B9u));
                const std::uint32_t h1 = HashMix(h0 ^ 0x85EBCA6Bu);
                const float angle = HashFloat01(h0) * 6.2831853f;
                const float rad = std::sqrt(HashFloat01(h1)) * radius;
                const float px = worldX + std::cos(angle) * rad;
                const float pz = worldZ + std::sin(angle) * rad;
                const float sMin = targetTmpl ? targetTmpl->MinScale : 0.85f;
                const float sMax = targetTmpl ? targetTmpl->MaxScale : 1.25f;
                const float scale = std::clamp(
                    (sMin + (sMax - sMin) * HashFloat01(HashMix(h1 ^ 0xC2B2AE35u))) * settings.ScaleMultiplier,
                    0.1f, 10.0f);
                if (appendWithSpacingCheck(px, worldY, pz, h0, scale, minSpacing)) {
                    ++affected;
                }
            }
            return affected;
        }
        case FoliageBrushMode::Erase:
        case FoliageBrushMode::SpeciesFilter: {
            const bool isFilter = (settings.Mode == FoliageBrushMode::SpeciesFilter);
            for (auto& cell : volume.Cells) {
                for (auto& g : cell.Species) {
                    if (isFilter) {
                        if (g.SpeciesId == targetSpeciesId) continue;
                    } else if (!settings.SpeciesFilterId.empty() && g.SpeciesId != settings.SpeciesFilterId) {
                        continue;
                    }
                    std::vector<std::uint32_t> removeIndices;
                    for (std::uint32_t i = 0u; i < static_cast<std::uint32_t>(g.Instances.size()); ++i) {
                        if (Dist2DInside(g.Instances[i], worldX, worldZ, rSq)) {
                            removeIndices.push_back(i);
                        }
                    }
                    if (removeIndices.empty()) continue;
                    for (std::uint32_t idx : removeIndices) {
                        if (outDelta && outDelta->EstimatedBytes() + sizeof(FoliageBrushInstanceRecord) + g.SpeciesId.size() < FoliageStrokeDelta::kMaxStrokeBytes) {
                            outDelta->Removed.push_back({cell.CellX, cell.CellZ, g.SpeciesId, idx, g.Instances[idx]});
                        }
                    }
                    for (auto it = removeIndices.rbegin(); it != removeIndices.rend(); ++it) {
                        g.Instances.erase(g.Instances.begin() + static_cast<std::ptrdiff_t>(*it));
                        ++affected;
                    }
                    SyncVisibilityBitmaskSize(g);
                }
            }
            return affected;
        }
        case FoliageBrushMode::DensityScale: {
            const float mul = std::clamp(settings.ScaleMultiplier, 0.1f, 10.0f);
            for (auto& cell : volume.Cells) {
                for (auto& g : cell.Species) {
                    if (!settings.SpeciesFilterId.empty() && g.SpeciesId != settings.SpeciesFilterId) continue;
                    for (std::uint32_t i = 0u; i < static_cast<std::uint32_t>(g.Instances.size()); ++i) {
                        if (!Dist2DInside(g.Instances[i], worldX, worldZ, rSq)) continue;
                        const auto before = g.Instances[i];
                        ScaleInstanceLinear(g.Instances[i], mul);
                        if (outDelta && outDelta->EstimatedBytes() + sizeof(FoliageBrushModifiedRecord) + g.SpeciesId.size() < FoliageStrokeDelta::kMaxStrokeBytes) {
                            outDelta->Modified.push_back({cell.CellX, cell.CellZ, g.SpeciesId, i, before, g.Instances[i]});
                        }
                        ++affected;
                    }
                }
            }
            return affected;
        }
        case FoliageBrushMode::ReSeed: {
            for (auto& cell : volume.Cells) {
                for (auto& g : cell.Species) {
                    if (!settings.SpeciesFilterId.empty() && g.SpeciesId != settings.SpeciesFilterId) continue;
                    for (std::uint32_t i = 0u; i < static_cast<std::uint32_t>(g.Instances.size()); ++i) {
                        if (!Dist2DInside(g.Instances[i], worldX, worldZ, rSq)) continue;
                        const auto before = g.Instances[i];
                        const std::uint32_t nextSeed = HashMix(before.Seed ^ settings.Seed ^ (i * 0x9E3779B9u) ^ 1u);
                        const float yaw = HashFloat01(nextSeed) * 6.2831853f;
                        const float scale = std::clamp(0.75f + 0.5f * HashFloat01(HashMix(nextSeed ^ 0x7F4A7C15u)), 0.1f, 10.0f);
                        auto after = MakePlacedInstance(
                            before.TransformRow0[3], before.TransformRow1[3], before.TransformRow2[3], yaw, scale, nextSeed);
                        after.GroundColorTintRGBA8 = before.GroundColorTintRGBA8;
                        g.Instances[i] = after;
                        if (outDelta && outDelta->EstimatedBytes() + sizeof(FoliageBrushModifiedRecord) + g.SpeciesId.size() < FoliageStrokeDelta::kMaxStrokeBytes) {
                            outDelta->Modified.push_back({cell.CellX, cell.CellZ, g.SpeciesId, i, before, after});
                        }
                        ++affected;
                    }
                }
            }
            return affected;
        }
    }
    return affected;
}

void FoliageBrushes::BuildOverlaySegments(const KiteFoliage::NativeFoliageVolume& volume,
                                          const FoliageBrushOverlayFlags& flags,
                                          float observerX,
                                          float observerZ,
                                          std::vector<FoliageOverlayLineSegment>& outSegments) {
    outSegments.clear();
    if (flags.FoliageCells) {
        for (const auto& cell : volume.Cells) {
            const float x0 = cell.BoundsMin[0], x1 = cell.BoundsMax[0];
            const float z0 = cell.BoundsMin[2], z1 = cell.BoundsMax[2];
            const float y = cell.BoundsMin[1] + 0.25f;
            const float col[4]{cell.Resident ? 0.1f : 0.7f, cell.Resident ? 0.9f : 0.4f, 0.2f, 1.0f};
            outSegments.push_back({{x0, y, z0}, {x1, y, z0}, {col[0], col[1], col[2], col[3]}});
            outSegments.push_back({{x1, y, z0}, {x1, y, z1}, {col[0], col[1], col[2], col[3]}});
            outSegments.push_back({{x1, y, z1}, {x0, y, z1}, {col[0], col[1], col[2], col[3]}});
            outSegments.push_back({{x0, y, z1}, {x0, y, z0}, {col[0], col[1], col[2], col[3]}});
        }
    }
    if (flags.FoliageCollisionPool) {
        const float r = std::max(1.0f, volume.TrunkCollisionRadiusMeters);
        const int segs = 16;
        for (int i = 0; i < segs; ++i) {
            const float a0 = (static_cast<float>(i) / segs) * 6.2831853f;
            const float a1 = (static_cast<float>(i + 1) / segs) * 6.2831853f;
            outSegments.push_back({
                {observerX + std::cos(a0) * r, 0.5f, observerZ + std::sin(a0) * r},
                {observerX + std::cos(a1) * r, 0.5f, observerZ + std::sin(a1) * r},
                {1.0f, 0.55f, 0.1f, 1.0f}
            });
        }
    }
    if (flags.GrassBendMap) {
        for (const auto& stamp : volume.InteractionStamps) {
            const float r = std::max(0.25f, stamp.Radius);
            outSegments.push_back({
                {stamp.Position[0] - r, stamp.Position[1] + 0.2f, stamp.Position[2]},
                {stamp.Position[0] + r, stamp.Position[1] + 0.2f, stamp.Position[2]},
                {0.2f, 0.7f, 1.0f, 1.0f}
            });
            outSegments.push_back({
                {stamp.Position[0], stamp.Position[1] + 0.2f, stamp.Position[2] - r},
                {stamp.Position[0], stamp.Position[1] + 0.2f, stamp.Position[2] + r},
                {0.2f, 0.7f, 1.0f, 1.0f}
            });
        }
    }
}

} // namespace KiteFoliageEditor
