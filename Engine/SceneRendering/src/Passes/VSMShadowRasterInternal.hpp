#pragma once

#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/VirtualShadowMapData.hpp>

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace Kite::Passes::Detail {

    inline constexpr uint32_t kVSMInstMatFlagGraphWPO  = 0x40000000u;
    inline constexpr uint32_t kVSMInstMatFlagDisplaced = 0x20000000u;

    struct alignas(16) VSMSWRasterPushConstants {
        uint32_t PoolDim = kVSMPhysicalPoolDim;
        uint32_t PageSizeTexels = kVSMPageSizeTexels;
        uint32_t TilesPerAxis = kVSMPhysicalPoolTilesPerAxis;
        uint32_t MaxSWBins = kVSMMaxTileBins;
    };
    static_assert(sizeof(VSMSWRasterPushConstants) == 16u, "VSMSWRasterPushConstants must be 16 bytes");

    struct alignas(16) VSMFinalizePageTablePush {
        uint32_t EntryCount = 0u;
        uint32_t ValidBit = kVSMPageFlagValid;
        uint32_t DirtyBit = kVSMPageFlagDirty;
        uint32_t Pad0 = 0u;
    };
    static_assert(sizeof(VSMFinalizePageTablePush) == 16u, "VSMFinalizePageTablePush must be 16 bytes");

    struct alignas(16) VSMHWRasterPushConstants {
        uint32_t PoolDim = kVSMPhysicalPoolDim;
        uint32_t PageSizeTexels = kVSMPageSizeTexels;
        uint32_t TilesPerAxis = kVSMPhysicalPoolTilesPerAxis;
        uint32_t MaxHWBins = kVSMMaxTileBins;
        uint32_t TimeSecBits = 0u;
        uint32_t Flags = 0u;
        uint32_t Pad0 = 0u;
        uint32_t Pad1 = 0u;
    };
    static_assert(sizeof(VSMHWRasterPushConstants) == 32u, "VSMHWRasterPushConstants must be 32 bytes");

    inline uint32_t PackShaderTimeBits(float seconds) noexcept {
        const float safe = std::isfinite(seconds) ? seconds : 0.0f;
        uint32_t bits = 0u;
        std::memcpy(&bits, &safe, sizeof(bits));
        return bits;
    }

    inline bool MaterialWantsVSMDisplacement(const RHI::RHIMaterial& mat) noexcept {
        const auto& d = mat.GetDesc();
        const bool wantsTess = (d.ReliefMode == MaterialReliefMode::NaniteTessellation) ||
                               (d.ReliefMode == MaterialReliefMode::Auto && d.DisplacementMagnitude > 1e-5f);
        if (!wantsTess || d.DisplacementMagnitude <= 1e-5f) {
            return false;
        }
        return d.UseHeightMap || d.PackORMHeightInAlpha ||
               mat.HasTexture(RHI::RHITextureSlot::Height) ||
               mat.HasTexture(RHI::RHITextureSlot::Roughness);
    }

    inline uint32_t FindVSMGraphHeightTexIdx(const std::vector<TextureRequest>& reqs,
                                             const uint32_t* header,
                                             size_t headerSlots) {
        if (!header || headerSlots == 0u) return 0u;
        uint32_t candIdx = 0u;
        auto hasHint = [](std::string_view text) -> bool {
            if (text.empty()) return false;
            std::string low(text);
            std::transform(low.begin(), low.end(), low.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return low.find("height") != std::string::npos || low.find("disp") != std::string::npos;
        };
        for (const auto& req : reqs) {
            const uint32_t slot = std::min<uint32_t>(req.Address.RegisterIndex, static_cast<uint32_t>(headerSlots - 1u));
            if (header[slot] >= 4u && (hasHint(req.SlotName) || hasHint(req.ResourceName))) {
                candIdx = header[slot];
            }
        }
        return candIdx;
    }

    inline uint64_t ComputeSpace9CasterMaterialGen(const RHI::RHIMaterial& mat, bool isDisplaced) noexcept {
        const auto& d = mat.GetDesc();
        const uint32_t alphaBits = std::bit_cast<uint32_t>(d.AlphaCutoff);
        const uint32_t baseR = std::bit_cast<uint32_t>(d.BaseColor.r);
        const uint32_t baseA = std::bit_cast<uint32_t>(d.BaseColor.a);
        const uint32_t uvSx = std::bit_cast<uint32_t>(d.UVScale.x);
        const uint32_t uvSy = std::bit_cast<uint32_t>(d.UVScale.y);
        const uint32_t uvOx = std::bit_cast<uint32_t>(d.UVOffset.x);
        const uint32_t uvOy = std::bit_cast<uint32_t>(d.UVOffset.y);
        const uint32_t dispBits = std::bit_cast<uint32_t>(d.DisplacementMagnitude);
        const uint32_t centerBits = std::bit_cast<uint32_t>(d.DisplacementCenter);
        uint64_t h = static_cast<uint64_t>(d.SurfaceType) ^
                     (static_cast<uint64_t>(d.ShadingModel) << 8u) ^
                     (static_cast<uint64_t>(d.ReliefMode) << 12u) ^
                     (static_cast<uint64_t>(alphaBits) << 16u) ^
                     (isDisplaced ? (1ull << 63u) : 0ull);
        h ^= (static_cast<uint64_t>(baseR) * 0x9E3779B97F4A7C15ull) ^
             (static_cast<uint64_t>(baseA) * 0xBF58476D1CE4E5B9ull) ^
             (static_cast<uint64_t>(uvSx ^ uvSy) * 0x94D049BB133111EBull) ^
             (static_cast<uint64_t>(dispBits) * 0xD6E8FEB86659FD93ull) ^
             (static_cast<uint64_t>(centerBits) * 0xA5A3564E27F8862Dull) ^
             static_cast<uint64_t>(uvOx ^ uvOy);
        return h == 0ull ? 1ull : h;
    }

} // namespace Kite::Passes::Detail
