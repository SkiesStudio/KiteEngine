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

        /// Inspects bound MaterialGraph texture requests for a candidate Height/Displacement slot.
        inline uint32_t FindGraphCandidateHeightTexIdx(std::span<const TextureRequest> reqs,
                                                       const uint32_t* header,
                                                       size_t headerSlots) {
            if (!header || headerSlots == 0u) return 0u;
            uint32_t candHeightIdx = 0u;
            auto containsHeightHint = [](std::string_view text) -> bool {
                if (text.empty()) return false;
                std::string low(text);
                std::transform(low.begin(), low.end(), low.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                return low.find("height") != std::string::npos || low.find("disp") != std::string::npos;
            };
            for (const auto& req : reqs) {
                const uint32_t slot = std::min<uint32_t>(req.Address.RegisterIndex, static_cast<uint32_t>(headerSlots - 1u));
                if (header[slot] >= 4u && (containsHeightHint(req.SlotName) || containsHeightHint(req.ResourceName))) {
                    candHeightIdx = header[slot];
                }
            }
            return candHeightIdx;
        }

        /// Checks whether a compiled MaterialGraph has resource warnings not satisfied by MaterialInstance overrides.
        inline bool HasUnresolvedGraphResourceWarnings(const MaterialGraphReadyGeneration& gen,
                                                      std::span<const RenderGraphTextureOverride> texOverrides,
                                                      std::span<const RenderProceduralTextureOverride> procOverrides) {
            if (gen.Resources.Warnings.empty()) return false;
            for (const auto& w : gen.Resources.Warnings) {
                if (w.Code != "MG_TEXTURE_FALLBACK" || w.NodeID == 0ull) {
                    return true;
                }
                bool overridden = false;
                for (const auto& gt : gen.Program.Graph.Textures) {
                    if (gt.NodeID != w.NodeID) continue;
                    for (const auto& tov : texOverrides) {
                        if (!tov.ParameterName.empty() && !tov.TexturePath.empty() &&
                            (tov.ParameterName == gt.ParameterName ||
                             tov.ParameterName == gt.SlotName ||
                             tov.ParameterName == gt.TextureSymbol)) {
                            overridden = true;
                            break;
                        }
                    }
                    if (overridden) break;
                    for (const auto& pov : procOverrides) {
                        if (pov.Texture && pov.Texture->IsValid() && !pov.SlotName.empty() &&
                            (pov.SlotName == gt.SlotName || pov.SlotName == gt.TextureSymbol ||
                             pov.SlotName == gt.ParameterName)) {
                            overridden = true;
                            break;
                        }
                    }
                    if (overridden) break;
                }
                if (!overridden) return true;
            }
            return false;
        }

} // namespace Kite::Passes::Detail
