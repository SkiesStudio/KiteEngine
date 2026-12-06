#pragma once

#include <KiteFoliage/NativeFoliage.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace KiteFoliageEditor {

enum class FoliageBrushMode : std::uint8_t {
    Paint = 0,
    Erase = 1,
    DensityScale = 2,
    ReSeed = 3,
    SpeciesFilter = 4,
    SinglePlace = 5,
    Lasso = 6,
    Select = 7,
    Reapply = 8
};

struct FoliageBrushSettings {
    FoliageBrushMode Mode = FoliageBrushMode::Paint;
    float RadiusMeters = 8.0f;
    float Density = 0.5f;
    float ScaleMultiplier = 1.0f;
    std::uint32_t Seed = 1337u;
    std::string SpeciesFilterId;
    float MinSpacingMeters = 1.5f;

    // M45 surface-aware & non-destructive painting extensions
    float TargetDensity = -1.0f; // < 0 preserves ScaleMultiplier-only mode in DensityScale
    float Falloff = 0.5f;
    std::uint32_t StrokeSalt = 0u;
    bool PaintOnTerrain = true;
    bool PaintOnStaticMeshes = true;
    bool PaintOnFoliage = false;
    bool AlignToSurfaceNormal = true;
    bool RespectSpeciesSlopeFilter = true;
    bool RespectSpeciesHeightFilter = true;
    bool RespectSpeciesSplatFilter = true;
    bool RespectSplineExclusion = true;
    std::array<float, 3> SurfaceNormalHint{0.0f, 1.0f, 0.0f};
    bool SingleHitIsMeshSurface = false;
    std::uint32_t SingleGroundColorTintRGBA8 = 0xFFFFFFFFu;
};

struct FoliageSurfaceHit {
    bool Valid = false;
    bool IsHole = false;
    bool IsMeshSurface = false;
    bool BlockedBySpline = false;
    float WorldPos[3]{0.0f, 0.0f, 0.0f};
    float Normal[3]{0.0f, 1.0f, 0.0f};
    std::uint8_t DominantSplatLayer = 0u;
    std::array<float, 8> SplatWeights{1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    std::uint32_t GroundColorTintRGBA8 = 0xFFFFFFFFu;
};

using FoliageSurfaceQueryFn = FoliageSurfaceHit (*)(void* userData,
                                                    float worldX,
                                                    float refY,
                                                    float worldZ,
                                                    bool allowTerrain,
                                                    bool allowStaticMesh);

struct FoliageBrushContext {
    FoliageSurfaceQueryFn QuerySurface = nullptr;
    void* UserData = nullptr;
    std::array<float, 3> BrushNormal{0.0f, 1.0f, 0.0f};
    std::vector<float> LassoPolygonXZ; // flat pairs [x0, z0, x1, z1, ...]
    bool LassoEraseMode = false;
};

struct FoliageSelectedInstance {
    bool Valid = false;
    std::int32_t CellX = 0;
    std::int32_t CellZ = 0;
    std::string SpeciesId;
    std::uint32_t InstanceIndex = 0u;
    Kite::SDK::FoliageInstancePOD Instance{};
};

struct FoliageBrushOverlayFlags {
    bool FoliageCells = false;
    bool FoliageCollisionPool = false;
    bool GrassBendMap = false;
};

struct FoliageOverlayLineSegment {
    float Start[3]{0.0f, 0.0f, 0.0f};
    float End[3]{0.0f, 0.0f, 0.0f};
    float ColorRGBA[4]{1.0f, 1.0f, 1.0f, 1.0f};
};

struct FoliageBrushModifiedRecord {
    std::int32_t CellX = 0;
    std::int32_t CellZ = 0;
    std::string SpeciesId;
    std::uint32_t InstanceIndex = 0u;
    Kite::SDK::FoliageInstancePOD Before{};
    Kite::SDK::FoliageInstancePOD After{};
};

struct FoliageBrushInstanceRecord {
    std::int32_t CellX = 0;
    std::int32_t CellZ = 0;
    std::string SpeciesId;
    std::uint32_t InstanceIndex = 0u;
    Kite::SDK::FoliageInstancePOD Instance{};
};

struct FoliageCellOverrideDeltaRecord {
    bool HadBefore = false;
    bool HadAfter = false;
    KiteFoliage::FoliageCellOverride Before{};
    KiteFoliage::FoliageCellOverride After{};
};

class FoliageStrokeDelta {
public:
    static constexpr std::size_t kMaxStrokeBytes = 64u * 1024u;

    std::vector<FoliageBrushModifiedRecord> Modified;
    std::vector<FoliageBrushInstanceRecord> Removed;
    std::vector<FoliageBrushInstanceRecord> Added;
    std::vector<FoliageCellOverrideDeltaRecord> OverrideDeltas;

    bool IsEmpty() const noexcept {
        return Modified.empty() && Removed.empty() && Added.empty() && OverrideDeltas.empty();
    }

    std::size_t EstimatedBytes() const noexcept;
    bool ApplyBefore(KiteFoliage::NativeFoliageVolume& volume) const;
    bool ApplyAfter(KiteFoliage::NativeFoliageVolume& volume) const;
};

class FoliageBrushes {
public:
    static std::uint32_t ApplyStroke(KiteFoliage::NativeFoliageVolume& volume,
                                     const FoliageBrushSettings& settings,
                                     float worldX,
                                     float worldY,
                                     float worldZ,
                                     FoliageStrokeDelta* outDelta = nullptr);

    static std::uint32_t ApplyStrokeEx(KiteFoliage::NativeFoliageVolume& volume,
                                       const FoliageBrushSettings& settings,
                                       const FoliageBrushContext* context,
                                       float worldX,
                                       float worldY,
                                       float worldZ,
                                       FoliageStrokeDelta* outDelta = nullptr);

    static std::uint32_t ApplyLassoStroke(KiteFoliage::NativeFoliageVolume& volume,
                                          const FoliageBrushSettings& settings,
                                          const FoliageBrushContext& context,
                                          FoliageStrokeDelta* outDelta = nullptr);

    static bool PickNearestInstance(const KiteFoliage::NativeFoliageVolume& volume,
                                    const float rayOrigin[3],
                                    const float rayDir[3],
                                    float maxDistanceMeters,
                                    const std::string& speciesFilterId,
                                    FoliageSelectedInstance& outSelected);

    static bool MoveSelectedInstance(KiteFoliage::NativeFoliageVolume& volume,
                                     FoliageSelectedInstance& selected,
                                     const float newWorldPos[3],
                                     const float newNormal[3],
                                     bool alignToNormal,
                                     bool isMeshSurface,
                                     FoliageStrokeDelta* outDelta = nullptr);

    static void BuildOverlaySegments(const KiteFoliage::NativeFoliageVolume& volume,
                                     const FoliageBrushOverlayFlags& flags,
                                     float observerX,
                                     float observerZ,
                                     std::vector<FoliageOverlayLineSegment>& outSegments);
};

} // namespace KiteFoliageEditor
