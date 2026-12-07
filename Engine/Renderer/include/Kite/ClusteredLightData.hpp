#pragma once

#include <Kite/FroxelShaderConstants.hpp>
#include <Kite/LightingService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <tuple>
#include <vector>

namespace Kite {

    inline constexpr uint32_t kClusterTileSizePx                 = 64u;
    inline constexpr uint32_t kClusterDepthSlices                = 24u;
    inline constexpr uint32_t kClusterMaxClusters                = 65536u;
    inline constexpr uint32_t kClusterMaxLights                  = 1024u;
    inline constexpr uint32_t kClusterDefaultMaxLightsPerCluster = 64u;
    inline constexpr uint32_t kClusterDefaultMaxTotalIndices     = 131072u;

    inline constexpr uint32_t kClusterLightTypeDirectional       = 0u;
    inline constexpr uint32_t kClusterLightTypePoint             = 1u;
    inline constexpr uint32_t kClusterLightTypeSpot              = 2u;
    inline constexpr uint32_t kClusterLightTypeRect              = 3u;

    inline constexpr uint32_t kClusterModeEnabled                = 1u << 0;
    inline constexpr uint32_t kClusterModeOverflowFallback       = 1u << 1;
    inline constexpr uint32_t kClusterModeDepthActiveMask        = 1u << 2;
    inline constexpr uint32_t kClusterModeDisableTelemetry       = 1u << 3;

    inline constexpr uint32_t kClusterFlagPerClusterOverflow     = 1u << 0;
    inline constexpr uint32_t kClusterFlagGlobalPoolOverflow     = 1u << 1;

    inline constexpr uint32_t kClusterInvalidShadowSlot          = 0xFFFFFFFFu;
    inline constexpr uint32_t kClusterNoOverflow                 = 0xFFFFFFFFu;

    struct alignas(16) ClusterLightHeader {
        glm::vec4 ViewCol0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 ViewCol1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 ViewCol2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 ViewCol3{ 0.0f, 0.0f, 0.0f, 1.0f };

        glm::vec4 InvProjCol0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 InvProjCol1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 InvProjCol2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 InvProjCol3{ 0.0f, 0.0f, 0.0f, 1.0f };

        glm::uvec4 GridDims{ 1u, 1u, 1u, kClusterTileSizePx }; // nx, ny, nz, tileSizePx
        glm::vec4  ViewportAndDepth{ 1.0f, 1.0f, 0.1f, 1000.0f }; // width, height, nearZ, farZ
        glm::vec4  DepthSliceParams{ 1.0f, 0.0f, 0.0f, 0.0f }; // logRatio, isOrtho, vpOriginX, vpOriginY
        glm::uvec4 LightAndMode{ 0u, 0u, 0u, 0u }; // totalLightCount, modeFlags, globalDirCount, gridGeneration
        glm::uvec4 CapacityParams{ kClusterDefaultMaxLightsPerCluster, kClusterDefaultMaxTotalIndices, kClusterMaxLights, 1u };
        glm::uvec4 Reserved[3]{};
    };
    static_assert(sizeof(ClusterLightHeader) == 256, "ClusterLightHeader must be 256 bytes");

    struct alignas(16) ClusteredLightRecord {
        glm::vec4  PositionAndRange{ 0.0f };      // xyz = worldPos (or dir for Directional), w = radius/range
        glm::vec4  DirectionAndIntensity{ 0.0f }; // xyz = normalized dir, w = scaled intensity (signed for Rect two-sided)
        glm::vec4  ColorAndParam0{ 0.0f };        // rgb = linear color, w = falloff (Point) / cosInner (Spot) / width (Rect)
        glm::vec4  AuxAndParam1{ 0.0f };          // xyz = rect Up (Rect) / viewDir (Spot/Rect), w = minRadSq (Point) / cosOuter (Spot) / signedHeight (Rect)
        glm::vec4  ViewPosAndBoundRadius{ 0.0f }; // xyz = view-space position (or dir), w = conservative bound radius in view space
        glm::uvec4 Meta{ 0u, kClusterInvalidShadowSlot, 0u, 0xFFFFFFFFu }; // x = type(0..3), y = shadowSlot(0..15 or 0xFFFFFFFF), z/w = packedProfiles/LightChannelMask
    };
    static_assert(sizeof(ClusteredLightRecord) == 96, "ClusteredLightRecord must be 96 bytes");

    struct alignas(16) ClusterGridCell {
        uint32_t Offset = 0u;
        uint32_t Count = 0u;
        uint32_t OverflowStartIndex = kClusterNoOverflow;
        uint32_t Flags = 0u;

        bool operator==(const ClusterGridCell&) const = default;
    };
    static_assert(sizeof(ClusterGridCell) == 16, "ClusterGridCell must be 16 bytes");

    struct ClusterCullTelemetry {
        uint32_t TotalAssignedIndices = 0u;
        uint32_t PerClusterOverflowClusters = 0u;
        uint32_t GlobalPoolOverflowClusters = 0u;
        uint32_t DroppedReferences = 0u;
        uint32_t MaxLightsInAnyCluster = 0u;
        uint32_t ActiveClusterCount = 0u;
        uint32_t FallbackTriggered = 0u;
        uint32_t GridGeneration = 0u;
    };
    static_assert(sizeof(ClusterCullTelemetry) == 32, "ClusterCullTelemetry must be 32 bytes");

    inline glm::uvec3 ComputeClusterGridDims(uint32_t width,
                                             uint32_t height,
                                             uint32_t tileSizePx = kClusterTileSizePx,
                                             uint32_t depthSlices = kClusterDepthSlices) {
        const uint32_t safeW = std::max(1u, width);
        const uint32_t safeH = std::max(1u, height);
        uint32_t safeTile = std::max(8u, tileSizePx);
        const uint32_t safeZ = std::max(1u, depthSlices);
        uint32_t nx = (safeW + safeTile - 1u) / safeTile;
        uint32_t ny = (safeH + safeTile - 1u) / safeTile;
        while (static_cast<uint64_t>(nx) * ny * safeZ > kClusterMaxClusters && safeTile < 512u) {
            safeTile *= 2u;
            nx = (safeW + safeTile - 1u) / safeTile;
            ny = (safeH + safeTile - 1u) / safeTile;
        }
        return { std::max(1u, nx), std::max(1u, ny), safeZ };
    }

    inline ClusterLightHeader BuildClusterLightHeader(const glm::mat4& viewMatrix,
                                                      const glm::mat4& projMatrixZO,
                                                      uint32_t width,
                                                      uint32_t height,
                                                      float nearClip,
                                                      float farClip,
                                                      uint32_t lightCount,
                                                      uint32_t globalDirCount,
                                                      uint32_t gridGeneration,
                                                      bool enabled,
                                                      uint32_t tileSizePx = kClusterTileSizePx,
                                                      uint32_t depthSlices = kClusterDepthSlices,
                                                      uint32_t maxLightsPerCluster = kClusterDefaultMaxLightsPerCluster,
                                                      uint32_t maxTotalIndices = kClusterDefaultMaxTotalIndices,
                                                      float viewportOriginX = 0.0f,
                                                      float viewportOriginY = 0.0f) {
        ClusterLightHeader hdr{};
        const uint32_t safeW = std::max(1u, width);
        const uint32_t safeH = std::max(1u, height);
        const bool isOrtho = std::abs(projMatrixZO[2][3]) < 0.5f;
        const float safeNear = isOrtho ? nearClip : std::max(0.01f, nearClip);
        const float safeFar = std::max(safeNear + 0.1f, farClip);
        const float logRatio = isOrtho ? (safeFar - safeNear) : std::log(safeFar / safeNear);

        uint32_t effTile = std::max(8u, tileSizePx);
        const uint32_t safeZ = std::max(1u, depthSlices);
        uint32_t nx = (safeW + effTile - 1u) / effTile;
        uint32_t ny = (safeH + effTile - 1u) / effTile;
        while (static_cast<uint64_t>(nx) * ny * safeZ > kClusterMaxClusters && effTile < 512u) {
            effTile *= 2u;
            nx = (safeW + effTile - 1u) / effTile;
            ny = (safeH + effTile - 1u) / effTile;
        }
        const uint32_t totalClusters = std::max(1u, nx * ny * safeZ);

        hdr.ViewCol0 = viewMatrix[0];
        hdr.ViewCol1 = viewMatrix[1];
        hdr.ViewCol2 = viewMatrix[2];
        hdr.ViewCol3 = viewMatrix[3];

        const glm::mat4 invProj = glm::inverse(projMatrixZO);
        hdr.InvProjCol0 = invProj[0];
        hdr.InvProjCol1 = invProj[1];
        hdr.InvProjCol2 = invProj[2];
        hdr.InvProjCol3 = invProj[3];

        hdr.GridDims = glm::uvec4(nx, ny, safeZ, effTile);
        hdr.ViewportAndDepth = glm::vec4(static_cast<float>(safeW), static_cast<float>(safeH), safeNear, safeFar);
        hdr.DepthSliceParams = glm::vec4(logRatio, isOrtho ? 1.0f : 0.0f, viewportOriginX, viewportOriginY);
        const uint32_t modeFlags = enabled ? (kClusterModeEnabled | kClusterModeOverflowFallback) : 0u;
        hdr.LightAndMode = glm::uvec4(lightCount, modeFlags, globalDirCount, gridGeneration);
        hdr.CapacityParams = glm::uvec4(
            std::max(1u, maxLightsPerCluster),
            std::max(1u, maxTotalIndices),
            std::min(kClusterMaxLights, std::max(lightCount, 1u)),
            totalClusters);
        return hdr;
    }

    inline float ComputeClusterSliceDepth(float sliceIndex,
                                          uint32_t nz,
                                          float nearZ,
                                          float logRatio,
                                          bool isOrtho) {
        const float t = sliceIndex / static_cast<float>(std::max(1u, nz));
        if (isOrtho) {
            return nearZ + logRatio * t;
        }
        // Matches FroxelSliceDepth in FroxelFogCommon.hlsli
        return nearZ * std::exp(logRatio * t);
    }

    inline uint32_t ComputeClusterSliceIndex(float linearViewZ,
                                             const ClusterLightHeader& hdr) {
        const float nearZ = hdr.ViewportAndDepth.z;
        const float farZ = hdr.ViewportAndDepth.w;
        const float logRatio = hdr.DepthSliceParams.x;
        const bool isOrtho = hdr.DepthSliceParams.y > 0.5f;
        const uint32_t nz = std::max(1u, hdr.GridDims.z);

        float norm = 0.0f;
        if (isOrtho) {
            norm = (std::abs(logRatio) > 1e-6f) ? ((linearViewZ - nearZ) / logRatio) : 0.0f;
        } else {
            const float zClamped = std::clamp(linearViewZ, nearZ, farZ);
            norm = (logRatio > 1e-6f) ? (std::log(zClamped / nearZ) / logRatio) : 0.0f;
        }
        norm = std::clamp(norm, 0.0f, 0.999999f);
        return std::min(nz - 1u, static_cast<uint32_t>(std::floor(norm * static_cast<float>(nz))));
    }

    inline uint32_t ComputeClusterIndexCPU(float pixelX,
                                           float pixelY,
                                           float linearViewZ,
                                           const ClusterLightHeader& hdr) {
        const float localX = std::max(0.0f, pixelX - hdr.DepthSliceParams.z);
        const float localY = std::max(0.0f, pixelY - hdr.DepthSliceParams.w);
        const uint32_t tileSize = std::max(1u, hdr.GridDims.w);
        const uint32_t tx = std::min(hdr.GridDims.x - 1u, static_cast<uint32_t>(localX) / tileSize);
        const uint32_t ty = std::min(hdr.GridDims.y - 1u, static_cast<uint32_t>(localY) / tileSize);
        const uint32_t tz = ComputeClusterSliceIndex(linearViewZ, hdr);
        return (tz * hdr.GridDims.y + ty) * hdr.GridDims.x + tx;
    }

    inline glm::vec3 ClusterUnprojectToViewZ(float ndcX,
                                             float ndcY,
                                             float targetViewZ,
                                             const glm::mat4& invProj,
                                             bool isOrtho) {
        const glm::vec4 p0h = invProj * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
        const glm::vec3 p0 = glm::vec3(p0h) / ((std::abs(p0h.w) > 1e-6f) ? p0h.w : 1.0f);
        if (isOrtho) {
            return glm::vec3(p0.x, p0.y, -targetViewZ);
        }
        const float denom = (-p0.z > 1e-5f) ? (-p0.z) : 1e-5f;
        const float scale = targetViewZ / denom;
        return glm::vec3(p0.x * scale, p0.y * scale, -targetViewZ);
    }

    inline void ComputeClusterViewAABB(uint32_t tx,
                                       uint32_t ty,
                                       uint32_t tz,
                                       const ClusterLightHeader& hdr,
                                       glm::vec3& outMin,
                                       glm::vec3& outMax) {
        const float w = std::max(1.0f, hdr.ViewportAndDepth.x);
        const float h = std::max(1.0f, hdr.ViewportAndDepth.y);
        const float tile = static_cast<float>(std::max(1u, hdr.GridDims.w));
        const float px0 = std::min(static_cast<float>(tx) * tile, w);
        const float py0 = std::min(static_cast<float>(ty) * tile, h);
        const float px1 = std::min(static_cast<float>(tx + 1u) * tile, w);
        const float py1 = std::min(static_cast<float>(ty + 1u) * tile, h);

        const float ndcX0 = (px0 / w) * 2.0f - 1.0f;
        const float ndcX1 = (px1 / w) * 2.0f - 1.0f;
        const float ndcYTop = 1.0f - (py0 / h) * 2.0f;
        const float ndcYBot = 1.0f - (py1 / h) * 2.0f;

        const bool isOrtho = hdr.DepthSliceParams.y > 0.5f;
        const float zNear = ComputeClusterSliceDepth(static_cast<float>(tz), hdr.GridDims.z,
                                                     hdr.ViewportAndDepth.z, hdr.DepthSliceParams.x, isOrtho);
        const float zFar = ComputeClusterSliceDepth(static_cast<float>(tz + 1u), hdr.GridDims.z,
                                                    hdr.ViewportAndDepth.z, hdr.DepthSliceParams.x, isOrtho);

        const glm::mat4 invProj(hdr.InvProjCol0, hdr.InvProjCol1, hdr.InvProjCol2, hdr.InvProjCol3);
        const glm::vec3 corners[8] = {
            ClusterUnprojectToViewZ(ndcX0, ndcYBot, zNear, invProj, isOrtho),
            ClusterUnprojectToViewZ(ndcX1, ndcYBot, zNear, invProj, isOrtho),
            ClusterUnprojectToViewZ(ndcX0, ndcYTop, zNear, invProj, isOrtho),
            ClusterUnprojectToViewZ(ndcX1, ndcYTop, zNear, invProj, isOrtho),
            ClusterUnprojectToViewZ(ndcX0, ndcYBot, zFar,  invProj, isOrtho),
            ClusterUnprojectToViewZ(ndcX1, ndcYBot, zFar,  invProj, isOrtho),
            ClusterUnprojectToViewZ(ndcX0, ndcYTop, zFar,  invProj, isOrtho),
            ClusterUnprojectToViewZ(ndcX1, ndcYTop, zFar,  invProj, isOrtho)
        };
        outMin = corners[0];
        outMax = corners[0];
        for (int i = 1; i < 8; ++i) {
            outMin = glm::min(outMin, corners[i]);
            outMax = glm::max(outMax, corners[i]);
        }
    }

    inline bool ClusterLightIntersectsAABBCPU(const ClusteredLightRecord& light,
                                              const glm::mat4& viewMatrix,
                                              const glm::vec3& bMin,
                                              const glm::vec3& bMax) {
        const uint32_t type = light.Meta.x;
        if (type == kClusterLightTypeDirectional) {
            return true;
        }
        const glm::vec3 posVS(light.ViewPosAndBoundRadius);
        const float radius = light.ViewPosAndBoundRadius.w;
        if (radius <= 0.0f) return false;

        const glm::vec3 closest = glm::clamp(posVS, bMin, bMax);
        const glm::vec3 diff = posVS - closest;
        if (glm::dot(diff, diff) > radius * radius) {
            return false;
        }

        if (type == kClusterLightTypeSpot) {
            const glm::vec3 rawDirVS = glm::vec3(viewMatrix * glm::vec4(glm::vec3(light.DirectionAndIntensity), 0.0f));
            const float len = glm::length(rawDirVS);
            const glm::vec3 dirVS = (len > 1e-6f) ? (rawDirVS / len) : glm::vec3(0.0f, 0.0f, -1.0f);
            const float cosOuter = std::clamp(light.AuxAndParam1.w, -1.0f, 1.0f);
            if (cosOuter > 0.0f) {
                const float sinOuter = std::sqrt(std::max(0.0f, 1.0f - cosOuter * cosOuter));
                const glm::vec3 sphereCenter = (bMin + bMax) * 0.5f;
                const float sphereRadius = glm::length(bMax - sphereCenter);
                const glm::vec3 v = sphereCenter - posVS;
                const float vLenSq = glm::dot(v, v);
                const float v1Len = glm::dot(v, dirVS);
                const float distClosestPt = cosOuter * std::sqrt(std::max(0.0f, vLenSq - v1Len * v1Len)) - v1Len * sinOuter;
                const bool angleCull = distClosestPt > sphereRadius;
                const bool frontCull = v1Len > (sphereRadius + radius);
                const bool backCull = v1Len < -sphereRadius;
                if (angleCull || frontCull || backCull) {
                    return false;
                }
            }
        } else if (type == kClusterLightTypeRect) {
            const bool twoSided = light.DirectionAndIntensity.w < 0.0f;
            if (!twoSided) {
                const glm::vec3 rawDirVS = glm::vec3(viewMatrix * glm::vec4(glm::vec3(light.DirectionAndIntensity), 0.0f));
                const float len = glm::length(rawDirVS);
                const glm::vec3 dirVS = (len > 1e-6f) ? (rawDirVS / len) : glm::vec3(0.0f, 0.0f, -1.0f);
                const glm::vec3 maxCorner(
                    dirVS.x >= 0.0f ? bMax.x : bMin.x,
                    dirVS.y >= 0.0f ? bMax.y : bMin.y,
                    dirVS.z >= 0.0f ? bMax.z : bMin.z);
                if (glm::dot(maxCorner - posVS, dirVS) < -1e-3f) {
                    return false;
                }
            }
        }
        return true;
    }

    inline std::vector<ClusteredLightRecord> PackClusteredLightsFromWorld(const RenderWorld& world,
                                                                          const glm::mat4& viewMatrix,
                                                                          uint32_t& outGlobalDirCount,
                                                                          uint32_t maxLights = kClusterMaxLights,
                                                                          const LightProfileResolver* profileResolver = nullptr) {
        constexpr float kDirectSunlightIlluminance = 100000.0f;
        constexpr float kDirectLuxToRadiance = 0.000035f;
        constexpr float kMaxArtistIntensity = 100.0f;
        auto artistIntensity = [](float v) {
            return std::isfinite(v) ? std::clamp(v, 0.0f, kMaxArtistIntensity) : 0.0f;
        };
        auto safeDir = [](const glm::vec3& v, const glm::vec3& fb) {
            const float lenSq = glm::dot(v, v);
            return (std::isfinite(lenSq) && lenSq > 1e-12f) ? (v / std::sqrt(lenSq)) : fb;
        };
        auto quantKey = [](const glm::vec3& p) -> uint64_t {
            const uint64_t qx = static_cast<uint64_t>(static_cast<int64_t>(std::llround(p.x * 1000.0)) + 0x100000ll) & 0x1FFFFFull;
            const uint64_t qy = static_cast<uint64_t>(static_cast<int64_t>(std::llround(p.y * 1000.0)) + 0x100000ll) & 0x1FFFFFull;
            const uint64_t qz = static_cast<uint64_t>(static_cast<int64_t>(std::llround(p.z * 1000.0)) + 0x100000ll) & 0x1FFFFFull;
            return (qx << 42u) | (qy << 21u) | qz;
        };

        struct SortKey {
            uint32_t Type = 0u;
            uint32_t Index = 0u;
            uint64_t StableKey = 0ull;
            glm::vec3 Position{ 0.0f };
        };
        std::vector<SortKey> keys;
        std::vector<ClusteredLightRecord> unorderedRecords;
        const size_t cpuParticleLightCap = std::min<size_t>(
            world.VFX.CpuParticleLights.size(), kVFXMaxParticleLightsPerFrame);
        const size_t reserveCount = world.AdditionalDirectionalLights.size() +
                                    world.PointLights.size() +
                                    cpuParticleLightCap +
                                    world.SpotLights.size() +
                                    world.RectLights.size();
        keys.reserve(reserveCount);
        unorderedRecords.reserve(reserveCount);

        const uint32_t legacyDirCount = std::min<uint32_t>(
            static_cast<uint32_t>(world.AdditionalDirectionalLights.size()), 16u);

        for (size_t i = 0u; i < world.AdditionalDirectionalLights.size(); ++i) {
            const auto& d = world.AdditionalDirectionalLights[i];
            const glm::vec3 dir = safeDir(d.Direction, { 0.0f, 1.0f, 0.0f });
            ClusteredLightRecord r{};
            r.PositionAndRange = glm::vec4(dir, 0.0f);
            r.DirectionAndIntensity = glm::vec4(dir, artistIntensity(d.Intensity) * kDirectSunlightIlluminance * kDirectLuxToRadiance);
            r.ColorAndParam0 = glm::vec4(glm::max(d.Color, glm::vec3(0.0f)), std::max(0.05f, d.CookieScale));
            r.ViewPosAndBoundRadius = glm::vec4(glm::vec3(viewMatrix * glm::vec4(dir, 0.0f)), 1e9f);
            const uint64_t key = quantKey(dir);
            const uint32_t cookieIdx = d.CookieBindlessIndex != 0u
                ? d.CookieBindlessIndex
                : (profileResolver ? profileResolver->GetCookie(d.CookieTexturePath) : 0u);
            r.Meta = glm::uvec4(kClusterLightTypeDirectional, kClusterInvalidShadowSlot,
                                (cookieIdx & 0xFFFFu) << 16u,
                                d.LightChannelMask);
            const uint32_t idx = static_cast<uint32_t>(unorderedRecords.size());
            unorderedRecords.push_back(r);
            keys.push_back({ kClusterLightTypeDirectional, idx, key, r.PositionAndRange });
        }

        for (size_t i = 0u; i < world.PointLights.size(); ++i) {
            const auto& p = world.PointLights[i];
            const float radius = (std::isfinite(p.Radius) && p.Radius > 0.0f) ? p.Radius : 0.0f;
            if (radius <= 0.0f) continue;
            ClusteredLightRecord r{};
            r.PositionAndRange = glm::vec4(p.Position, radius);
            r.DirectionAndIntensity = glm::vec4(0.0f, 0.0f, 0.0f, artistIntensity(p.Intensity) * 1000.0f);
            r.ColorAndParam0 = glm::vec4(glm::max(p.Color, glm::vec3(0.0f)), p.Falloff);
            r.AuxAndParam1 = glm::vec4(0.0f, 0.0f, 0.0f, 0.05f * 0.05f);
            r.ViewPosAndBoundRadius = glm::vec4(glm::vec3(viewMatrix * glm::vec4(p.Position, 1.0f)), radius);
            const uint32_t legacySlot = legacyDirCount + static_cast<uint32_t>(i);
            const uint32_t shadowSlot = (legacySlot < 16u) ? legacySlot : kClusterInvalidShadowSlot;
            const uint64_t key = (p.EntityID != 0u) ? static_cast<uint64_t>(p.EntityID) : (0x8000000000000000ull | quantKey(p.Position));
            const uint32_t iesIdx = p.IESBindlessIndex != 0u
                ? p.IESBindlessIndex
                : (profileResolver ? profileResolver->GetIES(p.IESProfilePath) : 0u);
            r.Meta = glm::uvec4(kClusterLightTypePoint, shadowSlot,
                                iesIdx & 0xFFFFu,
                                p.LightChannelMask);
            const uint32_t idx = static_cast<uint32_t>(unorderedRecords.size());
            unorderedRecords.push_back(r);
            keys.push_back({ kClusterLightTypePoint, idx, key, p.Position });
        }

        for (size_t i = 0u; i < cpuParticleLightCap; ++i) {
            const auto& pl = world.VFX.CpuParticleLights[i];
            const float radius = (std::isfinite(pl.PositionAndRange.w) && pl.PositionAndRange.w > 0.0f) ? pl.PositionAndRange.w : 0.0f;
            const float inten = artistIntensity(pl.ColorAndIntensity.w);
            if (radius <= 0.0f || inten <= 0.0f) continue;
            const glm::vec3 posWS(pl.PositionAndRange);
            ClusteredLightRecord r{};
            r.PositionAndRange = glm::vec4(posWS, radius);
            r.DirectionAndIntensity = glm::vec4(0.0f, 0.0f, 0.0f, inten * 1000.0f);
            r.ColorAndParam0 = glm::vec4(glm::max(glm::vec3(pl.ColorAndIntensity), glm::vec3(0.0f)), 2.0f);
            r.AuxAndParam1 = glm::vec4(0.0f, 0.0f, 0.0f, 0.05f * 0.05f);
            r.ViewPosAndBoundRadius = glm::vec4(glm::vec3(viewMatrix * glm::vec4(posWS, 1.0f)), radius);
            r.Meta = glm::uvec4(kClusterLightTypePoint, kClusterInvalidShadowSlot, 0u, 0xFFFFFFFFu);
            const uint64_t key = 0xC000000000000000ull | (static_cast<uint64_t>(i) << 32u) | quantKey(posWS);
            const uint32_t idx = static_cast<uint32_t>(unorderedRecords.size());
            unorderedRecords.push_back(r);
            keys.push_back({ kClusterLightTypePoint, idx, key, posWS });
        }

        for (size_t i = 0u; i < world.SpotLights.size(); ++i) {
            const auto& s = world.SpotLights[i];
            const float range = (std::isfinite(s.Range) && s.Range > 0.0f) ? s.Range : 0.0f;
            if (range <= 0.0f) continue;
            const glm::vec3 dir = safeDir(s.Direction, { 0.0f, -1.0f, 0.0f });
            const glm::vec3 dirVS = safeDir(glm::vec3(viewMatrix * glm::vec4(dir, 0.0f)), { 0.0f, 0.0f, -1.0f });
            ClusteredLightRecord r{};
            r.PositionAndRange = glm::vec4(s.Position, range);
            r.DirectionAndIntensity = glm::vec4(dir, artistIntensity(s.Intensity) * 500.0f);
            r.ColorAndParam0 = glm::vec4(glm::max(s.Color, glm::vec3(0.0f)), std::cos(glm::radians(s.InnerAngle)));
            r.AuxAndParam1 = glm::vec4(dirVS, std::cos(glm::radians(s.OuterAngle)));
            r.ViewPosAndBoundRadius = glm::vec4(glm::vec3(viewMatrix * glm::vec4(s.Position, 1.0f)), range);
            const uint32_t shadowSlot = (i < 16u) ? static_cast<uint32_t>(i) : kClusterInvalidShadowSlot;
            const uint64_t key = (s.EntityID != 0u) ? static_cast<uint64_t>(s.EntityID) : (0x8000000000000000ull | quantKey(s.Position));
            const uint32_t iesIdx = s.IESBindlessIndex != 0u
                ? s.IESBindlessIndex
                : (profileResolver ? profileResolver->GetIES(s.IESProfilePath) : 0u);
            const uint32_t cookieIdx = s.CookieBindlessIndex != 0u
                ? s.CookieBindlessIndex
                : (profileResolver ? profileResolver->GetCookie(s.CookieTexturePath) : 0u);
            r.Meta = glm::uvec4(kClusterLightTypeSpot, shadowSlot,
                                (iesIdx & 0xFFFFu) | ((cookieIdx & 0xFFFFu) << 16u),
                                s.LightChannelMask);
            const uint32_t idx = static_cast<uint32_t>(unorderedRecords.size());
            unorderedRecords.push_back(r);
            keys.push_back({ kClusterLightTypeSpot, idx, key, s.Position });
        }

        for (size_t i = 0u; i < world.RectLights.size(); ++i) {
            const auto& rl = world.RectLights[i];
            const float range = (std::isfinite(rl.Range) && rl.Range > 0.0f) ? rl.Range : 0.0f;
            if (range <= 0.0f) continue;
            const glm::vec3 dir = safeDir(rl.Direction, { 0.0f, 0.0f, -1.0f });
            const glm::vec3 upFb = (std::abs(dir.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
            const glm::vec3 orthoUp = safeDir(rl.Up - dir * glm::dot(rl.Up, dir),
                                              safeDir(glm::cross(upFb, dir), { 0.0f, 1.0f, 0.0f }));
            const float w = (std::isfinite(rl.Width) && rl.Width > 0.01f) ? rl.Width : 0.01f;
            const float h = (std::isfinite(rl.Height) && rl.Height > 0.01f) ? rl.Height : 0.01f;
            const float signedHeight = (rl.Shape == AreaLightShape::Disk) ? -h : h;
            const float safeInt = artistIntensity(std::isfinite(rl.Intensity) ? std::abs(rl.Intensity) : 0.0f);
            const float signedInt = rl.TwoSided ? -safeInt : safeInt;
            const float boundRadius = range + 0.5f * std::sqrt(w * w + h * h);

            ClusteredLightRecord r{};
            r.PositionAndRange = glm::vec4(rl.Position, range);
            r.DirectionAndIntensity = glm::vec4(dir, signedInt);
            r.ColorAndParam0 = glm::vec4(glm::max(rl.Color, glm::vec3(0.0f)), w);
            r.AuxAndParam1 = glm::vec4(orthoUp, signedHeight);
            r.ViewPosAndBoundRadius = glm::vec4(glm::vec3(viewMatrix * glm::vec4(rl.Position, 1.0f)), boundRadius);
            const uint32_t shadowSlot =
                (i < kVSMMaxShadowedRectLights && rl.ShadowPolicy != AreaLightShadowPolicy::UnshadowedAnalyticLTC)
                    ? static_cast<uint32_t>(i)
                    : kClusterInvalidShadowSlot;
            const uint64_t key = (rl.EntityID != 0u) ? rl.EntityID : (0x8000000000000000ull | quantKey(rl.Position));
            const uint32_t cookieIdx = rl.CookieBindlessIndex != 0u
                ? rl.CookieBindlessIndex
                : (profileResolver ? profileResolver->GetCookie(rl.CookieTexturePath) : 0u);
            r.Meta = glm::uvec4(kClusterLightTypeRect, shadowSlot,
                                (cookieIdx & 0xFFFFu) << 16u,
                                rl.LightChannelMask);
            const uint32_t idx = static_cast<uint32_t>(unorderedRecords.size());
            unorderedRecords.push_back(r);
            keys.push_back({ kClusterLightTypeRect, idx, key, rl.Position });
        }

        std::stable_sort(keys.begin(), keys.end(), [](const SortKey& a, const SortKey& b) {
            return std::tie(a.Type, a.StableKey, a.Position.x, a.Position.y, a.Position.z) <
                   std::tie(b.Type, b.StableKey, b.Position.x, b.Position.y, b.Position.z);
        });

        const size_t cap = std::min<size_t>(keys.size(), maxLights);
        std::vector<ClusteredLightRecord> out;
        out.reserve(cap);
        outGlobalDirCount = 0u;
        for (size_t i = 0u; i < cap; ++i) {
            if (keys[i].Type == kClusterLightTypeDirectional) ++outGlobalDirCount;
            out.push_back(unorderedRecords[keys[i].Index]);
        }
        return out;
    }

    inline void EvaluateClusterLightCullingCPU(const ClusterLightHeader& hdr,
                                               std::span<const ClusteredLightRecord> lights,
                                               std::vector<ClusterGridCell>& outGrid,
                                               std::vector<uint32_t>& outIndices,
                                               ClusterCullTelemetry& outTelemetry) {
        const uint32_t nx = hdr.GridDims.x;
        const uint32_t ny = hdr.GridDims.y;
        const uint32_t nz = hdr.GridDims.z;
        const uint32_t totalClusters = nx * ny * nz;
        const uint32_t maxPerCluster = std::max(1u, hdr.CapacityParams.x);
        const uint32_t maxTotal = std::max(1u, hdr.CapacityParams.y);
        const glm::mat4 viewMat(hdr.ViewCol0, hdr.ViewCol1, hdr.ViewCol2, hdr.ViewCol3);

        outGrid.assign(totalClusters, {});
        outIndices.clear();
        outTelemetry = {};
        outTelemetry.GridGeneration = hdr.LightAndMode.w;

        std::vector<std::vector<uint32_t>> matches(totalClusters);
        uint32_t cursor = 0u;
        for (uint32_t c = 0u; c < totalClusters; ++c) {
            const uint32_t tx = c % nx;
            const uint32_t ty = (c / nx) % ny;
            const uint32_t tz = c / (nx * ny);
            glm::vec3 bMin, bMax;
            ComputeClusterViewAABB(tx, ty, tz, hdr, bMin, bMax);

            auto& list = matches[c];
            for (uint32_t li = 0u; li < static_cast<uint32_t>(lights.size()); ++li) {
                if (ClusterLightIntersectsAABBCPU(lights[li], viewMat, bMin, bMax)) {
                    list.push_back(li);
                }
            }
            const uint32_t rawCount = static_cast<uint32_t>(list.size());
            if (rawCount > 0u) ++outTelemetry.ActiveClusterCount;
            outTelemetry.MaxLightsInAnyCluster = std::max(outTelemetry.MaxLightsInAnyCluster, rawCount);

            const uint32_t clamped = std::min(rawCount, maxPerCluster);
            const uint32_t offset = cursor;
            const uint32_t allocated = (offset < maxTotal) ? std::min(clamped, maxTotal - offset) : 0u;
            cursor += clamped;

            ClusterGridCell cell{};
            cell.Offset = offset;
            cell.Count = allocated;
            cell.OverflowStartIndex = (allocated < rawCount) ? list[allocated] : kClusterNoOverflow;
            if (rawCount > maxPerCluster) {
                cell.Flags |= kClusterFlagPerClusterOverflow;
                ++outTelemetry.PerClusterOverflowClusters;
            }
            if (allocated < clamped) {
                cell.Flags |= kClusterFlagGlobalPoolOverflow;
                ++outTelemetry.GlobalPoolOverflowClusters;
            }
            if (allocated < rawCount) {
                outTelemetry.DroppedReferences += (rawCount - allocated);
                outTelemetry.FallbackTriggered = 1u;
            }
            outGrid[c] = cell;
            for (uint32_t k = 0u; k < allocated; ++k) {
                outIndices.push_back(list[k]);
            }
        }
        outTelemetry.TotalAssignedIndices = static_cast<uint32_t>(outIndices.size());
    }

} // namespace Kite
