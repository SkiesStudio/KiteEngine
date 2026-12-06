#pragma once
#include <Kite/Export.hpp>

#include <Kite/Types.hpp>
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace Kite {

enum class FoliageSpeciesShadowPolicy : uint8_t {
    Full = 0,
    NearOnly = 1,
    None = 2
};

struct FoliageSpeciesAsset {
    std::string SpeciesId = "OakTree";
    std::string Name = "NewFoliageSpecies";
    std::array<std::string, 4> MeshPaths{};
    std::array<float, 4> LODDistances{ 25.0f, 75.0f, 150.0f, 250.0f };
    uint32_t LODCount = 1u;

    std::string MaterialPath;
    std::string ImpostorAlbedoPath;
    std::string ImpostorNormalPath;
    std::string ImpostorDepthPath;

    FoliageSpeciesShadowPolicy ShadowPolicy = FoliageSpeciesShadowPolicy::Full;
    float MinSpacingMeters = 2.5f;
    float DensityPerSqM = 0.05f;
    float MinHeight = -1000.0f;
    float MaxHeight = 10000.0f;
    float MinSlopeDeg = 0.0f;
    float MaxSlopeDeg = 45.0f;
    std::array<float, 8> SplatLayerWeights{ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
    float FlowmapWeight = 0.0f;
    float AlignToNormalBlend = 0.15f;
    float MinScale = 0.85f;
    float MaxScale = 1.25f;
    float CullDistance = 250.0f;
    float ScaleToZeroStart = 200.0f;
    float DitherTransitionWidth = 8.0f;

    std::string ParentSpeciesId;
    float ClusterRadiusMin = 1.0f;
    float ClusterRadiusMax = 5.0f;
    uint32_t ClusterCountMin = 2u;
    uint32_t ClusterCountMax = 6u;
    float NoiseClumpingScale = 0.0f;
    float NoiseClumpingStrength = 0.0f;
    float CanopyRadiusMeters = 0.0f;
    float ShadeTolerance = 1.0f;
    bool IsProceduralOnly = false;
    float ProceduralRingRadius = 60.0f;

    bool EnableTrunkCollider = false;
    float TrunkColliderRadius = 0.35f;
    float TrunkColliderHeight = 4.0f;
    bool EnableNavObstacle = false;
    bool Destructible = false;
    std::string DynamicFellingPrefabPath;

    bool SubsurfaceBacklight = true;
    float TerrainRootBlend = 0.5f;
    bool EnableNanite = true;
    bool NanitePreserveArea = true;
    float NanitePreserveAreaScale = 1.0f;

    KITE_API uint64_t ComputeSpecHash() const;
    KITE_API static bool Load(const std::filesystem::path& filepath, FoliageSpeciesAsset& outAsset);
    KITE_API static bool Save(const std::filesystem::path& filepath, const FoliageSpeciesAsset& asset);
    KITE_API static std::string Serialize(const FoliageSpeciesAsset& asset);
    KITE_API static bool Deserialize(std::string_view source, FoliageSpeciesAsset& outAsset);
};

} // namespace Kite
