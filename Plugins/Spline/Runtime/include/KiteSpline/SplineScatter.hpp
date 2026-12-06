#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteSpline/SplineCurve.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace KiteSpline {

enum class SplineScatterMode : std::uint32_t {
    AlongCurve = 0u,
    ClosedAreaFill = 1u
};

struct NativeSplineScatter {
    std::uint64_t TargetSplineEntityUUID = 0u;
    std::uint32_t DistributionMode = static_cast<std::uint32_t>(SplineScatterMode::AlongCurve);
    float Spacing = 4.0f;
    float Density = 0.05f;
    std::uint32_t Seed = 1337u;
    std::uint32_t MaxInstances = 4096u;
    float LateralOffsetMin = 0.0f;
    float LateralOffsetMax = 0.0f;
    float VerticalOffset = 0.0f;
    float PositionJitter = 0.25f;
    float ScaleMin = 0.85f;
    float ScaleMax = 1.15f;
    float YawRandomDeg = 360.0f;
    bool AlignToSpline = true;
    bool SnapToTerrain = false;
    bool Visible = true;
    float CullDistance = 250.0f;
    std::string MeshPath;
    std::string MaterialPath;

    // Transient runtime handles (never serialized)
    bool Running = false;
    bool GeometryDirty = true;
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    std::uint64_t BatchId = 0u;
    std::uint32_t LastInstanceCount = 0u;
    std::array<float, 3> CachedBoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> CachedBoundsMax{0.0f, 0.0f, 0.0f};

    bool Valid() const noexcept;
    bool Read(const std::string& text);
    std::string Write() const;
    void RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count) noexcept;
};

struct BuiltSplineScatterBatch {
    std::vector<Kite::SDK::FoliageInstancePOD> Instances;
    float BoundsMin[3]{0.0f, 0.0f, 0.0f};
    float BoundsMax[3]{0.0f, 0.0f, 0.0f};
};

struct SplineScatterBuilder {
    static bool Build(const NativeSplineScatter& scatter,
                      const SplineArcLengthTable& worldTable,
                      const Kite::SDK::WorldQueryService* worldQuery,
                      std::uint64_t owner,
                      BuiltSplineScatterBatch& outBatch);
};

} // namespace KiteSpline
