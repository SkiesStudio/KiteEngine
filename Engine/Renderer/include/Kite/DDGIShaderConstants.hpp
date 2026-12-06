#pragma once

#include <cstdint>
#include <glm/glm.hpp>

namespace Kite::DDGIContract {

    inline constexpr uint32_t MaxCascades = 3u;
    inline constexpr uint32_t MaxBatchProbes = 32u;

    // Shared 512-byte (CBV aligned) DDGI uniform contract shared between C++ and HLSL.
    struct alignas(256) DDGIShaderConstants {
        glm::vec4 ScreenSize{};      // View width, height, 1/width, 1/height
        glm::vec4 AtlasSize{};       // IrradW, IrradH, DistW, DistH
        glm::vec4 GridDimensions{};  // x, y, z per-cascade dims, w = probesPerCascade
        glm::vec4 GridOrigin{};      // Cascade 0 xyz world origin, w = atlasCols
        glm::vec4 GridSpacing{};     // Cascade 0 xyz spacing, w = Cascade 0 maxRayDistance
        glm::vec4 Params{};          // x = energyMultiplier, y = hysteresis, z = viewBias, w = normalBias
        glm::vec4 UpdateParams{};    // x = startProbeIndex, y = updateCount, z = captureCols, w = captureFaceRes
        glm::vec4 Flags{};           // x = samplingEnabled, y = hasHistoryForMultiBounce, z = fullResetAll, w = atlasRows
        glm::vec4 ClipParams{ 0.05f, 100.0f, 1.0f, 0.0f }; // x = captureNear, y = captureFar, z = cascadeCount, w = featureFlags (bit0=reloc, bit1=classify)
        glm::vec4 CaptureShadowDepth{}; // World-space plane for sampling the main-view CSM atlas
        glm::vec4 CascadeOrigin[MaxCascades]{};       // xyz = snapped world origin, w = cascade maxRayDist
        glm::vec4 CascadeSpacing[MaxCascades]{};      // xyz = cascade spacing, w = blendFraction
        glm::vec4 CascadeScrollOffset[MaxCascades]{}; // xyz = positive toroidal scroll offset in [0, dims-1], w = cascadeValid (1.0/0.0)
        glm::vec4 RelocationParams{ 0.25f, 0.45f, 0.0f, 0.0f }; // x = minFrontfaceDist, y = maxOffsetFraction, z = resetMaskBits, w = totalAtlasProbes
        glm::uvec4 UpdateBatchPacked[MaxBatchProbes / 4u]{};   // 32 packed slots: [0..15]=globalProbeIdx, [16..17]=cascadeIdx, [18]=resetSlot
        glm::vec4 CascadeScrollDelta[MaxCascades]{};  // xyz = signed cell delta this frame, w = 1.0 if cascade c full reset/teleport
        glm::vec4 Reserved[1]{};     // Padding to 512 bytes (32 * 16B)
    };
    static_assert(sizeof(DDGIShaderConstants) == 512, "DDGIShaderConstants must be 512 bytes aligned!");

} // namespace Kite::DDGIContract
