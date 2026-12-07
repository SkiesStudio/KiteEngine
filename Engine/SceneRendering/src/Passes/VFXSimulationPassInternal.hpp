#pragma once

#include "VFXSimulationPass.hpp"
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/VFXCompileQueue.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <algorithm>
#include <array>
#include <cstring>


namespace Kite::Passes::Detail {

        inline constexpr uint32_t kFrameSlotCount = 3u;
        inline constexpr uint32_t kThreadGroupSize = 64u;
        inline constexpr uint32_t kMaxInitialSlotUavSets = 64u;

        inline uint32_t NextPow2(uint32_t v, uint32_t minCap) {
            uint32_t cap = std::max(minCap, 1u);
            while (cap < v && cap < (1u << 28)) {
                cap *= 2u;
            }
            return std::max(cap, v);
        }

} // namespace Kite::Passes::Detail
