#include <KiteTerrainEditor/TerrainBrushes.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

#if defined(_WIN32)
#define KITE_TERRAIN_IMPORT extern "C" __declspec(dllimport)
#else
#define KITE_TERRAIN_IMPORT extern "C"
#endif

KITE_TERRAIN_IMPORT bool kite_terrain_get_dimensions(const void*, std::uint32_t*, std::uint32_t*, std::uint32_t*,
                                                     std::uint32_t*, std::uint32_t*, float*, float*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_get_height(const void*, std::uint32_t, std::uint32_t, float*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_set_height(void*, std::uint32_t, std::uint32_t, float) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_get_hole(const void*, std::uint32_t, std::uint32_t, bool*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_set_hole(void*, std::uint32_t, std::uint32_t, bool) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_get_splat_pixel(const void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint8_t*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_set_splat_pixel(void*, std::uint32_t, std::uint32_t, std::uint32_t, const std::uint8_t*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_sync_preview_dirty(void*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_commit_bounds(void*, const float*, const float*, std::uint32_t) noexcept;
KITE_TERRAIN_IMPORT std::uint32_t kite_terrain_layer_get_active(const void*) noexcept;
KITE_TERRAIN_IMPORT void kite_terrain_begin_edit_batch(void*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_end_edit_batch(void*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_get_layer_height_raw(const void*, std::uint32_t, std::uint32_t, std::uint32_t,
                                                            float*, std::uint8_t*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_set_layer_height_raw(void*, std::uint32_t, std::uint32_t, std::uint32_t,
                                                            float, std::uint8_t) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_get_layer_splat_raw(const void*, std::uint32_t, std::uint32_t, std::uint32_t,
                                                           std::uint32_t, std::uint8_t*, std::uint8_t*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_set_layer_splat_raw(void*, std::uint32_t, std::uint32_t, std::uint32_t,
                                                           std::uint32_t, const std::uint8_t*, std::uint8_t) noexcept;

namespace KiteTerrainEditor {

namespace {

float EvalFalloffWeight(float dist, float radius, float falloff) noexcept {
    if (radius <= 1e-5f || dist >= radius) return 0.0f;
    const float t = dist / radius;
    const float inner = std::clamp(1.0f - falloff, 0.0f, 0.99f);
    if (t <= inner) return 1.0f;
    const float s = (t - inner) / (1.0f - inner);
    return 0.5f * (1.0f + std::cos(s * 3.14159265359f));
}

float Hash2D(int x, int z) noexcept {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393u + static_cast<std::uint32_t>(z) * 668265263u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    h ^= (h >> 16u);
    return static_cast<float>(h & 0xFFFFu) / 65535.0f;
}

float ValueNoise2D(float x, float z) noexcept {
    const int x0 = static_cast<int>(std::floor(x));
    const int z0 = static_cast<int>(std::floor(z));
    const float tx = x - static_cast<float>(x0);
    const float tz = z - static_cast<float>(z0);
    const float sx = tx * tx * (3.0f - 2.0f * tx);
    const float sz = tz * tz * (3.0f - 2.0f * tz);
    const float n00 = Hash2D(x0, z0);
    const float n10 = Hash2D(x0 + 1, z0);
    const float n01 = Hash2D(x0, z0 + 1);
    const float n11 = Hash2D(x0 + 1, z0 + 1);
    const float nx0 = n00 + (n10 - n00) * sx;
    const float nx1 = n01 + (n11 - n01) * sx;
    return nx0 + (nx1 - nx0) * sz;
}

float FbmNoise2D(float x, float z) noexcept {
    float sum = 0.0f;
    float amp = 0.5f;
    float freq = 1.0f;
    for (int i = 0; i < 4; ++i) {
        sum += amp * (ValueNoise2D(x * freq, z * freq) * 2.0f - 1.0f);
        freq *= 2.03f;
        amp *= 0.5f;
    }
    return sum;
}

std::array<std::uint8_t, 8> QuantizeSumTo255(const std::array<float, 8>& weights, std::uint32_t activeLayers) noexcept {
    const std::uint32_t n = std::clamp(activeLayers, 1u, 8u);
    std::array<float, 8> clamped{};
    float sum = 0.0f;
    for (std::uint32_t i = 0u; i < n; ++i) {
        clamped[i] = std::max(0.0f, weights[i]);
        sum += clamped[i];
    }
    if (sum <= 1e-6f) {
        std::array<std::uint8_t, 8> out{};
        out[0] = 255u;
        return out;
    }

    std::array<std::uint8_t, 8> out{};
    std::array<float, 8> frac{};
    int total = 0;
    for (std::uint32_t i = 0u; i < n; ++i) {
        const float scaled = (clamped[i] / sum) * 255.0f;
        const int floored = static_cast<int>(std::floor(scaled));
        out[i] = static_cast<std::uint8_t>(std::clamp(floored, 0, 255));
        frac[i] = scaled - static_cast<float>(floored);
        total += out[i];
    }
    while (total < 255) {
        std::uint32_t best = 0u;
        for (std::uint32_t i = 1u; i < n; ++i) {
            if (frac[i] > frac[best]) best = i;
        }
        ++out[best];
        frac[best] = -1.0f;
        ++total;
    }
    while (total > 255) {
        std::uint32_t best = 0u;
        for (std::uint32_t i = 1u; i < n; ++i) {
            if (out[i] > 0u && frac[i] < frac[best]) best = i;
        }
        if (out[best] == 0u) break;
        --out[best];
        frac[best] = 2.0f;
        --total;
    }
    return out;
}

} // namespace

float AlphaStampBuffer::SampleRotated(float u, float v, float rotationDeg) const noexcept {
    if (Empty()) return 0.0f;
    const float rad = -rotationDeg * (3.14159265359f / 180.0f);
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    const float du = u - 0.5f;
    const float dv = v - 0.5f;
    const float ru = du * c - dv * s + 0.5f;
    const float rv = du * s + dv * c + 0.5f;
    if (ru < 0.0f || ru > 1.0f || rv < 0.0f || rv > 1.0f) return 0.0f;

    const float fx = std::clamp(ru, 0.0f, 1.0f) * static_cast<float>(Width > 1u ? Width - 1u : 0u);
    const float fy = std::clamp(rv, 0.0f, 1.0f) * static_cast<float>(Height > 1u ? Height - 1u : 0u);
    const std::uint32_t x0 = std::min(static_cast<std::uint32_t>(std::floor(fx)), Width - 1u);
    const std::uint32_t y0 = std::min(static_cast<std::uint32_t>(std::floor(fy)), Height - 1u);
    const std::uint32_t x1 = std::min(x0 + 1u, Width - 1u);
    const std::uint32_t y1 = std::min(y0 + 1u, Height - 1u);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const float v00 = Values[static_cast<std::size_t>(y0) * Width + x0];
    const float v10 = Values[static_cast<std::size_t>(y0) * Width + x1];
    const float v01 = Values[static_cast<std::size_t>(y1) * Width + x0];
    const float v11 = Values[static_cast<std::size_t>(y1) * Width + x1];
    const float r0 = v00 + (v10 - v00) * tx;
    const float r1 = v01 + (v11 - v01) * tx;
    return r0 + (r1 - r0) * ty;
}

void TerrainStrokeDelta::ExpandBounds(float minX, float minY, float minZ,
                                      float maxX, float maxY, float maxZ) noexcept {
    BoundsMin[0] = std::min(BoundsMin[0], minX);
    BoundsMin[1] = std::min(BoundsMin[1], minY);
    BoundsMin[2] = std::min(BoundsMin[2], minZ);
    BoundsMax[0] = std::max(BoundsMax[0], maxX);
    BoundsMax[1] = std::max(BoundsMax[1], maxY);
    BoundsMax[2] = std::max(BoundsMax[2], maxZ);
}

void TerrainStrokeDelta::RecordHeight(std::uint32_t x,
                                      std::uint32_t z,
                                      float oldH,
                                      float newH,
                                      std::uint8_t oldMask,
                                      std::uint8_t newMask) {
    const std::uint64_t key = (static_cast<std::uint64_t>(z) << 32u) | x;
    if (const auto it = HeightLookup.find(key); it != HeightLookup.end()) {
        HeightDeltas[it->second].NewHeight = newH;
        HeightDeltas[it->second].NewMask = newMask;
    } else {
        HeightLookup.emplace(key, HeightDeltas.size());
        HeightDeltas.push_back(HeightDeltaEntry{x, z, oldH, newH, oldMask, newMask});
    }
    ModificationMask |= 0x1u;
}

void TerrainStrokeDelta::RecordHole(std::uint32_t qx, std::uint32_t qz, bool oldHole, bool newHole) {
    const std::uint64_t key = (static_cast<std::uint64_t>(qz) << 32u) | qx;
    const std::uint8_t oh = oldHole ? 1u : 0u;
    const std::uint8_t nh = newHole ? 1u : 0u;
    if (const auto it = HoleLookup.find(key); it != HoleLookup.end()) {
        HoleDeltas[it->second].NewHole = nh;
    } else {
        HoleLookup.emplace(key, HoleDeltas.size());
        HoleDeltas.push_back(HoleDeltaEntry{qx, qz, oh, nh});
    }
    ModificationMask |= 0x2u;
}

void TerrainStrokeDelta::RecordSplat(std::uint32_t chunkIdx,
                                     std::uint32_t px,
                                     std::uint32_t py,
                                     const std::uint8_t oldW[8],
                                     const std::uint8_t newW[8],
                                     std::uint8_t oldMask,
                                     std::uint8_t newMask) {
    const std::uint64_t key = (static_cast<std::uint64_t>(chunkIdx) << 32u) |
                              (static_cast<std::uint64_t>(py) << 16u) | px;
    if (const auto it = SplatLookup.find(key); it != SplatLookup.end()) {
        std::memcpy(SplatDeltas[it->second].NewWeights.data(), newW, 8u);
        SplatDeltas[it->second].NewMask = newMask;
    } else {
        SplatDeltaEntry e{};
        e.ChunkIdx = chunkIdx;
        e.PX = px;
        e.PY = py;
        e.OldMask = oldMask;
        e.NewMask = newMask;
        std::memcpy(e.OldWeights.data(), oldW, 8u);
        std::memcpy(e.NewWeights.data(), newW, 8u);
        SplatLookup.emplace(key, SplatDeltas.size());
        SplatDeltas.push_back(e);
    }
    ModificationMask |= 0x4u;
}

void TerrainStrokeDelta::FinalizeCompact() noexcept {
    HeightLookup.clear();
    HoleLookup.clear();
    SplatLookup.clear();
}

bool TerrainStrokeDelta::ApplyBefore(void* terrainComp) const noexcept {
    if (!terrainComp || IsEmpty()) return false;
    kite_terrain_begin_edit_batch(terrainComp);
    for (const auto& h : HeightDeltas) {
        kite_terrain_set_layer_height_raw(terrainComp, TargetLayerId, h.X, h.Z, h.OldHeight, h.OldMask);
    }
    for (const auto& hl : HoleDeltas) {
        kite_terrain_set_hole(terrainComp, hl.QX, hl.QZ, hl.OldHole != 0u);
    }
    for (const auto& sp : SplatDeltas) {
        kite_terrain_set_layer_splat_raw(
            terrainComp, TargetLayerId, sp.ChunkIdx, sp.PX, sp.PY, sp.OldWeights.data(), sp.OldMask);
    }
    (void)kite_terrain_end_edit_batch(terrainComp);
    return kite_terrain_commit_bounds(terrainComp, BoundsMin, BoundsMax, ModificationMask);
}

bool TerrainStrokeDelta::ApplyAfter(void* terrainComp) const noexcept {
    if (!terrainComp || IsEmpty()) return false;
    kite_terrain_begin_edit_batch(terrainComp);
    for (const auto& h : HeightDeltas) {
        kite_terrain_set_layer_height_raw(terrainComp, TargetLayerId, h.X, h.Z, h.NewHeight, h.NewMask);
    }
    for (const auto& hl : HoleDeltas) {
        kite_terrain_set_hole(terrainComp, hl.QX, hl.QZ, hl.NewHole != 0u);
    }
    for (const auto& sp : SplatDeltas) {
        kite_terrain_set_layer_splat_raw(
            terrainComp, TargetLayerId, sp.ChunkIdx, sp.PX, sp.PY, sp.NewWeights.data(), sp.NewMask);
    }
    (void)kite_terrain_end_edit_batch(terrainComp);
    return kite_terrain_commit_bounds(terrainComp, BoundsMin, BoundsMax, ModificationMask);
}

bool TerrainBrushEngine::LoadAlphaStamp(const Kite::SDK::AssetIOService* assetIO,
                                        std::uint64_t owner,
                                        const char* virtualPath,
                                        AlphaStampBuffer& outStamp) {
    outStamp = {};
    if (!assetIO || owner == 0u || !virtualPath || virtualPath[0] == '\0' || !assetIO->ReadVfsBinary) {
        return false;
    }

    std::vector<std::uint8_t> raw;
    if (assetIO->ReadVfsBinary(
            assetIO->User, owner, virtualPath,
            [](void* u, const void* bytes, std::uint64_t sz) -> bool {
                const auto* b = static_cast<const std::uint8_t*>(bytes);
                if (sz > 0ull && b) static_cast<std::vector<std::uint8_t>*>(u)->assign(b, b + sz);
                return true;
            },
            &raw) != Kite::SDK::AssetIOStatus::Ok || raw.empty()) {
        return false;
    }

    if (assetIO->DecodeImage16) {
        struct Img16Capture {
            std::uint32_t W = 0u;
            std::uint32_t H = 0u;
            std::uint32_t C = 0u;
            std::vector<std::uint16_t> Pixels;
        } cap{};
        const auto st = assetIO->DecodeImage16(
            assetIO->User,
            owner,
            raw.data(),
            raw.size(),
            1u,
            [](void* u, std::uint32_t w, std::uint32_t h, std::uint32_t ch,
               const std::uint16_t* px, std::uint64_t sampleCount) -> bool {
                auto* dst = static_cast<Img16Capture*>(u);
                dst->W = w;
                dst->H = h;
                dst->C = ch;
                if (sampleCount > 0ull && px) {
                    dst->Pixels.assign(px, px + sampleCount);
                }
                return true;
            },
            &cap);
        if (st == Kite::SDK::AssetIOStatus::Ok && cap.W > 0u && cap.H > 0u && cap.C >= 1u &&
            cap.Pixels.size() >= std::size_t(cap.W) * cap.H * cap.C) {
            outStamp.Width = cap.W;
            outStamp.Height = cap.H;
            outStamp.SourcePath = virtualPath;
            outStamp.Values.resize(std::size_t(cap.W) * cap.H);
            for (std::size_t i = 0u; i < outStamp.Values.size(); ++i) {
                outStamp.Values[i] = static_cast<float>(cap.Pixels[i * cap.C]) / 65535.0f;
            }
            return true;
        }
    }

    const std::size_t side16 = static_cast<std::size_t>(std::round(std::sqrt(static_cast<double>(raw.size() / 2u))));
    if (side16 > 0u && side16 * side16 * 2u == raw.size()) {
        outStamp.Width = static_cast<std::uint32_t>(side16);
        outStamp.Height = static_cast<std::uint32_t>(side16);
        outStamp.SourcePath = virtualPath;
        outStamp.Values.resize(side16 * side16);
        for (std::size_t i = 0u; i < outStamp.Values.size(); ++i) {
            const std::uint16_t v = static_cast<std::uint16_t>(raw[i * 2u]) |
                                    (static_cast<std::uint16_t>(raw[i * 2u + 1u]) << 8u);
            outStamp.Values[i] = static_cast<float>(v) / 65535.0f;
        }
        return true;
    }

    const std::size_t side8 = static_cast<std::size_t>(std::round(std::sqrt(static_cast<double>(raw.size()))));
    if (side8 > 0u && side8 * side8 == raw.size()) {
        outStamp.Width = static_cast<std::uint32_t>(side8);
        outStamp.Height = static_cast<std::uint32_t>(side8);
        outStamp.SourcePath = virtualPath;
        outStamp.Values.resize(side8 * side8);
        for (std::size_t i = 0u; i < outStamp.Values.size(); ++i) {
            outStamp.Values[i] = static_cast<float>(raw[i]) / 255.0f;
        }
        return true;
    }

    return false;
}

bool TerrainBrushEngine::ApplyDab(void* terrainComp,
                                  const TerrainBrushSettings& settings,
                                  const AlphaStampBuffer* optionalStamp,
                                  float localX,
                                  float localZ,
                                  float dt,
                                  bool invert,
                                  TerrainStrokeDelta& ioDelta) {
    std::uint32_t width = 0u, depth = 0u, chunkSize = 33u, splatRes = 32u, layerCount = 1u;
    float spacing = 1.0f, elevation = 0.0f;
    if (!kite_terrain_get_dimensions(
            terrainComp, &width, &depth, &chunkSize, &splatRes, &layerCount, &spacing, &elevation) ||
        width < 2u || depth < 2u || spacing <= 1e-5f || settings.Radius <= 1e-4f) {
        return false;
    }

    const float clampedDt = std::clamp(dt, 0.005f, 0.2f);
    const float radius = settings.Radius;
    const float dirSign = invert ? -1.0f : 1.0f;
    bool modified = false;
    if (!ioDelta.HasTargetLayer) {
        ioDelta.TargetLayerId = kite_terrain_layer_get_active(terrainComp);
        ioDelta.HasTargetLayer = true;
    }
    const std::uint32_t targetLayerId = ioDelta.TargetLayerId;

    if (settings.Mode == TerrainBrushMode::PaintHoles) {
        const std::uint32_t minQx = static_cast<std::uint32_t>(
            std::max<int>(0, static_cast<int>(std::floor((localX - radius) / spacing))));
        const std::uint32_t maxQx = static_cast<std::uint32_t>(
            std::min<int>(static_cast<int>(width - 2u), static_cast<int>(std::ceil((localX + radius) / spacing))));
        const std::uint32_t minQz = static_cast<std::uint32_t>(
            std::max<int>(0, static_cast<int>(std::floor((localZ - radius) / spacing))));
        const std::uint32_t maxQz = static_cast<std::uint32_t>(
            std::min<int>(static_cast<int>(depth - 2u), static_cast<int>(std::ceil((localZ + radius) / spacing))));
        const bool targetHole = (settings.EraseHoles == 0u) && !invert;
        for (std::uint32_t qz = minQz; qz <= maxQz; ++qz) {
            const float cz = (static_cast<float>(qz) + 0.5f) * spacing;
            for (std::uint32_t qx = minQx; qx <= maxQx; ++qx) {
                const float cx = (static_cast<float>(qx) + 0.5f) * spacing;
                const float dist = std::hypot(cx - localX, cz - localZ);
                if (dist > radius) continue;
                bool oldHole = false;
                if (kite_terrain_get_hole(terrainComp, qx, qz, &oldHole) && oldHole != targetHole) {
                    kite_terrain_set_hole(terrainComp, qx, qz, targetHole);
                    ioDelta.RecordHole(qx, qz, oldHole, targetHole);
                    ioDelta.ExpandBounds(cx - spacing, elevation - 10.0f, cz - spacing,
                                         cx + spacing, elevation + 10.0f, cz + spacing);
                    modified = true;
                }
            }
        }
        if (modified) {
            kite_terrain_sync_preview_dirty(terrainComp);
        }
        return modified;
    }

    if (settings.Mode == TerrainBrushMode::PaintLayer) {
        const std::uint32_t activeLayers = std::clamp(layerCount, 1u, 8u);
        const std::uint32_t targetLayer = static_cast<std::uint32_t>(
            std::clamp(settings.TargetLayerIndex, 0, static_cast<int>(activeLayers) - 1));
        const std::uint32_t step = (chunkSize > 1u) ? (chunkSize - 1u) : 1u;
        const std::uint32_t cxCount = (width - 2u) / step + 1u;
        const std::uint32_t czCount = (depth - 2u) / step + 1u;

        const std::uint32_t minCx = static_cast<std::uint32_t>(
            std::max<int>(0, static_cast<int>(std::floor((localX - radius) / (spacing * step)))));
        const std::uint32_t maxCx = static_cast<std::uint32_t>(
            std::min<int>(static_cast<int>(cxCount - 1u), static_cast<int>(std::floor((localX + radius) / (spacing * step)))));
        const std::uint32_t minCz = static_cast<std::uint32_t>(
            std::max<int>(0, static_cast<int>(std::floor((localZ - radius) / (spacing * step)))));
        const std::uint32_t maxCz = static_cast<std::uint32_t>(
            std::min<int>(static_cast<int>(czCount - 1u), static_cast<int>(std::floor((localZ + radius) / (spacing * step)))));

        const float paintDelta = std::clamp(settings.Strength * clampedDt * 2.0f, 0.01f, 1.0f);
        kite_terrain_begin_edit_batch(terrainComp);
        for (std::uint32_t cz = minCz; cz <= maxCz; ++cz) {
            const float chunkMinZ = static_cast<float>(cz * step) * spacing;
            const std::uint32_t endZ = std::min((cz + 1u) * step, depth - 1u);
            const float spanZ = static_cast<float>(std::max(1u, endZ - cz * step)) * spacing;
            for (std::uint32_t cx = minCx; cx <= maxCx; ++cx) {
                const float chunkMinX = static_cast<float>(cx * step) * spacing;
                const std::uint32_t endX = std::min((cx + 1u) * step, width - 1u);
                const float spanX = static_cast<float>(std::max(1u, endX - cx * step)) * spacing;
                const std::uint32_t chunkIdx = cz * cxCount + cx;

                for (std::uint32_t py = 0u; py < splatRes; ++py) {
                    const float vz = chunkMinZ + (static_cast<float>(py) / static_cast<float>(std::max(1u, splatRes - 1u))) * spanZ;
                    for (std::uint32_t px = 0u; px < splatRes; ++px) {
                        const float vx = chunkMinX + (static_cast<float>(px) / static_cast<float>(std::max(1u, splatRes - 1u))) * spanX;
                        const float dist = std::hypot(vx - localX, vz - localZ);
                        const float wFall = EvalFalloffWeight(dist, radius, settings.Falloff);
                        if (wFall <= 1e-4f) continue;

                        std::uint8_t oldU8[8]{};
                        if (!kite_terrain_get_splat_pixel(terrainComp, chunkIdx, px, py, oldU8)) continue;

                        std::array<float, 8> fw{};
                        for (std::uint32_t l = 0u; l < activeLayers; ++l) {
                            fw[l] = static_cast<float>(oldU8[l]) / 255.0f;
                        }

                        const float delta = paintDelta * wFall;
                        if (!invert) {
                            fw[targetLayer] = std::min(1.0f, fw[targetLayer] + delta);
                            const float rem = std::max(0.0f, 1.0f - fw[targetLayer]);
                            float otherSum = 0.0f;
                            for (std::uint32_t l = 0u; l < activeLayers; ++l) {
                                if (l != targetLayer) otherSum += fw[l];
                            }
                            if (otherSum > 1e-6f) {
                                const float scale = rem / otherSum;
                                for (std::uint32_t l = 0u; l < activeLayers; ++l) {
                                    if (l != targetLayer) fw[l] *= scale;
                                }
                            } else if (activeLayers > 1u) {
                                const float even = rem / static_cast<float>(activeLayers - 1u);
                                for (std::uint32_t l = 0u; l < activeLayers; ++l) {
                                    if (l != targetLayer) fw[l] = even;
                                }
                            }
                        } else {
                            fw[targetLayer] = std::max(0.0f, fw[targetLayer] - delta);
                        }

                        const auto nextU8 = QuantizeSumTo255(fw, activeLayers);
                        if (std::memcmp(oldU8, nextU8.data(), 8u) != 0) {
                            std::uint8_t oldRawW[8]{};
                            std::uint8_t oldRawMask = 255u;
                            (void)kite_terrain_get_layer_splat_raw(
                                terrainComp, targetLayerId, chunkIdx, px, py, oldRawW, &oldRawMask);
                            kite_terrain_set_splat_pixel(terrainComp, chunkIdx, px, py, nextU8.data());
                            std::uint8_t newRawW[8]{};
                            std::uint8_t newRawMask = 255u;
                            (void)kite_terrain_get_layer_splat_raw(
                                terrainComp, targetLayerId, chunkIdx, px, py, newRawW, &newRawMask);
                            ioDelta.RecordSplat(chunkIdx, px, py, oldRawW, newRawW, oldRawMask, newRawMask);
                            ioDelta.ExpandBounds(vx - spacing, elevation - 1.0f, vz - spacing,
                                                 vx + spacing, elevation + 1.0f, vz + spacing);
                            modified = true;
                        }
                    }
                }
            }
        }
        (void)kite_terrain_end_edit_batch(terrainComp);
        if (modified) {
            kite_terrain_sync_preview_dirty(terrainComp);
        }
        return modified;
    }

    // Height sculpting modes (RaiseLower, Smooth, Flatten, Ramp, Noise, CustomAlphaStamp)
    const int minVx = std::max(0, static_cast<int>(std::floor((localX - radius) / spacing)));
    const int maxVx = std::min(static_cast<int>(width - 1u), static_cast<int>(std::ceil((localX + radius) / spacing)));
    const int minVz = std::max(0, static_cast<int>(std::floor((localZ - radius) / spacing)));
    const int maxVz = std::min(static_cast<int>(depth - 1u), static_cast<int>(std::ceil((localZ + radius) / spacing)));
    if (maxVx < minVx || maxVz < minVz) return false;

    const std::size_t boxW = static_cast<std::size_t>(maxVx - minVx + 1);
    const std::size_t boxH = static_cast<std::size_t>(maxVz - minVz + 1);
    std::vector<float> oldBox(boxW * boxH, 0.0f);
    for (int z = minVz; z <= maxVz; ++z) {
        for (int x = minVx; x <= maxVx; ++x) {
            float h = 0.0f;
            kite_terrain_get_height(terrainComp, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z), &h);
            oldBox[static_cast<std::size_t>(z - minVz) * boxW + (x - minVx)] = h;
        }
    }

    kite_terrain_begin_edit_batch(terrainComp);
    for (int z = minVz; z <= maxVz; ++z) {
        const float vz = static_cast<float>(z) * spacing;
        for (int x = minVx; x <= maxVx; ++x) {
            const float vx = static_cast<float>(x) * spacing;
            const float dist = std::hypot(vx - localX, vz - localZ);
            const float wFall = EvalFalloffWeight(dist, radius, settings.Falloff);
            if (wFall <= 1e-4f) continue;

            const float oldH = oldBox[static_cast<std::size_t>(z - minVz) * boxW + (x - minVx)];
            float newH = oldH;

            switch (settings.Mode) {
            case TerrainBrushMode::RaiseLower: {
                newH = oldH + dirSign * settings.Strength * clampedDt * wFall;
                break;
            }
            case TerrainBrushMode::Smooth: {
                float sum = 0.0f;
                int count = 0;
                for (int oz = -1; oz <= 1; ++oz) {
                    const int nz = std::clamp(z + oz, 0, static_cast<int>(depth - 1u));
                    for (int ox = -1; ox <= 1; ++ox) {
                        const int nx = std::clamp(x + ox, 0, static_cast<int>(width - 1u));
                        float nh = oldH;
                        if (nx >= minVx && nx <= maxVx && nz >= minVz && nz <= maxVz) {
                            nh = oldBox[static_cast<std::size_t>(nz - minVz) * boxW + (nx - minVx)];
                        } else {
                            kite_terrain_get_height(
                                terrainComp, static_cast<std::uint32_t>(nx), static_cast<std::uint32_t>(nz), &nh);
                        }
                        sum += nh;
                        ++count;
                    }
                }
                const float avg = (count > 0) ? (sum / static_cast<float>(count)) : oldH;
                const float alpha = std::clamp(settings.Strength * clampedDt * wFall * 0.5f, 0.0f, 1.0f);
                newH = oldH + (avg - oldH) * alpha;
                break;
            }
            case TerrainBrushMode::Flatten: {
                const float alpha = std::clamp(settings.Strength * clampedDt * wFall * 0.5f, 0.0f, 1.0f);
                newH = oldH + (settings.FlattenHeight - oldH) * alpha;
                break;
            }
            case TerrainBrushMode::Ramp: {
                float targetH = settings.FlattenHeight;
                if (settings.HasRampStart) {
                    const float endH = (settings.HasRampEnd &&
                                        std::abs(settings.RampEndLocal[1] - settings.RampStartLocal[1]) > 0.05f)
                        ? settings.RampEndLocal[1]
                        : settings.FlattenHeight;
                    const float dxR = localX - settings.RampStartLocal[0];
                    const float dzR = localZ - settings.RampStartLocal[2];
                    const float lenSq = dxR * dxR + dzR * dzR;
                    if (lenSq > 1e-4f) {
                        const float t = std::clamp(
                            ((vx - settings.RampStartLocal[0]) * dxR + (vz - settings.RampStartLocal[2]) * dzR) / lenSq,
                            0.0f, 1.0f);
                        targetH = settings.RampStartLocal[1] + (endH - settings.RampStartLocal[1]) * t;
                    } else {
                        targetH = settings.RampStartLocal[1];
                    }
                }
                const float alpha = std::clamp(settings.Strength * clampedDt * wFall * 0.7f, 0.0f, 1.0f);
                newH = oldH + (targetH - oldH) * alpha;
                break;
            }
            case TerrainBrushMode::Noise: {
                auto sampleOldBox = [&](int sx, int sz) noexcept -> float {
                    if (sx >= minVx && sx <= maxVx && sz >= minVz && sz <= maxVz) {
                        return oldBox[static_cast<std::size_t>(sz - minVz) * boxW + (sx - minVx)];
                    }
                    float nh = oldH;
                    kite_terrain_get_height(terrainComp, static_cast<std::uint32_t>(sx), static_cast<std::uint32_t>(sz), &nh);
                    return nh;
                };
                const float n = FbmNoise2D(vx * settings.NoiseFrequency, vz * settings.NoiseFrequency);
                const float hL = sampleOldBox(std::max(0, x - 1), z);
                const float hR = sampleOldBox(std::min<int>(width - 1, x + 1), z);
                const float hD = sampleOldBox(x, std::max(0, z - 1));
                const float hU = sampleOldBox(x, std::min<int>(depth - 1, z + 1));
                const float avgNeighbor = 0.25f * (hL + hR + hD + hU);
                const float eroded = oldH + (avgNeighbor - oldH) * 0.15f * wFall;
                newH = eroded + dirSign * n * settings.Strength * clampedDt * wFall;
                break;
            }
            case TerrainBrushMode::CustomAlphaStamp: {
                const float u = 0.5f + (vx - localX) / (2.0f * radius);
                const float v = 0.5f + (vz - localZ) / (2.0f * radius);
                const float stampVal = (optionalStamp && !optionalStamp->Empty())
                    ? optionalStamp->SampleRotated(u, v, settings.StampRotationDeg)
                    : wFall;
                newH = oldH + dirSign * stampVal * settings.Strength * clampedDt * wFall;
                break;
            }
            case TerrainBrushMode::Terrace: {
                const float stepH = std::max(0.25f, settings.TerraceStepHeight);
                const float phaseShift = invert ? (0.5f * stepH) : 0.0f;
                const float shifted = oldH - phaseShift;
                const float band = std::floor(shifted / stepH);
                const float frac = (shifted / stepH) - band;
                const float expPow = 1.0f + std::clamp(settings.TerraceSharpness, 0.05f, 0.99f) * 10.0f;
                const float remapped = (frac < 0.5f)
                    ? (0.5f * std::pow(std::clamp(2.0f * frac, 0.0f, 1.0f), expPow))
                    : (1.0f - 0.5f * std::pow(std::clamp(2.0f * (1.0f - frac), 0.0f, 1.0f), expPow));
                const float targetTerrace = phaseShift + (band + remapped) * stepH;
                const float alpha = std::clamp(settings.Strength * clampedDt * wFall * 0.75f, 0.0f, 1.0f);
                newH = oldH + (targetTerrace - oldH) * alpha;
                break;
            }
            case TerrainBrushMode::Erosion: {
                auto sampleOldBox = [&](int sx, int sz) noexcept -> float {
                    if (sx >= minVx && sx <= maxVx && sz >= minVz && sz <= maxVz) {
                        return oldBox[static_cast<std::size_t>(sz - minVz) * boxW + (sx - minVx)];
                    }
                    float nh = oldH;
                    kite_terrain_get_height(terrainComp, static_cast<std::uint32_t>(sx), static_cast<std::uint32_t>(sz), &nh);
                    return nh;
                };
                const float hL = sampleOldBox(std::max(0, x - 1), z);
                const float hR = sampleOldBox(std::min<int>(width - 1, x + 1), z);
                const float hD = sampleOldBox(x, std::max(0, z - 1));
                const float hU = sampleOldBox(x, std::min<int>(depth - 1, z + 1));
                const float talusAngleRad = std::clamp(settings.ErosionTalusAngleDeg, 5.0f, 80.0f) * (3.14159265359f / 180.0f);
                const float talus = spacing * std::tan(talusAngleRad);
                const float neighbors[4]{hL, hR, hD, hU};
                float deltaSum = 0.0f;
                float maxDownDrop = 0.0f;
                for (float nh : neighbors) {
                    const float diff = oldH - nh;
                    if (diff > talus) {
                        deltaSum -= 0.25f * (diff - talus);
                        maxDownDrop = std::max(maxDownDrop, diff - talus);
                    } else if (-diff > talus) {
                        deltaSum += 0.25f * ((-diff) - talus);
                    }
                }
                const float hydraulic = -0.15f * maxDownDrop;
                const float alpha = std::clamp(settings.Strength * clampedDt * wFall * 0.5f, 0.0f, 1.0f);
                newH = oldH + dirSign * (deltaSum + hydraulic) * alpha;
                break;
            }
            default:
                break;
            }

            if (std::abs(newH - oldH) > 1e-6f) {
                float oldRawH = oldH;
                std::uint8_t oldRawMask = 255u;
                (void)kite_terrain_get_layer_height_raw(
                    terrainComp, targetLayerId, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z),
                    &oldRawH, &oldRawMask);
                kite_terrain_set_height(terrainComp, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z), newH);
                float newRawH = newH;
                std::uint8_t newRawMask = 255u;
                (void)kite_terrain_get_layer_height_raw(
                    terrainComp, targetLayerId, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z),
                    &newRawH, &newRawMask);
                ioDelta.RecordHeight(
                    static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z),
                    oldRawH, newRawH, oldRawMask, newRawMask);
                ioDelta.ExpandBounds(vx - spacing, elevation + std::min(oldH, newH), vz - spacing,
                                     vx + spacing, elevation + std::max(oldH, newH), vz + spacing);
                modified = true;
            }
        }
    }
    (void)kite_terrain_end_edit_batch(terrainComp);

    if (modified) {
        kite_terrain_sync_preview_dirty(terrainComp);
    }
    return modified;
}

bool TerrainBrushEngine::ApplyStrokeSegment(void* terrainComp,
                                              const TerrainBrushSettings& settings,
                                              const AlphaStampBuffer* optionalStamp,
                                              float fromLocalX,
                                              float fromLocalZ,
                                              float toLocalX,
                                              float toLocalZ,
                                              float dt,
                                              bool invert,
                                              TerrainStrokeDelta& ioDelta) {
    const float dx = toLocalX - fromLocalX;
    const float dz = toLocalZ - fromLocalZ;
    const float dist = std::hypot(dx, dz);
    const float spacing = std::max(0.25f, settings.Radius * std::clamp(settings.StrokeSpacingFraction, 0.05f, 1.0f));
    const std::uint32_t steps = std::clamp<std::uint32_t>(
        static_cast<std::uint32_t>(std::ceil(dist / spacing)), 1u, 32u);
    const float subDt = std::max(0.005f, dt / static_cast<float>(steps));
    bool anyModified = false;
    for (std::uint32_t i = 1u; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        if (ApplyDab(terrainComp, settings, optionalStamp,
                     fromLocalX + dx * t, fromLocalZ + dz * t, subDt, invert, ioDelta)) {
            anyModified = true;
        }
    }
    return anyModified;
}

bool TerrainBrushEngine::EndStrokeCommit(void* terrainComp, TerrainStrokeDelta& delta) {
    if (!terrainComp || delta.IsEmpty()) {
        return false;
    }
    delta.FinalizeCompact();
    return kite_terrain_commit_bounds(
        terrainComp, delta.BoundsMin, delta.BoundsMax, delta.ModificationMask);
}

} // namespace KiteTerrainEditor
