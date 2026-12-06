#ifndef KITE_VIS_BUFFER_BINNING_COMMON_HLSLI
#define KITE_VIS_BUFFER_BINNING_COMMON_HLSLI

// Byte-locked HLSL mirror of Engine/Renderer/include/Kite/VisBufferBinningData.hpp

#define KITE_VIS_BIN_TILE_SIZE              8u
#define KITE_VIS_BIN_FAMILY_COUNT           4u
#define KITE_VIS_BIN_GENERIC_SLOT           4u
#define KITE_VIS_BIN_TOTAL_SLOTS            5u

#define KITE_VIS_BIN_CLASSIFY_WRITE_EMPTY   1u
#define KITE_VIS_BIN_CLASSIFY_PREV_CORR     2u
#define KITE_VIS_BIN_CLASSIFY_SCRATCH_ALPHA 4u
#define KITE_VIS_BIN_CLASSIFY_DEPTH_CHECK   8u
#define KITE_VIS_BIN_CLASSIFY_WRITE_REFL    16u

#define KITE_VIS_BIN_TELEM_FLAG_OVERFLOW        1u
#define KITE_VIS_BIN_TELEM_FLAG_GLOBAL_FALLBACK 2u

#define KITE_VIS_RESOLVE_BIN_FLAG_BINNED        1u
#define KITE_VIS_RESOLVE_BIN_FLAG_WAVE          2u
#define KITE_VIS_RESOLVE_BIN_FLAG_WAVE_STATS    4u

#define KITE_VIS_MAT_FAMILY_SOLID           0u
#define KITE_VIS_MAT_FAMILY_PROCEDURAL      1u
#define KITE_VIS_MAT_FAMILY_TEX_PBR         2u
#define KITE_VIS_MAT_FAMILY_PACKED_ORM      3u
#define KITE_VIS_MAT_FAMILY_GENERIC         4u

struct VisBinConstants {
    uint Width;
    uint Height;
    uint TileCountX;
    uint TileCountY;

    uint DrawRecordCount;
    uint SpecializedBinCap;
    uint TotalTileCapacity;
    uint Flags;
};

struct VisBinDispatchArg {
    uint DispatchX;
    uint DispatchY;
    uint DispatchZ;
    uint Reserved;
};

struct VisResolveBinPushConstants {
    uint FamilySlot;
    uint TileListOffset;
    uint ModeFlags;
    uint TileCapacity;
};

struct VisBinTelemetry {
    uint TileCountX;
    uint TileCountY;
    uint TotalTiles;
    uint ActiveForegroundTiles;
    uint HomogeneousTileCount;
    uint MixedFallbackTileCount;
    uint OverflowTileCount;
    uint EmptySkyTiles;
    uint FamilyTileCounts0;
    uint FamilyTileCounts1;
    uint FamilyTileCounts2;
    uint FamilyTileCounts3;
    uint FamilyTileCounts4;
    uint WaveFastPathExecutions;
    uint WaveSlowFallbackExecutions;
    uint Flags;
};

uint KiteClassifyVisMaterialFamily(uint recMaterialFlags, uint packedMeta) {
    // 2u = kVisMaterialFlagMaterialGraph
    if ((recMaterialFlags & 2u) != 0u) {
        return KITE_VIS_MAT_FAMILY_GENERIC;
    }
    uint shadingMode = (packedMeta >> 8u) & 0xFFu;
    uint texFlags = ((packedMeta >> 16u) & 0xFFFFu) | recMaterialFlags;
    // Texture bits: 8 | 16 | 32 | 64 | 128 | 256 | 512 = 1016 (0x3F8u)
    uint anyTexMask = 0x3F8u;

    if ((shadingMode == 3u || shadingMode == 4u) && (texFlags & anyTexMask) == 0u) {
        return KITE_VIS_MAT_FAMILY_SOLID;
    }
    if (shadingMode <= 2u && (texFlags & anyTexMask) == 0u) {
        return KITE_VIS_MAT_FAMILY_PROCEDURAL;
    }
    if (shadingMode == 5u) {
        return KITE_VIS_MAT_FAMILY_TEX_PBR;
    }
    if (shadingMode == 6u) {
        return KITE_VIS_MAT_FAMILY_PACKED_ORM;
    }
    return KITE_VIS_MAT_FAMILY_GENERIC;
}

// =========================================================================
// M37B-A0.1: VisDeferredLighting 8x8 Shading-Tile Binning Contracts
// =========================================================================
#define KITE_VIS_DEFERRED_BIN_SLOT_SIMPLE     0u
#define KITE_VIS_DEFERRED_BIN_SLOT_EXTENDED   1u
#define KITE_VIS_DEFERRED_BIN_TOTAL_SLOTS     2u

#define KITE_VIS_DEFERRED_CLASSIFY_WRITE_EMPTY    1u
#define KITE_VIS_DEFERRED_CLASSIFY_SCRATCH_ALPHA  2u
#define KITE_VIS_DEFERRED_CLASSIFY_DEPTH_CHECK    4u
#define KITE_VIS_DEFERRED_CLASSIFY_WRITE_REFL     8u
#define KITE_VIS_DEFERRED_CLASSIFY_FORCE_EXTENDED 16u
#define KITE_VIS_DEFERRED_CLASSIFY_CHECK_CHANNELS 32u

#define KITE_VIS_DEFERRED_TELEM_FLAG_OVERFLOW        1u
#define KITE_VIS_DEFERRED_TELEM_FLAG_GLOBAL_FALLBACK 2u
#define KITE_VIS_DEFERRED_TELEM_FLAG_WAVE_FAST_PATH  4u

struct VisDeferredBinConstants {
    uint Width;
    uint Height;
    uint TileCountX;
    uint TileCountY;

    uint DrawRecordCount;
    uint TotalTileCapacity;
    uint Flags;
    uint Reserved;
};

struct VisDeferredLightPushConstants {
    uint TileListOffset;
    uint TileCapacity;
    uint ModeFlags;
    uint Reserved;
};

#endif
