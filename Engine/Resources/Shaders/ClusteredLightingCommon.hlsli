#ifndef KITE_CLUSTERED_LIGHTING_COMMON_INCLUDED
#define KITE_CLUSTERED_LIGHTING_COMMON_INCLUDED

// Shared view-frustum Clustered Forward+ ABI (space3, t1..t4).
// Compatible with ForwardPBR.hlsl (b2 space0 MultiLightBuffer),
// MaterialSurface.hlsl (b0 space3 MultiLightBuffer), and VisBufferResolve.hlsl.

struct ClusterLightHeader {
    float4 ViewCol0;
    float4 ViewCol1;
    float4 ViewCol2;
    float4 ViewCol3;

    float4 InvProjCol0;
    float4 InvProjCol1;
    float4 InvProjCol2;
    float4 InvProjCol3;

    uint4  GridDims;         // x = nx, y = ny, z = nz, w = tileSizePx
    float4 ViewportAndDepth; // x = width, y = height, z = nearZ, w = farZ
    float4 DepthSliceParams; // x = logRatio (or far-near), y = isOrtho, z = vpOriginX, w = vpOriginY
    uint4  LightAndMode;     // x = totalLightCount, y = modeFlags, z = globalDirCount, w = gridGeneration
    uint4  CapacityParams;   // x = maxPerCluster, y = maxTotalIndices, z = fallbackCap, w = totalClusterCount
    uint4  Reserved[3];
};

struct ClusteredLightRecord {
    float4 PositionAndRange;      // xyz = worldPos (or dir for Directional), w = radius/range
    float4 DirectionAndIntensity; // xyz = normalized dir, w = scaled intensity (signed for Rect two-sided)
    float4 ColorAndParam0;        // rgb = linear color, w = falloff (Point) / cosInner (Spot) / width (Rect)
    float4 AuxAndParam1;          // xyz = rect Up (Rect) / viewDir (Spot), w = minRadSq (Point) / cosOuter (Spot) / signedHeight (Rect)
    float4 ViewPosAndBoundRadius; // xyz = view-space position (or dir), w = conservative bound radius
    uint4  Meta;                  // x = lightType(0..3), y = shadowSlot(0..15 or 0xFFFFFFFF), zw = stableLightKey
};

#define KITE_CLUSTER_LIGHT_TYPE_DIRECTIONAL 0u
#define KITE_CLUSTER_LIGHT_TYPE_POINT       1u
#define KITE_CLUSTER_LIGHT_TYPE_SPOT        2u
#define KITE_CLUSTER_LIGHT_TYPE_RECT        3u
#define KITE_CLUSTER_MODE_ENABLED           1u
#define KITE_CLUSTER_MODE_OVERFLOW_FALLBACK 2u
#define KITE_CLUSTER_NO_OVERFLOW            0xFFFFFFFFu

StructuredBuffer<ClusterLightHeader>   g_ClusterLightHeader  : register(t1, space3);
StructuredBuffer<uint4>                g_ClusterGrid         : register(t2, space3);
StructuredBuffer<uint>                 g_ClusterLightIndices : register(t3, space3);
StructuredBuffer<ClusteredLightRecord> g_ClusteredLights     : register(t4, space3);

bool KiteClusteredLightingEnabled() {
    return (g_ClusterLightHeader[0].LightAndMode.y & KITE_CLUSTER_MODE_ENABLED) != 0u;
}

uint KiteComputeClusterIndexFromFragment(float2 pixelXY, float3 worldPos) {
    ClusterLightHeader hdr = g_ClusterLightHeader[0];
    float4 vp = hdr.ViewCol0 * worldPos.x +
                hdr.ViewCol1 * worldPos.y +
                hdr.ViewCol2 * worldPos.z +
                hdr.ViewCol3;
    float linearViewZ = -vp.z;

    float localX = max(0.0, pixelXY.x - hdr.DepthSliceParams.z);
    float localY = max(0.0, pixelXY.y - hdr.DepthSliceParams.w);
    uint tileSize = max(hdr.GridDims.w, 1u);
    uint tx = min(hdr.GridDims.x - 1u, (uint)floor(localX / (float)tileSize));
    uint ty = min(hdr.GridDims.y - 1u, (uint)floor(localY / (float)tileSize));

    float nearZ = hdr.ViewportAndDepth.z;
    float farZ = hdr.ViewportAndDepth.w;
    float logRatio = hdr.DepthSliceParams.x;
    uint nz = max(hdr.GridDims.z, 1u);
    float norm = 0.0;
    if (hdr.DepthSliceParams.y > 0.5) {
        norm = abs(logRatio) > 1e-6 ? ((linearViewZ - nearZ) / logRatio) : 0.0;
    } else {
        float zClamped = clamp(linearViewZ, nearZ, farZ);
        norm = logRatio > 1e-6 ? (log(zClamped / nearZ) / logRatio) : 0.0;
    }
    norm = clamp(norm, 0.0, 0.999999);
    uint tz = min(nz - 1u, (uint)floor(norm * (float)nz));
    return (tz * hdr.GridDims.y + ty) * hdr.GridDims.x + tx;
}

#endif
