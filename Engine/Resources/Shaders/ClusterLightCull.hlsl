// Deterministic 3-pass View-Frustum Clustered Light Culling (M23-F1 / C23-13.1, C23-14.1, C23-14.2)

#include "KiteDepthCommon.hlsli"

struct ClusterLightHeader {
    float4 ViewCol0;
    float4 ViewCol1;
    float4 ViewCol2;
    float4 ViewCol3;

    float4 InvProjCol0;
    float4 InvProjCol1;
    float4 InvProjCol2;
    float4 InvProjCol3;

    uint4  GridDims;         // nx, ny, nz, tileSizePx
    float4 ViewportAndDepth; // width, height, nearZ, farZ
    float4 DepthSliceParams; // logRatio, isOrtho, vpOriginX, vpOriginY
    uint4  LightAndMode;     // totalLightCount, modeFlags, globalDirCount, gridGeneration
    uint4  CapacityParams;   // maxLightsPerCluster, maxTotalIndices, fallbackCap, totalClusterCount
    uint4  Reserved[3];
};

struct ClusteredLightRecord {
    float4 PositionAndRange;
    float4 DirectionAndIntensity;
    float4 ColorAndParam0;
    float4 AuxAndParam1;
    float4 ViewPosAndBoundRadius;
    uint4  Meta;
};

#define KITE_CL_TYPE_DIRECTIONAL 0u
#define KITE_CL_TYPE_POINT       1u
#define KITE_CL_TYPE_SPOT        2u
#define KITE_CL_TYPE_RECT        3u
#define KITE_CL_FLAG_PER_CLUSTER_OVF 1u
#define KITE_CL_FLAG_GLOBAL_POOL_OVF 2u
#define KITE_CL_MODE_DEPTH_ACTIVE_MASK 4u
#define KITE_CL_MODE_DISABLE_TELEMETRY 8u
#define KITE_CL_NO_OVERFLOW      0xFFFFFFFFu

#if defined(__spirv__)
struct ClusterLightCullPush_t {
    uint TotalClusters;
    uint BlockCount;
    uint ModeFlags;
    uint Pad;
};
[[vk::push_constant]] ClusterLightCullPush_t ClusterLightCullPush;
#define u_TotalClusters (ClusterLightCullPush.TotalClusters)
#define u_BlockCount    (ClusterLightCullPush.BlockCount)
#define u_ModeFlags     (ClusterLightCullPush.ModeFlags)
#else
cbuffer ClusterLightCullPush : register(b0, space0) {
    uint u_TotalClusters;
    uint u_BlockCount;
    uint u_ModeFlags;
    uint u_Pad;
};
#endif

RWStructuredBuffer<uint4>                g_ClusterGrid          : register(u0, space2);
RWStructuredBuffer<uint>                 g_ClusterLightIndices  : register(u1, space2);
RWStructuredBuffer<uint4>                g_ClusterScratchCounts : register(u2, space2); // x=clamped, y=localPrefix, z=rawCount, w=overflowStartIdx
RWStructuredBuffer<uint>                 g_BlockSums            : register(u3, space2);
RWStructuredBuffer<uint>                 g_ClusterTelemetry     : register(u4, space2); // 8 uints matching ClusterCullTelemetry
RWStructuredBuffer<uint>                 g_ClusterScratchIndices : register(u5, space2);
RWStructuredBuffer<uint>                 g_ActiveClusterMask    : register(u6, space2);
StructuredBuffer<ClusterLightHeader>     g_ClusterHeader        : register(t7, space2);
StructuredBuffer<ClusteredLightRecord>   g_ClusteredLights      : register(t8, space2);
Texture2D<float>                         g_SceneDepthTex        : register(t9, space2);

groupshared uint gs_Scan[256];
groupshared uint gs_TelSum[6];
groupshared uint gs_TelMax;

float3 KiteUnprojectClusterCorner(float ndcX, float ndcY, float targetViewZ, ClusterLightHeader hdr, bool isOrtho) {
    float4 p0h = hdr.InvProjCol0 * ndcX + hdr.InvProjCol1 * ndcY + hdr.InvProjCol2 * KiteNearDepth + hdr.InvProjCol3;
    float wSafe = (abs(p0h.w) > 1e-6) ? p0h.w : 1.0;
    float3 p0 = p0h.xyz / wSafe;
    if (isOrtho) {
        return float3(p0.x, p0.y, -targetViewZ);
    }
    float denom = max(-p0.z, 1e-5);
    float scale = targetViewZ / denom;
    return float3(p0.x * scale, p0.y * scale, -targetViewZ);
}

float KiteSliceDepth(float sliceIdx, uint nz, float nearZ, float logRatio, bool isOrtho) {
    float t = sliceIdx / max((float)nz, 1.0);
    return isOrtho ? (nearZ + logRatio * t) : (nearZ * exp(logRatio * t));
}

void KiteComputeClusterAABB(uint clusterIdx, ClusterLightHeader hdr, out float3 outMin, out float3 outMax) {
    uint nx = max(hdr.GridDims.x, 1u);
    uint ny = max(hdr.GridDims.y, 1u);
    uint nz = max(hdr.GridDims.z, 1u);
    uint tx = clusterIdx % nx;
    uint ty = (clusterIdx / nx) % ny;
    uint tz = clusterIdx / (nx * ny);

    float w = max(hdr.ViewportAndDepth.x, 1.0);
    float h = max(hdr.ViewportAndDepth.y, 1.0);
    float tile = max((float)hdr.GridDims.w, 1.0);
    float px0 = min((float)tx * tile, w);
    float py0 = min((float)ty * tile, h);
    float px1 = min((float)(tx + 1u) * tile, w);
    float py1 = min((float)(ty + 1u) * tile, h);

    float ndcX0 = (px0 / w) * 2.0 - 1.0;
    float ndcX1 = (px1 / w) * 2.0 - 1.0;
    float ndcYTop = 1.0 - (py0 / h) * 2.0;
    float ndcYBot = 1.0 - (py1 / h) * 2.0;

    bool isOrtho = hdr.DepthSliceParams.y > 0.5;
    float zNear = KiteSliceDepth((float)tz, nz, hdr.ViewportAndDepth.z, hdr.DepthSliceParams.x, isOrtho);
    float zFar  = KiteSliceDepth((float)(tz + 1u), nz, hdr.ViewportAndDepth.z, hdr.DepthSliceParams.x, isOrtho);

    float3 c0 = KiteUnprojectClusterCorner(ndcX0, ndcYBot, zNear, hdr, isOrtho);
    float3 c1 = KiteUnprojectClusterCorner(ndcX1, ndcYBot, zNear, hdr, isOrtho);
    float3 c2 = KiteUnprojectClusterCorner(ndcX0, ndcYTop, zNear, hdr, isOrtho);
    float3 c3 = KiteUnprojectClusterCorner(ndcX1, ndcYTop, zNear, hdr, isOrtho);
    float3 c4 = KiteUnprojectClusterCorner(ndcX0, ndcYBot, zFar,  hdr, isOrtho);
    float3 c5 = KiteUnprojectClusterCorner(ndcX1, ndcYBot, zFar,  hdr, isOrtho);
    float3 c6 = KiteUnprojectClusterCorner(ndcX0, ndcYTop, zFar,  hdr, isOrtho);
    float3 c7 = KiteUnprojectClusterCorner(ndcX1, ndcYTop, zFar,  hdr, isOrtho);

    outMin = min(min(min(c0, c1), min(c2, c3)), min(min(c4, c5), min(c6, c7)));
    outMax = max(max(max(c0, c1), max(c2, c3)), max(max(c4, c5), max(c6, c7)));
}

float3 KiteTransformViewDir(ClusterLightHeader hdr, float3 worldDir) {
    float3 vd = hdr.ViewCol0.xyz * worldDir.x + hdr.ViewCol1.xyz * worldDir.y + hdr.ViewCol2.xyz * worldDir.z;
    float len = length(vd);
    return (len > 1e-6) ? (vd / len) : float3(0.0, 0.0, -1.0);
}

bool KiteLightIntersectsClusterAABB(ClusteredLightRecord light, ClusterLightHeader hdr, float3 bMin, float3 bMax) {
    uint type = light.Meta.x;
    if (type == KITE_CL_TYPE_DIRECTIONAL) {
        return true;
    }
    float3 posVS = light.ViewPosAndBoundRadius.xyz;
    float radius = light.ViewPosAndBoundRadius.w;
    if (radius <= 0.0) return false;

    float3 closest = clamp(posVS, bMin, bMax);
    float3 diff = posVS - closest;
    if (dot(diff, diff) > radius * radius) {
        return false;
    }

    if (type == KITE_CL_TYPE_SPOT) {
        float3 dirVS = KiteTransformViewDir(hdr, light.DirectionAndIntensity.xyz);
        float cosOuter = clamp(light.AuxAndParam1.w, -1.0, 1.0);
        if (cosOuter > 0.0) {
            float sinOuter = sqrt(max(0.0, 1.0 - cosOuter * cosOuter));
            float3 sphereCenter = (bMin + bMax) * 0.5;
            float sphereRadius = length(bMax - sphereCenter);
            float3 v = sphereCenter - posVS;
            float vLenSq = dot(v, v);
            float v1Len = dot(v, dirVS);
            float distClosestPt = cosOuter * sqrt(max(0.0, vLenSq - v1Len * v1Len)) - v1Len * sinOuter;
            bool angleCull = distClosestPt > sphereRadius;
            bool frontCull = v1Len > (sphereRadius + radius);
            bool backCull = v1Len < -sphereRadius;
            if (angleCull || frontCull || backCull) {
                return false;
            }
        }
    } else if (type == KITE_CL_TYPE_RECT) {
        bool twoSided = light.DirectionAndIntensity.w < 0.0;
        if (!twoSided) {
            float3 dirVS = KiteTransformViewDir(hdr, light.DirectionAndIntensity.xyz);
            float3 maxCorner = float3(
                dirVS.x >= 0.0 ? bMax.x : bMin.x,
                dirVS.y >= 0.0 ? bMax.y : bMin.y,
                dirVS.z >= 0.0 ? bMax.z : bMin.z);
            if (dot(maxCorner - posVS, dirVS) < -1e-3) {
                return false;
            }
        }
    }
    return true;
}

[numthreads(256, 1, 1)]
void ClusterClearActiveMaskCS(uint3 dtid : SV_DispatchThreadID) {
    uint wordCount = (u_TotalClusters + 31u) >> 5u;
    if (dtid.x < wordCount) {
        g_ActiveClusterMask[dtid.x] = 0u;
    }
}

[numthreads(8, 8, 1)]
void ClusterMarkActiveCS(uint3 dtid : SV_DispatchThreadID) {
    ClusterLightHeader hdr = g_ClusterHeader[0];
    uint texW = 0u, texH = 0u;
    g_SceneDepthTex.GetDimensions(texW, texH);
    if (dtid.x >= texW || dtid.y >= texH) return;

    float depth = g_SceneDepthTex.Load(int3(dtid.xy, 0));
    if (!KiteIsValidSceneDepth(depth)) return;

    float w = max(hdr.ViewportAndDepth.x, 1.0);
    float h = max(hdr.ViewportAndDepth.y, 1.0);
    float localX = float(dtid.x) + 0.5 - hdr.DepthSliceParams.z;
    float localY = float(dtid.y) + 0.5 - hdr.DepthSliceParams.w;
    if (localX < 0.0 || localY < 0.0 || localX >= w || localY >= h) return;

    float ndcX = (localX / w) * 2.0 - 1.0;
    float ndcY = 1.0 - (localY / h) * 2.0;
    float4 viewH = hdr.InvProjCol0 * ndcX + hdr.InvProjCol1 * ndcY + hdr.InvProjCol2 * depth + hdr.InvProjCol3;
    float wSafe = (abs(viewH.w) > 1e-6) ? viewH.w : 1.0;
    float linearViewZ = -(viewH.z / wSafe);

    uint nx = max(hdr.GridDims.x, 1u);
    uint ny = max(hdr.GridDims.y, 1u);
    uint nz = max(hdr.GridDims.z, 1u);
    uint tileSize = max(hdr.GridDims.w, 1u);
    uint tx = min(nx - 1u, (uint)floor(localX / (float)tileSize));
    uint ty = min(ny - 1u, (uint)floor(localY / (float)tileSize));

    float nearZ = hdr.ViewportAndDepth.z;
    float farZ = hdr.ViewportAndDepth.w;
    float logRatio = hdr.DepthSliceParams.x;
    float norm = 0.0;
    if (hdr.DepthSliceParams.y > 0.5) {
        norm = abs(logRatio) > 1e-6 ? ((linearViewZ - nearZ) / logRatio) : 0.0;
    } else {
        float zClamped = clamp(linearViewZ, nearZ, farZ);
        norm = logRatio > 1e-6 ? (log(zClamped / nearZ) / logRatio) : 0.0;
    }
    norm = clamp(norm, 0.0, 0.999999);
    uint tz = min(nz - 1u, (uint)floor(norm * (float)nz));
    uint clusterIdx = (tz * ny + ty) * nx + tx;
    if (clusterIdx < hdr.CapacityParams.w) {
        uint word = clusterIdx >> 5u;
        uint bit = 1u << (clusterIdx & 31u);
        if ((g_ActiveClusterMask[word] & bit) == 0u) {
            InterlockedOr(g_ActiveClusterMask[word], bit);
        }
    }
}

[numthreads(256, 1, 1)]
void ClusterLightCountCS(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID) {
    uint blockIdx = groupId.x;
    uint localIdx = groupThreadId.x;
    if (blockIdx >= u_BlockCount) return;

    ClusterLightHeader hdr = g_ClusterHeader[0];
    uint totalClusters = min(u_TotalClusters, hdr.CapacityParams.w);
    uint clusterIdx = blockIdx * 256u + localIdx;
    uint lightCount = hdr.LightAndMode.x;
    uint maxPerCluster = max(hdr.CapacityParams.x, 1u);

    uint rawCount = 0u;
    uint clamped = 0u;
    uint firstOverflowIdx = KITE_CL_NO_OVERFLOW;

    bool clusterActive = (clusterIdx < totalClusters);
    if (clusterActive && (u_ModeFlags & KITE_CL_MODE_DEPTH_ACTIVE_MASK) != 0u) {
        clusterActive = (g_ActiveClusterMask[clusterIdx >> 5u] & (1u << (clusterIdx & 31u))) != 0u;
    }

    if (clusterActive) {
        float3 bMin, bMax;
        KiteComputeClusterAABB(clusterIdx, hdr, bMin, bMax);
        uint scratchBase = clusterIdx * maxPerCluster;
        [loop]
        for (uint li = 0u; li < lightCount; ++li) {
            if (KiteLightIntersectsClusterAABB(g_ClusteredLights[li], hdr, bMin, bMax)) {
                if (rawCount < maxPerCluster) {
                    g_ClusterScratchIndices[scratchBase + rawCount] = li;
                } else if (rawCount == maxPerCluster) {
                    firstOverflowIdx = li;
                }
                ++rawCount;
            }
        }
        clamped = min(rawCount, maxPerCluster);
    }

    gs_Scan[localIdx] = clamped;
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint offset = 1u; offset < 256u; offset <<= 1u) {
        uint addV = (localIdx >= offset) ? gs_Scan[localIdx - offset] : 0u;
        GroupMemoryBarrierWithGroupSync();
        gs_Scan[localIdx] += addV;
        GroupMemoryBarrierWithGroupSync();
    }

    uint inc = gs_Scan[localIdx];
    uint exc = inc - clamped;
    if (clusterIdx < totalClusters) {
        g_ClusterScratchCounts[clusterIdx] = uint4(clamped, exc, rawCount, firstOverflowIdx);
    }
    if (localIdx == 255u) {
        g_BlockSums[blockIdx] = inc;
    }
}

[numthreads(256, 1, 1)]
void ClusterLightScanBlocksCS(uint3 groupThreadId : SV_GroupThreadID) {
    uint tid = groupThreadId.x;
    uint n = min(u_BlockCount, 256u);
    uint val = (tid < n) ? g_BlockSums[tid] : 0u;

    gs_Scan[tid] = val;
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint offset = 1u; offset < 256u; offset <<= 1u) {
        uint addV = (tid >= offset) ? gs_Scan[tid - offset] : 0u;
        GroupMemoryBarrierWithGroupSync();
        gs_Scan[tid] += addV;
        GroupMemoryBarrierWithGroupSync();
    }

    if (tid < n) {
        g_BlockSums[tid] = gs_Scan[tid] - val;
    }
    if (tid == 0u) {
        ClusterLightHeader hdr = g_ClusterHeader[0];
        g_ClusterTelemetry[0] = 0u;
        g_ClusterTelemetry[1] = 0u;
        g_ClusterTelemetry[2] = 0u;
        g_ClusterTelemetry[3] = 0u;
        g_ClusterTelemetry[4] = 0u;
        g_ClusterTelemetry[5] = 0u;
        g_ClusterTelemetry[6] = 0u;
        g_ClusterTelemetry[7] = hdr.LightAndMode.w;
    }
}

[numthreads(256, 1, 1)]
void ClusterLightWriteCS(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID) {
    uint blockIdx = groupId.x;
    uint localIdx = groupThreadId.x;
    if (blockIdx >= u_BlockCount) return;

    bool enableTelemetry = (u_ModeFlags & KITE_CL_MODE_DISABLE_TELEMETRY) == 0u;
    if (enableTelemetry && localIdx < 6u) {
        gs_TelSum[localIdx] = 0u;
    }
    if (enableTelemetry && localIdx == 0u) {
        gs_TelMax = 0u;
    }
    if (enableTelemetry) {
        GroupMemoryBarrierWithGroupSync();
    }

    ClusterLightHeader hdr = g_ClusterHeader[0];
    uint totalClusters = min(u_TotalClusters, hdr.CapacityParams.w);
    uint clusterIdx = blockIdx * 256u + localIdx;
    if (clusterIdx < totalClusters) {
        uint4 sc = g_ClusterScratchCounts[clusterIdx];
        uint clamped = sc.x;
        uint localPrefix = sc.y;
        uint rawCount = sc.z;
        uint overflowStart = sc.w;

        uint maxPerCluster = max(hdr.CapacityParams.x, 1u);
        uint maxTotal = max(hdr.CapacityParams.y, 1u);

        uint offset = g_BlockSums[blockIdx] + localPrefix;
        uint allocated = (offset < maxTotal) ? min(clamped, maxTotal - offset) : 0u;

        uint flags = 0u;
        if (rawCount > maxPerCluster) {
            flags |= KITE_CL_FLAG_PER_CLUSTER_OVF;
            if (enableTelemetry) InterlockedAdd(gs_TelSum[1], 1u);
        }
        if (allocated < clamped) {
            flags |= KITE_CL_FLAG_GLOBAL_POOL_OVF;
            if (enableTelemetry) InterlockedAdd(gs_TelSum[2], 1u);
        }

        if (rawCount > 0u) {
            if (enableTelemetry) {
                InterlockedAdd(gs_TelSum[4], 1u);
                InterlockedMax(gs_TelMax, rawCount);
            }
            uint scratchBase = clusterIdx * maxPerCluster;
            for (uint k = 0u; k < allocated; ++k) {
                g_ClusterLightIndices[offset + k] = g_ClusterScratchIndices[scratchBase + k];
            }
            if (allocated < rawCount) {
                overflowStart = (allocated < clamped) ? g_ClusterScratchIndices[scratchBase + allocated] : sc.w;
                if (enableTelemetry) {
                    InterlockedAdd(gs_TelSum[3], rawCount - allocated);
                    InterlockedOr(gs_TelSum[5], 1u);
                }
            } else {
                overflowStart = KITE_CL_NO_OVERFLOW;
            }
            if (allocated > 0u && enableTelemetry) {
                InterlockedAdd(gs_TelSum[0], allocated);
            }
        } else {
            overflowStart = KITE_CL_NO_OVERFLOW;
        }

        g_ClusterGrid[clusterIdx] = uint4(offset, allocated, overflowStart, flags);
    }

    if (enableTelemetry) {
        GroupMemoryBarrierWithGroupSync();
        if (localIdx == 0u) {
            if (gs_TelSum[0] > 0u) InterlockedAdd(g_ClusterTelemetry[0], gs_TelSum[0]);
            if (gs_TelSum[1] > 0u) InterlockedAdd(g_ClusterTelemetry[1], gs_TelSum[1]);
            if (gs_TelSum[2] > 0u) InterlockedAdd(g_ClusterTelemetry[2], gs_TelSum[2]);
            if (gs_TelSum[3] > 0u) InterlockedAdd(g_ClusterTelemetry[3], gs_TelSum[3]);
            if (gs_TelMax > 0u)    InterlockedMax(g_ClusterTelemetry[4], gs_TelMax);
            if (gs_TelSum[4] > 0u) InterlockedAdd(g_ClusterTelemetry[5], gs_TelSum[4]);
            if (gs_TelSum[5] > 0u) InterlockedMax(g_ClusterTelemetry[6], 1u);
        }
    }
}
