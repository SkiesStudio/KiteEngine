#pragma once
#include <Kite/SDK/CoreTypes.hpp>
#include <cstdint>
#include <type_traits>

namespace Kite::SDK {

enum class ProceduralGeometryStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    UnsupportedVersion = 2,
    WrongThread = 3,
    InactiveScope = 4,
    InvalidScene = 5,
    NotFound = 6,
    ResourceLimit = 7
};

struct ProceduralVertexPOD {
    float Position[3];
    float Normal[3];
    float Tangent[4];
    float TexCoord[2];
    float Color[4];
};
static_assert(sizeof(ProceduralVertexPOD) == 64 &&
              std::is_standard_layout_v<ProceduralVertexPOD> &&
              std::is_trivially_copyable_v<ProceduralVertexPOD>,
              "ProceduralVertexPOD must match 64-byte RHIVertex3D layout");

struct ProceduralMeshLODDescPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const ProceduralVertexPOD* Vertices;
    std::uint32_t VertexCount;
    const std::uint32_t* Indices;
    std::uint32_t IndexCount;
    float MaxDistance;
    std::uint32_t Reserved;
};
static_assert(std::is_standard_layout_v<ProceduralMeshLODDescPOD> &&
              std::is_trivially_copyable_v<ProceduralMeshLODDescPOD>);

struct ProceduralMeshProxyDescPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    EntityRef AttachedEntity;
    float Position[3];
    float RotationWxyz[4];
    float Scale[3];
    float LocalBoundsMin[3];
    float LocalBoundsMax[3];
    std::uint8_t UseEntityTransform;
    std::uint8_t Visible;
    std::uint8_t CastsShadows;
    std::uint8_t Reserved;
    const char* MaterialPath;
};
static_assert(std::is_standard_layout_v<ProceduralMeshProxyDescPOD> &&
              std::is_trivially_copyable_v<ProceduralMeshProxyDescPOD>);

enum class ProceduralTextureFormat : std::uint32_t {
    RGBA8_UNORM = 0,
    R8_UNORM = 1,
    R16_UNORM = 2,
    RG16_FLOAT = 3,
    R32_FLOAT = 4
};

struct TextureStagingSlicePOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint64_t SliceHandle;
    void* MappedPtr;
    std::uint64_t ByteSize;
    std::uint32_t RowPitchBytes;
    std::uint32_t BytesPerPixel;
    std::uint32_t Width;
    std::uint32_t Height;
    std::uint32_t Layer;
    std::uint32_t OffsetX;
    std::uint32_t OffsetY;
    std::uint32_t Reserved;
};
static_assert(std::is_standard_layout_v<TextureStagingSlicePOD> &&
              std::is_trivially_copyable_v<TextureStagingSlicePOD>);

struct ProceduralTextureDescPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint32_t Width;
    std::uint32_t Height;
    std::uint32_t ArrayLayers;
    ProceduralTextureFormat Format;
    std::uint8_t IsTextureArray;
    std::uint8_t SRGB;
    std::uint8_t Reserved[2];
    const void* PixelData;
    std::uint64_t ByteSize;
};
static_assert(std::is_standard_layout_v<ProceduralTextureDescPOD> &&
              std::is_trivially_copyable_v<ProceduralTextureDescPOD>);

struct ProceduralScalarOverridePOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* Name;
    std::uint8_t ComponentCount;
    std::uint8_t Reserved[3];
    float Value[4];
};
static_assert(std::is_standard_layout_v<ProceduralScalarOverridePOD> &&
              std::is_trivially_copyable_v<ProceduralScalarOverridePOD>);

struct ProceduralTextureBindingPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SlotName;
    std::uint64_t TextureId;
};
static_assert(std::is_standard_layout_v<ProceduralTextureBindingPOD> &&
              std::is_trivially_copyable_v<ProceduralTextureBindingPOD>);

struct FoliageInstancePOD {
    float TransformRow0[4];
    float TransformRow1[4];
    float TransformRow2[4];
    std::uint32_t Seed;
    std::uint32_t GroundColorTintRGBA8;
    float ScaleBias;
    std::uint32_t DensityAndMaskFlags;
};
static_assert(sizeof(FoliageInstancePOD) == 64 &&
              std::is_standard_layout_v<FoliageInstancePOD> &&
              std::is_trivially_copyable_v<FoliageInstancePOD>,
              "FoliageInstancePOD must be exactly 64 bytes");

enum class FoliageShadowPolicy : std::uint8_t {
    Full = 0,
    NearOnly = 1,
    None = 2
};

inline constexpr std::uint8_t kInstancedBatchFlagDisableNanite = 1u << 0;

struct InstancedBatchDescPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SpeciesId;
    const char* MaterialPath;
    const char* const* MeshPaths;
    const float* LODDistances;
    std::uint32_t LODCount;
    FoliageShadowPolicy ShadowPolicy;
    std::uint8_t Visible;
    std::uint8_t RenderFlags;
    std::uint8_t Reserved[1];
    float BoundsMin[3];
    float BoundsMax[3];
    float CullDistance;
    float ScaleToZeroStart;
    float DitherTransitionWidth;
    const char* ImpostorAlbedoPath;
    const char* ImpostorNormalPath;
    const char* ImpostorDepthPath;
    const ProceduralMeshLODDescPOD* InlineLODs;
    std::uint32_t InlineLODCount;
    const FoliageInstancePOD* Instances;
    std::uint32_t InstanceCount;
};
static_assert(std::is_standard_layout_v<InstancedBatchDescPOD> &&
              std::is_trivially_copyable_v<InstancedBatchDescPOD>);

struct FoliageBendStampPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    float Position[3];
    float Radius;
    float Velocity[3];
    float Strength;
};
static_assert(std::is_standard_layout_v<FoliageBendStampPOD> &&
              std::is_trivially_copyable_v<FoliageBendStampPOD>);

enum class ProceduralVirtualGeometryTileMode : std::uint32_t {
    NaniteVirtualTile = 0,
    PatchLODPreview = 1
};

enum ProceduralVirtualGeometryTileFlags : std::uint32_t {
    ProceduralVGTileFlagVisible = 1u << 0,
    ProceduralVGTileFlagCastsShadows = 1u << 1,
    ProceduralVGTileFlagBorderLocked = 1u << 2,
    ProceduralVGTileFlagStreamingVfsBacked = 1u << 3
};

struct ProceduralVirtualGeometryTileDescPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint64_t TileId;
    std::int32_t TileX;
    std::int32_t TileZ;
    std::uint64_t ContentRevision;
    ProceduralVirtualGeometryTileMode Mode;
    std::uint32_t Flags;
    double WorldOriginD[3];
    float LocalBoundsMin[3];
    float LocalBoundsMax[3];
    std::int32_t QuantizeStepShift;
    std::uint32_t GridWidth;
    std::uint32_t GridDepth;
    const char* MaterialPath;
    const char* CookedVPAGVfsPath;
    const std::uint8_t* CookedVPAGBytes;
    std::uint64_t CookedVPAGByteCount;
    const std::uint8_t* CookedCDAGBytes;
    std::uint64_t CookedCDAGByteCount;
    const ProceduralVertexPOD* InlineVertices;
    std::uint32_t InlineVertexCount;
    const std::uint32_t* InlineIndices;
    std::uint32_t InlineIndexCount;
    const std::uint8_t* LockedVertexMask;
    std::uint32_t LockedVertexMaskCount;
    const ProceduralScalarOverridePOD* ScalarOverrides;
    std::uint32_t ScalarOverrideCount;
    const ProceduralTextureBindingPOD* TextureBindings;
    std::uint32_t TextureBindingCount;
};
static_assert(std::is_standard_layout_v<ProceduralVirtualGeometryTileDescPOD> &&
              std::is_trivially_copyable_v<ProceduralVirtualGeometryTileDescPOD>);

struct ProceduralVirtualSplatPageDescPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::int32_t TileX;
    std::int32_t TileZ;
    std::uint64_t ContentRevision;
    std::uint32_t PageResolution;
    std::uint32_t Flags;
    const std::uint8_t* Splat0RGBA;
    std::uint64_t Splat0ByteCount;
    const std::uint8_t* Splat1RGBA;
    std::uint64_t Splat1ByteCount;
};
static_assert(std::is_standard_layout_v<ProceduralVirtualSplatPageDescPOD> &&
              std::is_trivially_copyable_v<ProceduralVirtualSplatPageDescPOD>);

enum class WaterBodyKindPOD : std::uint32_t {
    Ocean = 0,
    Lake = 1,
    River = 2,
    Volume = 3
};

enum WaterBodyFlagsPOD : std::uint32_t {
    WaterBodyFlagVisible = 1u << 0,
    WaterBodyFlagInfiniteHorizon = 1u << 1,
    WaterBodyFlagEnableFFT = 1u << 2,
    WaterBodyFlagEnableReflections = 1u << 3,
    WaterBodyFlagEnableCaustics = 1u << 4,
    WaterBodyFlagActive = 1u << 5,
    WaterBodyFlagAffectsCameraUnderwater = 1u << 6
};

struct WaterBodyDescPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    WaterBodyKindPOD Kind;
    std::uint32_t Flags;
    std::uint64_t EntityHandle;
    std::uint64_t MeshProxyId;
    std::uint64_t ContentRevision;
    double WorldOriginD[3];
    float BoundsMin[3];
    float BoundsMax[3];
    float SwellAmplitude;
    float SwellWavelength;
    float SwellSteepness;
    float Choppiness;
    float WindCoupling;
    float WindDirectionDeg;
    std::uint32_t WaveOctaves;
    float ClipmapRadiusMeters;
    float ClipmapBaseCellMeters;
    std::uint32_t ClipmapRingCount;
    float DepthMeters;
    float ShorelineWidth;
    float FlowSpeed;
    float FluidDensity;
    float AbsorptionRGB[3];
    float ScatterRGB[3];
    float Turbidity;
    float SubsurfaceStrength;
    float IndexOfRefraction;
    float RefractionDistortion;
    float NormalStrength;
    float Roughness;
    float FoamDepthFadeMeters;
    float FoamCrestThreshold;
    float CausticsIntensity;
    float ShorelineWetnessHeight;
    std::uint32_t Reserved;
    const char* MaterialPath;
};
static_assert(std::is_standard_layout_v<WaterBodyDescPOD> &&
              std::is_trivially_copyable_v<WaterBodyDescPOD>);

struct WaterWakeStampPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    double WorldPositionD[3];
    float RadiusMeters;
    float VelocityXZ[2];
    float Strength;
    float TurbidityDeposit;
    std::uint32_t Flags;
    std::uint32_t Reserved;
};
static_assert(std::is_standard_layout_v<WaterWakeStampPOD> &&
              std::is_trivially_copyable_v<WaterWakeStampPOD>);

enum class TerrainDeformStampKindPOD : std::uint32_t {
    Crater = 0,
    WheelTrack = 1,
    MudSink = 2,
    Flatten = 3
};

enum TerrainDeformStampFlagsPOD : std::uint32_t {
    TerrainDeformFlagAffectsPhysics = 1u << 0,
    TerrainDeformFlagPersistDelta = 1u << 1,
    TerrainDeformFlagFlattenFoliage = 1u << 2,
    TerrainDeformFlagSpawnDebris = 1u << 3
};

enum TerrainClipmapFlagsPOD : std::uint32_t {
    TerrainClipmapFlagVisible = 1u << 0,
    TerrainClipmapFlagCastsShadows = 1u << 1,
    TerrainClipmapFlagEnableRTProxy = 1u << 2,
    TerrainClipmapFlagEnableAsyncDeform = 1u << 3
};

struct TerrainClipmapDescPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    std::uint64_t EntityHandle;
    std::uint64_t ContentRevision;
    std::uint32_t Flags;
    std::uint32_t ClipmapRings;
    std::uint64_t HeightmapAtlasTexId;
    std::uint64_t Splat0AtlasTexId;
    std::uint64_t Splat1AtlasTexId;
    std::uint64_t HoleMaskTexId;
    std::uint64_t AlbedoArrayTexId;
    std::uint64_t NormalArrayTexId;
    std::uint64_t ORMArrayTexId;
    double WorldOriginD[3];
    float BoundsMin[3];
    float BoundsMax[3];
    float SpacingMeters;
    float BaseCellMeters;
    float ClipmapRadiusMeters;
    float ElevationMeters;
    float MinHeightMeters;
    float MaxHeightMeters;
    std::uint32_t TileVertsPerSide;
    std::uint32_t AtlasGridTilesX;
    std::uint32_t AtlasGridTilesZ;
    std::uint32_t AtlasTexWidth;
    std::uint32_t AtlasTexHeight;
    float DeformGridMeters;
    std::uint32_t DeformResolution;
    float CollisionDeformThreshold;
    float RTProxyRadiusMeters;
    std::uint32_t LayerCount;
    std::uint32_t Reserved;
    const char* MaterialPath;
    float LayerTiling[8];
    float POMHeightScale;
    float ReservedParams[3];
};
static_assert(std::is_standard_layout_v<TerrainClipmapDescPOD> &&
              std::is_trivially_copyable_v<TerrainClipmapDescPOD>);

struct TerrainDeformStampPOD {
    std::uint32_t StructSize;
    std::uint32_t Version;
    double WorldPositionD[3];
    double PrevWorldPositionD[3];
    float RadiusMeters;
    float DepthDeltaMeters;
    float RimHeightMeters;
    float ScorchOrMudFactor;
    TerrainDeformStampKindPOD Kind;
    std::uint32_t Flags;
};
static_assert(std::is_standard_layout_v<TerrainDeformStampPOD> &&
              std::is_trivially_copyable_v<TerrainDeformStampPOD>);

struct ProceduralGeometryService {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SdkFingerprint;
    void* User;
    ProceduralGeometryStatus (*CreateMeshProxy)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        const ProceduralMeshProxyDescPOD* desc, std::uint64_t* outProxyId);
    ProceduralGeometryStatus (*UpdateMeshProxy)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t proxyId, const ProceduralMeshLODDescPOD* lod0);
    ProceduralGeometryStatus (*UpsertMeshProxyLOD)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t proxyId, std::uint32_t lodIndex, const ProceduralMeshLODDescPOD* lod);
    ProceduralGeometryStatus (*SetProxyLODChain)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t proxyId, const ProceduralMeshLODDescPOD* lods, std::uint32_t lodCount);
    ProceduralGeometryStatus (*DestroyMeshProxy)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t proxyId);
    ProceduralGeometryStatus (*UpsertProceduralTexture)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t textureId, const ProceduralTextureDescPOD* desc, std::uint64_t* outTextureId);
    ProceduralGeometryStatus (*CreateTextureArrayFromAssets)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t textureId, const char* const* assetPaths, std::uint32_t layerCount,
        bool srgb, std::uint64_t* outTextureId);
    ProceduralGeometryStatus (*UpdateTextureRegion)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t textureId, std::uint32_t layer, std::uint32_t x, std::uint32_t y,
        std::uint32_t width, std::uint32_t height, const void* pixelData, std::uint64_t byteSize);
    ProceduralGeometryStatus (*DestroyProceduralTexture)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t textureId);
    ProceduralGeometryStatus (*SetProxyMaterialAndOverrides)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t proxyId, const char* materialPath,
        const ProceduralScalarOverridePOD* scalars, std::uint32_t scalarCount,
        const ProceduralTextureBindingPOD* textures, std::uint32_t textureCount);
    ProceduralGeometryStatus (*SetProxyTransformAndBounds)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t proxyId, const float* pos3, const float* rotWxyz4, const float* scale3,
        const float* boundsMin3, const float* boundsMax3, bool useEntityTransform);
    ProceduralGeometryStatus (*SetProxyVisibility)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t proxyId, bool visible, bool castsShadows);
    ProceduralGeometryStatus (*UpsertInstancedBatch)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t batchId, const InstancedBatchDescPOD* desc, std::uint64_t* outBatchId);
    ProceduralGeometryStatus (*UpdateInstancedMask)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t batchId, const std::uint64_t* bitmaskWords, std::uint32_t wordCount);
    ProceduralGeometryStatus (*DestroyInstancedBatch)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t batchId);
    ProceduralGeometryStatus (*SetFoliageInteractionStamps)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        const FoliageBendStampPOD* stamps, std::uint32_t stampCount);
    ProceduralGeometryStatus (*RegisterVirtualGeometryTile)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        const ProceduralVirtualGeometryTileDescPOD* desc);
    ProceduralGeometryStatus (*UpdateVirtualSplatPage)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        const ProceduralVirtualSplatPageDescPOD* desc);
    ProceduralGeometryStatus (*UnregisterVirtualGeometryTile)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t tileId);
    ProceduralGeometryStatus (*UpsertWaterBody)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t waterId, const WaterBodyDescPOD* desc, std::uint64_t* outWaterId);
    ProceduralGeometryStatus (*DestroyWaterBody)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t waterId);
    ProceduralGeometryStatus (*SetWaterWakeStamps)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        const WaterWakeStampPOD* stamps, std::uint32_t stampCount);
    ProceduralGeometryStatus (*SetTerrainClipmap)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t clipmapId, const TerrainClipmapDescPOD* desc, std::uint64_t* outClipmapId);
    ProceduralGeometryStatus (*DestroyTerrainClipmap)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t clipmapId);
    ProceduralGeometryStatus (*PushTerrainDeformStamps)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        const TerrainDeformStampPOD* stamps, std::uint32_t stampCount);
    ProceduralGeometryStatus (*AcquireTextureStagingSlice)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t textureId, std::uint32_t layer, std::uint32_t x, std::uint32_t y,
        std::uint32_t width, std::uint32_t height, TextureStagingSlicePOD* outSlice);
    ProceduralGeometryStatus (*CommitTextureStagingSlice)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t sliceHandle);
    ProceduralGeometryStatus (*DiscardTextureStagingSlice)(void* user, std::uint64_t owner, std::uint64_t sceneId,
        std::uint64_t sliceHandle);
};
static_assert(std::is_standard_layout_v<ProceduralGeometryService> &&
              std::is_trivially_copyable_v<ProceduralGeometryService>);

} // namespace Kite::SDK
