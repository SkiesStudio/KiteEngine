#ifndef AXLE_GPU_INSTANCE_COMMON_HLSLI
#define AXLE_GPU_INSTANCE_COMMON_HLSLI

// Byte-locked mirror of Axle::GPUInstanceData and Axle::GPUGeometryLODRecord (space8).
#define AXLE_GPU_INSTANCE_FLAG_VISIBLE            1u
#define AXLE_GPU_INSTANCE_FLAG_CASTS_SHADOWS      2u
#define AXLE_GPU_INSTANCE_FLAG_HAS_MOTION_HISTORY 4u
#define AXLE_GPU_INSTANCE_FLAG_IS_SKINNED         8u
#define AXLE_GPU_INSTANCE_FLAG_TWO_SIDED          16u
#define AXLE_GPU_INSTANCE_FLAG_HAS_MESHLETS       32u
#define AXLE_GPU_INSTANCE_FLAG_CUTOUT             64u
#define AXLE_GPU_INSTANCE_FLAG_FORCE_LOD0         128u
#define AXLE_GPU_INSTANCE_FLAG_ARENA_RESIDENT     256u

#define AXLE_GPU_PIPELINE_BUCKET_OPAQUE_CULL_NONE  0u
#define AXLE_GPU_PIPELINE_BUCKET_OPAQUE_CULL_BACK  1u
#define AXLE_GPU_PIPELINE_BUCKET_OPAQUE_CULL_FRONT 2u
#define AXLE_GPU_PIPELINE_BUCKET_CUTOUT_CULL_NONE  3u
#define AXLE_GPU_PIPELINE_BUCKET_CUTOUT_CULL_BACK  4u
#define AXLE_GPU_PIPELINE_BUCKET_CUTOUT_CULL_FRONT 5u
#define AXLE_GPU_PIPELINE_BUCKET_WILDCARD          0xFFFFFFFEu
#define AXLE_GPU_PIPELINE_BUCKET_FALLBACK_DIRECT   0xFFFFFFFFu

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
    uint4 ClusterAndReserved;       // x=MeshletCount, y=ClusterDAGRootOffset, z=Reserved0, w=Reserved1
};

struct GPUGeometryLODRecord {
    uint4 LODSlices[4]; // x=BaseIndex, y=IndexCount, z=asuint(BaseVertex), w=asuint(ObjectSpaceError)
};

float4 AxleInstanceTransformPoint(GPUInstanceData inst, float3 localPos) {
    return inst.WorldCol0 * localPos.x +
           inst.WorldCol1 * localPos.y +
           inst.WorldCol2 * localPos.z +
           inst.WorldCol3;
}

float4 AxleInstanceTransformPrevPoint(GPUInstanceData inst, float3 localPos) {
    return inst.PrevWorldCol0 * localPos.x +
           inst.PrevWorldCol1 * localPos.y +
           inst.PrevWorldCol2 * localPos.z +
           inst.PrevWorldCol3;
}

uint4 AxleLoadGeometryLODSlice(ByteAddressBuffer geometryArena, uint lodDescOffset, uint lodIndex) {
    uint clamped = min(lodIndex, 3u);
    return geometryArena.Load4(lodDescOffset + clamped * 16u);
}

#endif // AXLE_GPU_INSTANCE_COMMON_HLSLI
