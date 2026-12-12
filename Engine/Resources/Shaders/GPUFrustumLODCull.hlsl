#include "GPUInstancePreCull.hlsli"

struct GPUCullViewDesc {
    float4 ViewProjCol0;
    float4 ViewProjCol1;
    float4 ViewProjCol2;
    float4 ViewProjCol3;

    float4 ViewCol0; // Camera: View Col0 | Shadow: xyz=LightPosition, w=NearPlane
    float4 ViewCol1; // Camera: View Col1 | Shadow: x=ProjScaleY, y=TexelWorldSize, z=CascadeIndex, w=ProjectionKind (0=Ortho, 1=Persp)
    float4 ViewCol2; // Camera: View Col2
    float4 ViewCol3; // Camera: View Col3

    float4 LODParams0;     // Camera: (ProjY, NearClip, ViewportHeight, ResScale*BiasFactor) | Shadow: (MaxTexelError, CutoutErrorScale, CutoutCoverageBoost, FarCascadeCoverageScale)
    float4 LODParams1;     // Camera: (MaxProjectedPixelError, IsPerspective, EnableLOD, 0) | Shadow: (CutoutMaxLOD, EnableLOD, 0, 0)
    float4 LODThresholds;  // Camera: CoverageThresholds[0..3] | Shadow: TexelDiameterThresholds[0..3]

    uint4  RangeParams;    // x=CandidateBaseOffset, y=CandidateCount, z=ArgBaseOffset, w=ArgCapacity
    uint4  OutputParams;   // x=LookupBaseOffset, y=CountSlotIndex, z=TotalVisibleSlotIndex, w=PipelineBucketFilter
    uint4  PolicyFlags;    // x=RequiredInstanceFlags, y=ExcludedInstanceFlags, z=ModeFlags, w=DecisionBaseOffset
    uint4  Reserved0;
    float4 CullPolicy; // viewport width, inherited threshold, distance scale, size scale
};

struct DrawIndexedCommand {
    uint indexNum;
    uint instanceNum;
    uint baseIndex;
    int  baseVertex;
    uint baseInstance;
};

#define KITE_CULL_MODE_SHADOW_VIEW             1u
#define KITE_CULL_MODE_ENABLE_FRUSTUM          2u
#define KITE_CULL_MODE_ENABLE_GPU_LOD          4u
#define KITE_CULL_MODE_USE_INSTANCE_LOD        8u
#define KITE_CULL_MODE_ZERO_UNUSED_FIXED_COUNT 16u
#define KITE_CULL_MODE_ORTHO_ALLOW_BEHIND_NEAR 32u

#if defined(__spirv__)
struct CullPushConstants_t {
    uint ViewCount;
    uint MaxBlocksPerView;
    uint ScratchBlocksStride;
    uint MaxEmitBlocks;
    uint MetaMask;
    uint Pad1;
    uint Pad2;
    uint Pad3;
};
[[vk::push_constant]] CullPushConstants_t CullPushConstants;
#define u_MetaMask            (CullPushConstants.MetaMask)
#define u_ViewCount           (CullPushConstants.ViewCount)
#define u_MaxBlocksPerView    (CullPushConstants.MaxBlocksPerView)
#define u_ScratchBlocksStride (CullPushConstants.ScratchBlocksStride)
#define u_MaxEmitBlocks       (CullPushConstants.MaxEmitBlocks)
#else
cbuffer CullPushConstants : register(b0, space0) {
    uint u_ViewCount;
    uint u_MaxBlocksPerView;
    uint u_ScratchBlocksStride;
    uint u_MaxEmitBlocks;
    uint u_MetaMask;
    uint u_Pad1;
    uint u_Pad2;
    uint u_Pad3;
};
#endif

StructuredBuffer<GPUCullViewDesc>      g_Views          : register(t5, space2);
RWStructuredBuffer<DrawIndexedCommand> g_IndirectArgs   : register(u0, space2);
RWStructuredBuffer<uint>               g_IndirectCounts : register(u1, space2);
RWStructuredBuffer<uint>               g_InstanceLookup : register(u2, space2);
RWStructuredBuffer<uint>               g_Decisions      : register(u3, space2);
RWStructuredBuffer<uint>               g_BlockSums      : register(u4, space2);

StructuredBuffer<GPUInstanceData>       g_Instances      : register(t0, space8);
ByteAddressBuffer                       g_GeometryArena  : register(t1, space8);
StructuredBuffer<GPUFoliageInstanceMeta> g_FoliageMeta   : register(t2, space8);

StructuredBuffer<GPUInstanceCullMeta> g_CullMeta : register(t3, space8);

groupshared uint gs_Scan[256];

bool KiteFrustumIntersectsBounds(GPUCullViewDesc view, GPUInstanceData inst, uint modeFlags) {
    float3 bMin = inst.LocalBoundsMinAndScale.xyz;
    float3 bMax = inst.LocalBoundsMaxAndPad.xyz;
    if (bMin.x > bMax.x || bMin.y > bMax.y || bMin.z > bMax.z) {
        return true; // Conservative fallback matching LocalShadowMap.cpp
    }
    float maxWPO = max(inst.LocalBoundsMaxAndPad.w, 0.0f);
    if (maxWPO > 0.0f) {
        float minAxisScale = max(min(length(inst.WorldCol0.xyz), min(length(inst.WorldCol1.xyz), length(inst.WorldCol2.xyz))), 1e-4f);
        float localWPO = maxWPO / minAxisScale;
        bMin -= float3(localWPO, localWPO, localWPO);
        bMax += float3(localWPO, localWPO, localWPO);
    }

    float4 clips[8];
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        float3 localPos = float3(
            (i & 1u) != 0u ? bMax.x : bMin.x,
            (i & 2u) != 0u ? bMax.y : bMin.y,
            (i & 4u) != 0u ? bMax.z : bMin.z);
        float4 worldPos = KiteInstanceTransformPoint(inst, localPos);
        clips[i] = view.ViewProjCol0 * worldPos.x +
                   view.ViewProjCol1 * worldPos.y +
                   view.ViewProjCol2 * worldPos.z +
                   view.ViewProjCol3 * worldPos.w;
    }

    bool allowBehindNear = (modeFlags & KITE_CULL_MODE_ORTHO_ALLOW_BEHIND_NEAR) != 0u;

    [unroll]
    for (int plane = 0; plane < 6; ++plane) {
        if (plane == 4 && allowBehindNear) continue;
        bool outside = true;
        [unroll]
        for (int c = 0; c < 8; ++c) {
            float4 p = clips[c];
            float v = (plane == 0) ? (p.x + p.w) :
                      (plane == 1) ? (p.w - p.x) :
                      (plane == 2) ? (p.y + p.w) :
                      (plane == 3) ? (p.w - p.y) :
                      (plane == 4) ? p.z : (p.w - p.z);
            if (v >= 0.0f) {
                outside = false;
                break;
            }
        }
        if (outside) return false;
    }
    return true;
}

float KiteComputeLODWorldError(GPUInstanceData inst, uint4 lodSlice) {
    float packedErr = asfloat(lodSlice.w);
    if (packedErr > 0.0f) {
        return packedErr * max(inst.LocalBoundsMinAndScale.w, 1e-6f);
    }
    if (packedErr < 0.0f) {
        return (-packedErr) * max(inst.WorldBoundsSphere.w, 0.0f);
    }
    return 0.0f;
}

uint KiteSelectDiscreteLODCamera(GPUCullViewDesc view, GPUInstanceData inst, uint lodCount, uint modeFlags) {
    if (lodCount <= 1u || (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_FORCE_LOD0) != 0u) {
        return 0u;
    }
    if ((modeFlags & KITE_CULL_MODE_USE_INSTANCE_LOD) != 0u) {
        uint preselected = (inst.MaterialAndFlags.y >> 8u) & 0xFFu;
        return min(preselected, lodCount - 1u);
    }
    if ((modeFlags & KITE_CULL_MODE_ENABLE_GPU_LOD) == 0u || view.LODParams1.z < 0.5f) {
        return 0u;
    }

    float safeRadius = max(inst.WorldBoundsSphere.w, 0.0f);
    float3 worldCenter = inst.WorldBoundsSphere.xyz;
    float3 viewPos = (view.ViewCol0 * worldCenter.x +
                      view.ViewCol1 * worldCenter.y +
                      view.ViewCol2 * worldCenter.z +
                      view.ViewCol3).xyz;
    float depth = -viewPos.z;
    float eyeDist = length(viewPos);
    float projY = view.LODParams0.x;
    float safeNear = max(view.LODParams0.y, 0.01f);
    float viewportHeight = max(view.LODParams0.z, 1.0f);
    float coverageScale = max(view.LODParams0.w, 0.0f);

    if ((depth - safeRadius) <= safeNear || eyeDist <= (safeRadius + safeNear) || projY <= 1e-6f) {
        return 0u;
    }

    float screenHeightFraction = 1.0f;
    if (view.LODParams1.y > 0.5f) {
        float denomSq = max(eyeDist * eyeDist - safeRadius * safeRadius, 1e-6f);
        screenHeightFraction = (safeRadius * projY) / sqrt(denomSq);
    } else {
        screenHeightFraction = safeRadius * projY;
    }
    screenHeightFraction = clamp(screenHeightFraction, 0.0f, 4.0f);
    float effectiveCoverage = max(0.0f, screenHeightFraction * coverageScale);

    uint maxLOD = min(lodCount, 4u) - 1u;
    float thresh[4] = { view.LODThresholds.x, view.LODThresholds.y, view.LODThresholds.z, view.LODThresholds.w };

    uint chosen = 0u;
    for (uint k = 1u; k <= maxLOD; ++k) {
        uint4 sl = KiteLoadGeometryLODSlice(g_GeometryArena, inst.ArenaOffsets.w, k);
        if (sl.y == 0u) break;
        if (effectiveCoverage < thresh[k]) {
            chosen = k;
        } else {
            break;
        }
    }

    float maxPixelErr = max(view.LODParams1.x, 0.1f);
    float pixelRatio = (safeRadius > 1e-6f)
        ? ((screenHeightFraction * 0.5f * viewportHeight) / safeRadius)
        : (0.5f * projY * viewportHeight);

    while (chosen > 0u) {
        uint4 sl = KiteLoadGeometryLODSlice(g_GeometryArena, inst.ArenaOffsets.w, chosen);
        float worldErr = KiteComputeLODWorldError(inst, sl);
        float projErr = worldErr * pixelRatio;
        if (projErr > maxPixelErr) {
            --chosen;
        } else {
            break;
        }
    }
    return chosen;
}

uint KiteSelectDiscreteLODShadow(GPUCullViewDesc view, GPUInstanceData inst, uint lodCount, uint modeFlags) {
    if (lodCount <= 1u || (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_FORCE_LOD0) != 0u) {
        return 0u;
    }
    if ((modeFlags & KITE_CULL_MODE_ENABLE_GPU_LOD) == 0u || view.LODParams1.y < 0.5f) {
        return 0u;
    }

    float radius = max(inst.WorldBoundsSphere.w, 0.0f);
    bool isPersp = view.ViewCol1.w > 0.5f;
    float texelWorld = view.ViewCol1.y;

    if (isPersp) {
        float dist = length(inst.WorldBoundsSphere.xyz - view.ViewCol0.xyz);
        float safeNear = max(0.01f, view.ViewCol0.w);
        if ((dist - radius) <= safeNear) {
            return 0u;
        }
        float projScaleY = (view.ViewCol1.x > 1e-6f) ? view.ViewCol1.x : 1.0f;
        texelWorld = (2.0f * dist) / max(projScaleY * max(view.LODParams1.z, 1.0f), 1.0f);
    }

    if (texelWorld <= 1e-7f) {
        return 0u;
    }

    float shadowTexelDiameter = (2.0f * radius) / texelWorld;
    float effectiveDiameter = shadowTexelDiameter;
    bool isCutout = (inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_CUTOUT) != 0u;
    uint cascadeIndex = (uint)view.ViewCol1.z;

    if (isCutout) {
        effectiveDiameter *= max(1.0f, view.LODParams0.z);
    } else if (!isPersp && cascadeIndex >= 2u) {
        effectiveDiameter *= clamp(view.LODParams0.w, 0.1f, 1.0f);
    }

    uint maxLOD = min(lodCount, 4u) - 1u;
    if (isCutout) {
        uint cutoutCap = (uint)max(0.0f, view.LODParams1.x);
        maxLOD = min(maxLOD, cutoutCap);
    }

    float thresh[4] = { view.LODThresholds.x, view.LODThresholds.y, view.LODThresholds.z, view.LODThresholds.w };
    uint selected = 0u;
    for (uint k = 1u; k <= maxLOD; ++k) {
        uint4 sl = KiteLoadGeometryLODSlice(g_GeometryArena, inst.ArenaOffsets.w, k);
        if (sl.y == 0u) break;
        if (effectiveDiameter < thresh[k]) {
            selected = k;
        } else {
            break;
        }
    }

    float maxTexelErr = isCutout ? (view.LODParams0.x * view.LODParams0.y) : view.LODParams0.x;
    while (selected > 0u) {
        uint4 sl = KiteLoadGeometryLODSlice(g_GeometryArena, inst.ArenaOffsets.w, selected);
        float worldErr = KiteComputeLODWorldError(inst, sl);
        float texelErr = worldErr / texelWorld;
        if (texelErr > maxTexelErr) {
            --selected;
        } else {
            break;
        }
    }
    return selected;
}

[numthreads(256, 1, 1)]
void EvaluateAndBlockScanCS(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID) {
    uint viewIdx = groupId.y;
    uint blockIdx = groupId.x;
    uint localIdx = groupThreadId.x;
    if (viewIdx >= u_ViewCount || blockIdx >= u_MaxBlocksPerView) return;

    GPUCullViewDesc view = g_Views[viewIdx];
    uint candIdx = blockIdx * 256u + localIdx;
    uint candCount = view.RangeParams.y;
    uint modeFlags = view.PolicyFlags.z;

    uint visible = 0u;
    uint chosenLOD = 0u;

    if (candIdx < candCount) {
        uint instIdx = view.RangeParams.x + candIdx;
        GPUInstanceData inst = g_Instances[instIdx];
        uint flags = inst.MaterialAndFlags.z;
        uint bucket = inst.MaterialAndFlags.w;
        bool passFilter =
            ((flags & view.PolicyFlags.x) == view.PolicyFlags.x) &&
            ((flags & view.PolicyFlags.y) == 0u) &&
            (view.OutputParams.w == KITE_GPU_PIPELINE_BUCKET_WILDCARD || bucket == view.OutputParams.w) &&
            (view.Reserved0.x == 0u || inst.MaterialAndFlags.x == view.Reserved0.x);

        if (passFilter &&
            ((modeFlags & KITE_CULL_MODE_SHADOW_VIEW) == 0u) &&
            ((flags & KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE) != 0u)) {
            GPUFoliageInstanceMeta fmeta = g_FoliageMeta[(u_MetaMask & 1u) ? instIdx : 0u];
            float cullDist = ((fmeta.FoliageFlags & KITE_GPU_FOLIAGE_META_FLAG_ACTIVE) != 0u)
                ? fmeta.CullDistance
                : 0.0f;
            if (cullDist > 0.0f) {
                float3 wc = inst.WorldBoundsSphere.xyz;
                float3 vp = (view.ViewCol0 * wc.x +
                             view.ViewCol1 * wc.y +
                             view.ViewCol2 * wc.z +
                             view.ViewCol3).xyz;
                if (length(vp) >= cullDist) {
                    passFilter = false;
                }
            }
        }

        if (passFilter && (modeFlags & KITE_CULL_MODE_SHADOW_VIEW) == 0u && (u_MetaMask & 2u)) {
            float3 camera = -float3(dot(view.ViewCol0.xyz, view.ViewCol3.xyz),
                                    dot(view.ViewCol1.xyz, view.ViewCol3.xyz),
                                    dot(view.ViewCol2.xyz, view.ViewCol3.xyz));
            passFilter = KiteInstanceReject(inst, g_CullMeta[instIdx], camera,
                float2(view.CullPolicy.x, view.LODParams0.z), view.CullPolicy.yzw,
                view.ViewProjCol0, view.ViewProjCol1, view.ViewProjCol2, view.ViewProjCol3) == 0u;
        }
        if (passFilter) {
            bool inFrustum = ((modeFlags & KITE_CULL_MODE_ENABLE_FRUSTUM) == 0u) ||
                             KiteFrustumIntersectsBounds(view, inst, modeFlags);
            if (inFrustum) {
                visible = 1u;
                uint lodCount = max(1u, inst.MaterialAndFlags.y & 0xFFu);
                if ((modeFlags & KITE_CULL_MODE_SHADOW_VIEW) != 0u) {
                    chosenLOD = KiteSelectDiscreteLODShadow(view, inst, lodCount, modeFlags);
                } else {
                    chosenLOD = KiteSelectDiscreteLODCamera(view, inst, lodCount, modeFlags);
                }
            }
        }
    }

    gs_Scan[localIdx] = visible;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint offset = 1u; offset < 256u; offset <<= 1u) {
        uint val = gs_Scan[localIdx];
        if (localIdx >= offset) {
            val += gs_Scan[localIdx - offset];
        }
        GroupMemoryBarrierWithGroupSync();
        gs_Scan[localIdx] = val;
        GroupMemoryBarrierWithGroupSync();
    }

    uint inclusive = gs_Scan[localIdx];
    uint exclusive = inclusive - visible;

    if (candIdx < candCount) {
        g_Decisions[view.PolicyFlags.w + candIdx] =
            visible != 0u ? (0x80000000u | ((chosenLOD & 0x3u) << 28u) | exclusive) : 0u;
    }

    if (localIdx == 255u) {
        g_BlockSums[viewIdx * u_ScratchBlocksStride + blockIdx] = inclusive;
    }
}

[numthreads(256, 1, 1)]
void ScanBlockSumsCS(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID) {
    uint viewIdx = groupId.y;
    uint localIdx = groupThreadId.x;
    if (viewIdx >= u_ViewCount) return;

    GPUCullViewDesc view = g_Views[viewIdx];
    uint candCount = view.RangeParams.y;
    uint blockCount = min((candCount + 255u) / 256u, u_ScratchBlocksStride);

    uint blockVal = (localIdx < blockCount) ? g_BlockSums[viewIdx * u_ScratchBlocksStride + localIdx] : 0u;
    gs_Scan[localIdx] = blockVal;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint offset = 1u; offset < 256u; offset <<= 1u) {
        uint val = gs_Scan[localIdx];
        if (localIdx >= offset) {
            val += gs_Scan[localIdx - offset];
        }
        GroupMemoryBarrierWithGroupSync();
        gs_Scan[localIdx] = val;
        GroupMemoryBarrierWithGroupSync();
    }

    uint inclusive = gs_Scan[localIdx];
    uint exclusive = inclusive - blockVal;
    if (localIdx < blockCount) {
        g_BlockSums[viewIdx * u_ScratchBlocksStride + localIdx] = exclusive;
    }

    if (localIdx == 255u) {
        uint totalVisible = inclusive;
        uint argCap = view.RangeParams.w;
        g_IndirectCounts[view.OutputParams.y] = min(totalVisible, argCap);
        if (view.OutputParams.z != view.OutputParams.y) {
            g_IndirectCounts[view.OutputParams.z] = totalVisible;
        }
    }
}

[numthreads(256, 1, 1)]
void EmitIndirectCS(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID) {
    uint viewIdx = groupId.y;
    uint blockIdx = groupId.x;
    uint localIdx = groupThreadId.x;
    if (viewIdx >= u_ViewCount || blockIdx >= u_MaxEmitBlocks) return;

    GPUCullViewDesc view = g_Views[viewIdx];
    uint candIdx = blockIdx * 256u + localIdx;
    uint candCount = view.RangeParams.y;
    uint argBase = view.RangeParams.z;
    uint argCap = view.RangeParams.w;

    if (candIdx < candCount && blockIdx < u_MaxBlocksPerView) {
        uint dec = g_Decisions[view.PolicyFlags.w + candIdx];
        if ((dec & 0x80000000u) != 0u) {
            uint chosenLOD = (dec >> 28u) & 0x3u;
            uint localExclusive = dec & 0x0FFFFFFFu;
            uint blockPrefix = g_BlockSums[viewIdx * u_ScratchBlocksStride + blockIdx];
            uint outIdx = blockPrefix + localExclusive;
            if (outIdx < argCap) {
                uint instIdx = view.RangeParams.x + candIdx;
                GPUInstanceData inst = g_Instances[instIdx];
                uint4 lodSlice = KiteLoadGeometryLODSlice(g_GeometryArena, inst.ArenaOffsets.w, chosenLOD);
                DrawIndexedCommand cmd;
                cmd.indexNum = lodSlice.y;
                cmd.instanceNum = 1u;
                cmd.baseIndex = lodSlice.x;
                cmd.baseVertex = asint(lodSlice.z);
                cmd.baseInstance = view.OutputParams.x + outIdx;
                g_IndirectArgs[argBase + outIdx] = cmd;
                g_InstanceLookup[view.OutputParams.x + outIdx] = instIdx;
            }
        }
    }

    if ((view.PolicyFlags.z & KITE_CULL_MODE_ZERO_UNUSED_FIXED_COUNT) != 0u && candIdx < argCap) {
        uint emittedCount = g_IndirectCounts[view.OutputParams.y];
        if (candIdx >= emittedCount) {
            DrawIndexedCommand zeroCmd;
            zeroCmd.indexNum = 0u;
            zeroCmd.instanceNum = 0u;
            zeroCmd.baseIndex = 0u;
            zeroCmd.baseVertex = 0;
            zeroCmd.baseInstance = 0u;
            g_IndirectArgs[argBase + candIdx] = zeroCmd;
        }
    }
}
