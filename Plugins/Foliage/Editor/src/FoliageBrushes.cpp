#include "FoliageBrushesInternal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace KiteFoliageEditor {
namespace {

constexpr float kPi = 3.14159265358979323846f;

std::uint64_t PackCellKey(std::int32_t x, std::int32_t z) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
           static_cast<std::uint64_t>(static_cast<std::uint32_t>(z));
}

std::array<float, 3> Cross3(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

std::array<float, 3> ExtractUpNormal(const Kite::SDK::FoliageInstancePOD& inst) noexcept {
    return Detail::Normalize3(inst.TransformRow0[1], inst.TransformRow1[1], inst.TransformRow2[1]);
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

bool Dist2DInside(const Kite::SDK::FoliageInstancePOD& inst, float wx, float wz, float rSq) noexcept {
    const float dx = inst.TransformRow0[3] - wx;
    const float dz = inst.TransformRow2[3] - wz;
    return (dx * dx + dz * dz) <= rSq;
}

std::pair<float, float> ComputeSpeciesScaleRange(const KiteFoliage::FoliageSpeciesRuntimeDesc* tmpl) noexcept {
    if (!tmpl) return {0.8f, 1.25f};
    const float lo = std::clamp(tmpl->MinScale, 0.05f, 10.0f);
    return {lo, std::max(lo, std::clamp(tmpl->MaxScale, 0.05f, 10.0f))};
}

bool CheckSpeciesSurfaceEligibility(const KiteFoliage::FoliageSpeciesRuntimeDesc* tmpl,
                                    const FoliageBrushSettings& settings,
                                    const FoliageSurfaceHit& hit) noexcept {
    if (!hit.Valid || hit.IsHole) return false;
    if (!hit.IsMeshSurface && !settings.PaintOnTerrain) return false;
    if (hit.IsMeshSurface && !settings.PaintOnStaticMeshes) return false;
    if (settings.RespectSplineExclusion && hit.BlockedBySpline) return false;
    if (!tmpl) return true;
    const float wy = hit.WorldPos[1];
    if (settings.RespectSpeciesHeightFilter && (wy < tmpl->MinHeight || wy > tmpl->MaxHeight)) return false;
    const auto n = Detail::Normalize3(hit.Normal[0], hit.Normal[1], hit.Normal[2]);
    const float slopeDeg = std::acos(std::clamp(n[1], -1.0f, 1.0f)) * (180.0f / kPi);
    if (settings.RespectSpeciesSlopeFilter && (slopeDeg < tmpl->MinSlopeDeg || slopeDeg > tmpl->MaxSlopeDeg)) return false;
    if (settings.RespectSpeciesSplatFilter && !hit.IsMeshSurface) {
        float weightSum = 0.0f, matchScore = 0.0f;
        for (std::size_t i = 0; i < tmpl->SplatLayerWeights.size(); ++i) {
            const float w = std::max(0.0f, tmpl->SplatLayerWeights[i]);
            weightSum += w;
            matchScore += w * std::max(0.0f, hit.SplatWeights[i]);
        }
        if (weightSum > 1e-4f && matchScore < 0.05f) return false;
    }
    return true;
}

FoliageSurfaceHit QuerySurfaceOrFallback(const FoliageBrushSettings& settings,
                                         const FoliageBrushContext* context,
                                         float wx,
                                         float refY,
                                         float wz) noexcept {
    if (context && context->QuerySurface) {
        return context->QuerySurface(
            context->UserData, wx, refY, wz, settings.PaintOnTerrain, settings.PaintOnStaticMeshes);
    }
    FoliageSurfaceHit hit{};
    hit.Valid = settings.PaintOnTerrain || settings.PaintOnStaticMeshes;
    hit.IsMeshSurface = settings.SingleHitIsMeshSurface || (!settings.PaintOnTerrain && settings.PaintOnStaticMeshes);
    hit.WorldPos[0] = wx; hit.WorldPos[1] = refY; hit.WorldPos[2] = wz;
    const auto srcN = context ? context->BrushNormal : settings.SurfaceNormalHint;
    const auto n = Detail::Normalize3(srcN[0], srcN[1], srcN[2]);
    hit.Normal[0] = n[0]; hit.Normal[1] = n[1]; hit.Normal[2] = n[2];
    hit.GroundColorTintRGBA8 = settings.SingleGroundColorTintRGBA8;
    return hit;
}

KiteFoliage::FoliageCellOverride* FindOrCreateOverrideLocal(std::vector<KiteFoliage::FoliageCellOverride>& overrides,
                                                             std::int32_t cellX,
                                                             std::int32_t cellZ,
                                                             bool create) {
    for (auto& ov : overrides) {
        if (ov.CellX == cellX && ov.CellZ == cellZ) return &ov;
    }
    if (!create) return nullptr;
    KiteFoliage::FoliageCellOverride ov{};
    ov.CellX = cellX; ov.CellZ = cellZ;
    overrides.push_back(std::move(ov));
    return &overrides.back();
}

} // namespace

namespace Detail {

std::uint32_t HashMix(std::uint32_t x) noexcept {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}

float HashFloat01(std::uint32_t h) noexcept {
    return static_cast<float>(h & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

std::array<float, 3> Normalize3(float x, float y, float z, const std::array<float, 3>& fallback) noexcept {
    const float lenSq = x * x + y * y + z * z;
    if (!(lenSq > 1e-10f)) return fallback;
    const float invLen = 1.0f / std::sqrt(lenSq);
    return {x * invLen, y * invLen, z * invLen};
}

float ExtractYawRad(const Kite::SDK::FoliageInstancePOD& inst) noexcept {
    return std::atan2(inst.TransformRow2[0], inst.TransformRow0[0]);
}

float ExtractScale(const Kite::SDK::FoliageInstancePOD& inst) noexcept {
    const float sy = std::sqrt(inst.TransformRow0[1] * inst.TransformRow0[1] +
                               inst.TransformRow1[1] * inst.TransformRow1[1] +
                               inst.TransformRow2[1] * inst.TransformRow2[1]);
    return (sy > 1e-4f) ? sy : std::max(0.1f, inst.ScaleBias);
}

std::array<float, 3> BlendSurfaceNormal(const float rawNormal[3], float alignBlend, bool alignToSurface) noexcept {
    const auto n = Normalize3(rawNormal[0], rawNormal[1], rawNormal[2]);
    if (!alignToSurface) return {0.0f, 1.0f, 0.0f};
    const float t = std::clamp(alignBlend, 0.0f, 1.0f);
    if (t >= 0.999f) return n;
    return Normalize3(n[0] * t, (1.0f - t) + n[1] * t, n[2] * t);
}

Kite::SDK::FoliageInstancePOD MakePlacedInstanceAligned(float wx, float wy, float wz,
                                                         const std::array<float, 3>& unitUp,
                                                         float yawRad, float scale, std::uint32_t seed,
                                                         std::uint32_t groundTintRGBA8, std::uint32_t maskFlags) noexcept {
    const auto up = Normalize3(unitUp[0], unitUp[1], unitUp[2]);
    const std::array<float, 3> ref = (std::abs(up[2]) < 0.99f) ? std::array<float, 3>{0.0f, 0.0f, 1.0f}
                                                                : std::array<float, 3>{1.0f, 0.0f, 0.0f};
    const auto u0 = Normalize3(Cross3(up, ref)[0], Cross3(up, ref)[1], Cross3(up, ref)[2], {1.0f, 0.0f, 0.0f});
    const auto v0Raw = Cross3(u0, up);
    const auto v0 = Normalize3(v0Raw[0], v0Raw[1], v0Raw[2], {0.0f, 0.0f, 1.0f});
    const float c = std::cos(yawRad), s = std::sin(yawRad);
    const float sc = std::clamp(scale, 0.05f, 20.0f);

    Kite::SDK::FoliageInstancePOD inst{};
    inst.TransformRow0[0] = (u0[0] * c + v0[0] * s) * sc; inst.TransformRow0[1] = up[0] * sc; inst.TransformRow0[2] = (-u0[0] * s + v0[0] * c) * sc; inst.TransformRow0[3] = wx;
    inst.TransformRow1[0] = (u0[1] * c + v0[1] * s) * sc; inst.TransformRow1[1] = up[1] * sc; inst.TransformRow1[2] = (-u0[1] * s + v0[1] * c) * sc; inst.TransformRow1[3] = wy;
    inst.TransformRow2[0] = (u0[2] * c + v0[2] * s) * sc; inst.TransformRow2[1] = up[2] * sc; inst.TransformRow2[2] = (-u0[2] * s + v0[2] * c) * sc; inst.TransformRow2[3] = wz;
    inst.Seed = seed; inst.GroundColorTintRGBA8 = groundTintRGBA8; inst.ScaleBias = sc; inst.DensityAndMaskFlags = maskFlags;
    return inst;
}

void EnsureCellBoundsIncludePoint(KiteFoliage::FoliageSpatialCell& cell, float x, float y, float z) noexcept {
    cell.BoundsMin[0] = std::min(cell.BoundsMin[0], x); cell.BoundsMin[1] = std::min(cell.BoundsMin[1], y); cell.BoundsMin[2] = std::min(cell.BoundsMin[2], z);
    cell.BoundsMax[0] = std::max(cell.BoundsMax[0], x); cell.BoundsMax[1] = std::max(cell.BoundsMax[1], y + 4.0f); cell.BoundsMax[2] = std::max(cell.BoundsMax[2], z);
}

KiteFoliage::FoliageSpatialCell* FindOrCreateCell(KiteFoliage::NativeFoliageVolume& vol, std::int32_t cellX, std::int32_t cellZ) {
    for (auto& c : vol.Cells) {
        if (c.CellX == cellX && c.CellZ == cellZ) { c.Resident = true; return &c; }
    }
    KiteFoliage::FoliageSpatialCell cell{};
    cell.CellX = cellX; cell.CellZ = cellZ; cell.CellSizeMeters = std::max(vol.CellSizeMeters, 8.0f);
    const float ox = static_cast<float>(cellX) * cell.CellSizeMeters, oz = static_cast<float>(cellZ) * cell.CellSizeMeters;
    cell.BoundsMin = {ox, 0.0f, oz}; cell.BoundsMax = {ox + cell.CellSizeMeters, 32.0f, oz + cell.CellSizeMeters}; cell.Resident = true;
    vol.Cells.push_back(std::move(cell));
    return &vol.Cells.back();
}

const KiteFoliage::FoliageSpeciesRuntimeDesc* ResolveTargetSpecies(const KiteFoliage::NativeFoliageVolume& vol, const std::string& filterId) {
    if (!filterId.empty()) {
        for (const auto& sp : vol.SpeciesPalette) if (sp.SpeciesId == filterId) return &sp;
    }
    return !vol.SpeciesPalette.empty() ? &vol.SpeciesPalette.front() : nullptr;
}

KiteFoliage::FoliageCellSpeciesGroup* FindOrCreateSpeciesGroup(KiteFoliage::FoliageSpatialCell& cell,
                                                               const KiteFoliage::FoliageSpeciesRuntimeDesc* tmpl,
                                                               const std::string& fallbackId) {
    const std::string targetId = tmpl ? tmpl->SpeciesId : (fallbackId.empty() ? std::string("DefaultSpecies") : fallbackId);
    for (auto& g : cell.Species) if (g.SpeciesId == targetId) return &g;
    KiteFoliage::FoliageCellSpeciesGroup group{}; group.SpeciesId = targetId;
    if (tmpl) {
        group.MaterialPath = tmpl->MaterialPath; group.MeshPaths = tmpl->MeshPaths;
        group.LODDistances = tmpl->LODDistances; group.LODCount = tmpl->LODCount;
        group.ShadowPolicy = tmpl->ShadowPolicy; group.CullDistance = tmpl->CullDistance;
        group.ScaleToZeroStart = tmpl->ScaleToZeroStart; group.DitherTransitionWidth = tmpl->DitherTransitionWidth;
        group.SpecHash = tmpl->SpecHash;
    }
    cell.Species.push_back(std::move(group));
    return &cell.Species.back();
}

void SyncVisibilityBitmaskSize(KiteFoliage::FoliageCellSpeciesGroup& g) {
    g.VisibilityBitmask.assign((g.Instances.size() + 63u) / 64u, ~0ull);
}

KiteFoliage::FoliageCellSpeciesGroup* FindSpeciesGroup(KiteFoliage::NativeFoliageVolume& vol,
                                                       std::int32_t cellX, std::int32_t cellZ, const std::string& speciesId) {
    for (auto& c : vol.Cells) {
        if (c.CellX != cellX || c.CellZ != cellZ) continue;
        for (auto& g : c.Species) if (g.SpeciesId == speciesId) return &g;
    }
    return nullptr;
}

bool IsInstanceActiveForBrush(const Kite::SDK::FoliageInstancePOD& inst) noexcept {
    return (inst.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagFelled) == 0u;
}

float ComputeEffectiveMinSpacing(const FoliageBrushSettings& settings,
                                 const KiteFoliage::FoliageSpeciesRuntimeDesc* tmpl) noexcept {
    const float base = tmpl ? std::max(0.15f, tmpl->MinSpacingMeters) : 0.5f;
    return std::max(0.15f, std::min(settings.MinSpacingMeters > 0.0f ? settings.MinSpacingMeters : base,
                                    std::max(settings.MinSpacingMeters, base)));
}

void SpatialOccupancyHash::BuildForBounds(const KiteFoliage::NativeFoliageVolume& volume,
                                          float minX, float maxX, float minZ, float maxZ, float minSpacing) {
    m_Buckets.clear(); m_CellSize = std::max(0.25f, minSpacing); m_MinSpacingSq = minSpacing * minSpacing;
    const float qMinX = minX - minSpacing, qMaxX = maxX + minSpacing, qMinZ = minZ - minSpacing, qMaxZ = maxZ + minSpacing;
    for (const auto& cell : volume.Cells) {
        const bool cellOverlaps = cell.BoundsMax[0] >= qMinX && cell.BoundsMin[0] <= qMaxX && cell.BoundsMax[2] >= qMinZ && cell.BoundsMin[2] <= qMaxZ;
        const float cs = std::max(cell.CellSizeMeters, 8.0f), cx = static_cast<float>(cell.CellX) * cs, cz = static_cast<float>(cell.CellZ) * cs;
        const bool coordOverlaps = (cx + cs) >= qMinX && cx <= qMaxX && (cz + cs) >= qMinZ && cz <= qMaxZ;
        if (!cellOverlaps && !coordOverlaps) continue;
        for (const auto& g : cell.Species) {
            for (const auto& inst : g.Instances) {
                if (!IsInstanceActiveForBrush(inst)) continue;
                const float ix = inst.TransformRow0[3], iz = inst.TransformRow2[3];
                if (ix >= qMinX && ix <= qMaxX && iz >= qMinZ && iz <= qMaxZ) Insert(ix, iz);
            }
        }
    }
}

bool SpatialOccupancyHash::HasNeighborTooClose(float x, float z) const noexcept {
    const std::int32_t bx = BucketCoord(x), bz = BucketCoord(z);
    for (std::int32_t dz = -1; dz <= 1; ++dz) {
        for (std::int32_t dx = -1; dx <= 1; ++dx) {
            const auto it = m_Buckets.find(PackCellKey(bx + dx, bz + dz));
            if (it == m_Buckets.end()) continue;
            for (const auto& pt : it->second) {
                const float px = pt.first - x, pz = pt.second - z;
                if (px * px + pz * pz < m_MinSpacingSq) return true;
            }
        }
    }
    return false;
}

void SpatialOccupancyHash::Insert(float x, float z) {
    m_Buckets[PackCellKey(BucketCoord(x), BucketCoord(z))].push_back({x, z});
}

std::int32_t SpatialOccupancyHash::BucketCoord(float v) const noexcept {
    return static_cast<std::int32_t>(std::floor(v / m_CellSize));
}

void OverrideTxnTracker::TouchCell(std::int32_t cellX, std::int32_t cellZ) {
    if (!m_Delta) return;
    const std::uint64_t key = PackCellKey(cellX, cellZ);
    if (m_Captured.find(key) != m_Captured.end()) return;
    CapturedState state{}; state.CellX = cellX; state.CellZ = cellZ;
    if (const auto* ov = FindOrCreateOverrideLocal(m_Volume.Overrides, cellX, cellZ, false)) {
        state.HadBefore = true; state.Before = *ov;
    }
    m_Captured.emplace(key, std::move(state));
    m_Order.push_back(key);
}

void OverrideTxnTracker::RecordManualAdd(std::int32_t cellX, std::int32_t cellZ,
                                         const std::string& speciesId, const Kite::SDK::FoliageInstancePOD& inst) {
    TouchCell(cellX, cellZ);
    if (auto* ov = FindOrCreateOverrideLocal(m_Volume.Overrides, cellX, cellZ, true)) {
        ov->ManualAdditions.push_back({speciesId, inst, false});
    }
}

void OverrideTxnTracker::RecordInstanceRemoved(std::int32_t cellX, std::int32_t cellZ,
                                               const std::string& speciesId, const Kite::SDK::FoliageInstancePOD& inst) {
    TouchCell(cellX, cellZ);
    if ((inst.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagManual) != 0u) {
        if (auto* ov = FindOrCreateOverrideLocal(m_Volume.Overrides, cellX, cellZ, false)) {
            auto& adds = ov->ManualAdditions;
            for (std::size_t i = 0; i < adds.size(); ++i) {
                if (adds[i].SpeciesId == speciesId && adds[i].Instance.Seed == inst.Seed) {
                    const float dx = adds[i].Instance.TransformRow0[3] - inst.TransformRow0[3];
                    const float dz = adds[i].Instance.TransformRow2[3] - inst.TransformRow2[3];
                    if (dx * dx + dz * dz < 1e-3f) { adds.erase(adds.begin() + static_cast<std::ptrdiff_t>(i)); return; }
                }
            }
        }
        return;
    }
    if (auto* ov = FindOrCreateOverrideLocal(m_Volume.Overrides, cellX, cellZ, true)) {
        const KiteFoliage::FoliageSuppressedKey key{speciesId, inst.Seed};
        if (std::find(ov->SuppressedKeys.begin(), ov->SuppressedKeys.end(), key) == ov->SuppressedKeys.end()) {
            ov->SuppressedKeys.push_back(key);
        }
    }
}

void OverrideTxnTracker::RecordManualModified(std::int32_t cellX, std::int32_t cellZ,
                                              const std::string& speciesId, const Kite::SDK::FoliageInstancePOD& before,
                                              const Kite::SDK::FoliageInstancePOD& after) {
    if ((before.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagManual) == 0u) return;
    TouchCell(cellX, cellZ);
    if (auto* ov = FindOrCreateOverrideLocal(m_Volume.Overrides, cellX, cellZ, false)) {
        for (auto& m : ov->ManualAdditions) {
            if (m.SpeciesId == speciesId && m.Instance.Seed == before.Seed) {
                const float dx = m.Instance.TransformRow0[3] - before.TransformRow0[3];
                const float dz = m.Instance.TransformRow2[3] - before.TransformRow2[3];
                if (dx * dx + dz * dz < 1e-3f) { m.Instance = after; return; }
            }
        }
    }
}

void OverrideTxnTracker::Commit() {
    if (!m_Delta) return;
    for (const std::uint64_t key : m_Order) {
        if (m_Delta->EstimatedBytes() + 512u >= FoliageStrokeDelta::kMaxStrokeBytes) break;
        const auto& st = m_Captured[key];
        FoliageCellOverrideDeltaRecord rec{};
        rec.HadBefore = st.HadBefore; rec.Before = st.Before;
        if (const auto* afterOv = FindOrCreateOverrideLocal(m_Volume.Overrides, st.CellX, st.CellZ, false)) {
            rec.HadAfter = true; rec.After = *afterOv;
        }
        m_Delta->OverrideDeltas.push_back(std::move(rec));
    }
}

bool TryPlaceCandidate(KiteFoliage::NativeFoliageVolume& volume,
                       const FoliageBrushSettings& settings,
                       const FoliageBrushContext* context,
                       const KiteFoliage::FoliageSpeciesRuntimeDesc* tmpl,
                       SpatialOccupancyHash& spatialHash,
                       OverrideTxnTracker& ovTxn,
                       FoliageStrokeDelta* outDelta,
                       float wx, float refY, float wz, std::uint32_t candidateHash) {
    if (spatialHash.HasNeighborTooClose(wx, wz)) return false;
    const FoliageSurfaceHit hit = QuerySurfaceOrFallback(settings, context, wx, refY, wz);
    if (!CheckSpeciesSurfaceEligibility(tmpl, settings, hit)) return false;

    const float cellSize = std::max(volume.CellSizeMeters, 8.0f);
    const auto cellX = static_cast<std::int32_t>(std::floor(hit.WorldPos[0] / cellSize));
    const auto cellZ = static_cast<std::int32_t>(std::floor(hit.WorldPos[2] / cellSize));
    auto* cell = FindOrCreateCell(volume, cellX, cellZ);
    auto* group = FindOrCreateSpeciesGroup(*cell, tmpl, settings.SpeciesFilterId);

    const auto scaleRange = ComputeSpeciesScaleRange(tmpl);
    const float yaw = HashFloat01(candidateHash) * kTwoPi;
    const float tScale = HashFloat01(HashMix(candidateHash ^ 0xA5A5A5A5u));
    const float scale = (scaleRange.first + tScale * (scaleRange.second - scaleRange.first)) *
                        std::clamp(settings.ScaleMultiplier, 0.1f, 10.0f);
    const float alignBlend = tmpl ? std::max(tmpl->AlignToNormalBlend, 0.25f) : 1.0f;
    const auto up = BlendSurfaceNormal(hit.Normal, settings.AlignToSurfaceNormal ? alignBlend : 0.0f,
                                       settings.AlignToSurfaceNormal);
    const std::uint32_t maskFlags = KiteFoliage::kFoliageInstanceFlagActive |
                                    KiteFoliage::kFoliageInstanceFlagManual |
                                    (hit.IsMeshSurface ? KiteFoliage::kFoliageInstanceFlagMeshSurface : 0u);
    auto inst = MakePlacedInstanceAligned(hit.WorldPos[0], hit.WorldPos[1], hit.WorldPos[2],
                                        up, yaw, scale, candidateHash, hit.GroundColorTintRGBA8, maskFlags);
    const std::uint32_t idx = static_cast<std::uint32_t>(group->Instances.size());
    group->Instances.push_back(inst);
    EnsureCellBoundsIncludePoint(*cell, hit.WorldPos[0], hit.WorldPos[1], hit.WorldPos[2]);
    SyncVisibilityBitmaskSize(*group);
    spatialHash.Insert(hit.WorldPos[0], hit.WorldPos[2]);
    ovTxn.RecordManualAdd(cellX, cellZ, group->SpeciesId, inst);
    if (outDelta &&
        outDelta->EstimatedBytes() + sizeof(FoliageBrushInstanceRecord) + group->SpeciesId.size() < FoliageStrokeDelta::kMaxStrokeBytes) {
        outDelta->Added.push_back({cellX, cellZ, group->SpeciesId, idx, inst});
    }
    return true;
}

} // namespace Detail

std::uint32_t FoliageBrushes::ApplyStroke(KiteFoliage::NativeFoliageVolume& volume,
                                          const FoliageBrushSettings& settings,
                                          float worldX,
                                          float worldY,
                                          float worldZ,
                                          FoliageStrokeDelta* outDelta) {
    return ApplyStrokeEx(volume, settings, nullptr, worldX, worldY, worldZ, outDelta);
}

std::uint32_t FoliageBrushes::ApplyStrokeEx(KiteFoliage::NativeFoliageVolume& volume,
                                            const FoliageBrushSettings& settings,
                                            const FoliageBrushContext* context,
                                            float worldX,
                                            float worldY,
                                            float worldZ,
                                            FoliageStrokeDelta* outDelta) {
    using namespace Detail;
    if (settings.Mode == FoliageBrushMode::Lasso && context && context->LassoPolygonXZ.size() >= 6u) {
        return ApplyLassoStroke(volume, settings, *context, outDelta);
    }
    if (settings.Mode == FoliageBrushMode::Select) return 0u;

    const float radius = std::max(0.25f, settings.RadiusMeters);
    const float rSq = radius * radius;
    const auto* targetTmpl = ResolveTargetSpecies(volume, settings.SpeciesFilterId);
    const float minSpacing = ComputeEffectiveMinSpacing(settings, targetTmpl);
    OverrideTxnTracker ovTxn(volume, outDelta);
    std::uint32_t affected = 0u;

    switch (settings.Mode) {
        case FoliageBrushMode::SinglePlace: {
            SpatialOccupancyHash spatialHash;
            spatialHash.BuildForBounds(volume, worldX, worldX, worldZ, worldZ, minSpacing);
            const std::uint32_t seed = HashMix(settings.Seed ^ settings.StrokeSalt ^ 0x9E3779B9u);
            if (TryPlaceCandidate(volume, settings, context, targetTmpl, spatialHash, ovTxn, outDelta,
                                  worldX, worldY, worldZ, seed)) {
                ++affected;
            }
            break;
        }
        case FoliageBrushMode::Paint: {
            const float area = kPi * rSq;
            const std::uint32_t desiredCount = std::clamp(
                static_cast<std::uint32_t>(std::ceil(area * std::clamp(settings.Density, 0.05f, 2.0f) * 0.2f)),
                1u, 192u);
            SpatialOccupancyHash spatialHash;
            spatialHash.BuildForBounds(volume, worldX - radius, worldX + radius, worldZ - radius, worldZ + radius, minSpacing);

            const std::uint32_t maxAttempts = desiredCount * 3u;
            for (std::uint32_t attempt = 0u; attempt < maxAttempts && affected < desiredCount; ++attempt) {
                const std::uint32_t h = HashMix(
                    settings.Seed ^ (settings.StrokeSalt * 0x85EBCA6Bu) ^ (attempt * 0x27D4EB2Du));
                const float angle = HashFloat01(h) * kTwoPi;
                const float distNorm = std::sqrt(HashFloat01(HashMix(h ^ 0xB5297A4Du)));
                const float falloffProb = 1.0f - settings.Falloff * (distNorm * distNorm) * 0.65f;
                if (HashFloat01(HashMix(h ^ 0x1B56C4E9u)) > falloffProb) {
                    continue;
                }
                const float dist = distNorm * radius;
                const float px = worldX + std::cos(angle) * dist;
                const float pz = worldZ + std::sin(angle) * dist;
                if (TryPlaceCandidate(volume, settings, context, targetTmpl, spatialHash, ovTxn, outDelta,
                                      px, worldY, pz, h)) {
                    ++affected;
                }
            }
            break;
        }
        case FoliageBrushMode::Erase: {
            affected = EraseMatchingInstances(
                volume, settings.SpeciesFilterId, false, ovTxn, outDelta,
                [worldX, worldZ, rSq](const Kite::SDK::FoliageInstancePOD& inst, std::uint32_t) {
                    return Dist2DInside(inst, worldX, worldZ, rSq);
                });
            break;
        }
        case FoliageBrushMode::SpeciesFilter: {
            affected = EraseMatchingInstances(
                volume, settings.SpeciesFilterId, true, ovTxn, outDelta,
                [worldX, worldZ, rSq](const Kite::SDK::FoliageInstancePOD& inst, std::uint32_t) {
                    return Dist2DInside(inst, worldX, worldZ, rSq);
                });
            break;
        }
        case FoliageBrushMode::DensityScale: {
            const float mul = std::clamp(settings.ScaleMultiplier, 0.1f, 10.0f);
            if (settings.TargetDensity < 0.0f) {
                for (auto& cell : volume.Cells) {
                    for (auto& g : cell.Species) {
                        if (!settings.SpeciesFilterId.empty() && g.SpeciesId != settings.SpeciesFilterId) {
                            continue;
                        }
                        for (std::uint32_t i = 0u; i < static_cast<std::uint32_t>(g.Instances.size()); ++i) {
                            if (!Dist2DInside(g.Instances[i], worldX, worldZ, rSq)) {
                                continue;
                            }
                            const auto before = g.Instances[i];
                            ScaleInstanceLinear(g.Instances[i], mul);
                            ovTxn.RecordManualModified(cell.CellX, cell.CellZ, g.SpeciesId, before, g.Instances[i]);
                            if (outDelta &&
                                outDelta->EstimatedBytes() + sizeof(FoliageBrushModifiedRecord) + g.SpeciesId.size() <
                                    FoliageStrokeDelta::kMaxStrokeBytes) {
                                outDelta->Modified.push_back({cell.CellX, cell.CellZ, g.SpeciesId, i, before, g.Instances[i]});
                            }
                            ++affected;
                        }
                    }
                }
            } else {
                const float clampedDensity = std::clamp(settings.TargetDensity, 0.0f, 2.0f);
                const float area = kPi * rSq;
                const std::uint32_t desiredInDisk = static_cast<std::uint32_t>(
                    std::round(area * clampedDensity / std::max(0.25f, minSpacing * minSpacing)));
                std::uint32_t existingInDisk = 0u;
                for (const auto& cell : volume.Cells) {
                    for (const auto& g : cell.Species) {
                        if (!settings.SpeciesFilterId.empty() && g.SpeciesId != settings.SpeciesFilterId) {
                            continue;
                        }
                        for (const auto& inst : g.Instances) {
                            if (IsInstanceActiveForBrush(inst) && Dist2DInside(inst, worldX, worldZ, rSq)) {
                                ++existingInDisk;
                            }
                        }
                    }
                }
                if (existingInDisk > desiredInDisk) {
                    const std::uint32_t keepThreshold = desiredInDisk;
                    std::uint32_t keptCount = 0u;
                    std::uint32_t seenInDisk = 0u;
                    affected = EraseMatchingInstances(
                        volume, settings.SpeciesFilterId, false, ovTxn, outDelta,
                        [worldX, worldZ, rSq, keepThreshold, existingInDisk, &keptCount, &seenInDisk](
                            const Kite::SDK::FoliageInstancePOD& inst, std::uint32_t) {
                            if (!IsInstanceActiveForBrush(inst) || !Dist2DInside(inst, worldX, worldZ, rSq)) {
                                return false;
                            }
                            const std::uint32_t remainingAfter = existingInDisk - seenInDisk - 1u;
                            const std::uint32_t neededKeep = (keepThreshold > keptCount) ? (keepThreshold - keptCount) : 0u;
                            ++seenInDisk;
                            if (neededKeep == 0u) {
                                return true;
                            }
                            const float keepProb = static_cast<float>(neededKeep) /
                                                   static_cast<float>(remainingAfter + 1u);
                            const bool shouldKeep = (remainingAfter < neededKeep) ||
                                                    (HashFloat01(HashMix(inst.Seed ^ 0x517CC1B7u)) <= keepProb);
                            if (shouldKeep) {
                                ++keptCount;
                                return false;
                            }
                            return true;
                        });
                } else if (existingInDisk < desiredInDisk) {
                    const std::uint32_t toAdd = std::min<std::uint32_t>(128u, desiredInDisk - existingInDisk);
                    SpatialOccupancyHash spatialHash;
                    spatialHash.BuildForBounds(volume, worldX - radius, worldX + radius, worldZ - radius, worldZ + radius, minSpacing);
                    for (std::uint32_t attempt = 0u; attempt < toAdd * 3u && affected < toAdd; ++attempt) {
                        const std::uint32_t h = HashMix(settings.Seed ^ (settings.StrokeSalt * 0x9E3779B9u) ^ attempt);
                        const float angle = HashFloat01(h) * kTwoPi;
                        const float dist = std::sqrt(HashFloat01(HashMix(h ^ 0x6C8E9CF5u))) * radius;
                        if (TryPlaceCandidate(volume, settings, context, targetTmpl, spatialHash, ovTxn, outDelta,
                                              worldX + std::cos(angle) * dist, worldY, worldZ + std::sin(angle) * dist, h)) {
                            ++affected;
                        }
                    }
                }
            }
            break;
        }
        case FoliageBrushMode::ReSeed: {
            for (auto& cell : volume.Cells) {
                for (auto& g : cell.Species) {
                    if (!settings.SpeciesFilterId.empty() && g.SpeciesId != settings.SpeciesFilterId) {
                        continue;
                    }
                    const auto* spTmpl = ResolveTargetSpecies(volume, g.SpeciesId);
                    const auto scaleRange = ComputeSpeciesScaleRange(spTmpl);
                    for (std::uint32_t i = 0u; i < static_cast<std::uint32_t>(g.Instances.size()); ++i) {
                        if (!Dist2DInside(g.Instances[i], worldX, worldZ, rSq)) {
                            continue;
                        }
                        const auto before = g.Instances[i];
                        const std::uint32_t nextSeed = HashMix(before.Seed ^ settings.Seed ^ (i * 0x9E3779B9u) ^ 1u);
                        const float yaw = HashFloat01(nextSeed) * kTwoPi;
                        const float scale = std::clamp(
                            scaleRange.first +
                                HashFloat01(HashMix(nextSeed ^ 0x7F4A7C15u)) * (scaleRange.second - scaleRange.first),
                            0.1f, 10.0f);
                        const auto existingUp = ExtractUpNormal(before);
                        auto after = MakePlacedInstanceAligned(
                            before.TransformRow0[3], before.TransformRow1[3], before.TransformRow2[3],
                            existingUp, yaw, scale, nextSeed, before.GroundColorTintRGBA8, before.DensityAndMaskFlags);
                        g.Instances[i] = after;
                        ovTxn.RecordManualModified(cell.CellX, cell.CellZ, g.SpeciesId, before, after);
                        if (outDelta &&
                            outDelta->EstimatedBytes() + sizeof(FoliageBrushModifiedRecord) + g.SpeciesId.size() <
                                FoliageStrokeDelta::kMaxStrokeBytes) {
                            outDelta->Modified.push_back({cell.CellX, cell.CellZ, g.SpeciesId, i, before, after});
                        }
                        ++affected;
                    }
                }
            }
            break;
        }
        case FoliageBrushMode::Reapply: {
            for (auto& cell : volume.Cells) {
                for (auto& g : cell.Species) {
                    if (!settings.SpeciesFilterId.empty() && g.SpeciesId != settings.SpeciesFilterId) {
                        continue;
                    }
                    const auto* spTmpl = ResolveTargetSpecies(volume, g.SpeciesId);
                    const auto scaleRange = ComputeSpeciesScaleRange(spTmpl);
                    for (std::size_t idx = g.Instances.size(); idx > 0u; --idx) {
                        const std::uint32_t i = static_cast<std::uint32_t>(idx - 1u);
                        if (!Dist2DInside(g.Instances[i], worldX, worldZ, rSq)) {
                            continue;
                        }
                        const auto before = g.Instances[i];
                        const float ix = before.TransformRow0[3];
                        const float iy = before.TransformRow1[3];
                        const float iz = before.TransformRow2[3];
                        const FoliageSurfaceHit hit = QuerySurfaceOrFallback(settings, context, ix, iy, iz);
                        if (!CheckSpeciesSurfaceEligibility(spTmpl, settings, hit)) {
                            ovTxn.RecordInstanceRemoved(cell.CellX, cell.CellZ, g.SpeciesId, before);
                            if (outDelta &&
                                outDelta->EstimatedBytes() + sizeof(FoliageBrushInstanceRecord) + g.SpeciesId.size() <
                                    FoliageStrokeDelta::kMaxStrokeBytes) {
                                outDelta->Removed.push_back({cell.CellX, cell.CellZ, g.SpeciesId, i, before});
                            }
                            g.Instances.erase(g.Instances.begin() + static_cast<std::ptrdiff_t>(i));
                            SyncVisibilityBitmaskSize(g);
                            ++affected;
                            continue;
                        }
                        const float yaw = ExtractYawRad(before);
                        const float curScale = ExtractScale(before);
                        const float clampedScale = std::clamp(curScale, scaleRange.first, scaleRange.second);
                        const float alignBlend = spTmpl ? std::max(spTmpl->AlignToNormalBlend, 0.25f) : 1.0f;
                        const auto up = BlendSurfaceNormal(hit.Normal, settings.AlignToSurfaceNormal ? alignBlend : 0.0f,
                                                           settings.AlignToSurfaceNormal);
                        const std::uint32_t flags =
                            (before.DensityAndMaskFlags & ~KiteFoliage::kFoliageInstanceFlagMeshSurface) |
                            (hit.IsMeshSurface ? KiteFoliage::kFoliageInstanceFlagMeshSurface : 0u);
                        auto after = MakePlacedInstanceAligned(
                            hit.WorldPos[0], hit.WorldPos[1], hit.WorldPos[2],
                            up, yaw, clampedScale, before.Seed, hit.GroundColorTintRGBA8, flags);
                        g.Instances[i] = after;
                        ovTxn.RecordManualModified(cell.CellX, cell.CellZ, g.SpeciesId, before, after);
                        if (outDelta &&
                            outDelta->EstimatedBytes() + sizeof(FoliageBrushModifiedRecord) + g.SpeciesId.size() <
                                FoliageStrokeDelta::kMaxStrokeBytes) {
                            outDelta->Modified.push_back({cell.CellX, cell.CellZ, g.SpeciesId, i, before, after});
                        }
                        ++affected;
                    }
                }
            }
            break;
        }
        default:
            break;
    }

    if (affected > 0u) {
        ++volume.ContentRevision;
        ovTxn.Commit();
    }
    return affected;
}

} // namespace KiteFoliageEditor
