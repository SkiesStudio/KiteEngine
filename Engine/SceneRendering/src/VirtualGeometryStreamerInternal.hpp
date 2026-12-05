#pragma once

#include <Kite/VirtualGeometryStreamer.hpp>
#include <bit>
#include <cstdint>

namespace Kite::Detail::VG {
        struct VGPageRequestPushConstants {
            uint32_t MaxRequests = kVGPageRequestCapacity;
            uint32_t HashCapacity = kVGPageRequestHashCapacity;
            uint32_t FrameIndex = 0u;
            uint32_t SyntheticRequestCount = 0u;
        };
        static_assert(sizeof(VGPageRequestPushConstants) == 16,
                      "VGPageRequestPushConstants must be 16 bytes");

        struct VGPageFixupPushConstants {
            uint32_t CommandOffset = 0u;
            uint32_t CommandCount = 0u;
            uint32_t MaxPageTableEntries = kVGDefaultMaxPageTableEntries;
            uint32_t MaxGroupMaskWords = (kVGDefaultMaxGroupResidencyBits + 31u) / 32u;
        };
        static_assert(sizeof(VGPageFixupPushConstants) == 16,
                      "VGPageFixupPushConstants must be 16 bytes");

        struct VGStreamingCutPushConstants {
            uint32_t NodeCount = 0u;
            uint32_t PageTableBase = 0u;
            uint32_t HashMask = 0u;
            uint32_t MaxOutputs = 0u;
            float ErrorThreshold = 1.0f;
            uint32_t ClearOutputsOnly = 0u;
            uint32_t Pad0 = 0u;
            uint32_t Pad1 = 0u;
        };
        static_assert(sizeof(VGStreamingCutPushConstants) == 32,
                      "VGStreamingCutPushConstants must be 32 bytes");

        inline uint32_t NextPowerOfTwo(uint32_t v) {
            if (v <= 1u) return 1u;
            return std::bit_ceil(v);
        }
} // namespace Kite::Detail::VG
