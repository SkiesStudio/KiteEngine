#pragma once
#include <Kite/Export.hpp>
#include <cstdint>
#include <array>
#include <functional>
#include <memory>
#include <ostream>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace Kite {
class Entity;
class SceneData;
enum class ExtensionPhase { Frame, FixedControls, PostPhysics, Animation, Late };
struct ExtensionDebugLine {
    std::shared_ptr<void> CodeLease;
    std::array<float, 3> From, To;
    std::array<float, 4> Color;
    std::string Channel;
    bool DepthTest = true;
};

struct ExtensionProceduralVertex {
    float Position[3];
    float Normal[3];
    float Tangent[4];
    float TexCoord[2];
    float Color[4];
};
static_assert(sizeof(ExtensionProceduralVertex) == 64 &&
              std::is_standard_layout_v<ExtensionProceduralVertex> &&
              std::is_trivially_copyable_v<ExtensionProceduralVertex>,
              "ExtensionProceduralVertex must match 64-byte RHIVertex3D layout");

struct ExtensionProceduralLODLevel {
    std::shared_ptr<const std::vector<ExtensionProceduralVertex>> Vertices;
    std::shared_ptr<const std::vector<std::uint32_t>> Indices;
    float MaxDistance = 0.0f;
};

enum class ExtensionProceduralTextureFormat : std::uint8_t {
    RGBA8_UNORM = 0,
    R8_UNORM = 1,
    R16_UNORM = 2,
    RG16_FLOAT = 3,
    R32_FLOAT = 4
};

struct ExtensionProceduralTexture {
    std::uint64_t OwnerId = 0;
    std::uint64_t TextureId = 0;
    std::uint64_t ContentRevision = 0;
    std::shared_ptr<void> CodeLease;
    std::uint32_t Width = 0;
    std::uint32_t Height = 0;
    std::uint32_t ArrayLayers = 1;
    bool IsTextureArray = false;
    bool FromAssets = false;
    ExtensionProceduralTextureFormat Format = ExtensionProceduralTextureFormat::RGBA8_UNORM;
    bool SRGB = false;
    std::shared_ptr<const std::vector<std::uint8_t>> Pixels;
    std::vector<std::string> AssetPaths;
};

struct ExtensionProceduralScalarOverride {
    std::string Name;
    std::uint8_t ComponentCount = 1;
    std::array<float, 4> Value{};
};

struct ExtensionProceduralTextureBinding {
    std::string SlotName;
    std::uint64_t OwnerId = 0;
    std::uint64_t TextureId = 0;
};

struct ExtensionProceduralMesh {
    std::uint64_t OwnerId = 0;
    std::uint64_t ProxyId = 0;
    std::uint64_t ContentRevision = 0;
    std::shared_ptr<void> CodeLease;
    std::uint64_t EntityHandle = 0;
    std::array<float, 3> Position{0.0f, 0.0f, 0.0f};
    std::array<float, 4> RotationWxyz{1.0f, 0.0f, 0.0f, 0.0f};
    std::array<float, 3> Scale{1.0f, 1.0f, 1.0f};
    std::array<float, 3> LocalBoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> LocalBoundsMax{0.0f, 0.0f, 0.0f};
    bool UseEntityTransform = false;
    bool Visible = true;
    bool CastsShadows = true;
    std::string MaterialPath;
    std::vector<ExtensionProceduralScalarOverride> ScalarOverrides;
    std::vector<ExtensionProceduralTextureBinding> TextureBindings;
    std::array<ExtensionProceduralLODLevel, 4> LODs;
    std::uint32_t LODCount = 0;
};

struct ExtensionFoliageInstancePOD {
    float TransformRow0[4]{1.0f, 0.0f, 0.0f, 0.0f};
    float TransformRow1[4]{0.0f, 1.0f, 0.0f, 0.0f};
    float TransformRow2[4]{0.0f, 0.0f, 1.0f, 0.0f};
    std::uint32_t Seed = 0;
    std::uint32_t GroundColorTintRGBA8 = 0xFFFFFFFFu;
    float ScaleBias = 1.0f;
    std::uint32_t DensityAndMaskFlags = 0x1u; // bit 0: visible
};
static_assert(sizeof(ExtensionFoliageInstancePOD) == 64 &&
              std::is_standard_layout_v<ExtensionFoliageInstancePOD> &&
              std::is_trivially_copyable_v<ExtensionFoliageInstancePOD>,
              "ExtensionFoliageInstancePOD must be exactly 64 bytes");

enum class ExtensionFoliageShadowPolicy : std::uint8_t {
    Full = 0,
    NearOnly = 1,
    None = 2
};

struct ExtensionInstancedBatch {
    std::uint64_t OwnerId = 0;
    std::uint64_t BatchId = 0;
    std::uint64_t ContentRevision = 0;
    std::shared_ptr<void> CodeLease;
    std::array<float, 3> BoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> BoundsMax{0.0f, 0.0f, 0.0f};
    ExtensionFoliageShadowPolicy ShadowPolicy = ExtensionFoliageShadowPolicy::Full;
    bool Visible = true;
    bool EnableNanite = true;
    float CullDistance = 250.0f;
    float ScaleToZeroStart = 200.0f;
    float DitherTransitionWidth = 8.0f;
    std::string SpeciesId;
    std::string MaterialPath;
    std::array<std::string, 4> MeshPaths{};
    std::array<float, 4> LODDistances{25.0f, 75.0f, 150.0f, 250.0f};
    std::uint32_t LODCount = 1;
    std::string ImpostorAlbedoPath;
    std::string ImpostorNormalPath;
    std::string ImpostorDepthPath;
    std::array<ExtensionProceduralLODLevel, 4> InlineLODs;
    std::uint32_t InlineLODCount = 0;
    std::shared_ptr<const std::vector<ExtensionFoliageInstancePOD>> Instances;
    std::vector<std::uint64_t> VisibilityBitmask;
};

struct ExtensionFoliageBendStamp {
    std::uint64_t OwnerId = 0;
    std::uint64_t StampId = 0;
    std::shared_ptr<void> CodeLease;
    std::array<float, 3> Position{0.0f, 0.0f, 0.0f};
    float Radius = 1.0f;
    std::array<float, 3> Velocity{0.0f, 0.0f, 0.0f};
    float Strength = 1.0f;
};

enum class ExtensionVirtualGeometryTileMode : std::uint8_t {
    NaniteVirtualTile = 0,
    PatchLODPreview = 1
};

struct ExtensionVirtualGeometryTile {
    std::uint64_t OwnerId = 0;
    std::uint64_t TileId = 0;
    std::int32_t TileX = 0;
    std::int32_t TileZ = 0;
    std::uint64_t ContentRevision = 1;
    std::shared_ptr<void> CodeLease;
    ExtensionVirtualGeometryTileMode Mode = ExtensionVirtualGeometryTileMode::NaniteVirtualTile;
    std::uint32_t Flags = 0u; // bits mirror ProceduralVirtualGeometryTileFlags
    std::array<double, 3> WorldOriginD{0.0, 0.0, 0.0};
    std::array<float, 3> LocalBoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> LocalBoundsMax{0.0f, 0.0f, 0.0f};
    std::int32_t QuantizeStepShift = -13;
    std::uint32_t GridWidth = 0;
    std::uint32_t GridDepth = 0;
    std::string MaterialPath;
    std::string CookedVPAGVfsPath;
    std::shared_ptr<const std::vector<std::uint8_t>> CookedVPAGBytes;
    std::shared_ptr<const std::vector<std::uint8_t>> CookedCDAGBytes;
    std::shared_ptr<const std::vector<ExtensionProceduralVertex>> InlineVertices;
    std::shared_ptr<const std::vector<std::uint32_t>> InlineIndices;
    std::shared_ptr<const std::vector<std::uint8_t>> LockedVertexMask;
    std::vector<ExtensionProceduralScalarOverride> ScalarOverrides;
    std::vector<ExtensionProceduralTextureBinding> TextureBindings;
};

struct ExtensionVirtualSplatPage {
    std::uint64_t OwnerId = 0;
    std::int32_t TileX = 0;
    std::int32_t TileZ = 0;
    std::uint64_t ContentRevision = 1;
    std::uint32_t PageResolution = 0;
    std::uint32_t Flags = 0;
    std::shared_ptr<void> CodeLease;
    std::shared_ptr<const std::vector<std::uint8_t>> Splat0RGBA;
    std::shared_ptr<const std::vector<std::uint8_t>> Splat1RGBA;
};

// Host-owned implementations isolate optional systems from the data/simulation
// layers. Extension objects retain any executable code required by their data.
class SceneExtension {
public:
    virtual ~SceneExtension() = default;
    virtual void Clear() {}
    virtual void Destroy(Entity) = 0;
    virtual bool CanCopy(Entity) const = 0;
    virtual bool Copy(Entity destination, const SceneExtension& source, Entity sourceEntity,
                      const std::unordered_map<std::uint64_t, std::uint64_t>& remap) = 0;
    virtual bool Serialize(Entity, std::ostream&) const = 0;
    virtual bool Deserialize(Entity, const std::string&, const std::vector<std::string>&) = 0;
    virtual bool Ready(std::vector<std::string>& errors) const = 0;
    virtual void Start() {}
    virtual void Stop() {}
    virtual void Update(ExtensionPhase, float) {}
    virtual void ExtractDebug(std::vector<ExtensionDebugLine>&) const {}
    virtual void ExtractProceduralMeshes(std::vector<ExtensionProceduralMesh>&) const {}
    virtual void ExtractProceduralTextures(std::vector<ExtensionProceduralTexture>&) const {}
    virtual void ExtractInstancedBatches(std::vector<ExtensionInstancedBatch>&) const {}
    virtual void ExtractFoliageBendStamps(std::vector<ExtensionFoliageBendStamp>&) const {}
    virtual void ExtractVirtualGeometryTiles(std::vector<ExtensionVirtualGeometryTile>&) const {}
    virtual void ExtractVirtualSplatPages(std::vector<ExtensionVirtualSplatPage>&) const {}
    virtual void BeginTransaction() {}
    virtual bool EndTransaction(bool) { return true; }
};

class SceneExtensionRegistry {
public:
    using Factory = std::function<std::shared_ptr<SceneExtension>(SceneData&)>;
    KITE_API static bool Register(const std::string& key, Factory factory);
    KITE_API static void Unregister(const std::string& key);
};
}
