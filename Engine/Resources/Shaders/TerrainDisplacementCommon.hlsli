#ifndef KITE_TERRAIN_DISPLACEMENT_COMMON
#define KITE_TERRAIN_DISPLACEMENT_COMMON

#ifdef KITE_TESS_UNIFORM_MATERIAL
#define KITE_TESS_SAMPLE_TEX(texIdx, smpIdx, uv) \
    g_BindlessTextures2D[texIdx].SampleLevel(g_BindlessSamplers[smpIdx], uv, 0.0f)
#else
#define KITE_TESS_SAMPLE_TEX(texIdx, smpIdx, uv) \
    g_BindlessTextures2D[NonUniformResourceIndex(texIdx)].SampleLevel( \
        g_BindlessSamplers[NonUniformResourceIndex(smpIdx)], uv, 0.0f)
#endif

// The dicer and VSM raster must sample identical layers at each world position.
float KiteTerrainHeight(float2 rawUV, float3 worldPos, float effDispCenter,
    uint MatTexIdx, uint Splat1TexIdx, uint ReliefHeightTexIdx, uint MatSmpIdx, float4 TerrainTiling0, float4 TerrainTiling1, float4 TerrainChunkRect, uint TerrainLayerCount)
{
    const float2 splatUV = saturate(rawUV) * TerrainChunkRect.zw + TerrainChunkRect.xy;
    const float4 sw0 = KITE_TESS_SAMPLE_TEX(MatTexIdx, MatSmpIdx, splatUV);
    const float4 sw1 = (TerrainLayerCount > 4u && Splat1TexIdx != 0u)
        ? KITE_TESS_SAMPLE_TEX(Splat1TexIdx, MatSmpIdx, splatUV)
        : float4(0.0f, 0.0f, 0.0f, 0.0f);

    float w[8];
    w[0] = sw0.x;
    w[1] = (TerrainLayerCount > 1u) ? sw0.y : 0.0f;
    w[2] = (TerrainLayerCount > 2u) ? sw0.z : 0.0f;
    w[3] = (TerrainLayerCount > 3u) ? sw0.w : 0.0f;
    w[4] = (TerrainLayerCount > 4u) ? sw1.x : 0.0f;
    w[5] = (TerrainLayerCount > 5u) ? sw1.y : 0.0f;
    w[6] = (TerrainLayerCount > 6u) ? sw1.z : 0.0f;
    w[7] = (TerrainLayerCount > 7u) ? sw1.w : 0.0f;

    float lTile[8];
    lTile[0] = TerrainTiling0.x; lTile[1] = TerrainTiling0.y;
    lTile[2] = TerrainTiling0.z; lTile[3] = TerrainTiling0.w;
    lTile[4] = TerrainTiling1.x; lTile[5] = TerrainTiling1.y;
    lTile[6] = TerrainTiling1.z; lTile[7] = TerrainTiling1.w;

    float hAccum = 0.0f;
    float wAccum = 0.0f;
    const float2 cellScale = float2(0.25f, 0.5f);
    [unroll] for (uint i = 0u; i < 8u; ++i)
    {
        if (w[i] > 0.01f)
        {
            const float ts = max(1e-4f, lTile[i]);
            const float2 cellOff = float2(float(i & 3u), float(i >> 2u));
            const float2 atlasUV = (cellOff + clamp(frac(worldPos.xz * ts), 0.004f, 0.996f)) * cellScale;
            const float lh = KITE_TESS_SAMPLE_TEX(ReliefHeightTexIdx, MatSmpIdx, atlasUV).r;
            hAccum += lh * w[i];
            wAccum += w[i];
        }
    }
    return (wAccum > 1e-5f) ? (hAccum / wAccum) : effDispCenter;
}
#endif
