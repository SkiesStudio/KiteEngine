#include <Kite/ProceduralVirtualGeometryRegistry.hpp>

#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMesh.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>
#include <unordered_set>

namespace Kite {
namespace {

uint64_t ComputeTileAssetKey(uint64_t ownerId, uint64_t tileId) noexcept {
    uint64_t h = 0x517cc1b727220a95ull;
    h ^= ownerId * 0x9e3779b97f4a7c15ull;
    h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ull;
    h ^= tileId * 0x94d049bb133111ebull;
    h = (h ^ (h >> 27)) * 0x517cc1b727220a95ull;
    return h != 0ull ? h : 1ull;
}

KiteMeshSource BuildMeshSourceFromExtension(
    const std::string& name,
    const std::vector<ExtensionProceduralVertex>& verts,
    const std::vector<uint32_t>& indices,
    const std::array<float, 3>& boundsMin,
    const std::array<float, 3>& boundsMax) {
    KiteMeshSource src{};
    src.Name = name;
    src.Vertices.resize(verts.size());
    src.Normals.resize(verts.size());
    src.UVs.resize(verts.size());
    for (size_t i = 0u; i < verts.size(); ++i) {
        src.Vertices[i] = glm::vec3(verts[i].Position[0], verts[i].Position[1], verts[i].Position[2]);
        src.Normals[i] = glm::vec3(verts[i].Normal[0], verts[i].Normal[1], verts[i].Normal[2]);
        src.UVs[i] = glm::vec2(verts[i].TexCoord[0], verts[i].TexCoord[1]);
    }
    src.Indices = indices;
    const glm::vec3 bMin(boundsMin[0], boundsMin[1], boundsMin[2]);
    const glm::vec3 bMax(boundsMax[0], boundsMax[1], boundsMax[2]);
    src.BoundingSize = glm::max(glm::vec3(0.001f), bMax - bMin);
    src.HalfExtent = src.BoundingSize * 0.5f;
    return src;
}

std::shared_ptr<RHI::RHIMesh> CreateRHIMeshFromExtensionVertices(
    const std::vector<ExtensionProceduralVertex>& verts,
    const std::vector<uint32_t>& indices,
    const std::string& debugName) {
    if (verts.empty() || indices.empty()) {
        return nullptr;
    }
    std::vector<RHI::RHIVertex3D> rhiVerts(verts.size());
    static_assert(sizeof(RHI::RHIVertex3D) == sizeof(ExtensionProceduralVertex));
    std::memcpy(rhiVerts.data(), verts.data(), verts.size() * sizeof(RHI::RHIVertex3D));
    auto mesh = std::make_shared<RHI::RHIMesh>();
    if (!mesh->Init(rhiVerts, indices, debugName)) {
        return nullptr;
    }
    return mesh;
}

std::vector<uint32_t> CollectLevel0BoundaryNodes(const StaticClusterDAGData& dag) {
    std::vector<uint32_t> out;
    out.reserve(dag.Nodes.size());
    for (uint32_t ni = 0u; ni < static_cast<uint32_t>(dag.Nodes.size()); ++ni) {
        if (dag.Nodes[ni].Level == 0u) {
            out.push_back(ni);
        }
    }
    return out;
}

} // namespace

ProceduralVirtualGeometryRegistry& ProceduralVirtualGeometryRegistry::Get() {
    static ProceduralVirtualGeometryRegistry s_Instance;
    return s_Instance;
}

std::vector<uint8_t> ProceduralVirtualGeometryRegistry::BuildPerimeterLockMask(
    uint32_t gridWidth,
    uint32_t gridDepth) {
    if (gridWidth < 2u || gridDepth < 2u) {
        return {};
    }
    std::vector<uint8_t> mask(static_cast<size_t>(gridWidth) * gridDepth, 0u);
    for (uint32_t z = 0u; z < gridDepth; ++z) {
        for (uint32_t x = 0u; x < gridWidth; ++x) {
            if (x == 0u || z == 0u || x + 1u == gridWidth || z + 1u == gridDepth) {
                mask[static_cast<size_t>(z) * gridWidth + x] = 1u;
            }
        }
    }
    return mask;
}

bool ProceduralVirtualGeometryRegistry::BuildBorderLockedTerrainTileDAG(
    const KiteMeshSource& source,
    uint32_t gridWidth,
    uint32_t gridDepth,
    int32_t quantizeStepShift,
    StaticClusterDAGData& outDAG,
    VirtualGeometryPageData& outVPAG,
    std::vector<uint8_t>& outCBVHBlob,
    StaticMeshletData* outMeshlets,
    std::string* outError,
    const std::vector<uint8_t>* optionalLockedMask) {
    if (source.Vertices.empty() || source.Indices.empty() || (source.Indices.size() % 3u) != 0u) {
        if (outError) *outError = "Nanite terrain tile source mesh is empty or invalid.";
        return false;
    }

    std::vector<uint8_t> lockedMask;
    if (optionalLockedMask && optionalLockedMask->size() == source.Vertices.size()) {
        lockedMask = *optionalLockedMask;
    } else if (gridWidth >= 2u && gridDepth >= 2u &&
               static_cast<size_t>(gridWidth) * gridDepth == source.Vertices.size()) {
        lockedMask = BuildPerimeterLockMask(gridWidth, gridDepth);
    } else {
        lockedMask.assign(source.Vertices.size(), 0u);
        glm::vec3 bMin(std::numeric_limits<float>::max());
        glm::vec3 bMax(std::numeric_limits<float>::lowest());
        for (const auto& v : source.Vertices) {
            bMin = glm::min(bMin, v);
            bMax = glm::max(bMax, v);
        }
        const float eps = 1e-3f;
        for (size_t i = 0u; i < source.Vertices.size(); ++i) {
            const auto& v = source.Vertices[i];
            if (std::abs(v.x - bMin.x) <= eps || std::abs(v.x - bMax.x) <= eps ||
                std::abs(v.z - bMin.z) <= eps || std::abs(v.z - bMax.z) <= eps) {
                lockedMask[i] = 1u;
            }
        }
    }

    StaticClusterDAGProfile dagProf{};
    dagProf.LockOpenBorders = true;
    dagProf.LockMaterialSeams = true;
    StaticClusterDAGBuildResult dagRes = StaticClusterDAGBuilder::Build(source, dagProf, {}, lockedMask);
    if (!dagRes.Success) {
        if (outError) *outError = "StaticClusterDAGBuilder::Build failed: " + dagRes.ErrorMessage;
        return false;
    }

    outDAG = std::move(dagRes.Data);
    (void)quantizeStepShift; // Default shift (-13) already applied uniformly across quantized headers.

    if (outMeshlets) {
        StaticMeshletProfile mProf = dagProf.BaseMeshletProfile;
        StaticMeshletBuildResult mRes = StaticMeshletBuilder::Build(source, mProf, {}, lockedMask);
        if (!mRes.Success) {
            if (outError) *outError = "StaticMeshletBuilder::Build failed: " + mRes.ErrorMessage;
            return false;
        }
        *outMeshlets = std::move(mRes.Data);
    }

    std::string blobErr;
    if (!StaticClusterDAGBuilder::PackGPUBVHBlob(outDAG, outCBVHBlob, &blobErr, true)) {
        if (outError) *outError = "PackGPUBVHBlob failed: " + blobErr;
        return false;
    }

    VirtualGeometryPageProfile vpagProf{};
    vpagProf.CompressStreamingPages = true;
    if (outDAG.Nodes.size() <= 256u) {
        vpagProf.AllowSmallTestPageBudget = true;
        vpagProf.TargetPageBytes = 16u * 1024u;
        vpagProf.MaxPageBytes = 32u * 1024u;
    }
    VirtualGeometryPageBuildResult vpagRes = VirtualGeometryPageBuilder::Build(outDAG, vpagProf);
    if (!vpagRes.Success) {
        if (outError) *outError = "VirtualGeometryPageBuilder::Build failed: " + vpagRes.ErrorMessage;
        return false;
    }
    outVPAG = std::move(vpagRes.Data);
    return true;
}

bool ProceduralVirtualGeometryRegistry::VerifyAdjacentTileBorderSeam(
    const StaticClusterDAGData& tileA,
    const glm::dvec3& originA,
    const StaticClusterDAGData& tileB,
    const glm::dvec3& originB,
    bool sharedAlongX,
    uint32_t& outMatchedBoundaryVerts,
    float& outMaxPositionDeltaMeters) {
    outMatchedBoundaryVerts = 0u;
    outMaxPositionDeltaMeters = 0.0f;

    if (tileA.Nodes.empty() || tileB.Nodes.empty() ||
        tileA.QuantizedClusterHeaders.size() != tileA.Nodes.size() ||
        tileB.QuantizedClusterHeaders.size() != tileB.Nodes.size()) {
        return false;
    }

    auto extractWorldEdgeVerts = [](const StaticClusterDAGData& dag,
                                    const glm::dvec3& origin,
                                    double targetCoord,
                                    bool matchX,
                                    std::vector<glm::dvec3>& outPts) {
        const std::vector<uint32_t> leafNodes = CollectLevel0BoundaryNodes(dag);
        for (uint32_t ni : leafNodes) {
            const auto& node = dag.Nodes[ni];
            const auto& hdr = dag.QuantizedClusterHeaders[ni];
            for (uint32_t vi = 0u; vi < node.VertexCount; ++vi) {
                const uint32_t qIdx = node.VertexOffset + vi;
                if (qIdx >= dag.QuantizedClusterVertices.size()) continue;
                glm::vec3 pos{0.0f}, nrm{0.0f}, tanUnused{0.0f};
                glm::vec4 tan4{0.0f};
                glm::vec2 uv0{0.0f};
                bool isExt = false;
                StaticClusterDAGBuilder::DecodeQuantizedClusterVertex(
                    hdr, dag.QuantizedClusterVertices[qIdx], pos, nrm, tan4, uv0, &isExt);
                (void)tanUnused;
                const glm::dvec3 wp = origin + glm::dvec3(pos);
                const double axisVal = matchX ? wp.x : wp.z;
                if (std::abs(axisVal - targetCoord) < 0.05) {
                    outPts.push_back(wp);
                }
            }
        }
    };

    // Determine shared plane coordinate from tileA's maximum boundary along the join axis.
    double maxA = -1e18;
    for (uint32_t ni : CollectLevel0BoundaryNodes(tileA)) {
        const auto& node = tileA.Nodes[ni];
        maxA = std::max(maxA, sharedAlongX ? (originA.x + node.BoundsMax.x) : (originA.z + node.BoundsMax.z));
    }
    double minB = 1e18;
    for (uint32_t ni : CollectLevel0BoundaryNodes(tileB)) {
        const auto& node = tileB.Nodes[ni];
        minB = std::min(minB, sharedAlongX ? (originB.x + node.BoundsMin.x) : (originB.z + node.BoundsMin.z));
    }
    const double sharedPlane = 0.5 * (maxA + minB);

    std::vector<glm::dvec3> ptsA;
    std::vector<glm::dvec3> ptsB;
    extractWorldEdgeVerts(tileA, originA, sharedPlane, sharedAlongX, ptsA);
    extractWorldEdgeVerts(tileB, originB, sharedPlane, sharedAlongX, ptsB);
    if (ptsA.empty() || ptsB.empty()) {
        return false;
    }

    // Deduplicate quantized edge points along the orthogonal tangent coordinate.
    auto dedup = [sharedAlongX](std::vector<glm::dvec3>& pts) {
        std::sort(pts.begin(), pts.end(), [sharedAlongX](const glm::dvec3& a, const glm::dvec3& b) {
            return sharedAlongX ? (a.z < b.z) : (a.x < b.x);
        });
        std::vector<glm::dvec3> unique;
        for (const auto& p : pts) {
            if (unique.empty() ||
                std::abs((sharedAlongX ? (p.z - unique.back().z) : (p.x - unique.back().x))) > 1e-3) {
                unique.push_back(p);
            }
        }
        pts = std::move(unique);
    };
    dedup(ptsA);
    dedup(ptsB);

    for (const auto& pa : ptsA) {
        double bestDist = 1e18;
        for (const auto& pb : ptsB) {
            const double d = glm::length(pa - pb);
            if (d < bestDist) {
                bestDist = d;
            }
        }
        if (bestDist < 1.0) {
            ++outMatchedBoundaryVerts;
            outMaxPositionDeltaMeters = std::max(outMaxPositionDeltaMeters, static_cast<float>(bestDist));
        }
    }

    return outMatchedBoundaryVerts >= 2u && outMaxPositionDeltaMeters <= 0.002f;
}

void ProceduralVirtualGeometryRegistry::DrainCompletedAsyncLocked(bool nativeReady, uint64_t deviceEpoch) {
    std::vector<AsyncCompletedPayload> completed;
    {
        std::lock_guard<std::mutex> lock(m_AsyncSink->Mutex);
        completed.swap(m_AsyncSink->Completed);
    }
    for (auto& item : completed) {
        auto it = m_Tiles.find(item.Key);
        if (it == m_Tiles.end()) continue;
        TileEntry& e = it->second;
        if (e.InFlightAsyncRevision == item.ContentRevision) {
            e.InFlightAsyncRevision = 0ull;
        }
        if (!item.Success || item.ContentRevision < e.LastSubmittedRevision) {
            continue;
        }
        e.NaniteMeshSource = std::move(item.MeshSource);
        e.NaniteMeshlets = std::move(item.Meshlets);
        e.NaniteCBVHBlob = std::move(item.CBVHBlob);
        e.NaniteVPAG = std::move(item.InMemoryVPAG);
        e.ActiveNaniteRevision = item.ContentRevision;
        const bool canCreateGPU = nativeReady && RHI::RHIDevice::Get().CanCreateResources();
        if (canCreateGPU && item.SourceVertices && item.SourceIndices) {
            e.NaniteRHIMesh = CreateRHIMeshFromExtensionVertices(
                *item.SourceVertices, *item.SourceIndices,
                "NaniteTerrainTile_" + std::to_string(e.TileX) + "_" + std::to_string(e.TileZ));
            e.NaniteRHIView = e.NaniteRHIMesh ? e.NaniteRHIMesh->CaptureView() : nullptr;
            e.MeshDeviceEpoch = deviceEpoch;
        } else if (!nativeReady) {
            e.NaniteRHIMesh.reset();
            e.NaniteRHIView.reset();
        }
        if (e.RequestedMode == ExtensionVirtualGeometryTileMode::NaniteVirtualTile) {
            e.ActiveMode = ExtensionVirtualGeometryTileMode::NaniteVirtualTile;
            ++m_AtomicSwapCount;
        }
    }
}

void ProceduralVirtualGeometryRegistry::DispatchAsyncDAGBuildLocked(
    const ExtensionVirtualGeometryTile& tile,
    const std::shared_ptr<const std::vector<ExtensionProceduralVertex>>& verts,
    const std::shared_ptr<const std::vector<uint32_t>>& indices,
    const std::shared_ptr<const std::vector<uint8_t>>& lockedMask) {
    if (!verts || verts->empty() || !indices || indices->empty()) {
        return;
    }
    const ProceduralVirtualGeometryTileKey key{ tile.OwnerId, tile.TileId };
    auto& entry = m_Tiles[key];
    if (entry.InFlightAsyncRevision == tile.ContentRevision) {
        return;
    }
    entry.InFlightAsyncRevision = tile.ContentRevision;

    const std::shared_ptr<AsyncSink> sink = m_AsyncSink;
    const uint64_t rev = tile.ContentRevision;
    const uint32_t gw = tile.GridWidth;
    const uint32_t gd = tile.GridDepth;
    const int32_t qShift = tile.QuantizeStepShift;
    const auto bMin = tile.LocalBoundsMin;
    const auto bMax = tile.LocalBoundsMax;
    const std::string tileName = "TerrainTile_" + std::to_string(tile.TileX) + "_" + std::to_string(tile.TileZ);

    auto runBuild = [key, rev, gw, gd, qShift, bMin, bMax, tileName, verts, indices, lockedMask, sink]() {
        AsyncCompletedPayload payload{};
        payload.Key = key;
        payload.ContentRevision = rev;
        payload.SourceVertices = verts;
        payload.SourceIndices = indices;

        auto src = std::make_shared<KiteMeshSource>(
            BuildMeshSourceFromExtension(tileName, *verts, *indices, bMin, bMax));
        StaticClusterDAGData dag;
        auto vpag = std::make_shared<VirtualGeometryPageData>();
        auto cbvh = std::make_shared<std::vector<uint8_t>>();
        auto meshlets = std::make_shared<StaticMeshletData>();
        std::string err;
        if (BuildBorderLockedTerrainTileDAG(
                *src, gw, gd, qShift, dag, *vpag, *cbvh, meshlets.get(), &err, lockedMask.get())) {
            src->DerivedMeshlets = *meshlets;
            src->DerivedClusterDAG = std::move(dag);
            src->DerivedVirtualGeometryPages = vpag->Directory;
            payload.MeshSource = std::move(src);
            payload.Meshlets = std::move(meshlets);
            payload.CBVHBlob = std::move(cbvh);
            payload.InMemoryVPAG = std::move(vpag);
            payload.Success = true;
        } else {
            KITE_CORE_WARN("ProceduralVirtualGeometryRegistry async build failed: {0}", err);
        }

        if (sink) {
            std::lock_guard<std::mutex> lock(sink->Mutex);
            sink->Completed.push_back(std::move(payload));
            sink->InFlight.fetch_sub(1u, std::memory_order_release);
        }
    };

    m_AsyncSink->InFlight.fetch_add(1u, std::memory_order_release);
    if (JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext()) {
        JobHandle h = JobSystem::Dispatch(std::move(runBuild));
        h.Detach();
    } else {
        runBuild();
    }
}

void ProceduralVirtualGeometryRegistry::SyncTiles(
    const std::vector<ExtensionVirtualGeometryTile>& extractedTiles,
    bool nativeReady,
    uint64_t deviceEpoch,
    std::vector<ResolvedVirtualGeometryTileOutput>& outTiles) {
    outTiles.clear();
    std::lock_guard<std::mutex> lock(m_Mutex);
    const bool canCreateGPU = nativeReady && RHI::RHIDevice::Get().CanCreateResources();
    ++m_Tick;
    if (!nativeReady || m_LastDeviceEpoch != deviceEpoch) {
        for (auto& [k, entry] : m_Tiles) {
            (void)k;
            entry.NaniteRHIMesh.reset();
            entry.NaniteRHIView.reset();
            entry.PreviewRHIMesh.reset();
            entry.PreviewRHIView.reset();
            entry.MeshDeviceEpoch = 0ull;
        }
        m_LastDeviceEpoch = deviceEpoch;
    }

    DrainCompletedAsyncLocked(nativeReady, deviceEpoch);

    for (const auto& tile : extractedTiles) {
        if ((tile.Flags & 0x1u) == 0u) {
            continue;
        }
        const ProceduralVirtualGeometryTileKey key{ tile.OwnerId, tile.TileId };
        auto& entry = m_Tiles[key];
        entry.Key = key;
        entry.TileX = tile.TileX;
        entry.TileZ = tile.TileZ;
        entry.RequestedMode = tile.Mode;
        entry.Flags = tile.Flags;
        entry.WorldOriginD = glm::dvec3(tile.WorldOriginD[0], tile.WorldOriginD[1], tile.WorldOriginD[2]);
        entry.LocalBoundsMin = glm::vec3(tile.LocalBoundsMin[0], tile.LocalBoundsMin[1], tile.LocalBoundsMin[2]);
        entry.LocalBoundsMax = glm::vec3(tile.LocalBoundsMax[0], tile.LocalBoundsMax[1], tile.LocalBoundsMax[2]);
        entry.QuantizeStepShift = tile.QuantizeStepShift;
        entry.MaterialPath = tile.MaterialPath;
        entry.CookedVPAGVfsPath = tile.CookedVPAGVfsPath;
        entry.ScalarOverrides = tile.ScalarOverrides;
        entry.TextureBindings = tile.TextureBindings;
        entry.LastSeenTick = m_Tick;

        const bool revChanged = (entry.LastSubmittedRevision != tile.ContentRevision);
        entry.LastSubmittedRevision = tile.ContentRevision;

        // Refresh preview RHI mesh whenever revision changes or device epoch reset.
        if (canCreateGPU && tile.InlineVertices && tile.InlineIndices &&
            (!entry.PreviewRHIMesh || !entry.PreviewRHIView ||
             entry.ActivePreviewRevision != tile.ContentRevision ||
             entry.MeshDeviceEpoch != deviceEpoch)) {
            entry.PreviewRHIMesh = CreateRHIMeshFromExtensionVertices(
                *tile.InlineVertices, *tile.InlineIndices,
                "TerrainPatchPreview_" + std::to_string(tile.TileX) + "_" + std::to_string(tile.TileZ));
            entry.PreviewRHIView = entry.PreviewRHIMesh ? entry.PreviewRHIMesh->CaptureView() : nullptr;
            entry.ActivePreviewRevision = tile.ContentRevision;
            entry.MeshDeviceEpoch = deviceEpoch;
        }

        if (tile.Mode == ExtensionVirtualGeometryTileMode::PatchLODPreview) {
            entry.ActiveMode = ExtensionVirtualGeometryTileMode::PatchLODPreview;
        } else {
            // NaniteVirtualTile mode: accept pre-cooked payloads immediately or queue async build from preview mesh.
            if (tile.CookedVPAGBytes && tile.CookedCDAGBytes && entry.ActiveNaniteRevision != tile.ContentRevision) {
                StaticClusterDAGData dag;
                auto vpag = std::make_shared<VirtualGeometryPageData>();
                auto cbvh = std::make_shared<std::vector<uint8_t>>();
                if (StaticClusterDAGBuilder::DeserializeClusterDAGSection(*tile.CookedCDAGBytes, dag) &&
                    VirtualGeometryPageBuilder::DeserializeVPAGSection(*tile.CookedVPAGBytes, *vpag) &&
                    StaticClusterDAGBuilder::PackGPUBVHBlob(dag, *cbvh, nullptr, true)) {
                    entry.NaniteCBVHBlob = std::move(cbvh);
                    entry.NaniteVPAG = std::move(vpag);
                    if (canCreateGPU && tile.InlineVertices && tile.InlineIndices) {
                        entry.NaniteRHIMesh = entry.PreviewRHIMesh;
                        entry.NaniteRHIView = entry.PreviewRHIView;
                    }
                    entry.ActiveNaniteRevision = tile.ContentRevision;
                    entry.ActiveMode = ExtensionVirtualGeometryTileMode::NaniteVirtualTile;
                    ++m_AtomicSwapCount;
                }
            } else if (!tile.CookedVPAGVfsPath.empty() && entry.ActiveNaniteRevision != tile.ContentRevision) {
                // VFS cooked tile: load mesh/CBVH/meshlets while VirtualGeometryStreamer opens VPAG stream.
                const std::filesystem::path resolved = FileSystem::ResolveAssetPath(tile.CookedVPAGVfsPath);
                auto loadedSource = std::make_shared<KiteMeshSource>();
                if ((AssetSerializer::LoadFromKiteBinary(tile.CookedVPAGVfsPath, *loadedSource) ||
                     AssetSerializer::LoadFromKiteBinary(resolved, *loadedSource)) &&
                    !loadedSource->DerivedClusterDAG.Empty()) {
                    auto cbvh = std::make_shared<std::vector<uint8_t>>();
                    if (StaticClusterDAGBuilder::PackGPUBVHBlob(loadedSource->DerivedClusterDAG, *cbvh, nullptr, true)) {
                        entry.NaniteCBVHBlob = std::move(cbvh);
                        if (!loadedSource->DerivedMeshlets.Empty()) {
                            entry.NaniteMeshlets = std::make_shared<StaticMeshletData>(loadedSource->DerivedMeshlets);
                        }
                        entry.NaniteMeshSource = loadedSource;
                        entry.NaniteVPAG.reset();
                        if (canCreateGPU && !loadedSource->Vertices.empty() && !loadedSource->Indices.empty()) {
                            entry.NaniteRHIMesh = RHI::RHIMesh::CreateFromRaw(
                                loadedSource->Vertices,
                                loadedSource->Indices,
                                loadedSource->Normals,
                                loadedSource->UVs,
                                loadedSource->ColorPrimary,
                                "VFSNaniteTerrainTile");
                            entry.NaniteRHIView = entry.NaniteRHIMesh ? entry.NaniteRHIMesh->CaptureView() : nullptr;
                            entry.MeshDeviceEpoch = deviceEpoch;
                        }
                        entry.ActiveNaniteRevision = tile.ContentRevision;
                        entry.ActiveMode = ExtensionVirtualGeometryTileMode::NaniteVirtualTile;
                        ++m_AtomicSwapCount;
                    }
                }
            } else if (entry.ActiveNaniteRevision != tile.ContentRevision || revChanged) {
                // Dual-mode live sculpt fallback: stay on PatchLODPreview until async ClusterDAG rebuild completes.
                if (entry.ActiveNaniteRevision != tile.ContentRevision) {
                    entry.ActiveMode = ExtensionVirtualGeometryTileMode::PatchLODPreview;
                    DispatchAsyncDAGBuildLocked(tile, tile.InlineVertices, tile.InlineIndices, tile.LockedVertexMask);
                }
            } else {
                entry.ActiveMode = ExtensionVirtualGeometryTileMode::NaniteVirtualTile;
            }
        }

        // Ensure RHI view exists if native device recovered after async CPU build completed.
        if (canCreateGPU && entry.ActiveMode == ExtensionVirtualGeometryTileMode::NaniteVirtualTile &&
            (!entry.NaniteRHIView || entry.MeshDeviceEpoch != deviceEpoch) &&
            entry.NaniteMeshSource && !entry.NaniteMeshSource->Vertices.empty() && !entry.NaniteMeshSource->Indices.empty()) {
            entry.NaniteRHIMesh = RHI::RHIMesh::CreateFromRaw(
                entry.NaniteMeshSource->Vertices,
                entry.NaniteMeshSource->Indices,
                entry.NaniteMeshSource->Normals,
                entry.NaniteMeshSource->UVs,
                entry.NaniteMeshSource->ColorPrimary,
                "NaniteTerrainTile");
            entry.NaniteRHIView = entry.NaniteRHIMesh ? entry.NaniteRHIMesh->CaptureView() : nullptr;
            entry.MeshDeviceEpoch = deviceEpoch;
        }

        ResolvedVirtualGeometryTileOutput out{};
        out.OwnerId = tile.OwnerId;
        out.TileId = tile.TileId;
        out.TileX = tile.TileX;
        out.TileZ = tile.TileZ;
        out.ContentRevision = tile.ContentRevision;
        out.ProceduralAssetKey = ComputeTileAssetKey(tile.OwnerId, tile.TileId);
        out.Mode = entry.ActiveMode;
        out.Flags = tile.Flags;
        out.WorldOriginD = entry.WorldOriginD;
        out.LocalBoundsMin = entry.LocalBoundsMin;
        out.LocalBoundsMax = entry.LocalBoundsMax;
        out.QuantizeStepShift = entry.QuantizeStepShift;
        out.MaterialPath = entry.MaterialPath;
        out.ScalarOverrides = entry.ScalarOverrides;
        out.TextureBindings = entry.TextureBindings;

        if (entry.ActiveMode == ExtensionVirtualGeometryTileMode::NaniteVirtualTile) {
            out.CookedVPAGVfsPath = entry.CookedVPAGVfsPath;
            out.Meshlets = entry.NaniteMeshlets;
            out.CBVHBlob = entry.NaniteCBVHBlob;
            out.InMemoryVPAG = entry.NaniteVPAG;
            out.NativeMesh = entry.NaniteRHIMesh ? entry.NaniteRHIMesh : entry.PreviewRHIMesh;
            out.NativeView = entry.NaniteRHIView ? entry.NaniteRHIView : entry.PreviewRHIView;
        } else {
            out.NativeMesh = entry.PreviewRHIMesh;
            out.NativeView = entry.PreviewRHIView;
        }
        outTiles.push_back(std::move(out));
    }

    // Reap stale unregistered tiles after 240 sync frames.
    std::erase_if(m_Tiles, [&](const auto& kv) {
        return (m_Tick - kv.second.LastSeenTick) > 240ull;
    });
}

void ProceduralVirtualGeometryRegistry::FlushPendingAsyncBuildsForTest() {
    while (m_AsyncSink && m_AsyncSink->InFlight.load(std::memory_order_acquire) > 0u) {
        std::this_thread::yield();
    }
}

void ProceduralVirtualGeometryRegistry::ResetForTests() {
    FlushPendingAsyncBuildsForTest();
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Tiles.clear();
    if (m_AsyncSink) {
        std::lock_guard<std::mutex> al(m_AsyncSink->Mutex);
        m_AsyncSink->Completed.clear();
    }
    m_Tick = 0ull;
    m_AtomicSwapCount = 0ull;
    m_LastDeviceEpoch = 0ull;
}

ProceduralVirtualGeometryStats ProceduralVirtualGeometryRegistry::GetStats() const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    ProceduralVirtualGeometryStats s{};
    s.ActiveTileCount = static_cast<uint32_t>(m_Tiles.size());
    for (const auto& [k, e] : m_Tiles) {
        (void)k;
        if (e.ActiveMode == ExtensionVirtualGeometryTileMode::NaniteVirtualTile) {
            ++s.NaniteTileCount;
        } else {
            ++s.PatchLODPreviewCount;
        }
    }
    s.PendingAsyncBuildCount = m_AsyncSink ? m_AsyncSink->InFlight.load(std::memory_order_acquire) : 0u;
    s.AtomicSwapCount = m_AtomicSwapCount;
    return s;
}

} // namespace Kite
