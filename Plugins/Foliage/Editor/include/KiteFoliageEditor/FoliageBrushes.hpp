#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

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
    SinglePlace = 5
};

struct FoliageBrushSettings {
    FoliageBrushMode Mode = FoliageBrushMode::Paint;
    float RadiusMeters = 8.0f;
    float Density = 0.5f;
    float ScaleMultiplier = 1.0f;
    std::uint32_t Seed = 1337u;
    std::string SpeciesFilterId;
    float MinSpacingMeters = 1.5f;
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

class FoliageStrokeDelta {
public:
    static constexpr std::size_t kMaxStrokeBytes = 64u * 1024u;

    std::vector<FoliageBrushModifiedRecord> Modified;
    std::vector<FoliageBrushInstanceRecord> Removed;
    std::vector<FoliageBrushInstanceRecord> Added;

    bool IsEmpty() const noexcept {
        return Modified.empty() && Removed.empty() && Added.empty();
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

    static void BuildOverlaySegments(const KiteFoliage::NativeFoliageVolume& volume,
                                       const FoliageBrushOverlayFlags& flags,
                                       float observerX,
                                       float observerZ,
                                       std::vector<FoliageOverlayLineSegment>& outSegments);
};

} // namespace KiteFoliageEditor
