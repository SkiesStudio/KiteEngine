#include <Kite/TerrainCooker.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/StaticMeshLOD.hpp>
#include <Kite/StaticMeshlet.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace Kite {
namespace {

glm::vec3 ComputeTerrainNormalAt(const ParsedTerrainKtdc& terrain, uint32_t gx, uint32_t gz) noexcept {
    const uint32_t w = terrain.Width;
    const uint32_t d = terrain.Depth;
    const uint32_t x0 = (gx > 0u) ? (gx - 1u) : gx;
    const uint32_t x1 = (gx + 1u < w) ? (gx + 1u) : gx;
    const uint32_t z0 = (gz > 0u) ? (gz - 1u) : gz;
    const uint32_t z1 = (gz + 1u < d) ? (gz + 1u) : gz;
    const float dx = static_cast<float>(x1 - x0) * terrain.Spacing;
    const float dz = static_cast<float>(z1 - z0) * terrain.Spacing;
    const float hL = terrain.Heights[static_cast<size_t>(gz) * w + x0];
    const float hR = terrain.Heights[static_cast<size_t>(gz) * w + x1];
    const float hD = terrain.Heights[static_cast<size_t>(z0) * w + gx];
    const float hU = terrain.Heights[static_cast<size_t>(z1) * w + gx];
    const float sx = (dx > 1e-6f) ? ((hR - hL) / dx) : 0.0f;
    const float sz = (dz > 1e-6f) ? ((hU - hD) / dz) : 0.0f;
    glm::vec3 n(-sx, 1.0f, -sz);
    const float len = glm::length(n);
    return (len > 1e-6f) ? (n / len) : glm::vec3(0.0f, 1.0f, 0.0f);
}

} // namespace

SHA256Digest TerrainCooker::ComputeTerrainNaniteProductKey(
    uint64_t canonicalAssetUUID,
    const std::string& normalizedDataPath,
    const SHA256Digest& layrAndHeightHash,
    const SHA256Digest& cookProfileHash) {
    SHA256Hasher h;
    const char domain[] = "KiteTerrainNaniteVPAG_v1";
    h.Update(domain, sizeof(domain) - 1u);
    h.Update(&canonicalAssetUUID, sizeof(canonicalAssetUUID));
    h.Update(normalizedDataPath.data(), normalizedDataPath.size());
    h.Update(layrAndHeightHash.Bytes.data(), layrAndHeightHash.Bytes.size());
    h.Update(cookProfileHash.Bytes.data(), cookProfileHash.Bytes.size());
    return h.Finalize();
}

bool TerrainCooker::CookTerrainNaniteTiles(
    const ParsedTerrainKtdc& terrain,
    const SHA256Digest& productKey,
    const TerrainNaniteCookOptions& options,
    TerrainNaniteCookResult& outResult) {
    outResult = {};
    outResult.ProductKey = productKey;
    if (terrain.Width < 2u || terrain.Depth < 2u ||
        terrain.Heights.size() != static_cast<size_t>(terrain.Width) * terrain.Depth) {
        outResult.ErrorMessage = "TerrainCooker::CookTerrainNaniteTiles: invalid terrain dimensions or height array.";
        return false;
    }

    const uint32_t chunkStep = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const uint32_t chunksX = std::max(1u, terrain.ChunksX);
    const uint32_t chunksZ = std::max(1u, terrain.ChunksZ);
    const uint32_t stride = std::clamp(options.TileChunkStride, 1u, 8u);
    const uint32_t tilesX = (chunksX + stride - 1u) / stride;
    const uint32_t tilesZ = (chunksZ + stride - 1u) / stride;
    const std::string keyPrefix = productKey.ToHex().substr(0, 16);
    const uint32_t holeStride = (terrain.Width > 1u) ? (terrain.Width - 1u) : 0u;

    for (uint32_t tz = 0u; tz < tilesZ; ++tz) {
        for (uint32_t tx = 0u; tx < tilesX; ++tx) {
            const uint32_t startX = tx * stride * chunkStep;
            const uint32_t startZ = tz * stride * chunkStep;
            if (startX + 1u >= terrain.Width || startZ + 1u >= terrain.Depth) {
                continue;
            }
            const uint32_t endX = std::min((tx + 1u) * stride * chunkStep, terrain.Width - 1u);
            const uint32_t endZ = std::min((tz + 1u) * stride * chunkStep, terrain.Depth - 1u);
            const uint32_t localW = endX - startX + 1u;
            const uint32_t localD = endZ - startZ + 1u;
            if (localW < 2u || localD < 2u) {
                continue;
            }

            KiteMeshSource src{};
            src.Name = "TerrainTile_" + std::to_string(tx) + "_" + std::to_string(tz);
            src.Vertices.resize(static_cast<size_t>(localW) * localD);
            src.Normals.resize(src.Vertices.size());
            src.UVs.resize(src.Vertices.size());
            std::vector<uint8_t> lockedMask(src.Vertices.size(), 0u);

            glm::vec3 bMin(std::numeric_limits<float>::max());
            glm::vec3 bMax(std::numeric_limits<float>::lowest());
            const float invU = 1.0f / static_cast<float>(localW - 1u);
            const float invV = 1.0f / static_cast<float>(localD - 1u);

            for (uint32_t lz = 0u; lz < localD; ++lz) {
                for (uint32_t lx = 0u; lx < localW; ++lx) {
                    const uint32_t gx = startX + lx;
                    const uint32_t gz = startZ + lz;
                    const size_t vIdx = static_cast<size_t>(lz) * localW + lx;
                    const float h = terrain.Heights[static_cast<size_t>(gz) * terrain.Width + gx];
                    const glm::vec3 p(
                        static_cast<float>(lx) * terrain.Spacing,
                        h,
                        static_cast<float>(lz) * terrain.Spacing);
                    src.Vertices[vIdx] = p;
                    src.Normals[vIdx] = ComputeTerrainNormalAt(terrain, gx, gz);
                    src.UVs[vIdx] = glm::vec2(static_cast<float>(lx) * invU, static_cast<float>(lz) * invV);
                    if (lx == 0u || lz == 0u || lx + 1u == localW || lz + 1u == localD) {
                        lockedMask[vIdx] = 1u;
                    }
                    bMin = glm::min(bMin, p);
                    bMax = glm::max(bMax, p);
                }
            }

            src.BoundingSize = glm::max(glm::vec3(0.001f), bMax - bMin);
            src.HalfExtent = src.BoundingSize * 0.5f;
            src.Indices.reserve(static_cast<size_t>(localW - 1u) * (localD - 1u) * 6u);
            for (uint32_t qz = 0u; qz + 1u < localD; ++qz) {
                for (uint32_t qx = 0u; qx + 1u < localW; ++qx) {
                    if (holeStride > 0u && !terrain.HoleQuads.empty()) {
                        const size_t hIdx = static_cast<size_t>(startZ + qz) * holeStride + (startX + qx);
                        if (hIdx < terrain.HoleQuads.size() && terrain.HoleQuads[hIdx] != 0u) {
                            continue;
                        }
                    }
                    const uint32_t i00 = qz * localW + qx;
                    const uint32_t i10 = i00 + 1u;
                    const uint32_t i01 = i00 + localW;
                    const uint32_t i11 = i01 + 1u;
                    src.Indices.push_back(i00);
                    src.Indices.push_back(i01);
                    src.Indices.push_back(i10);
                    src.Indices.push_back(i10);
                    src.Indices.push_back(i01);
                    src.Indices.push_back(i11);
                }
            }
            if (src.Indices.empty()) {
                continue;
            }

            StaticMeshletProfile meshletProf{};
            meshletProf.LockOpenBorders = true;
            meshletProf.LockMaterialSeams = true;
            const StaticMeshletBuildResult meshletRes =
                StaticMeshletBuilder::Build(src, meshletProf, {}, lockedMask);
            if (!meshletRes.Success) {
                outResult.ErrorMessage = "StaticMeshletBuilder failed for terrain tile: " + meshletRes.ErrorMessage;
                return false;
            }
            src.DerivedMeshlets = meshletRes.Data;

            StaticClusterDAGProfile dagProf{};
            dagProf.LockOpenBorders = true;
            dagProf.LockMaterialSeams = true;
            const StaticClusterDAGBuildResult dagRes =
                StaticClusterDAGBuilder::Build(src, dagProf, {}, lockedMask);
            if (!dagRes.Success) {
                outResult.ErrorMessage = "StaticClusterDAGBuilder failed for terrain tile: " + dagRes.ErrorMessage;
                return false;
            }
            src.DerivedClusterDAG = dagRes.Data;
            if (options.QuantizeStepShift != src.DerivedClusterDAG.QuantizeStepShift) {
                src.DerivedClusterDAG.QuantizeStepShift = options.QuantizeStepShift;
                for (auto& hdr : src.DerivedClusterDAG.QuantizedClusterHeaders) {
                    hdr.QuantizeStepShift = options.QuantizeStepShift;
                }
            }

            VirtualGeometryPageProfile vpagProf{};
            vpagProf.CompressStreamingPages = options.CompressStreamingPages;
            vpagProf.TargetPageBytes = options.TargetPageBytes;
            vpagProf.MaxPageBytes = options.MaxPageBytes;
            if (src.DerivedClusterDAG.Nodes.size() <= 256u) {
                vpagProf.AllowSmallTestPageBudget = true;
                vpagProf.TargetPageBytes = std::min(options.TargetPageBytes, 16u * 1024u);
                vpagProf.MaxPageBytes = std::min(options.MaxPageBytes, 32u * 1024u);
            }
            const VirtualGeometryPageBuildResult vpagRes =
                VirtualGeometryPageBuilder::Build(src.DerivedClusterDAG, vpagProf);
            if (!vpagRes.Success) {
                outResult.ErrorMessage = "VirtualGeometryPageBuilder failed for terrain tile: " + vpagRes.ErrorMessage;
                return false;
            }
            src.DerivedVirtualGeometryPages = vpagRes.Data.Directory;

            const StaticMeshLODChain fallbackLod = StaticMeshLODBuilder::BuildLOD0FallbackChain(src);
            src.DerivedLODs = fallbackLod;

            std::vector<uint8_t> kitebinBytes;
            VirtualGeometryPageData builtVPAG{};
            StaticClusterDAGData outDAG{};
            if (!AssetSerializer::SerializeKiteBinaryWithDerived(
                    src,
                    kitebinBytes,
                    SHA256Digest{},
                    StaticMeshLODProfile{}, true,
                    meshletProf, true,
                    {}, &src.DerivedLODs, &src.DerivedMeshlets,
                    dagProf, true, &outDAG,
                    vpagProf, true, &builtVPAG)) {
                outResult.ErrorMessage = "SerializeKiteBinaryWithDerived failed for terrain tile.";
                return false;
            }

            TerrainNaniteTileRecord rec{};
            rec.TileX = tx;
            rec.TileZ = tz;
            rec.DerivedVfsPath = "derived/nanite/terrain_" + keyPrefix +
                "_t" + std::to_string(tx) + "_" + std::to_string(tz) + ".kitebin";
            rec.CookedKitebinBytes = std::move(kitebinBytes);
            rec.PageCount = builtVPAG.Directory.PageCount();
            rec.RootPageCount = builtVPAG.Directory.RootPageCount;
            rec.StreamingPageCount = builtVPAG.Directory.StreamingPageCount;
            rec.ClusterCount = static_cast<uint32_t>(outDAG.Nodes.size());
            rec.QuantizeStepShift = outDAG.QuantizeStepShift;
            rec.BorderLocked = true;
            outResult.Tiles.push_back(std::move(rec));
        }
    }

    if (outResult.Tiles.empty()) {
        outResult.ErrorMessage = "TerrainCooker::CookTerrainNaniteTiles produced zero valid tiles.";
        return false;
    }
    outResult.Success = true;
    return true;
}

} // namespace Kite
