#include <KiteFoliageEditor/FoliageBrushes.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace KiteFoliageEditor {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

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

std::uint64_t PackCellKey(std::int32_t x, std::int32_t z) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
           static_cast<std::uint64_t>(static_cast<std::uint32_t>(z));
}

std::array<float, 3> Normalize3(float x, float y, float z, const std::array<float, 3>& fallback = {0.0f, 1.0f, 0.0f}) noexcept {
    const float lenSq = x * x + y * y + z * z;
    if (!(lenSq > 1e-10f)) {
        return fallback;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    return {x * invLen, y * invLen, z * invLen};
}

std::array<float, 3> Cross3(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
    return {
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0]
    };
}

std::array<float, 3> ExtractUpNormal(const Kite::SDK::FoliageInstancePOD& inst) noexcept {
    return Normalize3(inst.TransformRow0[1], inst.TransformRow1[1], inst.TransformRow2[1]);
}

float ExtractYawRad(const Kite::SDK::FoliageInstancePOD& inst) noexcept {
    return std::atan2(inst.TransformRow2[0], inst.TransformRow0[0]);
}

float ExtractScale(const Kite::SDK::FoliageInstancePOD& inst) noexcept {
    const float sy = std::sqrt(
        inst.TransformRow0[1] * inst.TransformRow0[1] +
        inst.TransformRow1[1] * inst.TransformRow1[1] +
        inst.TransformRow2[1] * inst.TransformRow2[1]);
    return (sy > 1e-4f) ? sy : std::max(0.1f, inst.ScaleBias);
}

std::array<float, 3> BlendSurfaceNormal(const float rawNormal[3], float alignBlend, bool alignToSurface) noexcept {
    const auto n = Normalize3(rawNormal[0], rawNormal[1], rawNormal[2]);
    if (!alignToSurface) {
        return {0.0f, 1.0f, 0.0f};
    }
    const float t = std::clamp(alignBlend, 0.0f, 1.0f);
    if (t >= 0.999f) {
        return n;
    }
    return Normalize3(n[0] * t, (1.0f - t) + n[1] * t, n[2] * t);
}

Kite::SDK::FoliageInstancePOD MakePlacedInstanceAligned(float wx,
                                                         float wy,
                                                         float wz,
                                                         const std::array<float, 3>& unitUp,
                                                         float yawRad,
                                                         float scale,
                                                         std::uint32_t seed,
                                                         std::uint32_t groundTintRGBA8,
                                                         std::uint32_t maskFlags) noexcept {
    const auto up = Normalize3(unitUp[0], unitUp[1], unitUp[2]);
    const std::array<float, 3> ref = (std::abs(up[2]) < 0.99f)
        ? std::array<float, 3>{0.0f, 0.0f, 1.0f}
        : std::array<float, 3>{1.0f, 0.0f, 0.0f};
    const auto u0 = Normalize3(
        Cross3(up, ref)[0], Cross3(up, ref)[1], Cross3(up, ref)[2], {1.0f, 0.0f, 0.0f});
    const auto v0Raw = Cross3(u0, up);
    const auto v0 = Normalize3(v0Raw[0], v0Raw[1], v0Raw[2], {0.0f, 0.0f, 1.0f});

    const float c = std::cos(yawRad);
    const float s = std::sin(yawRad);
    const float clampedScale = std::clamp(scale, 0.05f, 20.0f);
    const std::array<float, 3> col0{
        (u0[0] * c + v0[0] * s) * clampedScale,
        (u0[1] * c + v0[1] * s) * clampedScale,
        (u0[2] * c + v0[2] * s) * clampedScale
    };
    const std::array<float, 3> col1{
        up[0] * clampedScale,
        up[1] * clampedScale,
        up[2] * clampedScale
    };
    const std::array<float, 3> col2{
        (-u0[0] * s + v0[0] * c) * clampedScale,
        (-u0[1] * s + v0[1] * c) * clampedScale,
        (-u0[2] * s + v0[2] * c) * clampedScale
    };

    Kite::SDK::FoliageInstancePOD inst{};
    inst.TransformRow0[0] = col0[0];
    inst.TransformRow0[1] = col1[0];
    inst.TransformRow0[2] = col2[0];
    inst.TransformRow0[3] = wx;
    inst.TransformRow1[0] = col0[1];
    inst.TransformRow1[1] = col1[1];
    inst.TransformRow1[2] = col2[1];
    inst.TransformRow1[3] = wy;
    inst.TransformRow2[0] = col0[2];
    inst.TransformRow2[1] = col1[2];
    inst.TransformRow2[2] = col2[2];
    inst.TransformRow2[3] = wz;
    inst.Seed = seed;
    inst.GroundColorTintRGBA8 = groundTintRGBA8;
    inst.ScaleBias = clampedScale;
    inst.DensityAndMaskFlags = maskFlags;
    return inst;
}

void ScaleInstanceLinear(Kite::SDK::FoliageInstancePOD& inst, float ratio) noexcept {
    if (!(ratio > 0.0f)) {
        return;
    }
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
            if (sp.SpeciesId == filterId) {
                return &sp;
            }
        }
    }
    if (!vol.SpeciesPalette.empty()) {
        return &vol.SpeciesPalette.front();
    }
    return nullptr;
}

KiteFoliage::FoliageCellSpeciesGroup* FindOrCreateSpeciesGroup(KiteFoliage::FoliageSpatialCell& cell,
                                                               const KiteFoliage::FoliageSpeciesRuntimeDesc* tmpl,
                                                               const std::string& fallbackId) {
    const std::string targetId = tmpl ? tmpl->SpeciesId : (fallbackId.empty() ? std::string("DefaultSpecies") : fallbackId);
    for (auto& g : cell.Species) {
        if (g.SpeciesId == targetId) {
            return &g;
        }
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
        if (c.CellX != cellX || c.CellZ != cellZ) {
            continue;
        }
        for (auto& g : c.Species) {
            if (g.SpeciesId == speciesId) {
                return &g;
            }
        }
    }
    return nullptr;
}

bool Dist2DInside(const Kite::SDK::FoliageInstancePOD& inst, float wx, float wz, float rSq) noexcept {
    const float dx = inst.TransformRow0[3] - wx;
    const float dz = inst.TransformRow2[3] - wz;
    return (dx * dx + dz * dz) <= rSq;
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

std::pair<float, float> ComputeSpeciesScaleRange(const KiteFoliage::FoliageSpeciesRuntimeDesc* tmpl) noexcept {
    if (!tmpl) {
        return {0.8f, 1.25f};
    }
    const float lo = std::clamp(tmpl->MinScale, 0.05f, 10.0f);
    const float hi = std::max(lo, std::clamp(tmpl->MaxScale, 0.05f, 10.0f));
    return {lo, hi};
}

bool CheckSpeciesSurfaceEligibility(const KiteFoliage::FoliageSpeciesRuntimeDesc* tmpl,
                                    const FoliageBrushSettings& settings,
                                    const FoliageSurfaceHit& hit) noexcept {
    if (!hit.Valid || hit.IsHole) {
        return false;
    }
    if (!hit.IsMeshSurface && !settings.PaintOnTerrain) {
        return false;
    }
    if (hit.IsMeshSurface && !settings.PaintOnStaticMeshes) {
        return false;
    }
    if (settings.RespectSplineExclusion && hit.BlockedBySpline) {
        return false;
    }
    if (!tmpl) {
        return true;
    }

    const float wy = hit.WorldPos[1];
    if (settings.RespectSpeciesHeightFilter && (wy < tmpl->MinHeight || wy > tmpl->MaxHeight)) {
        return false;
    }

    const auto n = Normalize3(hit.Normal[0], hit.Normal[1], hit.Normal[2]);
    const float slopeRad = std::acos(std::clamp(n[1], -1.0f, 1.0f));
    const float slopeDeg = slopeRad * (180.0f / kPi);
    if (settings.RespectSpeciesSlopeFilter && (slopeDeg < tmpl->MinSlopeDeg || slopeDeg > tmpl->MaxSlopeDeg)) {
        return false;
    }

    if (settings.RespectSpeciesSplatFilter && !hit.IsMeshSurface) {
        float weightSum = 0.0f;
        float matchScore = 0.0f;
        for (std::size_t i = 0; i < tmpl->SplatLayerWeights.size(); ++i) {
            const float w = std::max(0.0f, tmpl->SplatLayerWeights[i]);
            weightSum += w;
            matchScore += w * std::max(0.0f, hit.SplatWeights[i]);
        }
        if (weightSum > 1e-4f && matchScore < 0.05f) {
            return false;
        }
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
    hit.WorldPos[0] = wx;
    hit.WorldPos[1] = refY;
    hit.WorldPos[2] = wz;
    if (context) {
        const auto n = Normalize3(context->BrushNormal[0], context->BrushNormal[1], context->BrushNormal[2]);
        hit.Normal[0] = n[0];
        hit.Normal[1] = n[1];
        hit.Normal[2] = n[2];
    } else {
        const auto n = Normalize3(
            settings.SurfaceNormalHint[0], settings.SurfaceNormalHint[1], settings.SurfaceNormalHint[2]);
        hit.Normal[0] = n[0];
        hit.Normal[1] = n[1];
        hit.Normal[2] = n[2];
    }
    hit.GroundColorTintRGBA8 = settings.SingleGroundColorTintRGBA8;
    return hit;
}

class SpatialOccupancyHash {
public:
    void BuildForBounds(const KiteFoliage::NativeFoliageVolume& volume,
                        float minX,
                        float maxX,
                        float minZ,
                        float maxZ,
                        float minSpacing) {
        m_Buckets.clear();
        m_CellSize = std::max(0.25f, minSpacing);
        m_MinSpacingSq = minSpacing * minSpacing;
        const float qMinX = minX - minSpacing;
        const float qMaxX = maxX + minSpacing;
        const float qMinZ = minZ - minSpacing;
        const float qMaxZ = maxZ + minSpacing;

        for (const auto& cell : volume.Cells) {
            const bool cellOverlaps =
                cell.BoundsMax[0] >= qMinX && cell.BoundsMin[0] <= qMaxX &&
                cell.BoundsMax[2] >= qMinZ && cell.BoundsMin[2] <= qMaxZ;
            const float volCellSize = std::max(cell.CellSizeMeters, 8.0f);
            const float coordMinX = static_cast<float>(cell.CellX) * volCellSize;
            const float coordMinZ = static_cast<float>(cell.CellZ) * volCellSize;
            const bool coordOverlaps =
                (coordMinX + volCellSize) >= qMinX && coordMinX <= qMaxX &&
                (coordMinZ + volCellSize) >= qMinZ && coordMinZ <= qMaxZ;
            if (!cellOverlaps && !coordOverlaps) {
                continue;
            }
            for (const auto& g : cell.Species) {
                for (const auto& inst : g.Instances) {
                    if (!IsInstanceActiveForBrush(inst)) {
                        continue;
                    }
                    const float ix = inst.TransformRow0[3];
                    const float iz = inst.TransformRow2[3];
                    if (ix >= qMinX && ix <= qMaxX && iz >= qMinZ && iz <= qMaxZ) {
                        Insert(ix, iz);
                    }
                }
            }
        }
    }

    bool HasNeighborTooClose(float x, float z) const noexcept {
        const std::int32_t bx = BucketCoord(x);
        const std::int32_t bz = BucketCoord(z);
        for (std::int32_t dz = -1; dz <= 1; ++dz) {
            for (std::int32_t dx = -1; dx <= 1; ++dx) {
                const auto it = m_Buckets.find(PackCellKey(bx + dx, bz + dz));
                if (it == m_Buckets.end()) {
                    continue;
                }
                for (const auto& pt : it->second) {
                    const float px = pt.first - x;
                    const float pz = pt.second - z;
                    if (px * px + pz * pz < m_MinSpacingSq) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    void Insert(float x, float z) {
        const std::uint64_t key = PackCellKey(BucketCoord(x), BucketCoord(z));
        m_Buckets[key].push_back({x, z});
    }

private:
    std::int32_t BucketCoord(float v) const noexcept {
        return static_cast<std::int32_t>(std::floor(v / m_CellSize));
    }

    float m_CellSize = 1.0f;
    float m_MinSpacingSq = 1.0f;
    std::unordered_map<std::uint64_t, std::vector<std::pair<float, float>>> m_Buckets;
};

KiteFoliage::FoliageCellOverride* FindOrCreateOverrideLocal(std::vector<KiteFoliage::FoliageCellOverride>& overrides,
                                                             std::int32_t cellX,
                                                             std::int32_t cellZ,
                                                             bool create) {
    for (auto& ov : overrides) {
        if (ov.CellX == cellX && ov.CellZ == cellZ) {
            return &ov;
        }
    }
    if (!create) {
        return nullptr;
    }
    KiteFoliage::FoliageCellOverride ov{};
    ov.CellX = cellX;
    ov.CellZ = cellZ;
    overrides.push_back(std::move(ov));
    return &overrides.back();
}

class OverrideTxnTracker {
public:
    explicit OverrideTxnTracker(KiteFoliage::NativeFoliageVolume& vol, FoliageStrokeDelta* delta)
        : m_Volume(vol), m_Delta(delta) {}

    void TouchCell(std::int32_t cellX, std::int32_t cellZ) {
        if (!m_Delta) {
            return;
        }
        const std::uint64_t key = PackCellKey(cellX, cellZ);
        if (m_Captured.find(key) != m_Captured.end()) {
            return;
        }
        CapturedState state{};
        state.CellX = cellX;
        state.CellZ = cellZ;
        if (const auto* ov = FindOrCreateOverrideLocal(
                m_Volume.Overrides, cellX, cellZ, false)) {
            state.HadBefore = true;
            state.Before = *ov;
        }
        m_Captured.emplace(key, std::move(state));
        m_Order.push_back(key);
    }

    void RecordManualAdd(std::int32_t cellX,
                         std::int32_t cellZ,
                         const std::string& speciesId,
                         const Kite::SDK::FoliageInstancePOD& inst) {
        TouchCell(cellX, cellZ);
        auto* ov = FindOrCreateOverrideLocal(
            m_Volume.Overrides, cellX, cellZ, true);
        if (!ov) {
            return;
        }
        ov->ManualAdditions.push_back({speciesId, inst, false});
    }

    void RecordInstanceRemoved(std::int32_t cellX,
                               std::int32_t cellZ,
                               const std::string& speciesId,
                               const Kite::SDK::FoliageInstancePOD& inst) {
        TouchCell(cellX, cellZ);
        const bool isManual = (inst.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagManual) != 0u;
        if (isManual) {
            if (auto* ov = FindOrCreateOverrideLocal(
                    m_Volume.Overrides, cellX, cellZ, false)) {
                auto& adds = ov->ManualAdditions;
                for (std::size_t i = 0; i < adds.size(); ++i) {
                    if (adds[i].SpeciesId == speciesId && adds[i].Instance.Seed == inst.Seed) {
                        const float dx = adds[i].Instance.TransformRow0[3] - inst.TransformRow0[3];
                        const float dz = adds[i].Instance.TransformRow2[3] - inst.TransformRow2[3];
                        if (dx * dx + dz * dz < 1e-3f) {
                            adds.erase(adds.begin() + static_cast<std::ptrdiff_t>(i));
                            return;
                        }
                    }
                }
            }
            return;
        }

        auto* ov = FindOrCreateOverrideLocal(
            m_Volume.Overrides, cellX, cellZ, true);
        if (!ov) {
            return;
        }
        const KiteFoliage::FoliageSuppressedKey key{speciesId, inst.Seed};
        if (std::find(ov->SuppressedKeys.begin(), ov->SuppressedKeys.end(), key) == ov->SuppressedKeys.end()) {
            ov->SuppressedKeys.push_back(key);
        }
    }

    void RecordManualModified(std::int32_t cellX,
                              std::int32_t cellZ,
                              const std::string& speciesId,
                              const Kite::SDK::FoliageInstancePOD& before,
                              const Kite::SDK::FoliageInstancePOD& after) {
        if ((before.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagManual) == 0u) {
            return;
        }
        TouchCell(cellX, cellZ);
        if (auto* ov = FindOrCreateOverrideLocal(
                m_Volume.Overrides, cellX, cellZ, false)) {
            for (auto& m : ov->ManualAdditions) {
                if (m.SpeciesId == speciesId && m.Instance.Seed == before.Seed) {
                    const float dx = m.Instance.TransformRow0[3] - before.TransformRow0[3];
                    const float dz = m.Instance.TransformRow2[3] - before.TransformRow2[3];
                    if (dx * dx + dz * dz < 1e-3f) {
                        m.Instance = after;
                        return;
                    }
                }
            }
        }
    }

    void Commit() {
        if (!m_Delta) {
            return;
        }
        for (const std::uint64_t key : m_Order) {
            if (m_Delta->EstimatedBytes() + 512u >= FoliageStrokeDelta::kMaxStrokeBytes) {
                break;
            }
            const auto& st = m_Captured[key];
            FoliageCellOverrideDeltaRecord rec{};
            rec.HadBefore = st.HadBefore;
            rec.Before = st.Before;
            if (const auto* afterOv = FindOrCreateOverrideLocal(
                    m_Volume.Overrides, st.CellX, st.CellZ, false)) {
                rec.HadAfter = true;
                rec.After = *afterOv;
            }
            m_Delta->OverrideDeltas.push_back(std::move(rec));
        }
    }

private:
    struct CapturedState {
        std::int32_t CellX = 0;
        std::int32_t CellZ = 0;
        bool HadBefore = false;
        KiteFoliage::FoliageCellOverride Before{};
    };

    KiteFoliage::NativeFoliageVolume& m_Volume;
    FoliageStrokeDelta* m_Delta = nullptr;
    std::unordered_map<std::uint64_t, CapturedState> m_Captured;
    std::vector<std::uint64_t> m_Order;
};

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
        if (it != volume.Overrides.end()) {
            volume.Overrides.erase(it);
        }
        return;
    }
    if (it != volume.Overrides.end()) {
        *it = state;
    } else {
        volume.Overrides.push_back(state);
    }
}

bool PointInPolygonXZ(float px, float pz, const std::vector<float>& polyXZ) noexcept {
    const std::size_t nVerts = polyXZ.size() / 2u;
    if (nVerts < 3u) {
        return false;
    }
    bool inside = false;
    for (std::size_t i = 0, j = nVerts - 1u; i < nVerts; j = i++) {
        const float xi = polyXZ[i * 2u];
        const float zi = polyXZ[i * 2u + 1u];
        const float xj = polyXZ[j * 2u];
        const float zj = polyXZ[j * 2u + 1u];
        const bool crosses = (zi > pz) != (zj > pz);
        if (crosses) {
            const float intersectX = (xj - xi) * (pz - zi) / ((zj - zi) + 1e-12f) + xi;
            if (px < intersectX) {
                inside = !inside;
            }
        }
    }
    return inside;
}

bool TryPlaceCandidate(KiteFoliage::NativeFoliageVolume& volume,
                       const FoliageBrushSettings& settings,
                       const FoliageBrushContext* context,
                       const KiteFoliage::FoliageSpeciesRuntimeDesc* tmpl,
                       SpatialOccupancyHash& spatialHash,
                       OverrideTxnTracker& ovTxn,
                       FoliageStrokeDelta* outDelta,
                       float wx,
                       float refY,
                       float wz,
                       std::uint32_t candidateHash) {
    if (spatialHash.HasNeighborTooClose(wx, wz)) {
        return false;
    }
    const FoliageSurfaceHit hit = QuerySurfaceOrFallback(settings, context, wx, refY, wz);
    if (!CheckSpeciesSurfaceEligibility(tmpl, settings, hit)) {
        return false;
    }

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
    auto inst = MakePlacedInstanceAligned(
        hit.WorldPos[0], hit.WorldPos[1], hit.WorldPos[2],
        up, yaw, scale, candidateHash, hit.GroundColorTintRGBA8, maskFlags);

    const std::uint32_t idx = static_cast<std::uint32_t>(group->Instances.size());
    group->Instances.push_back(inst);
    EnsureCellBoundsIncludePoint(*cell, hit.WorldPos[0], hit.WorldPos[1], hit.WorldPos[2]);
    SyncVisibilityBitmaskSize(*group);
    spatialHash.Insert(hit.WorldPos[0], hit.WorldPos[2]);
    ovTxn.RecordManualAdd(cellX, cellZ, group->SpeciesId, inst);

    if (outDelta &&
        outDelta->EstimatedBytes() + sizeof(FoliageBrushInstanceRecord) + group->SpeciesId.size() <
            FoliageStrokeDelta::kMaxStrokeBytes) {
        outDelta->Added.push_back({cellX, cellZ, group->SpeciesId, idx, inst});
    }
    return true;
}

template <typename PredFn>
std::uint32_t EraseMatchingInstances(KiteFoliage::NativeFoliageVolume& volume,
                                     const std::string& speciesFilterId,
                                     bool invertSpeciesFilter,
                                     OverrideTxnTracker& ovTxn,
                                     FoliageStrokeDelta* outDelta,
                                     PredFn&& pred) {
    std::uint32_t affected = 0u;
    for (auto& cell : volume.Cells) {
        for (auto& g : cell.Species) {
            if (!speciesFilterId.empty()) {
                const bool match = (g.SpeciesId == speciesFilterId);
                if (!invertSpeciesFilter && !match) {
                    continue;
                }
                if (invertSpeciesFilter && match) {
                    continue;
                }
            } else if (invertSpeciesFilter) {
                continue;
            }
            bool groupErased = false;
            for (std::size_t idx = g.Instances.size(); idx > 0u; --idx) {
                const std::uint32_t i = static_cast<std::uint32_t>(idx - 1u);
                if (!pred(g.Instances[i], i)) {
                    continue;
                }
                const auto removedInst = g.Instances[i];
                ovTxn.RecordInstanceRemoved(cell.CellX, cell.CellZ, g.SpeciesId, removedInst);
                if (outDelta &&
                    outDelta->EstimatedBytes() + sizeof(FoliageBrushInstanceRecord) + g.SpeciesId.size() <
                        FoliageStrokeDelta::kMaxStrokeBytes) {
                    outDelta->Removed.push_back({cell.CellX, cell.CellZ, g.SpeciesId, i, removedInst});
                }
                g.Instances.erase(g.Instances.begin() + static_cast<std::ptrdiff_t>(i));
                ++affected;
                groupErased = true;
            }
            if (groupErased) {
                SyncVisibilityBitmaskSize(g);
            }
        }
    }
    return affected;
}

} // namespace

std::size_t FoliageStrokeDelta::EstimatedBytes() const noexcept {
    std::size_t total = sizeof(*this);
    total += Modified.size() * sizeof(FoliageBrushModifiedRecord);
    for (const auto& m : Modified) {
        total += m.SpeciesId.capacity();
    }
    total += Removed.size() * sizeof(FoliageBrushInstanceRecord);
    for (const auto& r : Removed) {
        total += r.SpeciesId.capacity();
    }
    total += Added.size() * sizeof(FoliageBrushInstanceRecord);
    for (const auto& a : Added) {
        total += a.SpeciesId.capacity();
    }
    for (const auto& o : OverrideDeltas) {
        total += sizeof(FoliageCellOverrideDeltaRecord) +
                 o.Before.ManualAdditions.size() * sizeof(KiteFoliage::FoliageOverrideManualEntry) +
                 o.After.ManualAdditions.size() * sizeof(KiteFoliage::FoliageOverrideManualEntry);
    }
    return total;
}

bool FoliageStrokeDelta::ApplyBefore(KiteFoliage::NativeFoliageVolume& volume) const {
    if (IsEmpty()) {
        return false;
    }
    for (auto it = Added.rbegin(); it != Added.rend(); ++it) {
        if (auto* g = FindSpeciesGroup(volume, it->CellX, it->CellZ, it->SpeciesId)) {
            if (it->InstanceIndex < g->Instances.size()) {
                g->Instances.erase(g->Instances.begin() + static_cast<std::ptrdiff_t>(it->InstanceIndex));
                SyncVisibilityBitmaskSize(*g);
            }
        }
    }
    for (auto it = Removed.rbegin(); it != Removed.rend(); ++it) {
        auto* cell = FindOrCreateCell(volume, it->CellX, it->CellZ);
        if (!cell) {
            continue;
        }
        const auto* tmpl = ResolveTargetSpecies(volume, it->SpeciesId);
        auto* g = FindOrCreateSpeciesGroup(*cell, tmpl, it->SpeciesId);
        const std::size_t idx = std::min<std::size_t>(it->InstanceIndex, g->Instances.size());
        g->Instances.insert(g->Instances.begin() + static_cast<std::ptrdiff_t>(idx), it->Instance);
        SyncVisibilityBitmaskSize(*g);
    }
    for (const auto& m : Modified) {
        if (auto* g = FindSpeciesGroup(volume, m.CellX, m.CellZ, m.SpeciesId)) {
            if (m.InstanceIndex < g->Instances.size()) {
                g->Instances[m.InstanceIndex] = m.Before;
            }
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
    if (IsEmpty()) {
        return false;
    }
    for (const auto& m : Modified) {
        if (auto* g = FindSpeciesGroup(volume, m.CellX, m.CellZ, m.SpeciesId)) {
            if (m.InstanceIndex < g->Instances.size()) {
                g->Instances[m.InstanceIndex] = m.After;
            }
        }
    }
    for (const auto& r : Removed) {
        if (auto* g = FindSpeciesGroup(volume, r.CellX, r.CellZ, r.SpeciesId)) {
            if (r.InstanceIndex < g->Instances.size()) {
                g->Instances.erase(g->Instances.begin() + static_cast<std::ptrdiff_t>(r.InstanceIndex));
                SyncVisibilityBitmaskSize(*g);
            }
        }
    }
    for (const auto& a : Added) {
        auto* cell = FindOrCreateCell(volume, a.CellX, a.CellZ);
        if (!cell) {
            continue;
        }
        const auto* tmpl = ResolveTargetSpecies(volume, a.SpeciesId);
        auto* g = FindOrCreateSpeciesGroup(*cell, tmpl, a.SpeciesId);
        const std::size_t idx = std::min<std::size_t>(a.InstanceIndex, g->Instances.size());
        g->Instances.insert(g->Instances.begin() + static_cast<std::ptrdiff_t>(idx), a.Instance);
        EnsureCellBoundsIncludePoint(*cell, a.Instance.TransformRow0[3], a.Instance.TransformRow1[3], a.Instance.TransformRow2[3]);
        SyncVisibilityBitmaskSize(*g);
    }
    for (const auto& o : OverrideDeltas) {
        const std::int32_t cx = o.HadAfter ? o.After.CellX : o.Before.CellX;
        const std::int32_t cz = o.HadAfter ? o.After.CellZ : o.Before.CellZ;
        ApplyOverrideState(volume, cx, cz, o.HadAfter, o.After);
    }
    ++volume.ContentRevision;
    return true;
}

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
    if (settings.Mode == FoliageBrushMode::Lasso && context && context->LassoPolygonXZ.size() >= 6u) {
        return ApplyLassoStroke(volume, settings, *context, outDelta);
    }
    if (settings.Mode == FoliageBrushMode::Select) {
        return 0u;
    }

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

std::uint32_t FoliageBrushes::ApplyLassoStroke(KiteFoliage::NativeFoliageVolume& volume,
                                               const FoliageBrushSettings& settings,
                                               const FoliageBrushContext& context,
                                               FoliageStrokeDelta* outDelta) {
    if (context.LassoPolygonXZ.size() < 6u) {
        return 0u;
    }

    float minX = context.LassoPolygonXZ[0];
    float maxX = context.LassoPolygonXZ[0];
    float minZ = context.LassoPolygonXZ[1];
    float maxZ = context.LassoPolygonXZ[1];
    for (std::size_t i = 0; i + 1u < context.LassoPolygonXZ.size(); i += 2u) {
        minX = std::min(minX, context.LassoPolygonXZ[i]);
        maxX = std::max(maxX, context.LassoPolygonXZ[i]);
        minZ = std::min(minZ, context.LassoPolygonXZ[i + 1u]);
        maxZ = std::max(maxZ, context.LassoPolygonXZ[i + 1u]);
    }

    OverrideTxnTracker ovTxn(volume, outDelta);
    std::uint32_t affected = 0u;

    if (context.LassoEraseMode) {
        affected = EraseMatchingInstances(
            volume, settings.SpeciesFilterId, false, ovTxn, outDelta,
            [&context](const Kite::SDK::FoliageInstancePOD& inst, std::uint32_t) {
                return PointInPolygonXZ(inst.TransformRow0[3], inst.TransformRow2[3], context.LassoPolygonXZ);
            });
    } else {
        const auto* targetTmpl = ResolveTargetSpecies(volume, settings.SpeciesFilterId);
        const float minSpacing = ComputeEffectiveMinSpacing(settings, targetTmpl);
        const float boxArea = std::max(1.0f, (maxX - minX) * (maxZ - minZ));
        const std::uint32_t maxAttempts = std::clamp(
            static_cast<std::uint32_t>(std::ceil(boxArea * std::clamp(settings.Density, 0.05f, 2.0f) * 0.4f)),
            4u, 768u);

        SpatialOccupancyHash spatialHash;
        spatialHash.BuildForBounds(volume, minX, maxX, minZ, maxZ, minSpacing);

        for (std::uint32_t attempt = 0u; attempt < maxAttempts; ++attempt) {
            const std::uint32_t h = HashMix(settings.Seed ^ (settings.StrokeSalt * 0x9E3779B9u) ^ (attempt * 0x85EBCA6Bu));
            const float px = minX + HashFloat01(h) * (maxX - minX);
            const float pz = minZ + HashFloat01(HashMix(h ^ 0xC2B2AE35u)) * (maxZ - minZ);
            if (!PointInPolygonXZ(px, pz, context.LassoPolygonXZ)) {
                continue;
            }
            if (TryPlaceCandidate(volume, settings, &context, targetTmpl, spatialHash, ovTxn, outDelta,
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
    if (!rayOrigin || !rayDir || !(maxDistanceMeters > 0.0f)) {
        return false;
    }
    const auto dir = Normalize3(rayDir[0], rayDir[1], rayDir[2], {0.0f, 0.0f, 1.0f});
    float bestT = maxDistanceMeters;

    for (const auto& cell : volume.Cells) {
        for (const auto& g : cell.Species) {
            if (!speciesFilterId.empty() && g.SpeciesId != speciesFilterId) {
                continue;
            }
            const auto* spTmpl = ResolveTargetSpecies(volume, g.SpeciesId);
            const float baseRadius = spTmpl ? std::max(1.0f, spTmpl->CanopyRadiusMeters > 0.1f ? spTmpl->CanopyRadiusMeters : 1.5f) : 1.5f;
            for (std::uint32_t i = 0u; i < static_cast<std::uint32_t>(g.Instances.size()); ++i) {
                const auto& inst = g.Instances[i];
                if (!IsInstanceActiveForBrush(inst)) {
                    continue;
                }
                const float r = std::max(0.75f, baseRadius * std::clamp(inst.ScaleBias, 0.4f, 4.0f));
                const float cx = inst.TransformRow0[3];
                const float cy = inst.TransformRow1[3] + r * 0.65f;
                const float cz = inst.TransformRow2[3];
                const float ocx = cx - rayOrigin[0];
                const float ocy = cy - rayOrigin[1];
                const float ocz = cz - rayOrigin[2];
                const float proj = ocx * dir[0] + ocy * dir[1] + ocz * dir[2];
                if (proj < 0.0f || proj > bestT) {
                    continue;
                }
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
    if (!selected.Valid || !newWorldPos || !newNormal) {
        return false;
    }
    auto* oldGroup = FindSpeciesGroup(volume, selected.CellX, selected.CellZ, selected.SpeciesId);
    if (!oldGroup || selected.InstanceIndex >= oldGroup->Instances.size()) {
        return false;
    }

    const auto before = oldGroup->Instances[selected.InstanceIndex];
    const auto* spTmpl = ResolveTargetSpecies(volume, selected.SpeciesId);
    const float yaw = ExtractYawRad(before);
    const float scale = ExtractScale(before);
    const float alignBlend = spTmpl ? std::max(spTmpl->AlignToNormalBlend, 0.25f) : 1.0f;
    const auto up = BlendSurfaceNormal(newNormal, alignToNormal ? alignBlend : 0.0f, alignToNormal);
    const std::uint32_t nextFlags =
        (before.DensityAndMaskFlags & ~KiteFoliage::kFoliageInstanceFlagMeshSurface) |
        KiteFoliage::kFoliageInstanceFlagActive |
        KiteFoliage::kFoliageInstanceFlagManual |
        (isMeshSurface ? KiteFoliage::kFoliageInstanceFlagMeshSurface : 0u);
    const auto after = MakePlacedInstanceAligned(
        newWorldPos[0], newWorldPos[1], newWorldPos[2],
        up, yaw, scale, before.Seed, before.GroundColorTintRGBA8, nextFlags);

    const float cellSize = std::max(volume.CellSizeMeters, 8.0f);
    const auto newCellX = static_cast<std::int32_t>(std::floor(newWorldPos[0] / cellSize));
    const auto newCellZ = static_cast<std::int32_t>(std::floor(newWorldPos[2] / cellSize));

    OverrideTxnTracker ovTxn(volume, outDelta);
    if (newCellX == selected.CellX && newCellZ == selected.CellZ) {
        oldGroup->Instances[selected.InstanceIndex] = after;
        if (auto* cell = FindOrCreateCell(volume, newCellX, newCellZ)) {
            EnsureCellBoundsIncludePoint(*cell, newWorldPos[0], newWorldPos[1], newWorldPos[2]);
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
        if (outDelta) {
            outDelta->Removed.push_back({selected.CellX, selected.CellZ, selected.SpeciesId, oldIndex, before});
        }
        oldGroup->Instances.erase(oldGroup->Instances.begin() + static_cast<std::ptrdiff_t>(oldIndex));
        SyncVisibilityBitmaskSize(*oldGroup);

        auto* dstCell = FindOrCreateCell(volume, newCellX, newCellZ);
        auto* dstGroup = FindOrCreateSpeciesGroup(*dstCell, spTmpl, selected.SpeciesId);
        const std::uint32_t newIndex = static_cast<std::uint32_t>(dstGroup->Instances.size());
        dstGroup->Instances.push_back(after);
        EnsureCellBoundsIncludePoint(*dstCell, newWorldPos[0], newWorldPos[1], newWorldPos[2]);
        SyncVisibilityBitmaskSize(*dstGroup);
        ovTxn.RecordManualAdd(newCellX, newCellZ, selected.SpeciesId, after);
        if (outDelta) {
            outDelta->Added.push_back({newCellX, newCellZ, selected.SpeciesId, newIndex, after});
        }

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
            const float a0 = (static_cast<float>(i) / segs) * kTwoPi;
            const float a1 = (static_cast<float>(i + 1) / segs) * kTwoPi;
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
