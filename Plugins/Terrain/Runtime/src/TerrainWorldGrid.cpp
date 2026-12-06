#include <KiteTerrain/TerrainWorldGrid.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace KiteTerrain {
namespace {

inline double Hash2D(std::int64_t ix, std::int64_t iz, std::uint64_t seed) noexcept {
    std::uint64_t h = seed ^ (static_cast<std::uint64_t>(ix) * 0x9e3779b97f4a7c15ull) ^
                      (static_cast<std::uint64_t>(iz) * 0xbf58476d1ce4e5b9ull);
    h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ull;
    h = (h ^ (h >> 27)) * 0x94d049bb133111ebull;
    h ^= (h >> 31);
    return static_cast<double>(h & 0xFFFFFFFFull) / static_cast<double>(0xFFFFFFFFull);
}

inline double SmoothStep5(double t) noexcept {
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

inline double ValueNoise2D(double x, double z, std::uint64_t seed) noexcept {
    const double fx = std::floor(x);
    const double fz = std::floor(z);
    const auto ix = static_cast<std::int64_t>(fx);
    const auto iz = static_cast<std::int64_t>(fz);
    const double ux = SmoothStep5(x - fx);
    const double uz = SmoothStep5(z - fz);

    const double v00 = Hash2D(ix, iz, seed);
    const double v10 = Hash2D(ix + 1, iz, seed);
    const double v01 = Hash2D(ix, iz + 1, seed);
    const double v11 = Hash2D(ix + 1, iz + 1, seed);

    const double a = v00 + (v10 - v00) * ux;
    const double b = v01 + (v11 - v01) * ux;
    return (a + (b - a) * uz) * 2.0 - 1.0;
}

inline std::uint64_t PackLocalVertexKey(std::uint32_t vx, std::uint32_t vz) noexcept {
    return (static_cast<std::uint64_t>(vz) << 32) | static_cast<std::uint64_t>(vx);
}

} // namespace

void TerrainWorldGrid::Configure(const TerrainWorldGridConfig& config) {
    m_Config = config;
    if (m_Config.TileVertsPerSide < 33u) m_Config.TileVertsPerSide = 33u;
    if (m_Config.ChunkSize != 33u && m_Config.ChunkSize != 65u) m_Config.ChunkSize = 33u;
    if (m_Config.SplatResPerChunk == 0u || m_Config.SplatResPerChunk > 512u) m_Config.SplatResPerChunk = 32u;
    if (!std::isfinite(m_Config.Spacing) || m_Config.Spacing < 0.05f) m_Config.Spacing = 2.0f;
}

double TerrainWorldGrid::TileWorldSpan() const noexcept {
    return static_cast<double>(m_Config.TileVertsPerSide - 1u) * static_cast<double>(m_Config.Spacing);
}

TerrainTileCoord TerrainWorldGrid::WorldToTileCoordD(double worldX, double worldZ) const noexcept {
    const double span = TileWorldSpan();
    const double inv = (span > 1e-6) ? (1.0 / span) : 1.0;
    return TerrainTileCoord{
        static_cast<std::int32_t>(std::floor((worldX - m_Config.WorldOriginX) * inv)),
        static_cast<std::int32_t>(std::floor((worldZ - m_Config.WorldOriginZ) * inv))
    };
}

void TerrainWorldGrid::GetTileOriginD(TerrainTileCoord coord, double& outOriginX, double& outOriginZ) const noexcept {
    const double span = TileWorldSpan();
    outOriginX = m_Config.WorldOriginX + static_cast<double>(coord.X) * span;
    outOriginZ = m_Config.WorldOriginZ + static_cast<double>(coord.Z) * span;
}

void TerrainWorldGrid::RegisterAuthoredTile(TerrainTileCoord coord, std::string vfsPath) {
    m_AuthoredTiles[coord] = std::move(vfsPath);
}

bool TerrainWorldGrid::UnregisterAuthoredTile(TerrainTileCoord coord) {
    return m_AuthoredTiles.erase(coord) > 0u;
}

bool TerrainWorldGrid::HasAuthoredTile(TerrainTileCoord coord) const {
    return m_AuthoredTiles.contains(coord);
}

std::string TerrainWorldGrid::GetAuthoredTilePath(TerrainTileCoord coord) const {
    const auto it = m_AuthoredTiles.find(coord);
    return (it != m_AuthoredTiles.end()) ? it->second : std::string{};
}

void TerrainWorldGrid::ClearAuthoredTiles() {
    m_AuthoredTiles.clear();
}

float TerrainWorldGrid::SampleProceduralRawHeightD(double worldX, double worldZ) const noexcept {
    const auto& p = m_Config.Procedural;
    if (!p.Enabled) return p.BaseElevation;

    const std::uint32_t octaves = std::clamp(p.Octaves, 1u, 10u);
    double freq = std::max(1e-6, static_cast<double>(p.Frequency));
    double amp = 1.0;
    double normSum = 0.0;
    double fbmSum = 0.0;
    double ridgeSum = 0.0;

    for (std::uint32_t o = 0u; o < octaves; ++o) {
        const double n = ValueNoise2D(worldX * freq, worldZ * freq, p.Seed + static_cast<std::uint64_t>(o) * 7919ull);
        fbmSum += n * amp;
        const double r = 1.0 - std::abs(n);
        ridgeSum += (r * r * 2.0 - 1.0) * amp;
        normSum += amp;
        freq *= static_cast<double>(std::max(1.1f, p.Lacunarity));
        amp *= static_cast<double>(std::clamp(p.Persistence, 0.05f, 0.95f));
    }

    const double invNorm = (normSum > 1e-8) ? (1.0 / normSum) : 1.0;
    const double ridgeBlend = std::clamp(static_cast<double>(p.MountainRidgeWeight), 0.0, 1.0);
    const double combined = (fbmSum * invNorm) * (1.0 - ridgeBlend) + (ridgeSum * invNorm) * ridgeBlend;
    return p.BaseElevation + static_cast<float>(combined * static_cast<double>(p.Amplitude));
}

float TerrainWorldGrid::EvaluateProceduralHeightD(double worldX, double worldZ) const noexcept {
    float h = SampleProceduralRawHeightD(worldX, worldZ);
    const double span = TileWorldSpan();
    if (span > 1e-6 && m_Config.Spacing > 0.0f && !m_SparseDeltas.empty()) {
        const TerrainTileCoord tc = WorldToTileCoordD(worldX, worldZ);
        if (m_SparseDeltas.contains(tc)) {
            double ox = 0.0, oz = 0.0;
            GetTileOriginD(tc, ox, oz);
            const double fx = (worldX - ox) / static_cast<double>(m_Config.Spacing);
            const double fz = (worldZ - oz) / static_cast<double>(m_Config.Spacing);
            const std::uint32_t maxV = m_Config.TileVertsPerSide - 1u;
            const std::uint32_t x0 = static_cast<std::uint32_t>(std::clamp<std::int64_t>(static_cast<std::int64_t>(std::floor(fx)), 0, maxV));
            const std::uint32_t z0 = static_cast<std::uint32_t>(std::clamp<std::int64_t>(static_cast<std::int64_t>(std::floor(fz)), 0, maxV));
            const std::uint32_t x1 = std::min(x0 + 1u, maxV);
            const std::uint32_t z1 = std::min(z0 + 1u, maxV);
            const float tx = static_cast<float>(std::clamp(fx - static_cast<double>(x0), 0.0, 1.0));
            const float tz = static_cast<float>(std::clamp(fz - static_cast<double>(z0), 0.0, 1.0));
            const float d00 = GetSparseHeightDelta(tc, x0, z0);
            const float d10 = GetSparseHeightDelta(tc, x1, z0);
            const float d01 = GetSparseHeightDelta(tc, x0, z1);
            const float d11 = GetSparseHeightDelta(tc, x1, z1);
            const float d0 = d00 + (d10 - d00) * tx;
            const float d1 = d01 + (d11 - d01) * tx;
            h += d0 + (d1 - d0) * tz;
        }
    }
    return h;
}

void TerrainWorldGrid::EvaluateProceduralSurfaceD(double worldX, double worldZ,
                                                  float& outHeight,
                                                  float outNormal[3],
                                                  std::uint8_t outSplat8[8]) const noexcept {
    const double eps = std::max(0.25, static_cast<double>(m_Config.Spacing) * 0.5);
    outHeight = EvaluateProceduralHeightD(worldX, worldZ);
    const float hL = EvaluateProceduralHeightD(worldX - eps, worldZ);
    const float hR = EvaluateProceduralHeightD(worldX + eps, worldZ);
    const float hD = EvaluateProceduralHeightD(worldX, worldZ - eps);
    const float hU = EvaluateProceduralHeightD(worldX, worldZ + eps);

    const float dx = (hR - hL) / static_cast<float>(2.0 * eps);
    const float dz = (hU - hD) / static_cast<float>(2.0 * eps);
    const float invLen = 1.0f / std::sqrt(dx * dx + 1.0f + dz * dz);
    outNormal[0] = -dx * invLen;
    outNormal[1] = invLen;
    outNormal[2] = -dz * invLen;

    // Deterministic biome 8-layer splat classification (Grass / Dirt / Rock / Snow / Gravel / Sand / Cliff / Moss)
    for (int i = 0; i < 8; ++i) outSplat8[i] = 0u;
    const float ny = std::clamp(outNormal[1], 0.0f, 1.0f);
    const float amp = std::max(1.0f, m_Config.Procedural.Amplitude);
    const float relH = (outHeight - m_Config.Procedural.BaseElevation) / amp;
    if (ny < 0.68f) {
        outSplat8[2] = 255u; // Steep Rock
    } else if (relH > 0.55f) {
        outSplat8[3] = 255u; // High-altitude Snow
    } else if (relH < -0.25f) {
        outSplat8[5] = 255u; // Low-basin Sand
    } else if (ny < 0.85f) {
        outSplat8[1] = 255u; // Moderate-slope Dirt
    } else {
        outSplat8[0] = 255u; // Gentle Grass
    }
}

void TerrainWorldGrid::RecordSparseHeightDelta(TerrainTileCoord coord, std::uint32_t vx, std::uint32_t vz, float heightDelta) {
    if (std::abs(heightDelta) <= 1e-6f) {
        const auto it = m_SparseDeltas.find(coord);
        if (it != m_SparseDeltas.end()) {
            it->second.erase(PackLocalVertexKey(vx, vz));
            if (it->second.empty()) m_SparseDeltas.erase(it);
        }
        return;
    }
    m_SparseDeltas[coord][PackLocalVertexKey(vx, vz)] = heightDelta;
}

float TerrainWorldGrid::GetSparseHeightDelta(TerrainTileCoord coord, std::uint32_t vx, std::uint32_t vz) const noexcept {
    const auto it = m_SparseDeltas.find(coord);
    if (it == m_SparseDeltas.end()) return 0.0f;
    const auto vit = it->second.find(PackLocalVertexKey(vx, vz));
    return (vit != it->second.end()) ? vit->second : 0.0f;
}

bool TerrainWorldGrid::HasSparseDeltasForTile(TerrainTileCoord coord) const {
    const auto it = m_SparseDeltas.find(coord);
    return it != m_SparseDeltas.end() && !it->second.empty();
}

void TerrainWorldGrid::ClearSparseDeltas() {
    m_SparseDeltas.clear();
}

bool TerrainWorldGrid::BuildTileChunkPayload(TerrainTileCoord tileCoord,
                                             std::uint32_t chunkX,
                                             std::uint32_t chunkZ,
                                             StreamedChunkPayload& outPayload) const {
    if (!m_Config.Procedural.Enabled) return false;
    const std::uint32_t step = (m_Config.ChunkSize > 1u) ? (m_Config.ChunkSize - 1u) : 32u;
    const std::uint32_t maxV = m_Config.TileVertsPerSide - 1u;
    const std::uint32_t startX = chunkX * step;
    const std::uint32_t startZ = chunkZ * step;
    if (startX >= maxV || startZ >= maxV) return false;

    const std::uint32_t endX = std::min(startX + step, maxV);
    const std::uint32_t endZ = std::min(startZ + step, maxV);
    const std::uint32_t sizeX = endX - startX + 1u;
    const std::uint32_t sizeZ = endZ - startZ + 1u;

    const std::uint32_t chunksPerSide = (maxV > 0u) ? ((maxV - 1u) / step + 1u) : 1u;
    const std::uint32_t chunkSide = m_Config.ChunkSize;

    double tileOriginX = 0.0, tileOriginZ = 0.0;
    GetTileOriginD(tileCoord, tileOriginX, tileOriginZ);

    outPayload = {};
    outPayload.ChunkIndex = chunkZ * chunksPerSide + chunkX;
    outPayload.ChunkX = chunkX;
    outPayload.ChunkZ = chunkZ;
    outPayload.ChunkSide = chunkSide;
    outPayload.SplatResolution = m_Config.SplatResPerChunk;
    outPayload.Spacing = m_Config.Spacing;
    outPayload.Elevation = m_Config.Procedural.BaseElevation;
    outPayload.LocalHeights.resize(static_cast<std::size_t>(chunkSide) * chunkSide);
    outPayload.LocalHoles.assign(static_cast<std::size_t>(chunkSide - 1u) * (chunkSide - 1u), 0u);

    float minY = std::numeric_limits<float>::max();
    float maxY = std::numeric_limits<float>::lowest();
    for (std::uint32_t lz = 0u; lz < chunkSide; ++lz) {
        const std::uint32_t gz = std::min(startZ + lz, maxV);
        const double wz = tileOriginZ + static_cast<double>(gz) * static_cast<double>(m_Config.Spacing);
        for (std::uint32_t lx = 0u; lx < chunkSide; ++lx) {
            const std::uint32_t gx = std::min(startX + lx, maxV);
            const double wx = tileOriginX + static_cast<double>(gx) * static_cast<double>(m_Config.Spacing);
            // Boundary-exact: sample raw double height and add matching corner sparse delta
            const float h = SampleProceduralRawHeightD(wx, wz) + GetSparseHeightDelta(tileCoord, gx, gz);
            outPayload.LocalHeights[static_cast<std::size_t>(lz) * chunkSide + lx] = h;
            minY = std::min(minY, h);
            maxY = std::max(maxY, h);
        }
    }
    outPayload.MinY = minY;
    outPayload.MaxY = maxY;

    // Populate 1-vertex neighbor halos deterministically using continuous procedural evaluation + neighbor sparse deltas.
    outPayload.HaloWest.resize(chunkSide);
    outPayload.HaloEast.resize(chunkSide);
    outPayload.HaloSouth.resize(chunkSide);
    outPayload.HaloNorth.resize(chunkSide);
    const std::int64_t westX = static_cast<std::int64_t>(startX) - 1;
    const std::int64_t eastX = static_cast<std::int64_t>(endX) + 1;
    const std::int64_t southZ = static_cast<std::int64_t>(startZ) - 1;
    const std::int64_t northZ = static_cast<std::int64_t>(endZ) + 1;
    for (std::uint32_t i = 0u; i < chunkSide; ++i) {
        const std::uint32_t gz = std::min(startZ + i, maxV);
        const std::uint32_t gx = std::min(startX + i, maxV);
        const double wz = tileOriginZ + static_cast<double>(gz) * static_cast<double>(m_Config.Spacing);
        const double wx = tileOriginX + static_cast<double>(gx) * static_cast<double>(m_Config.Spacing);
        outPayload.HaloWest[i]  = EvaluateProceduralHeightD(tileOriginX + static_cast<double>(westX) * m_Config.Spacing, wz);
        outPayload.HaloEast[i]  = EvaluateProceduralHeightD(tileOriginX + static_cast<double>(eastX) * m_Config.Spacing, wz);
        outPayload.HaloSouth[i] = EvaluateProceduralHeightD(wx, tileOriginZ + static_cast<double>(southZ) * m_Config.Spacing);
        outPayload.HaloNorth[i] = EvaluateProceduralHeightD(wx, tileOriginZ + static_cast<double>(northZ) * m_Config.Spacing);
    }

    const std::size_t splatPixels = static_cast<std::size_t>(outPayload.SplatResolution) * outPayload.SplatResolution;
    outPayload.Splat0RGBA.resize(splatPixels * 4u, 0u);
    outPayload.Splat1RGBA.resize(splatPixels * 4u, 0u);
    const double chunkWorldW = static_cast<double>(endX - startX) * static_cast<double>(m_Config.Spacing);
    const double chunkWorldD = static_cast<double>(endZ - startZ) * static_cast<double>(m_Config.Spacing);
    const double chunkOriginX = tileOriginX + static_cast<double>(startX) * static_cast<double>(m_Config.Spacing);
    const double chunkOriginZ = tileOriginZ + static_cast<double>(startZ) * static_cast<double>(m_Config.Spacing);

    for (std::uint32_t py = 0u; py < outPayload.SplatResolution; ++py) {
        const double v = (static_cast<double>(py) + 0.5) / static_cast<double>(outPayload.SplatResolution);
        const double wz = chunkOriginZ + v * chunkWorldD;
        for (std::uint32_t px = 0u; px < outPayload.SplatResolution; ++px) {
            const double u = (static_cast<double>(px) + 0.5) / static_cast<double>(outPayload.SplatResolution);
            const double wx = chunkOriginX + u * chunkWorldW;
            float sh = 0.0f;
            float sn[3]{};
            std::uint8_t splat8[8]{};
            EvaluateProceduralSurfaceD(wx, wz, sh, sn, splat8);
            const std::size_t off = (static_cast<std::size_t>(py) * outPayload.SplatResolution + px) * 4u;
            for (int c = 0; c < 4; ++c) {
                outPayload.Splat0RGBA[off + c] = splat8[c];
                outPayload.Splat1RGBA[off + c] = splat8[4 + c];
            }
        }
    }

    outPayload.RamBytes = outPayload.LocalHeights.size() * sizeof(float) +
                          outPayload.LocalHoles.size() +
                          outPayload.Splat0RGBA.size() +
                          outPayload.Splat1RGBA.size();
    return true;
}

bool TerrainWorldGrid::SampleWorldD(double worldX,
                                    double worldZ,
                                    const NativeTerrain* activeFallbackTerrain,
                                    const double activeFallbackOriginXZ[2],
                                    float& outHeight,
                                    float outNormal[3],
                                    std::uint8_t* outSplat8) const noexcept {
    if (activeFallbackTerrain && !activeFallbackTerrain->Heights.empty() && activeFallbackTerrain->Spacing > 0.0f) {
        const double ox = activeFallbackOriginXZ ? activeFallbackOriginXZ[0] : 0.0;
        const double oz = activeFallbackOriginXZ ? activeFallbackOriginXZ[1] : 0.0;
        const double gx = (worldX - ox) / static_cast<double>(activeFallbackTerrain->Spacing);
        const double gz = (worldZ - oz) / static_cast<double>(activeFallbackTerrain->Spacing);
        const std::uint32_t w = activeFallbackTerrain->Width;
        const std::uint32_t d = activeFallbackTerrain->Depth;
        if (w >= 2u && d >= 2u && gx >= 0.0 && gz >= 0.0 &&
            gx <= static_cast<double>(w - 1u) && gz <= static_cast<double>(d - 1u)) {
            const std::uint32_t ix = std::min(static_cast<std::uint32_t>(std::floor(gx)), w - 2u);
            const std::uint32_t iz = std::min(static_cast<std::uint32_t>(std::floor(gz)), d - 2u);
            const float tx = static_cast<float>(gx - static_cast<double>(ix));
            const float tz = static_cast<float>(gz - static_cast<double>(iz));
            const auto H = [&](std::uint32_t vx, std::uint32_t vz) -> float {
                return activeFallbackTerrain->Heights[static_cast<std::size_t>(vz) * w + vx];
            };
            const float h00 = H(ix, iz), h10 = H(ix + 1u, iz);
            const float h01 = H(ix, iz + 1u), h11 = H(ix + 1u, iz + 1u);
            const float h0 = h00 + (h10 - h00) * tx;
            const float h1 = h01 + (h11 - h01) * tx;
            outHeight = activeFallbackTerrain->Elevation + h0 + (h1 - h0) * tz;

            const float inv2S = 1.0f / (2.0f * activeFallbackTerrain->Spacing);
            const float hL = H(ix > 0u ? ix - 1u : ix, iz);
            const float hR = H(std::min(ix + 1u, w - 1u), iz);
            const float hD = H(ix, iz > 0u ? iz - 1u : iz);
            const float hU = H(ix, std::min(iz + 1u, d - 1u));
            const float dx = (hR - hL) * inv2S;
            const float dz = (hU - hD) * inv2S;
            const float invL = 1.0f / std::sqrt(dx * dx + 1.0f + dz * dz);
            outNormal[0] = -dx * invL;
            outNormal[1] = invL;
            outNormal[2] = -dz * invL;
            if (outSplat8) {
                for (int i = 0; i < 8; ++i) outSplat8[i] = 0u;
                outSplat8[0] = 255u;
            }
            return true;
        }
    }

    if (!m_Config.Procedural.Enabled) return false;
    std::uint8_t localSplat[8]{};
    EvaluateProceduralSurfaceD(worldX, worldZ, outHeight, outNormal, localSplat);
    if (outSplat8) {
        for (int i = 0; i < 8; ++i) outSplat8[i] = localSplat[i];
    }
    return true;
}

} // namespace KiteTerrain
