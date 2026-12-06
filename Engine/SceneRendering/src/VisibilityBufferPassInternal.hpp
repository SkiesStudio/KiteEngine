#pragma once

#include <Kite/VisibilityBufferPass.hpp>
#include <Kite/VisBufferInlineShaders.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/JobSystem.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_set>


namespace Kite::Detail {

        inline uint64_t MakeRasterPSOKey(nri::Format depthFormat, CullMode cullMode, bool reverseWinding, bool indirectLookupStream) {
            uint64_t key = static_cast<uint64_t>(depthFormat);
            key |= (static_cast<uint64_t>(cullMode) << 16u);
            key |= (static_cast<uint64_t>(reverseWinding ? 1u : 0u) << 24u);
            key |= (static_cast<uint64_t>(indirectLookupStream ? 1u : 0u) << 25u);
            return key;
        }

        inline uint64_t MakeMeshRasterPSOKey(nri::Format depthFormat, CullMode cullMode, bool reverseWinding) {
            uint64_t key = static_cast<uint64_t>(depthFormat);
            key |= (static_cast<uint64_t>(cullMode) << 16u);
            key |= (static_cast<uint64_t>(reverseWinding ? 1u : 0u) << 24u);
            return key;
        }

} // namespace Kite::Detail
