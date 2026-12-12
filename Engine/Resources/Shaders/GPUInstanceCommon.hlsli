#ifndef KITE_GPU_INSTANCE_COMMON_HLSLI
#define KITE_GPU_INSTANCE_COMMON_HLSLI

// Byte-locked mirror of Kite::GPUInstanceData and Kite::GPUGeometryLODRecord (space8).
#define KITE_GPU_INSTANCE_FLAG_VISIBLE            1u
#define KITE_GPU_INSTANCE_FLAG_CASTS_SHADOWS      2u
#define KITE_GPU_INSTANCE_FLAG_HAS_MOTION_HISTORY 4u
#define KITE_GPU_INSTANCE_FLAG_IS_SKINNED         8u
#define KITE_GPU_INSTANCE_FLAG_TWO_SIDED          16u
#define KITE_GPU_INSTANCE_FLAG_HAS_MESHLETS       32u
#define KITE_GPU_INSTANCE_FLAG_CUTOUT             64u
#define KITE_GPU_INSTANCE_FLAG_FORCE_LOD0         128u
#define KITE_GPU_INSTANCE_FLAG_ARENA_RESIDENT     256u
#define KITE_GPU_INSTANCE_FLAG_HAS_CLUSTER_DAG    512u
#define KITE_GPU_INSTANCE_FLAG_HAS_WPO            1024u
#define KITE_GPU_INSTANCE_FLAG_SHADOW_NEAR_ONLY   2048u
#define KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE       4096u
#define KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA          8192u
#define KITE_GPU_INSTANCE_FLAG_HAS_VPAG_STREAMING      16384u
#define KITE_GPU_INSTANCE_FLAG_HAS_DISPLACEMENT        32768u
#define KITE_GPU_INSTANCE_FLAG_HAS_LIGHT_CHANNEL_MASK  65536u

#define KITE_GPU_PIPELINE_BUCKET_OPAQUE_CULL_NONE  0u
#define KITE_GPU_PIPELINE_BUCKET_OPAQUE_CULL_BACK  1u
#define KITE_GPU_PIPELINE_BUCKET_OPAQUE_CULL_FRONT 2u
#define KITE_GPU_PIPELINE_BUCKET_CUTOUT_CULL_NONE  3u
#define KITE_GPU_PIPELINE_BUCKET_CUTOUT_CULL_BACK  4u
#define KITE_GPU_PIPELINE_BUCKET_CUTOUT_CULL_FRONT 5u
#define KITE_GPU_PIPELINE_BUCKET_WPO_BASE          6u
#define KITE_GPU_PIPELINE_BUCKET_WILDCARD          0xFFFFFFFEu
#define KITE_GPU_PIPELINE_BUCKET_FALLBACK_DIRECT   0xFFFFFFFFu

#define GPU_CULL_IS_HLOD_PROXY 1u
#define GPU_CULL_DISABLE_HIZ 2u
#define GPU_CULL_DISABLE_SHADOW_DISTANCE 4u

struct GPUInstanceCullMeta {
    float MaxDrawDistance;    // 0
    float MinScreenSizePx;    // 4
    float FadeStartDistance;  // 8
    uint CullFlags;           // 12
};

struct GPUInstanceData {
    float4 WorldCol0;
    float4 WorldCol1;
    float4 WorldCol2;
    float4 WorldCol3;

    float4 PrevWorldCol0;
    float4 PrevWorldCol1;
    float4 PrevWorldCol2;
    float4 PrevWorldCol3;

    float4 WorldBoundsSphere;
    float4 LocalBoundsMinAndScale;
    float4 LocalBoundsMaxAndPad;

    uint4 IdentityAndGeneration;    // x=EntityID, y=UUIDLo, z=UUIDHi, w=InstanceGeneration
    uint4 ArenaOffsets;             // x=VertexByteOffset, y=IndexByteOffset, z=MeshletByteOffset, w=GeometryLODDescOffset
    uint4 MaterialAndFlags;         // x=MaterialIndex, y=PackedLODSurfaceCull, z=VisibilityFlags, w=PipelineBucketKey
    uint4 PrimaryGeometryAndMatGen; // x=LOD0BaseIndex, y=LOD0IndexCount, z=asuint(LOD0BaseVertex), w=MaterialGeneration
    uint4 ClusterAndReserved;       // x=MeshletCount, y=ClusterDAGRootOffset, z=ClusterDAGByteSize, w=DecalReceiverMask
};

#define KITE_GPU_MESHLET_FLAG_CONE_CULLABLE 1u

struct GPUGeometryLODRecord {
    uint4 LODSlices[4]; // x=BaseIndex, y=IndexCount, z=asuint(BaseVertex), w=asuint(ObjectSpaceError)
};

struct GPUMeshletDescriptor {
    float4 BoundingSphere;    // xyz = local center, w = local radius
    float4 ConeApexAndCutoff; // xyz = local cone apex, w = cutoff
    float4 ConeAxisAndFlags;  // xyz = local cone axis, w = asfloat(flags)
    uint4 IndexRangeAndMeta;  // x = ExpandedBaseIndex, y = IndexCount, z = asuint(BaseVertex), w = MaterialSlot
};

#define KITE_GPU_FOLIAGE_META_FLAG_ACTIVE           1u
#define KITE_GPU_FOLIAGE_META_FLAG_SHADOW_NEAR_ONLY 2u

struct GPUFoliageInstanceMeta {
    float ScaleToZeroStart;
    float CullDistance;
    float DitherTransitionWidth;
    float PerInstanceRandom;
    uint  GroundColorTintRGBA8;
    uint  Seed;
    uint  FoliageFlags;
    float NaniteMaxDistance;
};

float4 KiteUnpackRGBA8(uint packed) {
    return float4(
        float((packed >> 0u) & 0xFFu) / 255.0f,
        float((packed >> 8u) & 0xFFu) / 255.0f,
        float((packed >> 16u) & 0xFFu) / 255.0f,
        float((packed >> 24u) & 0xFFu) / 255.0f);
}

float4 KiteInstanceTransformPoint(GPUInstanceData inst, float3 localPos) {
    return inst.WorldCol0 * localPos.x +
           inst.WorldCol1 * localPos.y +
           inst.WorldCol2 * localPos.z +
           inst.WorldCol3;
}

float4 KiteInstanceTransformPrevPoint(GPUInstanceData inst, float3 localPos) {
    return inst.PrevWorldCol0 * localPos.x +
           inst.PrevWorldCol1 * localPos.y +
           inst.PrevWorldCol2 * localPos.z +
           inst.PrevWorldCol3;
}

float3 KiteLWCToTileLocalPos(float3 translatedWorldPos, float4 viewOriginFrac) {
    return translatedWorldPos + viewOriginFrac.xyz;
}

float3 KiteLWCToWorldPosApprox(float3 translatedWorldPos, float4 viewOriginTile, float4 viewOriginFrac) {
    return (viewOriginTile.xyz * viewOriginTile.w + viewOriginFrac.xyz) + translatedWorldPos;
}

uint4 KiteLoadGeometryLODSlice(ByteAddressBuffer geometryArena, uint lodDescOffset, uint lodIndex) {
    uint clamped = min(lodIndex, 3u);
    return geometryArena.Load4(lodDescOffset + clamped * 16u);
}

GPUMeshletDescriptor KiteLoadMeshletDescriptor(ByteAddressBuffer geometryArena, uint meshletBaseOffset, uint meshletIndex) {
    uint baseByte = meshletBaseOffset + meshletIndex * 64u;
    GPUMeshletDescriptor d;
    d.BoundingSphere    = asfloat(geometryArena.Load4(baseByte + 0u));
    d.ConeApexAndCutoff = asfloat(geometryArena.Load4(baseByte + 16u));
    d.ConeAxisAndFlags  = asfloat(geometryArena.Load4(baseByte + 32u));
    d.IndexRangeAndMeta = geometryArena.Load4(baseByte + 48u);
    return d;
}

#endif // KITE_GPU_INSTANCE_COMMON_HLSLI
