#include "FoliageBrushesInternal.hpp"

#include <algorithm>
#include <cmath>

namespace KiteFoliageEditor {
namespace {

bool PointInPolygonXZ(float px, float pz, const std::vector<float>& polyXZ) noexcept {
    const std::size_t nVerts = polyXZ.size() / 2u;
    if (nVerts < 3u) return false;
    bool inside = false;
    for (std::size_t i = 0, j = nVerts - 1u; i < nVerts; j = i++) {
        const float xi = polyXZ[i * 2u], zi = polyXZ[i * 2u + 1u];
        const float xj = polyXZ[j * 2u], zj = polyXZ[j * 2u + 1u];
        if ((zi > pz) != (zj > pz)) {
            const float intersectX = (xj - xi) * (pz - zi) / ((zj - zi) + 1e-12f) + xi;
            if (px < intersectX) inside = !inside;
        }
    }
    return inside;
}

void ApplyOverrideState(KiteFoliage::NativeFoliageVolume& volume,
                        std::int32_t cellX,
                        std::int32_t cellZ,
                        bool hasState,
                        const KiteFoliage::FoliageCellOverride& state) {
    auto it = std::find_if(volume.Overrides.begin(), volume.Overrides.end(),
                           [cellX, cellZ](const KiteFoliage::FoliageCellOverride& o) {
                               return o.CellX == cellX && o.CellZ == cellZ;
                           });
    if (!hasState) {
        if (it != volume.Overrides.end()) volume.Overrides.erase(it);
        return;
    }
    if (it != volume.Overrides.end()) *it = state;
    else volume.Overrides.push_back(state);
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
    for (const auto& o : OverrideDeltas) {
        total += sizeof(FoliageCellOverrideDeltaRecord) +
                 o.Before.ManualAdditions.size() * sizeof(KiteFoliage::FoliageOverrideManualEntry) +
                 o.After.ManualAdditions.size() * sizeof(KiteFoliage::FoliageOverrideManualEntry);
    }
    return total;
}

bool FoliageStrokeDelta::ApplyBefore(KiteFoliage::NativeFoliageVolume& volume) const {
    if (IsEmpty()) return false;
    for (auto it = Added.rbegin(); it != Added.rend(); ++it) {
        if (auto* g = Detail::FindSpeciesGroup(volume, it->CellX, it->CellZ, it->SpeciesId)) {
            if (it->InstanceIndex < g->Instances.size()) {
                g->Instances.erase(g->Instances.begin() + static_cast<std::ptrdiff_t>(it->InstanceIndex));
                Detail::SyncVisibilityBitmaskSize(*g);
            }
        }
    }
    for (auto it = Removed.rbegin(); it != Removed.rend(); ++it) {
        auto* cell = Detail::FindOrCreateCell(volume, it->CellX, it->CellZ);
        if (!cell) continue;
        const auto* tmpl = Detail::ResolveTargetSpecies(volume, it->SpeciesId);
        auto* g = Detail::FindOrCreateSpeciesGroup(*cell, tmpl, it->SpeciesId);
        const std::size_t idx = std::min<std::size_t>(it->InstanceIndex, g->Instances.size());
        g->Instances.insert(g->Instances.begin() + static_cast<std::ptrdiff_t>(idx), it->Instance);
        Detail::SyncVisibilityBitmaskSize(*g);
    }
    for (const auto& m : Modified) {
        if (auto* g = Detail::FindSpeciesGroup(volume, m.CellX, m.CellZ, m.SpeciesId)) {
            if (m.InstanceIndex < g->Instances.size()) g->Instances[m.InstanceIndex] = m.Before;
        }
    }
    for (auto it = OverrideDeltas.rbegin(); it != OverrideDeltas.rend(); ++it) {
        const std::int32_t cx = it->HadBefore ? it->Before.CellX : it->After.CellX;
        const std::int32_t cz = it->HadBefore ? it->Before.CellZ : it->After.CellZ;
        ApplyOverrideState(volume, cx, cz, it->HadBefore, it->Before);
    }
    ++volume.ContentRevision;
    return true;
}

bool FoliageStrokeDelta::ApplyAfter(KiteFoliage::NativeFoliageVolume& volume) const {
    if (IsEmpty()) return false;
    for (const auto& m : Modified) {
        if (auto* g = Detail::FindSpeciesGroup(volume, m.CellX, m.CellZ, m.SpeciesId)) {
            if (m.InstanceIndex < g->Instances.size()) g->Instances[m.InstanceIndex] = m.After;
        }
    }
    for (const auto& r : Removed) {
        if (auto* g = Detail::FindSpeciesGroup(volume, r.CellX, r.CellZ, r.SpeciesId)) {
            if (r.InstanceIndex < g->Instances.size()) {
                g->Instances.erase(g->Instances.begin() + static_cast<std::ptrdiff_t>(r.InstanceIndex));
                Detail::SyncVisibilityBitmaskSize(*g);
            }
        }
    }
    for (const auto& a : Added) {
        auto* cell = Detail::FindOrCreateCell(volume, a.CellX, a.CellZ);
        if (!cell) continue;
        const auto* tmpl = Detail::ResolveTargetSpecies(volume, a.SpeciesId);
        auto* g = Detail::FindOrCreateSpeciesGroup(*cell, tmpl, a.SpeciesId);
        const std::size_t idx = std::min<std::size_t>(a.InstanceIndex, g->Instances.size());
        g->Instances.insert(g->Instances.begin() + static_cast<std::ptrdiff_t>(idx), a.Instance);
        Detail::EnsureCellBoundsIncludePoint(*cell, a.Instance.TransformRow0[3], a.Instance.TransformRow1[3], a.Instance.TransformRow2[3]);
        Detail::SyncVisibilityBitmaskSize(*g);
    }
    for (const auto& o : OverrideDeltas) {
        const std::int32_t cx = o.HadAfter ? o.After.CellX : o.Before.CellX;
        const std::int32_t cz = o.HadAfter ? o.After.CellZ : o.Before.CellZ;
        ApplyOverrideState(volume, cx, cz, o.HadAfter, o.After);
    }
    ++volume.ContentRevision;
    return true;
}

std::uint32_t FoliageBrushes::ApplyLassoStroke(KiteFoliage::NativeFoliageVolume& volume,
                                               const FoliageBrushSettings& settings,
                                               const FoliageBrushContext& context,
                                               FoliageStrokeDelta* outDelta) {
    if (context.LassoPolygonXZ.size() < 6u) return 0u;

    float minX = context.LassoPolygonXZ[0], maxX = context.LassoPolygonXZ[0];
    float minZ = context.LassoPolygonXZ[1], maxZ = context.LassoPolygonXZ[1];
    for (std::size_t i = 0; i + 1u < context.LassoPolygonXZ.size(); i += 2u) {
        minX = std::min(minX, context.LassoPolygonXZ[i]);
        maxX = std::max(maxX, context.LassoPolygonXZ[i]);
        minZ = std::min(minZ, context.LassoPolygonXZ[i + 1u]);
        maxZ = std::max(maxZ, context.LassoPolygonXZ[i + 1u]);
    }

    Detail::OverrideTxnTracker ovTxn(volume, outDelta);
    std::uint32_t affected = 0u;

    if (context.LassoEraseMode) {
        affected = Detail::EraseMatchingInstances(
            volume, settings.SpeciesFilterId, false, ovTxn, outDelta,
            [&context](const Kite::SDK::FoliageInstancePOD& inst, std::uint32_t) {
                return PointInPolygonXZ(inst.TransformRow0[3], inst.TransformRow2[3], context.LassoPolygonXZ);
            });
    } else {
        const auto* targetTmpl = Detail::ResolveTargetSpecies(volume, settings.SpeciesFilterId);
        const float minSpacing = Detail::ComputeEffectiveMinSpacing(settings, targetTmpl);
        const float boxArea = std::max(1.0f, (maxX - minX) * (maxZ - minZ));
        const std::uint32_t maxAttempts = std::clamp(
            static_cast<std::uint32_t>(std::ceil(boxArea * std::clamp(settings.Density, 0.05f, 2.0f) * 0.4f)),
            4u, 768u);

        Detail::SpatialOccupancyHash spatialHash;
        spatialHash.BuildForBounds(volume, minX, maxX, minZ, maxZ, minSpacing);

        for (std::uint32_t attempt = 0u; attempt < maxAttempts; ++attempt) {
            const std::uint32_t h = Detail::HashMix(settings.Seed ^ (settings.StrokeSalt * 0x9E3779B9u) ^ (attempt * 0x85EBCA6Bu));
            const float px = minX + Detail::HashFloat01(h) * (maxX - minX);
            const float pz = minZ + Detail::HashFloat01(Detail::HashMix(h ^ 0xC2B2AE35u)) * (maxZ - minZ);
            if (!PointInPolygonXZ(px, pz, context.LassoPolygonXZ)) continue;
            if (Detail::TryPlaceCandidate(volume, settings, &context, targetTmpl, spatialHash, ovTxn, outDelta,
                                          px, 0.0f, pz, h)) {
                ++affected;
            }
        }
    }

    if (affected > 0u) {
        ++volume.ContentRevision;
        ovTxn.Commit();
    }
    return affected;
}

bool FoliageBrushes::PickNearestInstance(const KiteFoliage::NativeFoliageVolume& volume,
                                         const float rayOrigin[3],
                                         const float rayDir[3],
                                         float maxDistanceMeters,
                                         const std::string& speciesFilterId,
                                         FoliageSelectedInstance& outSelected) {
    outSelected = {};
    if (!rayOrigin || !rayDir || !(maxDistanceMeters > 0.0f)) return false;
    const auto dir = Detail::Normalize3(rayDir[0], rayDir[1], rayDir[2], {0.0f, 0.0f, 1.0f});
    float bestT = maxDistanceMeters;

    for (const auto& cell : volume.Cells) {
        for (const auto& g : cell.Species) {
            if (!speciesFilterId.empty() && g.SpeciesId != speciesFilterId) continue;
            const auto* spTmpl = Detail::ResolveTargetSpecies(volume, g.SpeciesId);
            const float baseRadius = spTmpl ? std::max(1.0f, spTmpl->CanopyRadiusMeters > 0.1f ? spTmpl->CanopyRadiusMeters : 1.5f) : 1.5f;
            for (std::uint32_t i = 0u; i < static_cast<std::uint32_t>(g.Instances.size()); ++i) {
                const auto& inst = g.Instances[i];
                if (!Detail::IsInstanceActiveForBrush(inst)) continue;
                const float r = std::max(0.75f, baseRadius * std::clamp(inst.ScaleBias, 0.4f, 4.0f));
                const float ocx = inst.TransformRow0[3] - rayOrigin[0];
                const float ocy = (inst.TransformRow1[3] + r * 0.65f) - rayOrigin[1];
                const float ocz = inst.TransformRow2[3] - rayOrigin[2];
                const float proj = ocx * dir[0] + ocy * dir[1] + ocz * dir[2];
                if (proj < 0.0f || proj > bestT) continue;
                const float dSq = (ocx * ocx + ocy * ocy + ocz * ocz) - proj * proj;
                if (dSq <= r * r) {
                    bestT = proj;
                    outSelected.Valid = true;
                    outSelected.CellX = cell.CellX;
                    outSelected.CellZ = cell.CellZ;
                    outSelected.SpeciesId = g.SpeciesId;
                    outSelected.InstanceIndex = i;
                    outSelected.Instance = inst;
                }
            }
        }
    }
    return outSelected.Valid;
}

bool FoliageBrushes::MoveSelectedInstance(KiteFoliage::NativeFoliageVolume& volume,
                                          FoliageSelectedInstance& selected,
                                          const float newWorldPos[3],
                                          const float newNormal[3],
                                          bool alignToNormal,
                                          bool isMeshSurface,
                                          FoliageStrokeDelta* outDelta) {
    if (!selected.Valid || !newWorldPos || !newNormal) return false;
    auto* oldGroup = Detail::FindSpeciesGroup(volume, selected.CellX, selected.CellZ, selected.SpeciesId);
    if (!oldGroup || selected.InstanceIndex >= oldGroup->Instances.size()) return false;

    const auto before = oldGroup->Instances[selected.InstanceIndex];
    const auto* spTmpl = Detail::ResolveTargetSpecies(volume, selected.SpeciesId);
    const float yaw = Detail::ExtractYawRad(before);
    const float scale = Detail::ExtractScale(before);
    const float alignBlend = spTmpl ? std::max(spTmpl->AlignToNormalBlend, 0.25f) : 1.0f;
    const auto up = Detail::BlendSurfaceNormal(newNormal, alignToNormal ? alignBlend : 0.0f, alignToNormal);
    const std::uint32_t nextFlags =
        (before.DensityAndMaskFlags & ~KiteFoliage::kFoliageInstanceFlagMeshSurface) |
        KiteFoliage::kFoliageInstanceFlagActive |
        KiteFoliage::kFoliageInstanceFlagManual |
        (isMeshSurface ? KiteFoliage::kFoliageInstanceFlagMeshSurface : 0u);
    const auto after = Detail::MakePlacedInstanceAligned(
        newWorldPos[0], newWorldPos[1], newWorldPos[2],
        up, yaw, scale, before.Seed, before.GroundColorTintRGBA8, nextFlags);

    const float cellSize = std::max(volume.CellSizeMeters, 8.0f);
    const auto newCellX = static_cast<std::int32_t>(std::floor(newWorldPos[0] / cellSize));
    const auto newCellZ = static_cast<std::int32_t>(std::floor(newWorldPos[2] / cellSize));

    Detail::OverrideTxnTracker ovTxn(volume, outDelta);
    if (newCellX == selected.CellX && newCellZ == selected.CellZ) {
        oldGroup->Instances[selected.InstanceIndex] = after;
        if (auto* cell = Detail::FindOrCreateCell(volume, newCellX, newCellZ)) {
            Detail::EnsureCellBoundsIncludePoint(*cell, newWorldPos[0], newWorldPos[1], newWorldPos[2]);
        }
        ovTxn.RecordManualModified(selected.CellX, selected.CellZ, selected.SpeciesId, before, after);
        if ((before.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagManual) == 0u) {
            ovTxn.RecordInstanceRemoved(selected.CellX, selected.CellZ, selected.SpeciesId, before);
            ovTxn.RecordManualAdd(newCellX, newCellZ, selected.SpeciesId, after);
        }
        if (outDelta) {
            outDelta->Modified.push_back({selected.CellX, selected.CellZ, selected.SpeciesId, selected.InstanceIndex, before, after});
        }
        selected.Instance = after;
    } else {
        const std::uint32_t oldIndex = selected.InstanceIndex;
        ovTxn.RecordInstanceRemoved(selected.CellX, selected.CellZ, selected.SpeciesId, before);
        if (outDelta) outDelta->Removed.push_back({selected.CellX, selected.CellZ, selected.SpeciesId, oldIndex, before});
        oldGroup->Instances.erase(oldGroup->Instances.begin() + static_cast<std::ptrdiff_t>(oldIndex));
        Detail::SyncVisibilityBitmaskSize(*oldGroup);

        auto* dstCell = Detail::FindOrCreateCell(volume, newCellX, newCellZ);
        auto* dstGroup = Detail::FindOrCreateSpeciesGroup(*dstCell, spTmpl, selected.SpeciesId);
        const std::uint32_t newIndex = static_cast<std::uint32_t>(dstGroup->Instances.size());
        dstGroup->Instances.push_back(after);
        Detail::EnsureCellBoundsIncludePoint(*dstCell, newWorldPos[0], newWorldPos[1], newWorldPos[2]);
        Detail::SyncVisibilityBitmaskSize(*dstGroup);
        ovTxn.RecordManualAdd(newCellX, newCellZ, selected.SpeciesId, after);
        if (outDelta) outDelta->Added.push_back({newCellX, newCellZ, selected.SpeciesId, newIndex, after});

        selected.CellX = newCellX;
        selected.CellZ = newCellZ;
        selected.InstanceIndex = newIndex;
        selected.Instance = after;
    }

    ++volume.ContentRevision;
    ovTxn.Commit();
    return true;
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
            const float a0 = (static_cast<float>(i) / segs) * Detail::kTwoPi;
            const float a1 = (static_cast<float>(i + 1) / segs) * Detail::kTwoPi;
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
