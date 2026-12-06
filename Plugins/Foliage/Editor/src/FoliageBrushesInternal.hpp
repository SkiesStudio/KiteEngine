#pragma once

#include <KiteFoliageEditor/FoliageBrushes.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace KiteFoliageEditor::Detail {

constexpr float kTwoPi = 6.28318530717958647692f;

std::uint32_t HashMix(std::uint32_t x) noexcept;
float HashFloat01(std::uint32_t h) noexcept;
std::array<float, 3> Normalize3(float x, float y, float z, const std::array<float, 3>& fallback = {0.0f, 1.0f, 0.0f}) noexcept;
float ExtractYawRad(const Kite::SDK::FoliageInstancePOD& inst) noexcept;
float ExtractScale(const Kite::SDK::FoliageInstancePOD& inst) noexcept;
std::array<float, 3> BlendSurfaceNormal(const float rawNormal[3], float alignBlend, bool alignToSurface) noexcept;

Kite::SDK::FoliageInstancePOD MakePlacedInstanceAligned(float wx,
                                                         float wy,
                                                         float wz,
                                                         const std::array<float, 3>& unitUp,
                                                         float yawRad,
                                                         float scale,
                                                         std::uint32_t seed,
                                                         std::uint32_t groundTintRGBA8,
                                                         std::uint32_t maskFlags) noexcept;

void EnsureCellBoundsIncludePoint(KiteFoliage::FoliageSpatialCell& cell, float x, float y, float z) noexcept;
KiteFoliage::FoliageSpatialCell* FindOrCreateCell(KiteFoliage::NativeFoliageVolume& vol,
                                                  std::int32_t cellX,
                                                  std::int32_t cellZ);
const KiteFoliage::FoliageSpeciesRuntimeDesc* ResolveTargetSpecies(const KiteFoliage::NativeFoliageVolume& vol,
                                                                   const std::string& filterId);
KiteFoliage::FoliageCellSpeciesGroup* FindOrCreateSpeciesGroup(KiteFoliage::FoliageSpatialCell& cell,
                                                               const KiteFoliage::FoliageSpeciesRuntimeDesc* tmpl,
                                                               const std::string& fallbackId);
void SyncVisibilityBitmaskSize(KiteFoliage::FoliageCellSpeciesGroup& g);
KiteFoliage::FoliageCellSpeciesGroup* FindSpeciesGroup(KiteFoliage::NativeFoliageVolume& vol,
                                                       std::int32_t cellX,
                                                       std::int32_t cellZ,
                                                       const std::string& speciesId);
bool IsInstanceActiveForBrush(const Kite::SDK::FoliageInstancePOD& inst) noexcept;
float ComputeEffectiveMinSpacing(const FoliageBrushSettings& settings,
                                 const KiteFoliage::FoliageSpeciesRuntimeDesc* tmpl) noexcept;

class SpatialOccupancyHash {
public:
    void BuildForBounds(const KiteFoliage::NativeFoliageVolume& volume,
                        float minX,
                        float maxX,
                        float minZ,
                        float maxZ,
                        float minSpacing);
    bool HasNeighborTooClose(float x, float z) const noexcept;
    void Insert(float x, float z);

private:
    std::int32_t BucketCoord(float v) const noexcept;
    float m_CellSize = 1.0f;
    float m_MinSpacingSq = 1.0f;
    std::unordered_map<std::uint64_t, std::vector<std::pair<float, float>>> m_Buckets;
};

class OverrideTxnTracker {
public:
    explicit OverrideTxnTracker(KiteFoliage::NativeFoliageVolume& vol, FoliageStrokeDelta* delta)
        : m_Volume(vol), m_Delta(delta) {}

    void TouchCell(std::int32_t cellX, std::int32_t cellZ);
    void RecordManualAdd(std::int32_t cellX,
                         std::int32_t cellZ,
                         const std::string& speciesId,
                         const Kite::SDK::FoliageInstancePOD& inst);
    void RecordInstanceRemoved(std::int32_t cellX,
                               std::int32_t cellZ,
                               const std::string& speciesId,
                               const Kite::SDK::FoliageInstancePOD& inst);
    void RecordManualModified(std::int32_t cellX,
                              std::int32_t cellZ,
                              const std::string& speciesId,
                              const Kite::SDK::FoliageInstancePOD& before,
                              const Kite::SDK::FoliageInstancePOD& after);
    void Commit();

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
                       std::uint32_t candidateHash);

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
                if (!invertSpeciesFilter && !match) continue;
                if (invertSpeciesFilter && match) continue;
            } else if (invertSpeciesFilter) {
                continue;
            }
            bool groupErased = false;
            for (std::size_t idx = g.Instances.size(); idx > 0u; --idx) {
                const std::uint32_t i = static_cast<std::uint32_t>(idx - 1u);
                if (!pred(g.Instances[i], i)) continue;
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
            if (groupErased) SyncVisibilityBitmaskSize(g);
        }
    }
    return affected;
}

} // namespace KiteFoliageEditor::Detail
