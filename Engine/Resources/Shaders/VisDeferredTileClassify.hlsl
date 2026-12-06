#include "VisBufferBinningCommon.hlsli"
#include "VisGBufferCommon.hlsli"
#include "GPUInstanceCommon.hlsli"

cbuffer VisDeferredBinConstantsCB : register(b0, space0) {
    VisDeferredBinConstants u_DefBin;
};

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_HDRColor               : register(u0, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReflectionEnvironment  : register(u11, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> out_ReflectionResponse     : register(u12, space2);

RWStructuredBuffer<VisBinDispatchArg> g_OutDefBinArgs      : register(u5, space2);
RWStructuredBuffer<uint>              g_OutDefTileLists    : register(u6, space2);
RWStructuredBuffer<uint>              g_OutDefBinTelemetry : register(u7, space2);

Texture2D<float4> g_GBuffer2 : register(t3, space2);

struct VisDrawRecord {
    uint InstanceIndex;
    uint ClusterIndex;
    uint BaseIndex;
    int  BaseVertex;
    uint MaterialIndex;
    uint MaterialFlags;
    uint PartitionID;
    uint GeometryGeneration;
};

Texture2D<uint>                   g_VisBuffer      : register(t0, space8);
StructuredBuffer<GPUInstanceData> g_Instances      : register(t4, space8);
StructuredBuffer<VisDrawRecord>   g_VisDrawRecords : register(t5, space8);

[numthreads(64, 1, 1)]
void CSDefBinClear(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx < KITE_VIS_DEFERRED_BIN_TOTAL_SLOTS) {
        VisBinDispatchArg z;
        z.DispatchX = 0u;
        z.DispatchY = 1u;
        z.DispatchZ = 1u;
        z.Reserved = 0u;
        g_OutDefBinArgs[idx] = z;
    }
    if (idx < 8u) {
        uint val = 0u;
        if (idx == 0u) val = u_DefBin.TileCountX;
        else if (idx == 1u) val = u_DefBin.TileCountY;
        else if (idx == 2u) val = u_DefBin.TileCountX * u_DefBin.TileCountY;
        else if (idx == 7u) {
#if defined(KITE_VIS_WAVE_FAST_PATH) && (KITE_VIS_WAVE_FAST_PATH != 0)
            val = KITE_VIS_DEFERRED_TELEM_FLAG_WAVE_FAST_PATH;
#endif
        }
        g_OutDefBinTelemetry[idx] = val;
    }
}

groupshared uint gs_DefTileFlags;

[numthreads(KITE_VIS_BIN_TILE_SIZE, KITE_VIS_BIN_TILE_SIZE, 1)]
void CSDefBinClassify(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    if (gid.x >= u_DefBin.TileCountX || gid.y >= u_DefBin.TileCountY) {
        return;
    }
    if (gtid.x == 0u && gtid.y == 0u) {
        gs_DefTileFlags = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    uint2 px = gid.xy * KITE_VIS_BIN_TILE_SIZE + gtid.xy;
    bool inBounds = (px.x < u_DefBin.Width && px.y < u_DefBin.Height);
    uint localFlags = 0u;

    if (inBounds) {
        float4 gb2 = g_GBuffer2.Load(int3(px, 0));
        uint shadingModelID = 0u;
        uint gbFlags = 0u;
        KiteUnpackGBufferShadingMeta(gb2.w, shadingModelID, gbFlags);
        if (shadingModelID != KITE_VIS_SHADING_MODEL_EMPTY_OR_FORWARD) {
            localFlags |= 1u;
            if (shadingModelID != KITE_VIS_SHADING_MODEL_STANDARD_PBR) {
                localFlags |= 2u;
            } else if ((u_DefBin.Flags & KITE_VIS_DEFERRED_CLASSIFY_CHECK_CHANNELS) != 0u) {
                uint packedVisID = g_VisBuffer.Load(int3(px, 0));
                uint visDrawPlus1 = packedVisID >> 7u;
                if (visDrawPlus1 > 0u && (visDrawPlus1 - 1u) < u_DefBin.DrawRecordCount) {
                    VisDrawRecord rec = g_VisDrawRecords[visDrawPlus1 - 1u];
                    GPUInstanceData inst = g_Instances[rec.InstanceIndex];
                    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_LIGHT_CHANNEL_MASK) != 0u) {
                        localFlags |= 2u;
                    }
                }
            }
        }
    }

#if defined(KITE_VIS_WAVE_FAST_PATH) && (KITE_VIS_WAVE_FAST_PATH != 0)
    uint waveFlags = WaveActiveBitOr(localFlags);
    if (WaveIsFirstLane() && waveFlags != 0u) {
        InterlockedOr(gs_DefTileFlags, waveFlags);
    }
#else
    if (localFlags != 0u) {
        InterlockedOr(gs_DefTileFlags, localFlags);
    }
#endif
    GroupMemoryBarrierWithGroupSync();

    uint tileFlags = gs_DefTileFlags;
    if ((tileFlags & 1u) == 0u) {
        if (inBounds) {
            bool writeScratchMask = (u_DefBin.Flags & KITE_VIS_DEFERRED_CLASSIFY_SCRATCH_ALPHA) != 0u;
            bool depthOwnerCheck = (u_DefBin.Flags & KITE_VIS_DEFERRED_CLASSIFY_DEPTH_CHECK) != 0u;
            bool writeReflection = (u_DefBin.Flags & KITE_VIS_DEFERRED_CLASSIFY_WRITE_REFL) != 0u;
            if (writeScratchMask) {
                out_HDRColor[px] = float4(0.0, 0.0, 0.0, 0.0);
            } else if (!depthOwnerCheck) {
                out_HDRColor[px] = float4(0.0, 0.0, 0.0, 1.0);
            }
            if (writeReflection && !depthOwnerCheck) {
                out_ReflectionEnvironment[px] = float4(0.0, 0.0, 0.0, -1.0);
                out_ReflectionResponse[px] = float4(0.0, 0.0, 0.0, 1.0);
            }
        }
        if (gtid.x == 0u && gtid.y == 0u) {
            InterlockedAdd(g_OutDefBinTelemetry[5], 1u); // SkippedTiles
        }
        return;
    }

    if (gtid.x != 0u || gtid.y != 0u) {
        return;
    }

    bool useExtended = ((u_DefBin.Flags & KITE_VIS_DEFERRED_CLASSIFY_FORCE_EXTENDED) != 0u) ||
                       ((tileFlags & 2u) != 0u);
    uint slotIdx = useExtended ? KITE_VIS_DEFERRED_BIN_SLOT_EXTENDED : KITE_VIS_DEFERRED_BIN_SLOT_SIMPLE;

    uint dst = 0u;
    InterlockedAdd(g_OutDefBinArgs[slotIdx].DispatchX, 1u, dst);
    if (dst < u_DefBin.TotalTileCapacity) {
        uint packedTile = (gid.x & 0xFFFFu) | ((gid.y & 0xFFFFu) << 16u);
        g_OutDefTileLists[slotIdx * u_DefBin.TotalTileCapacity + dst] = packedTile;
        InterlockedAdd(g_OutDefBinTelemetry[useExtended ? 4u : 3u], 1u); // SimpleTiles or ExtendedTiles
    } else {
        InterlockedAdd(g_OutDefBinTelemetry[6], 1u); // OverflowTiles
        InterlockedOr(g_OutDefBinTelemetry[7], KITE_VIS_DEFERRED_TELEM_FLAG_OVERFLOW);
    }
}

[numthreads(1, 1, 1)]
void CSDefBinFinalize() {
    uint totalTiles = u_DefBin.TileCountX * u_DefBin.TileCountY;
    uint flags = g_OutDefBinTelemetry[7];
    bool overflow = (totalTiles > u_DefBin.TotalTileCapacity) ||
                    ((flags & KITE_VIS_DEFERRED_TELEM_FLAG_OVERFLOW) != 0u) ||
                    (g_OutDefBinArgs[KITE_VIS_DEFERRED_BIN_SLOT_SIMPLE].DispatchX > u_DefBin.TotalTileCapacity) ||
                    (g_OutDefBinArgs[KITE_VIS_DEFERRED_BIN_SLOT_EXTENDED].DispatchX > u_DefBin.TotalTileCapacity);

    if (overflow) {
        g_OutDefBinArgs[KITE_VIS_DEFERRED_BIN_SLOT_SIMPLE].DispatchX = 0u;
        g_OutDefBinArgs[KITE_VIS_DEFERRED_BIN_SLOT_SIMPLE].DispatchY = 1u;
        g_OutDefBinArgs[KITE_VIS_DEFERRED_BIN_SLOT_SIMPLE].DispatchZ = 1u;
        g_OutDefBinArgs[KITE_VIS_DEFERRED_BIN_SLOT_EXTENDED].DispatchX = max(1u, u_DefBin.TileCountX);
        g_OutDefBinArgs[KITE_VIS_DEFERRED_BIN_SLOT_EXTENDED].DispatchY = max(1u, u_DefBin.TileCountY);
        g_OutDefBinArgs[KITE_VIS_DEFERRED_BIN_SLOT_EXTENDED].DispatchZ = 1u;
        g_OutDefBinTelemetry[7] = flags | KITE_VIS_DEFERRED_TELEM_FLAG_OVERFLOW | KITE_VIS_DEFERRED_TELEM_FLAG_GLOBAL_FALLBACK;
        if (g_OutDefBinTelemetry[6] == 0u) {
            g_OutDefBinTelemetry[6] = totalTiles;
        }
    } else {
        [unroll]
        for (uint s = 0u; s < KITE_VIS_DEFERRED_BIN_TOTAL_SLOTS; ++s) {
            g_OutDefBinArgs[s].DispatchX = min(g_OutDefBinArgs[s].DispatchX, u_DefBin.TotalTileCapacity);
            g_OutDefBinArgs[s].DispatchY = 1u;
            g_OutDefBinArgs[s].DispatchZ = 1u;
        }
    }
}
