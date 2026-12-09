#include "VisBufferBinningCommon.hlsli"

cbuffer VisBinConstantsCB : register(b0, space0) {
    VisBinConstants u_Bin;
};

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4>                out_HDRColor               : register(u0, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4>                out_ReceiverNormal         : register(u1, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4>                out_ReceiverMaterial       : register(u2, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4>                out_ReceiverMotionValidity : register(u3, space2);
#if defined(__spirv__)
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint>                  out_CorrespondenceID       : register(u4, space2);
RWStructuredBuffer<VisBinDispatchArg> g_OutBinArgs            : register(u5, space2);
RWStructuredBuffer<uint>           g_OutTileLists             : register(u6, space2);
RWStructuredBuffer<uint>           g_OutBinTelemetry          : register(u7, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4>                out_GBuffer2               : register(u8, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4>                out_ReflectionEnvironment  : register(u11, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4>                out_ReflectionResponse     : register(u12, space2);

Texture2D<uint>                    g_VisBuffer                : register(t0, space8);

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
StructuredBuffer<VisDrawRecord>    g_VisDrawRecords           : register(t1, space8);

struct GPUBindlessMaterialRecord {
    float4 BaseColor;
    float4 SecondaryColor;
    float4 PBRParams;
    float4 UVAndCoat;
    float4 ExtraMaterial;
    float4 SheenAndSSS;
    uint4  TextureIndices0;
    uint4  TextureIndices1AndMeta;
};
StructuredBuffer<GPUBindlessMaterialRecord> g_BindlessMaterials : register(t0, space9);

[numthreads(64, 1, 1)]
void CSBinClear(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx < KITE_VIS_BIN_TOTAL_SLOTS) {
        VisBinDispatchArg z;
        z.DispatchX = 0u;
        z.DispatchY = 1u;
        z.DispatchZ = 1u;
        z.Reserved = 0u;
        g_OutBinArgs[idx] = z;
    }
    if (idx < 16u) {
        uint val = 0u;
        if (idx == 0u) val = u_Bin.TileCountX;
        else if (idx == 1u) val = u_Bin.TileCountY;
        else if (idx == 2u) val = u_Bin.TileCountX * u_Bin.TileCountY;
        g_OutBinTelemetry[idx] = val;
    }
}

groupshared uint gs_FgCount;
groupshared uint gs_InvalidCount;
groupshared uint gs_FamilyMask;

[numthreads(KITE_VIS_BIN_TILE_SIZE, KITE_VIS_BIN_TILE_SIZE, 1)]
void CSBinClassify(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    if (gid.x >= u_Bin.TileCountX || gid.y >= u_Bin.TileCountY) {
        return;
    }
    if (gtid.x == 0u && gtid.y == 0u) {
        gs_FgCount = 0u;
        gs_InvalidCount = 0u;
        gs_FamilyMask = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    uint2 px = gid.xy * KITE_VIS_BIN_TILE_SIZE + gtid.xy;
    bool inBounds = (px.x < u_Bin.Width && px.y < u_Bin.Height);
    bool isEmptyPixel = false;

    if (inBounds) {
        uint packedVisID = g_VisBuffer.Load(int3(px, 0));
        uint visDrawPlus1 = packedVisID >> 7u;
        if (visDrawPlus1 == 0u) {
            isEmptyPixel = true;
        } else if ((packedVisID & 0x80000000u) != 0u) {
            InterlockedAdd(gs_FgCount, 1u);
            InterlockedOr(gs_FamilyMask, (1u << KITE_VIS_MAT_FAMILY_GENERIC));
        } else {
            uint drawIdx = visDrawPlus1 - 1u;
            if (drawIdx >= u_Bin.DrawRecordCount) {
                InterlockedAdd(gs_InvalidCount, 1u);
            } else {
                VisDrawRecord rec = g_VisDrawRecords[drawIdx];
                GPUBindlessMaterialRecord mat = g_BindlessMaterials[rec.MaterialIndex];
                uint fam = KiteClassifyVisMaterialFamily(rec.MaterialFlags, mat.TextureIndices1AndMeta.z);
                InterlockedAdd(gs_FgCount, 1u);
                InterlockedOr(gs_FamilyMask, (1u << fam));
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();

    uint fgCount = gs_FgCount;
    uint invCount = gs_InvalidCount;
    if (fgCount == 0u && invCount == 0u) {
        // Pure empty tile: emit clear pixel writes here and omit tile from resolve bins
        if (inBounds && isEmptyPixel) {
            bool writeScratchMask = (u_Bin.Flags & KITE_VIS_BIN_CLASSIFY_SCRATCH_ALPHA) != 0u;
            bool depthOwnerCheck = (u_Bin.Flags & KITE_VIS_BIN_CLASSIFY_DEPTH_CHECK) != 0u;
            bool writeReceivers = (u_Bin.Flags & KITE_VIS_BIN_CLASSIFY_WRITE_EMPTY) != 0u;
            bool writeReflection = (u_Bin.Flags & KITE_VIS_BIN_CLASSIFY_WRITE_REFL) != 0u;
            if (writeScratchMask) {
                out_HDRColor[px] = float4(0.0, 0.0, 0.0, 0.0);
            } else if (!depthOwnerCheck) {
                out_HDRColor[px] = float4(0.0, 0.0, 0.0, 1.0);
            }
            if (writeReceivers) {
                out_ReceiverNormal[px] = float4(0.0, 0.0, 0.0, 0.0);
                out_ReceiverMaterial[px] = float4(0.0, 0.0, 0.0, 0.0);
                out_ReceiverMotionValidity[px] = float4(0.0, 0.0, 0.0, -2.0);
                out_CorrespondenceID[px] = 0u;
            }
            if (writeReflection && !depthOwnerCheck) {
                out_ReflectionEnvironment[px] = float4(0.0, 0.0, 0.0, -1.0);
                out_ReflectionResponse[px] = float4(0.0, 0.0, 0.0, 1.0);
            }
            out_GBuffer2[px] = float4(0.0, 0.0, 0.0, 0.0);
        }
        if (gtid.x == 0u && gtid.y == 0u) {
            InterlockedAdd(g_OutBinTelemetry[7], 1u); // EmptySkyTiles
        }
        return;
    }

    if (gtid.x != 0u || gtid.y != 0u) {
        return;
    }

    InterlockedAdd(g_OutBinTelemetry[3], 1u); // ActiveForegroundTiles

    uint mask = gs_FamilyMask;
    uint lo = firstbitlow(mask);
    uint hi = firstbithigh(mask);
    bool singleFamily = (mask != 0u) && (lo == hi) && (lo < KITE_VIS_BIN_FAMILY_COUNT) && (invCount == 0u);

    uint targetSlot = KITE_VIS_BIN_GENERIC_SLOT;
    bool isHomogeneous = false;
    bool overflowedSpecialized = false;

    if (singleFamily) {
        uint specSlot = 0u;
        InterlockedAdd(g_OutBinArgs[lo].DispatchX, 1u, specSlot);
        if (specSlot < u_Bin.SpecializedBinCap && specSlot < u_Bin.TotalTileCapacity) {
            targetSlot = lo;
            isHomogeneous = true;
            uint packedTile = (gid.x & 0xFFFFu) | ((gid.y & 0xFFFFu) << 16u);
            g_OutTileLists[targetSlot * u_Bin.TotalTileCapacity + specSlot] = packedTile;
            InterlockedAdd(g_OutBinTelemetry[4], 1u); // HomogeneousTileCount
            InterlockedAdd(g_OutBinTelemetry[8u + targetSlot], 1u);
            return;
        }
        overflowedSpecialized = true;
    }

    // Mixed tile, Generic family (MaterialGraph / unfamiliar), or specialized bin cap overflow -> Generic slot 4
    uint genSlot = 0u;
    InterlockedAdd(g_OutBinArgs[KITE_VIS_BIN_GENERIC_SLOT].DispatchX, 1u, genSlot);
    if (genSlot < u_Bin.TotalTileCapacity) {
        uint packedTile = (gid.x & 0xFFFFu) | ((gid.y & 0xFFFFu) << 16u);
        g_OutTileLists[KITE_VIS_BIN_GENERIC_SLOT * u_Bin.TotalTileCapacity + genSlot] = packedTile;
    } else {
        InterlockedOr(g_OutBinTelemetry[15], KITE_VIS_BIN_TELEM_FLAG_OVERFLOW);
    }

    if (overflowedSpecialized || genSlot >= u_Bin.TotalTileCapacity) {
        InterlockedAdd(g_OutBinTelemetry[6], 1u); // OverflowTileCount
    } else {
        InterlockedAdd(g_OutBinTelemetry[5], 1u); // MixedFallbackTileCount
    }
    InterlockedAdd(g_OutBinTelemetry[8u + KITE_VIS_BIN_GENERIC_SLOT], 1u);
}

[numthreads(1, 1, 1)]
void CSBinFinalize() {
    uint totalTiles = u_Bin.TileCountX * u_Bin.TileCountY;
    uint flags = g_OutBinTelemetry[15];
    bool capExceeded = (totalTiles > u_Bin.TotalTileCapacity) || ((flags & KITE_VIS_BIN_TELEM_FLAG_OVERFLOW) != 0u);
    if (!capExceeded && g_OutBinArgs[KITE_VIS_BIN_GENERIC_SLOT].DispatchX > u_Bin.TotalTileCapacity) {
        capExceeded = true;
    }

    [unroll]
    for (uint s = 0u; s < KITE_VIS_BIN_FAMILY_COUNT; ++s) {
        uint c = min(g_OutBinArgs[s].DispatchX, min(u_Bin.SpecializedBinCap, u_Bin.TotalTileCapacity));
        g_OutBinArgs[s].DispatchX = capExceeded ? 0u : c;
        g_OutBinArgs[s].DispatchY = 1u;
        g_OutBinArgs[s].DispatchZ = 1u;
    }

    if (capExceeded) {
        g_OutBinArgs[KITE_VIS_BIN_GENERIC_SLOT].DispatchX = max(1u, u_Bin.TileCountX);
        g_OutBinArgs[KITE_VIS_BIN_GENERIC_SLOT].DispatchY = max(1u, u_Bin.TileCountY);
        g_OutBinArgs[KITE_VIS_BIN_GENERIC_SLOT].DispatchZ = 1u;
        g_OutBinTelemetry[15] = flags | KITE_VIS_BIN_TELEM_FLAG_OVERFLOW | KITE_VIS_BIN_TELEM_FLAG_GLOBAL_FALLBACK;
        if (g_OutBinTelemetry[6] == 0u) {
            g_OutBinTelemetry[6] = totalTiles;
        }
    } else {
        uint gc = min(g_OutBinArgs[KITE_VIS_BIN_GENERIC_SLOT].DispatchX, u_Bin.TotalTileCapacity);
        g_OutBinArgs[KITE_VIS_BIN_GENERIC_SLOT].DispatchX = gc;
        g_OutBinArgs[KITE_VIS_BIN_GENERIC_SLOT].DispatchY = 1u;
        g_OutBinArgs[KITE_VIS_BIN_GENERIC_SLOT].DispatchZ = 1u;
    }
}
