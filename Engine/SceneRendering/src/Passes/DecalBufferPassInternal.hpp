#pragma once

#include "DecalBufferPass.hpp"
#include "PassShaderUtils.hpp"
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <Kite/FileSystem.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/RHI/RHIMaterial.hpp>

#include <algorithm>
#include <array>
#include <cstring>


namespace Kite::Passes::Detail {

        inline uint32_t HashDecalCorrespondenceSeed(const RenderDecalVolume& d, uint32_t fallbackIdx) {
            const uint64_t stableUuid = static_cast<uint64_t>(d.StableUUID);
            uint64_t h = (stableUuid != 0ull)
                ? stableUuid
                : (static_cast<uint64_t>(d.EntityID) | (static_cast<uint64_t>(fallbackIdx + 1u) << 32u));
            h ^= (h >> 33u);
            h *= 0xff51afd7ed558ccduLL;
            h ^= (h >> 33u);
            h *= 0xc4ceb9fe1a85ec53uLL;
            h ^= (h >> 33u);
            const uint32_t out = static_cast<uint32_t>(h ^ (h >> 32u));
            return out != 0u ? out : 1u;
        }

} // namespace Kite::Passes::Detail
