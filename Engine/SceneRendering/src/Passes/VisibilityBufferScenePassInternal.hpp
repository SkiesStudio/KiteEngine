#pragma once

#include "VisibilityBufferScenePass.hpp"
#include <Kite/RenderFrameBlackboard.hpp>
#include "EnvironmentCoordinator.hpp"
#include "ForwardOpaquePass.hpp"
#include "ShadowPass.hpp"
#include <Kite/ClusterLightCuller.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/LODSelection.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/VisBufferInlineShaders.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>

#include <algorithm>
#include <cmath>


namespace Kite::Passes::Detail {
    using namespace Kite::RHI;

        inline uint32_t BucketIndexForSurfaceAndCull(SurfaceType surf, CullMode cull) {
            const uint32_t cullIdx = (cull == CullMode::Back) ? 1u : ((cull == CullMode::Front) ? 2u : 0u);
            return (surf == SurfaceType::Cutout) ? (3u + cullIdx) : cullIdx;
        }

        inline bool IsCutoutBucket(uint32_t bucketIdx) {
            return bucketIdx >= 3u;
        }

        inline CullMode CullModeForBucketIndex(uint32_t idx) {
            const uint32_t c = idx % 3u;
            if (c == 1u) return CullMode::Back;
            if (c == 2u) return CullMode::Front;
            return CullMode::None;
        }

        inline uint64_t HashBindlessMaterialContent(const GPUBindlessMaterialRecord& rec,
                                                    const GPUMaterialReliefRecord& relief = {}) {
            // Hash first 124 bytes (excluding TextureIndices1AndMeta.w which carries slot generation) + relief record.
            const auto* bytes = reinterpret_cast<const uint8_t*>(&rec);
            uint64_t h = 14695981039346656037ull;
            for (size_t i = 0u; i < 124u; ++i) {
                h ^= bytes[i];
                h *= 1099511628211ull;
            }
            const auto* rbytes = reinterpret_cast<const uint8_t*>(&relief);
            for (size_t i = 0u; i < sizeof(GPUMaterialReliefRecord); ++i) {
                h ^= rbytes[i];
                h *= 1099511628211ull;
            }
            return h;
        }

        inline bool BindlessMaterialContentEquals(const GPUBindlessMaterialRecord& a,
                                                   const GPUBindlessMaterialRecord& b,
                                                   const GPUMaterialReliefRecord& ra = {},
                                                   const GPUMaterialReliefRecord& rb = {}) {
            return std::memcmp(&a, &b, 124u) == 0 &&
                   std::memcmp(&ra, &rb, sizeof(GPUMaterialReliefRecord)) == 0;
        }

        inline uint64_t HashGraphParamContent(uint32_t layoutHash32, std::span<const uint8_t> bytes) {
            uint64_t h = 14695981039346656037ull ^ static_cast<uint64_t>(layoutHash32);
            for (uint8_t b : bytes) {
                h ^= b;
                h *= 1099511628211ull;
            }
            return h;
        }

} // namespace Kite::Passes::Detail
