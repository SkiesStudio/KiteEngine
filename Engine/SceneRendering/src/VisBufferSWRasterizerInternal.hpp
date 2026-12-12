#pragma once

#include <Kite/VisBufferSWRasterizer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace Kite::Detail {
    // Match the indirect layout in BVHTraverseLevel. At the maximum draw
    // budget this needs 8192 rows, with at most 63 padded groups at the end.
    inline void DispatchRasterGroups(RHI::RHICommandBuffer& commands, uint32_t count) {
        if (count > 65535u) commands.Dispatch(64u, 1u + (count - 1u) / 64u, 1u);
        else if (count) commands.Dispatch(count, 1u, 1u);
    }

    inline uint32_t RasterGroupLimit(const VisBufferSWDispatchInputs& in) {
        if (!in.UseIndirectQueue) return in.ClusterCount;
        const auto capacity = in.SWClusterQueue->GetSize() / sizeof(uint32_t);
        return uint32_t(std::min<uint64_t>(capacity, in.ClusterCount ? in.ClusterCount : UINT32_MAX));
    }
}

