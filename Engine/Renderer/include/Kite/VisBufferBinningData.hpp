#pragma once

#include <Kite/VisibilityBufferData.hpp>
#include <NRI.h>
#include <cstdint>

namespace Kite {

    inline constexpr uint32_t kVisBinTileSize                    = 8u;
    inline constexpr uint32_t kVisBinFamilyCount                 = 4u; // Documented max specialized built-in PBR families
    inline constexpr uint32_t kVisBinGenericSlot                 = 4u; // Slot 4 = generic fallback (mixed / MaterialGraph / overflow)
    inline constexpr uint32_t kVisBinTotalDispatchSlots          = 5u; // [0..3] specialized, [4] generic
    inline constexpr uint32_t kVisBinMaxShaderPermutations       = 5u; // 1 generic + 4 specialized resolve compute PSOs
    inline constexpr uint32_t kVisBinDefaultTileCapacity         = 65536u;

    inline constexpr uint32_t kVisBinClassifyFlagWriteEmptyClear   = 1u << 0;
    inline constexpr uint32_t kVisBinClassifyFlagHasPrevCorr       = 1u << 1;
    inline constexpr uint32_t kVisBinClassifyFlagScratchAlpha      = 1u << 2;
    inline constexpr uint32_t kVisBinClassifyFlagDepthOwnerCheck   = 1u << 3;
    inline constexpr uint32_t kVisBinClassifyFlagWriteReflection   = 1u << 4;

    inline constexpr uint32_t kVisBinTelemetryFlagOverflow       = 1u << 0;
    inline constexpr uint32_t kVisBinTelemetryFlagGlobalFallback = 1u << 1;

    inline constexpr uint32_t kVisResolveBinFlagBinnedDispatch   = 1u << 0;
    inline constexpr uint32_t kVisResolveBinFlagEnableWave       = 1u << 1;
    inline constexpr uint32_t kVisResolveBinFlagRecordWaveStats  = 1u << 2;

    enum class VisMaterialFamily : uint8_t {
        SolidColorPBR        = 0u, // shadingMode 3 or 4, no texture flags
        ProceduralPatternPBR = 1u, // shadingMode 0/1/2, no normal map / bindless textures
        StandardTexturedPBR  = 2u, // shadingMode 5 (discrete PBR textures)
        PackedORMTexturedPBR = 3u, // shadingMode 6 (packed ORM PBR textures)
        GenericFallback      = 4u  // Mixed tiles, MaterialGraph materials, or overflow
    };

    enum class VisResolveDispatchMode : uint8_t {
        Generic             = 0u,
        GenericWaveFastPath = 1u,
        TiledBinned         = 2u
    };

    struct alignas(16) VisBinConstants {
        uint32_t Width             = 0u;
        uint32_t Height            = 0u;
        uint32_t TileCountX        = 0u;
        uint32_t TileCountY        = 0u;

        uint32_t DrawRecordCount   = 0u;
        uint32_t SpecializedBinCap = kVisBinDefaultTileCapacity;
        uint32_t TotalTileCapacity = kVisBinDefaultTileCapacity;
        uint32_t Flags             = 0u;
    };
    static_assert(sizeof(VisBinConstants) == 32, "VisBinConstants must be 32 bytes");

    struct alignas(16) VisBinDispatchArg {
        uint32_t DispatchX = 0u;
        uint32_t DispatchY = 1u;
        uint32_t DispatchZ = 1u;
        uint32_t Reserved  = 0u;
    };
    static_assert(sizeof(VisBinDispatchArg) == 16, "VisBinDispatchArg must be 16 bytes");
    static_assert(sizeof(VisBinDispatchArg) >= sizeof(nri::DispatchDesc), "VisBinDispatchArg must hold nri::DispatchDesc");

    struct alignas(16) VisResolveBinPushConstants {
        uint32_t FamilySlot     = kVisBinGenericSlot;
        uint32_t TileListOffset = 0u;
        uint32_t ModeFlags      = 0u;
        uint32_t TileCapacity   = 0u;
    };
    static_assert(sizeof(VisResolveBinPushConstants) == 16, "VisResolveBinPushConstants must be 16 bytes");

    struct VisBinTelemetry {
        uint32_t TileCountX                = 0u;
        uint32_t TileCountY                = 0u;
        uint32_t TotalTiles                = 0u;
        uint32_t ActiveForegroundTiles     = 0u;
        uint32_t HomogeneousTileCount      = 0u;
        uint32_t MixedFallbackTileCount    = 0u;
        uint32_t OverflowTileCount         = 0u;
        uint32_t EmptySkyTiles             = 0u;
        uint32_t FamilyTileCounts[kVisBinTotalDispatchSlots]{};
        uint32_t WaveFastPathExecutions    = 0u;
        uint32_t WaveSlowFallbackExecutions = 0u;
        uint32_t Flags                     = 0u;

        bool operator==(const VisBinTelemetry&) const = default;
    };
    static_assert(sizeof(VisBinTelemetry) == 64, "VisBinTelemetry must be 64 bytes");

    inline const char* VisMaterialFamilyName(VisMaterialFamily fam) {
        switch (fam) {
            case VisMaterialFamily::SolidColorPBR:        return "SolidColorPBR";
            case VisMaterialFamily::ProceduralPatternPBR: return "ProceduralPatternPBR";
            case VisMaterialFamily::StandardTexturedPBR:  return "StandardTexturedPBR";
            case VisMaterialFamily::PackedORMTexturedPBR: return "PackedORMTexturedPBR";
            default:                                      return "GenericFallback";
        }
    }

    inline VisMaterialFamily ClassifyVisMaterialFamilyCPU(uint32_t recMaterialFlags, uint32_t packedMeta) {
        if ((recMaterialFlags & kVisMaterialFlagMaterialGraph) != 0u) {
            return VisMaterialFamily::GenericFallback;
        }
        const uint32_t shadingMode = (packedMeta >> 8u) & 0xFFu;
        const uint32_t texFlags = ((packedMeta >> 16u) & 0xFFFFu) | recMaterialFlags;
        const uint32_t anyTexMask =
            kVisMaterialFlagHasAlbedoTex | kVisMaterialFlagHasNormalTex |
            kVisMaterialFlagHasRoughTex | kVisMaterialFlagHasMetalTex |
            kVisMaterialFlagHasAOTex | kVisMaterialFlagHasEmissiveTex |
            kVisMaterialFlagPackedORM;

        if ((shadingMode == 3u || shadingMode == 4u) && (texFlags & anyTexMask) == 0u) {
            return VisMaterialFamily::SolidColorPBR;
        }
        if (shadingMode <= 2u && (texFlags & anyTexMask) == 0u) {
            return VisMaterialFamily::ProceduralPatternPBR;
        }
        if (shadingMode == 5u) {
            return VisMaterialFamily::StandardTexturedPBR;
        }
        if (shadingMode == 6u) {
            return VisMaterialFamily::PackedORMTexturedPBR;
        }
        return VisMaterialFamily::GenericFallback;
    }

    // =========================================================================
    // M37B-A0.1: VisDeferredLighting 8x8 Shading-Tile Binning Contracts
    // =========================================================================
    inline constexpr uint32_t kVisDeferredBinSlotSimple     = 0u;
    inline constexpr uint32_t kVisDeferredBinSlotExtended   = 1u;
    inline constexpr uint32_t kVisDeferredBinTotalSlots     = 2u;
    inline constexpr uint32_t kVisDeferredDefaultTileCapacity = kVisBinDefaultTileCapacity;

    inline constexpr uint32_t kVisDeferredClassifyFlagWriteEmptyClear       = 1u << 0;
    inline constexpr uint32_t kVisDeferredClassifyFlagScratchAlpha          = 1u << 1;
    inline constexpr uint32_t kVisDeferredClassifyFlagDepthOwnerCheck       = 1u << 2;
    inline constexpr uint32_t kVisDeferredClassifyFlagWriteReflection       = 1u << 3;
    inline constexpr uint32_t kVisDeferredClassifyFlagForceExtendedGlobal   = 1u << 4;
    inline constexpr uint32_t kVisDeferredClassifyFlagCheckInstanceChannels = 1u << 5;

    inline constexpr uint32_t kVisDeferredTelemFlagOverflow       = 1u << 0;
    inline constexpr uint32_t kVisDeferredTelemFlagGlobalFallback = 1u << 1;
    inline constexpr uint32_t kVisDeferredTelemFlagWaveFastPath   = 1u << 2;

    struct alignas(16) VisDeferredBinConstants {
        uint32_t Width             = 0u;
        uint32_t Height            = 0u;
        uint32_t TileCountX        = 0u;
        uint32_t TileCountY        = 0u;

        uint32_t DrawRecordCount   = 0u;
        uint32_t TotalTileCapacity = kVisDeferredDefaultTileCapacity;
        uint32_t Flags             = 0u;
        uint32_t Reserved          = 0u;
    };
    static_assert(sizeof(VisDeferredBinConstants) == 32, "VisDeferredBinConstants must be 32 bytes");

    struct alignas(16) VisDeferredLightPushConstants {
        uint32_t TileListOffset = 0u;
        uint32_t TileCapacity   = 0u;
        uint32_t ModeFlags      = 0u;
        uint32_t Reserved       = 0u;
    };
    static_assert(sizeof(VisDeferredLightPushConstants) == 16, "VisDeferredLightPushConstants must be 16 bytes");

    struct VisDeferredTileTelemetry {
        uint32_t TileCountX    = 0u;
        uint32_t TileCountY    = 0u;
        uint32_t TotalTiles    = 0u;
        uint32_t SimpleTiles   = 0u;
        uint32_t ExtendedTiles = 0u;
        uint32_t SkippedTiles  = 0u;
        uint32_t OverflowTiles = 0u;
        uint32_t Flags         = 0u;

        bool operator==(const VisDeferredTileTelemetry&) const = default;
    };
    static_assert(sizeof(VisDeferredTileTelemetry) == 32, "VisDeferredTileTelemetry must be 32 bytes");

    enum class VisDeferredTileBin : uint8_t {
        Skipped           = 0u,
        SimpleStandardPBR = 1u,
        FullExtended      = 2u
    };

    inline VisDeferredTileBin ClassifyVisDeferredTileCPU(bool hasForeground,
                                                         bool hasExtendedShadingModel,
                                                         bool hasCustomLightChannelInstance,
                                                         bool forceExtendedGlobal) {
        if (!hasForeground) {
            return VisDeferredTileBin::Skipped;
        }
        if (forceExtendedGlobal || hasExtendedShadingModel || hasCustomLightChannelInstance) {
            return VisDeferredTileBin::FullExtended;
        }
        return VisDeferredTileBin::SimpleStandardPBR;
    }

} // namespace Kite
