#pragma once

#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/VirtualShadowMapData.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace Kite::Passes::Detail {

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

    inline uint64_t ComputeCutoutMaterialGen(const RHI::RHIMaterial& mat) noexcept {
        const auto& d = mat.GetDesc();
        const uint32_t alphaBits = std::bit_cast<uint32_t>(d.AlphaCutoff);
        const uint32_t baseR = std::bit_cast<uint32_t>(d.BaseColor.r);
        const uint32_t baseA = std::bit_cast<uint32_t>(d.BaseColor.a);
        const uint32_t uvSx = std::bit_cast<uint32_t>(d.UVScale.x);
        const uint32_t uvSy = std::bit_cast<uint32_t>(d.UVScale.y);
        const uint32_t uvOx = std::bit_cast<uint32_t>(d.UVOffset.x);
        const uint32_t uvOy = std::bit_cast<uint32_t>(d.UVOffset.y);
        uint64_t h = static_cast<uint64_t>(d.SurfaceType) ^
                     (static_cast<uint64_t>(d.ShadingModel) << 8u) ^
                     (static_cast<uint64_t>(alphaBits) << 16u);
        h ^= (static_cast<uint64_t>(baseR) * 0x9E3779B97F4A7C15ull) ^
             (static_cast<uint64_t>(baseA) * 0xBF58476D1CE4E5B9ull) ^
             (static_cast<uint64_t>(uvSx ^ uvSy) * 0x94D049BB133111EBull) ^
             static_cast<uint64_t>(uvOx ^ uvOy);
        return h == 0ull ? 1ull : h;
    }

} // namespace Kite::Passes::Detail
