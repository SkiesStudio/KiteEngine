#include <Kite/Navigation/NavMeshBaker.hpp>
#include <Kite/Profiler.hpp>
#include "NavInternal.hpp"

#include <DetourAlloc.h>
#include <DetourNavMeshBuilder.h>
#include <DetourTileCacheBuilder.h>
#include <Recast.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <tuple>

namespace Kite::Navigation {

    namespace {

        struct TriXzBounds {
            float MinX = 0.0f;
            float MaxX = 0.0f;
            float MinZ = 0.0f;
            float MaxZ = 0.0f;
        };

        struct RcHeightfieldDeleter {
            void operator()(rcHeightfield* p) const noexcept { rcFreeHeightField(p); }
        };
        struct RcCompactDeleter {
            void operator()(rcCompactHeightfield* p) const noexcept { rcFreeCompactHeightfield(p); }
        };
        struct RcLayerSetDeleter {
            void operator()(rcHeightfieldLayerSet* p) const noexcept { rcFreeHeightfieldLayerSet(p); }
        };
        struct RcContourSetDeleter {
            void operator()(rcContourSet* p) const noexcept { rcFreeContourSet(p); }
        };
        struct RcPolyMeshDeleter {
            void operator()(rcPolyMesh* p) const noexcept { rcFreePolyMesh(p); }
        };
        struct RcPolyMeshDetailDeleter {
            void operator()(rcPolyMeshDetail* p) const noexcept { rcFreePolyMeshDetail(p); }
        };
        struct DtFreeDeleter {
            void operator()(unsigned char* p) const noexcept { dtFree(p); }
        };

        void ComputeGlobalBounds(const NavGeometryInput& input,
                                 const NavAgentProfile& profile,
                                 float outBMin[3],
                                 float outBMax[3]) noexcept {
            const bool validBounds =
                input.BoundsMax.x >= input.BoundsMin.x &&
                input.BoundsMax.z >= input.BoundsMin.z &&
                (input.BoundsMax.x > input.BoundsMin.x || input.BoundsMax.z > input.BoundsMin.z);

            if (validBounds) {
                outBMin[0] = input.BoundsMin.x;
                outBMin[1] = input.BoundsMin.y - profile.CellHeight;
                outBMin[2] = input.BoundsMin.z;
                outBMax[0] = input.BoundsMax.x;
                outBMax[1] = std::max(input.BoundsMax.y, input.BoundsMin.y) +
                             std::max(profile.Height + 1.0f, profile.CellHeight * 8.0f);
                outBMax[2] = input.BoundsMax.z;
                return;
            }

            if (input.Vertices.size() >= 3) {
                outBMin[0] = outBMax[0] = input.Vertices[0];
                outBMin[1] = outBMax[1] = input.Vertices[1];
                outBMin[2] = outBMax[2] = input.Vertices[2];
                for (size_t i = 3; i + 2 < input.Vertices.size(); i += 3) {
                    outBMin[0] = std::min(outBMin[0], input.Vertices[i + 0]);
                    outBMin[1] = std::min(outBMin[1], input.Vertices[i + 1]);
                    outBMin[2] = std::min(outBMin[2], input.Vertices[i + 2]);
                    outBMax[0] = std::max(outBMax[0], input.Vertices[i + 0]);
                    outBMax[1] = std::max(outBMax[1], input.Vertices[i + 1]);
                    outBMax[2] = std::max(outBMax[2], input.Vertices[i + 2]);
                }
                outBMin[1] -= profile.CellHeight;
                outBMax[1] += std::max(profile.Height + 1.0f, profile.CellHeight * 8.0f);
            } else {
                std::memset(outBMin, 0, sizeof(float) * 3);
                std::memset(outBMax, 0, sizeof(float) * 3);
            }
        }

        void ApplyModifiersToCompactHeightfield(rcContext& ctx,
                                                rcCompactHeightfield& chf,
                                                std::span<const NavModifierInput> sortedMods) {
            for (const auto& mod : sortedMods) {
                const uint8_t area = static_cast<uint8_t>(mod.AreaId);
                if (mod.Shape == NavModifierShape::Cylinder) {
                    const float basePos[3] = {
                        mod.Center.x,
                        mod.Center.y - mod.Height * 0.5f,
                        mod.Center.z
                    };
                    rcMarkCylinderArea(&ctx, basePos, std::max(0.01f, mod.Radius), std::max(0.01f, mod.Height), area, chf);
                } else {
                    const float hx = std::abs(mod.HalfExtents.x);
                    const float hy = std::abs(mod.HalfExtents.y);
                    const float hz = std::abs(mod.HalfExtents.z);
                    if (std::abs(mod.YawRadians) < 1e-4f) {
                        const float bmin[3] = {mod.Center.x - hx, mod.Center.y - hy, mod.Center.z - hz};
                        const float bmax[3] = {mod.Center.x + hx, mod.Center.y + hy, mod.Center.z + hz};
                        rcMarkBoxArea(&ctx, bmin, bmax, area, chf);
                    } else {
                        const float c = std::cos(mod.YawRadians);
                        const float s = std::sin(mod.YawRadians);
                        auto corner = [&](float lx, float lz, float* dst) {
                            dst[0] = mod.Center.x + (lx * c - lz * s);
                            dst[1] = mod.Center.y;
                            dst[2] = mod.Center.z + (lx * s + lz * c);
                        };
                        float polyVerts[12]{};
                        corner(-hx, -hz, &polyVerts[0]);
                        corner(-hx, +hz, &polyVerts[3]);
                        corner(+hx, +hz, &polyVerts[6]);
                        corner(+hx, -hz, &polyVerts[9]);
                        rcMarkConvexPolyArea(&ctx, polyVerts, 4, mod.Center.y - hy, mod.Center.y + hy, area, chf);
                    }
                }
            }
        }

        bool RasterizeAndBuildSingleTile(const NavGeometryInput& input,
                                         std::span<const TriXzBounds> triBounds,
                                         std::span<const unsigned char> filteredTriAreas,
                                         const NavAgentProfile& profile,
                                         const NavBakeOptions& options,
                                         std::span<const NavModifierInput> sortedMods,
                                         const float gridBMin[3],
                                         const float gridBMax[3],
                                         int32_t tx,
                                         int32_t ty,
                                         const Kite::OwnerToken& cancelToken,
                                         std::vector<NavBakeTileData>& outTileSlot) {
            outTileSlot.clear();
            if (!cancelToken.IsValid()) {
                return false;
            }

            const float cs = profile.CellSize;
            const float ch = profile.CellHeight;
            const int32_t ts = profile.TileSizeVoxels;
            const float tileWorldSize = static_cast<float>(ts) * cs;

            const int walkableHeight = std::max(3, static_cast<int>(std::ceil(profile.Height / ch)));
            const int walkableClimb = std::max(0, static_cast<int>(std::floor(profile.MaxClimb / ch)));
            const int walkableRadius = std::max(0, static_cast<int>(std::ceil(profile.Radius / cs)));
            const int borderSize = walkableRadius + 3;

            rcConfig cfg{};
            cfg.cs = cs;
            cfg.ch = ch;
            cfg.walkableSlopeAngle = profile.MaxSlopeDeg;
            cfg.walkableHeight = walkableHeight;
            cfg.walkableClimb = walkableClimb;
            cfg.walkableRadius = walkableRadius;
            cfg.maxEdgeLen = std::max(0, static_cast<int>(std::round((profile.Radius * 8.0f) / cs)));
            cfg.maxSimplificationError = profile.MaxSimplificationError;
            cfg.minRegionArea = profile.MinRegionArea * profile.MinRegionArea;
            cfg.mergeRegionArea = profile.MergeRegionArea * profile.MergeRegionArea;
            cfg.maxVertsPerPoly = 6;
            cfg.tileSize = ts;
            cfg.borderSize = borderSize;
            cfg.width = ts + borderSize * 2;
            cfg.height = ts + borderSize * 2;
            cfg.detailSampleDist = (profile.DetailSampleDist < 0.9f) ? 0.0f : (profile.CellSize * profile.DetailSampleDist);
            cfg.detailSampleMaxError = profile.CellHeight * profile.DetailSampleMaxError;

            const float padWorld = static_cast<float>(borderSize) * cs;
            cfg.bmin[0] = gridBMin[0] + static_cast<float>(tx) * tileWorldSize - padWorld;
            cfg.bmin[1] = gridBMin[1];
            cfg.bmin[2] = gridBMin[2] + static_cast<float>(ty) * tileWorldSize - padWorld;
            cfg.bmax[0] = gridBMin[0] + static_cast<float>(tx + 1) * tileWorldSize + padWorld;
            cfg.bmax[1] = gridBMax[1];
            cfg.bmax[2] = gridBMin[2] + static_cast<float>(ty + 1) * tileWorldSize + padWorld;

            // Gather triangles overlapping padded tile bounds in exact canonical index order.
            std::vector<int> overlapIndices;
            std::vector<unsigned char> overlapAreas;
            const size_t totalTris = triBounds.size();
            overlapIndices.reserve(std::min<size_t>(totalTris * 3u, 1024u));
            overlapAreas.reserve(std::min<size_t>(totalTris, 512u));

            for (size_t t = 0; t < totalTris; ++t) {
                const TriXzBounds& tb = triBounds[t];
                if (tb.MaxX < cfg.bmin[0] || tb.MinX > cfg.bmax[0] ||
                    tb.MaxZ < cfg.bmin[2] || tb.MinZ > cfg.bmax[2]) {
                    continue;
                }
                overlapIndices.push_back(input.Indices[t * 3 + 0]);
                overlapIndices.push_back(input.Indices[t * 3 + 1]);
                overlapIndices.push_back(input.Indices[t * 3 + 2]);
                overlapAreas.push_back(filteredTriAreas[t]);
            }

            if (overlapAreas.empty()) {
                return true; // Empty tile is valid and produces zero output tiles.
            }

            rcContext ctx(false);
            std::unique_ptr<rcHeightfield, RcHeightfieldDeleter> solid(rcAllocHeightfield());
            if (!solid || !rcCreateHeightfield(&ctx, *solid, cfg.width, cfg.height, cfg.bmin, cfg.bmax, cfg.cs, cfg.ch)) {
                return false;
            }

            if (!rcRasterizeTriangles(
                    &ctx,
                    input.Vertices.data(),
                    static_cast<int>(input.GetVertexCount()),
                    overlapIndices.data(),
                    overlapAreas.data(),
                    static_cast<int>(overlapAreas.size()),
                    *solid,
                    cfg.walkableClimb)) {
                return false;
            }

            if (!cancelToken.IsValid()) {
                return false;
            }

            rcFilterLowHangingWalkableObstacles(&ctx, cfg.walkableClimb, *solid);
            rcFilterLedgeSpans(&ctx, cfg.walkableHeight, cfg.walkableClimb, *solid);
            rcFilterWalkableLowHeightSpans(&ctx, cfg.walkableHeight, *solid);

            std::unique_ptr<rcCompactHeightfield, RcCompactDeleter> chf(rcAllocCompactHeightfield());
            if (!chf || !rcBuildCompactHeightfield(&ctx, cfg.walkableHeight, cfg.walkableClimb, *solid, *chf)) {
                return false;
            }
            solid.reset();

            if (!rcErodeWalkableArea(&ctx, cfg.walkableRadius, *chf)) {
                return false;
            }

            ApplyModifiersToCompactHeightfield(ctx, *chf, sortedMods);

            if (!cancelToken.IsValid()) {
                return false;
            }

            if (options.EnableDynamicObstacles) {
                std::unique_ptr<rcHeightfieldLayerSet, RcLayerSetDeleter> lset(rcAllocHeightfieldLayerSet());
                if (!lset || !rcBuildHeightfieldLayers(&ctx, *chf, cfg.borderSize, cfg.walkableHeight, *lset)) {
                    return false;
                }

                KiteTileCacheCompressor compressor;
                const int maxLayers = std::min<int>(lset->nlayers, static_cast<int>(profile.MaxLayersPerTile));
                for (int l = 0; l < maxLayers; ++l) {
                    const rcHeightfieldLayer& layer = lset->layers[l];
                    if (layer.minx > layer.maxx || layer.miny > layer.maxy) {
                        continue;
                    }

                    dtTileCacheLayerHeader header{};
                    header.magic = DT_TILECACHE_MAGIC;
                    header.version = DT_TILECACHE_VERSION;
                    header.tx = tx;
                    header.ty = ty;
                    header.tlayer = l;
                    std::memcpy(header.bmin, layer.bmin, sizeof(header.bmin));
                    std::memcpy(header.bmax, layer.bmax, sizeof(header.bmax));
                    header.hmin = static_cast<unsigned short>(layer.hmin);
                    header.hmax = static_cast<unsigned short>(layer.hmax);
                    header.width = static_cast<unsigned char>(layer.width);
                    header.height = static_cast<unsigned char>(layer.height);
                    header.minx = static_cast<unsigned char>(layer.minx);
                    header.maxx = static_cast<unsigned char>(layer.maxx);
                    header.miny = static_cast<unsigned char>(layer.miny);
                    header.maxy = static_cast<unsigned char>(layer.maxy);

                    unsigned char* rawData = nullptr;
                    int rawDataSize = 0;
                    const dtStatus buildSt = dtBuildTileCacheLayer(
                        &compressor,
                        &header,
                        layer.heights,
                        layer.areas,
                        layer.cons,
                        &rawData,
                        &rawDataSize);
                    std::unique_ptr<unsigned char, DtFreeDeleter> ownedData(rawData);
                    if (dtStatusFailed(buildSt) || !rawData || rawDataSize <= 0) {
                        return false;
                    }

                    NavBakeTileData td;
                    td.Tx = tx;
                    td.Ty = ty;
                    td.TLayer = l;
                    td.Data.assign(rawData, rawData + rawDataSize);
                    outTileSlot.push_back(std::move(td));
                }
                return true;
            }

            // Static Detour NavMesh tile mode (EnableDynamicObstacles == false).
            if (!rcBuildDistanceField(&ctx, *chf)) {
                return false;
            }
            if (!rcBuildRegions(&ctx, *chf, cfg.borderSize, cfg.minRegionArea, cfg.mergeRegionArea)) {
                return false;
            }

            std::unique_ptr<rcContourSet, RcContourSetDeleter> cset(rcAllocContourSet());
            if (!cset || !rcBuildContours(&ctx, *chf, cfg.maxSimplificationError, cfg.maxEdgeLen, *cset)) {
                return false;
            }

            std::unique_ptr<rcPolyMesh, RcPolyMeshDeleter> pmesh(rcAllocPolyMesh());
            if (!pmesh || !rcBuildPolyMesh(&ctx, *cset, cfg.maxVertsPerPoly, *pmesh)) {
                return false;
            }

            if (pmesh->npolys == 0) {
                return true;
            }

            std::unique_ptr<rcPolyMeshDetail, RcPolyMeshDetailDeleter> dmesh(rcAllocPolyMeshDetail());
            if (!dmesh || !rcBuildPolyMeshDetail(&ctx, *pmesh, *chf, cfg.detailSampleDist, cfg.detailSampleMaxError, *dmesh)) {
                return false;
            }

            for (int i = 0; i < pmesh->npolys; ++i) {
                pmesh->flags[i] = DefaultPolyFlagsForArea(static_cast<NavAreaId>(pmesh->areas[i]));
            }

            dtNavMeshCreateParams params{};
            params.verts = pmesh->verts;
            params.vertCount = pmesh->nverts;
            params.polys = pmesh->polys;
            params.polyAreas = pmesh->areas;
            params.polyFlags = pmesh->flags;
            params.polyCount = pmesh->npolys;
            params.nvp = pmesh->nvp;
            params.detailMeshes = dmesh->meshes;
            params.detailVerts = dmesh->verts;
            params.detailVertsCount = dmesh->nverts;
            params.detailTris = dmesh->tris;
            params.detailTriCount = dmesh->ntris;
            params.tileX = tx;
            params.tileY = ty;
            params.tileLayer = 0;
            std::memcpy(params.bmin, pmesh->bmin, sizeof(params.bmin));
            std::memcpy(params.bmax, pmesh->bmax, sizeof(params.bmax));
            params.walkableHeight = profile.Height;
            params.walkableRadius = profile.Radius;
            params.walkableClimb = profile.MaxClimb;
            params.cs = cs;
            params.ch = ch;
            params.buildBvTree = true;

            TileOffMeshScratch linkScratch;
            linkScratch.PopulateForCreateParams(
                profile.AgentTypeId,
                gridBMin,
                tileWorldSize,
                tileWorldSize,
                input.OffMeshLinks,
                params);

            unsigned char* navData = nullptr;
            int navDataSize = 0;
            if (!dtCreateNavMeshData(&params, &navData, &navDataSize)) {
                return true; // Empty/degenerate detail yields no tile cleanly.
            }
            std::unique_ptr<unsigned char, DtFreeDeleter> ownedNav(navData);
            if (navData && navDataSize > 0) {
                NavBakeTileData td;
                td.Tx = tx;
                td.Ty = ty;
                td.TLayer = 0;
                td.Data.assign(navData, navData + navDataSize);
                outTileSlot.push_back(std::move(td));
            }
            return true;
        }

        bool PrepareGeometryForProfile(const NavGeometryInput& input,
                                       const NavAgentProfile& profile,
                                       std::vector<TriXzBounds>& outTriBounds,
                                       std::vector<unsigned char>& outFilteredAreas,
                                       std::vector<NavModifierInput>& outSortedMods) {
            const size_t triCount = input.GetTriangleCount();
            outTriBounds.resize(triCount);
            outFilteredAreas.resize(triCount);

            for (size_t t = 0; t < triCount; ++t) {
                const uint8_t a = (t < input.TriangleAreas.size())
                    ? input.TriangleAreas[t]
                    : static_cast<uint8_t>(NavAreaId::Walkable);
                outFilteredAreas[t] = (a < DT_MAX_AREAS) ? a : static_cast<uint8_t>(NavAreaId::Walkable);

                const int32_t i0 = input.Indices[t * 3 + 0];
                const int32_t i1 = input.Indices[t * 3 + 1];
                const int32_t i2 = input.Indices[t * 3 + 2];
                const float x0 = input.Vertices[static_cast<size_t>(i0) * 3 + 0];
                const float z0 = input.Vertices[static_cast<size_t>(i0) * 3 + 2];
                const float x1 = input.Vertices[static_cast<size_t>(i1) * 3 + 0];
                const float z1 = input.Vertices[static_cast<size_t>(i1) * 3 + 2];
                const float x2 = input.Vertices[static_cast<size_t>(i2) * 3 + 0];
                const float z2 = input.Vertices[static_cast<size_t>(i2) * 3 + 2];
                outTriBounds[t] = TriXzBounds{
                    std::min({x0, x1, x2}), std::max({x0, x1, x2}),
                    std::min({z0, z1, z2}), std::max({z0, z1, z2})
                };
            }

            if (triCount > 0) {
                rcContext ctx(false);
                rcClearUnwalkableTriangles(
                    &ctx,
                    profile.MaxSlopeDeg,
                    input.Vertices.data(),
                    static_cast<int>(input.GetVertexCount()),
                    input.Indices.data(),
                    static_cast<int>(triCount),
                    outFilteredAreas.data());
            }

            const uint32_t agentBit = (profile.AgentTypeId < 32u) ? (1u << profile.AgentTypeId) : 0xFFFFFFFFu;
            outSortedMods.clear();
            for (const auto& mod : input.Modifiers) {
                if ((mod.AgentTypeMask & agentBit) != 0u) {
                    outSortedMods.push_back(mod);
                }
            }
            // Ascending Priority so higher priority overwrites lower priority cleanly.
            std::sort(outSortedMods.begin(), outSortedMods.end(),
                [](const NavModifierInput& a, const NavModifierInput& b) {
                    const uint8_t sA = static_cast<uint8_t>(a.Shape);
                    const uint8_t sB = static_cast<uint8_t>(b.Shape);
                    const uint8_t aA = static_cast<uint8_t>(a.AreaId);
                    const uint8_t aB = static_cast<uint8_t>(b.AreaId);
                    return std::tie(a.Priority, a.FromExternalProvider, sA, aA,
                                    a.Center.x, a.Center.y, a.Center.z) <
                           std::tie(b.Priority, b.FromExternalProvider, sB, aB,
                                    b.Center.x, b.Center.y, b.Center.z);
                });

            return true;
        }

    } // namespace

    NavBakeResult NavMeshBaker::BakeSync(const NavGeometryInput& input,
                                         std::span<const NavAgentProfile> profiles,
                                         const NavBakeOptions& options,
                                         const Kite::OwnerToken& cancelToken,
                                         std::shared_ptr<NavBakeProgress> progress) {
        KITE_PROFILE_SCOPE_CAT("NavMeshBaker::BakeSync", "Navigation");

        NavBakeResult result;
        if (!progress) {
            progress = std::make_shared<NavBakeProgress>();
        }
        progress->CompletedTiles.store(0, std::memory_order_relaxed);
        progress->TotalTiles.store(0, std::memory_order_relaxed);
        progress->Cancelled.store(false, std::memory_order_relaxed);
        progress->Succeeded.store(false, std::memory_order_relaxed);
        progress->Finished.store(false, std::memory_order_relaxed);

        auto finishCancelled = [&]() {
            result.Succeeded = false;
            result.Cancelled = true;
            result.ErrorMessage = "Navigation bake cancelled";
            result.AssetData = {};
            progress->Cancelled.store(true, std::memory_order_release);
            progress->Succeeded.store(false, std::memory_order_release);
            progress->Finished.store(true, std::memory_order_release);
            return result;
        };

        auto finishError = [&](const std::string& err) {
            result.Succeeded = false;
            result.Cancelled = false;
            result.ErrorMessage = err;
            result.AssetData = {};
            progress->Succeeded.store(false, std::memory_order_release);
            progress->Finished.store(true, std::memory_order_release);
            return result;
        };

        if (!cancelToken.IsValid()) {
            return finishCancelled();
        }

        if (profiles.empty()) {
            return finishError("At least one NavAgentProfile is required");
        }

        std::vector<NavAgentProfile> sortedProfiles(profiles.begin(), profiles.end());
        std::sort(sortedProfiles.begin(), sortedProfiles.end(),
            [](const NavAgentProfile& a, const NavAgentProfile& b) {
                return a.AgentTypeId < b.AgentTypeId;
            });

        for (size_t i = 0; i < sortedProfiles.size(); ++i) {
            std::string valErr;
            if (!sortedProfiles[i].Validate(&valErr)) {
                return finishError(valErr);
            }
            if (i > 0 && sortedProfiles[i].AgentTypeId == sortedProfiles[i - 1].AgentTypeId) {
                return finishError("Duplicate NavAgentProfile::AgentTypeId");
            }
        }

        if (input.Indices.size() % 3 != 0 || input.Vertices.size() % 3 != 0) {
            return finishError("Malformed triangle soup buffer size");
        }

        struct ProfileGridPlan {
            const NavAgentProfile* Profile = nullptr;
            float BMin[3]{};
            float BMax[3]{};
            int32_t GridW = 0;
            int32_t GridH = 0;
            int32_t TileCols = 0;
            int32_t TileRows = 0;
        };
        std::vector<ProfileGridPlan> plans;
        plans.reserve(sortedProfiles.size());
        uint32_t totalTileJobs = 0;

        for (const auto& prof : sortedProfiles) {
            ProfileGridPlan plan;
            plan.Profile = &prof;
            ComputeGlobalBounds(input, prof, plan.BMin, plan.BMax);
            rcCalcGridSize(plan.BMin, plan.BMax, prof.CellSize, &plan.GridW, &plan.GridH);
            plan.TileCols = std::max<int32_t>(1, (plan.GridW + prof.TileSizeVoxels - 1) / prof.TileSizeVoxels);
            plan.TileRows = std::max<int32_t>(1, (plan.GridH + prof.TileSizeVoxels - 1) / prof.TileSizeVoxels);
            totalTileJobs += static_cast<uint32_t>(plan.TileCols * plan.TileRows);
            plans.push_back(plan);
        }

        progress->TotalTiles.store(totalTileJobs, std::memory_order_release);

        NavMeshAssetData asset;
        asset.Meta.FormatVersion = 1;
        asset.Meta.PolyRefBits = 64;
        asset.Meta.AgentLayerCount = static_cast<uint32_t>(sortedProfiles.size());
        asset.Meta.Flags = (options.EnableDynamicObstacles ? kNavMetaFlag_HasDynamicTileCache : 0u) |
                           (input.HasExternalProviders ? kNavMetaFlag_HasExternalProviders : 0u);
        asset.Meta.SceneGeometryHash = input.SceneGeometryHash;
        asset.Meta.ExternalProviderHash = input.ExternalProviderHash;
        asset.Meta.ConfigAndLinksHash = input.ConfigAndLinksHash;
        asset.Meta.BoundsMin[0] = input.BoundsMin.x;
        asset.Meta.BoundsMin[1] = input.BoundsMin.y;
        asset.Meta.BoundsMin[2] = input.BoundsMin.z;
        asset.Meta.BoundsMax[0] = input.BoundsMax.x;
        asset.Meta.BoundsMax[1] = input.BoundsMax.y;
        asset.Meta.BoundsMax[2] = input.BoundsMax.z;
        asset.Profiles = sortedProfiles;
        asset.DefaultAreaCosts = options.DefaultAreaCosts;
        asset.SurfaceRules = options.SurfaceRules;
        asset.OffMeshLinks = input.OffMeshLinks;
        asset.Layers.reserve(sortedProfiles.size());

        std::vector<TriXzBounds> triBounds;
        std::vector<unsigned char> filteredAreas;
        std::vector<NavModifierInput> sortedMods;

        const bool useParallelWorkers =
            options.MaxWorkerThreads != 1u &&
            Kite::JobSystem::IsInitialized() &&
            Kite::JobSystem::IsValidSchedulerContext() &&
            Kite::JobSystem::GetTotalThreadCount() > 1u;

        for (const auto& plan : plans) {
            if (!cancelToken.IsValid()) {
                return finishCancelled();
            }

            const NavAgentProfile& prof = *plan.Profile;
            PrepareGeometryForProfile(input, prof, triBounds, filteredAreas, sortedMods);

            const uint32_t slotCount = static_cast<uint32_t>(plan.TileCols * plan.TileRows);
            std::vector<std::vector<NavBakeTileData>> slotTiles(slotCount);
            std::atomic<bool> anySlotError{false};

            auto runSlot = [&](uint32_t slotIdx) {
                if (!cancelToken.IsValid() || anySlotError.load(std::memory_order_relaxed)) {
                    return;
                }
                const int32_t ty = static_cast<int32_t>(slotIdx / static_cast<uint32_t>(plan.TileCols));
                const int32_t tx = static_cast<int32_t>(slotIdx % static_cast<uint32_t>(plan.TileCols));
                if (!RasterizeAndBuildSingleTile(
                        input,
                        triBounds,
                        filteredAreas,
                        prof,
                        options,
                        sortedMods,
                        plan.BMin,
                        plan.BMax,
                        tx,
                        ty,
                        cancelToken,
                        slotTiles[slotIdx])) {
                    if (cancelToken.IsValid()) {
                        anySlotError.store(true, std::memory_order_release);
                    }
                }
                progress->CompletedTiles.fetch_add(1u, std::memory_order_relaxed);
            };

            if (useParallelWorkers && slotCount > 1u) {
                Kite::JobSystem::ParallelFor(slotCount, [&](Kite::u32 idx) {
                    runSlot(idx);
                }, 1u);
            } else {
                for (uint32_t slotIdx = 0; slotIdx < slotCount; ++slotIdx) {
                    runSlot(slotIdx);
                }
            }

            if (!cancelToken.IsValid()) {
                return finishCancelled();
            }
            if (anySlotError.load(std::memory_order_acquire)) {
                return finishError("Tile rasterization or compression failed");
            }

            NavMeshLayerData layerData;
            layerData.AgentTypeId = prof.AgentTypeId;
            layerData.IsTileCache = options.EnableDynamicObstacles;
            std::memcpy(layerData.Origin, plan.BMin, sizeof(layerData.Origin));
            layerData.TileWidth = static_cast<float>(prof.TileSizeVoxels) * prof.CellSize;
            layerData.TileHeight = static_cast<float>(prof.TileSizeVoxels) * prof.CellSize;
            layerData.GridWidth = prof.TileSizeVoxels;
            layerData.GridHeight = prof.TileSizeVoxels;
            layerData.MaxTiles = prof.MaxTiles;
            layerData.MaxPolysPerTile = prof.MaxPolysPerTile;
            layerData.MaxLayersPerTile = prof.MaxLayersPerTile;
            layerData.MaxObstacles = prof.MaxObstacles;
            layerData.CellSize = prof.CellSize;
            layerData.CellHeight = prof.CellHeight;
            layerData.WalkableHeight = prof.Height;
            layerData.WalkableRadius = prof.Radius;
            layerData.WalkableClimb = prof.MaxClimb;
            layerData.MaxSimplificationError = prof.MaxSimplificationError;

            // Assemble slots in canonical (ty, tx, tlayer) order regardless of worker completion order.
            for (uint32_t slotIdx = 0; slotIdx < slotCount; ++slotIdx) {
                auto& tiles = slotTiles[slotIdx];
                std::sort(tiles.begin(), tiles.end(), [](const NavBakeTileData& a, const NavBakeTileData& b) {
                    return std::tie(a.Ty, a.Tx, a.TLayer) < std::tie(b.Ty, b.Tx, b.TLayer);
                });
                for (auto& td : tiles) {
                    layerData.Tiles.push_back(std::move(td));
                }
            }

            asset.Layers.push_back(std::move(layerData));
        }

        result.Succeeded = true;
        result.Cancelled = false;
        result.AssetData = std::move(asset);
        progress->Succeeded.store(true, std::memory_order_release);
        progress->Finished.store(true, std::memory_order_release);
        return result;
    }

    NavAsyncBakeHandle NavMeshBaker::BakeAsync(NavGeometryInput input,
                                               std::vector<NavAgentProfile> profiles,
                                               NavBakeOptions options,
                                               const Kite::OwnerToken& ownerToken,
                                               std::function<void(NavBakeResult)> onMainThreadComplete) {
        NavAsyncBakeHandle handle;
        handle.Progress = std::make_shared<NavBakeProgress>();

        auto sharedProgress = handle.Progress;
        handle.Job = Kite::JobSystem::Dispatch(
            [input = std::move(input),
             profiles = std::move(profiles),
             options = std::move(options),
             ownerToken,
             sharedProgress,
             onComplete = std::move(onMainThreadComplete)]() mutable {
                NavBakeResult res = BakeSync(input, profiles, options, ownerToken, sharedProgress);
                if (onComplete && ownerToken.IsValid()) {
                    Kite::JobSystem::PostToMainThread(
                        ownerToken,
                        [cb = std::move(onComplete), r = std::move(res)]() mutable {
                            cb(std::move(r));
                        });
                }
            });

        return handle;
    }

    bool NavMeshBaker::RebuildDirtyTiles(const NavGeometryInput& input,
                                         const NavAgentProfile& profile,
                                         const NavBakeOptions& options,
                                         const glm::vec3& dirtyMin,
                                         const glm::vec3& dirtyMax,
                                         std::vector<NavBakeTileData>& outTiles,
                                         std::string* outError,
                                         const Kite::OwnerToken& cancelToken) {
        outTiles.clear();
        if (!profile.Validate(outError)) {
            return false;
        }
        if (!cancelToken.IsValid()) {
            if (outError) *outError = "Cancelled";
            return false;
        }

        float bmin[3]{};
        float bmax[3]{};
        ComputeGlobalBounds(input, profile, bmin, bmax);

        int gw = 0;
        int gh = 0;
        rcCalcGridSize(bmin, bmax, profile.CellSize, &gw, &gh);
        const int32_t ts = profile.TileSizeVoxels;
        const int32_t tw = std::max<int32_t>(1, (gw + ts - 1) / ts);
        const int32_t th = std::max<int32_t>(1, (gh + ts - 1) / ts);
        const float tileWorld = static_cast<float>(ts) * profile.CellSize;

        const glm::vec3 dmin = glm::min(dirtyMin, dirtyMax);
        const glm::vec3 dmax = glm::max(dirtyMin, dirtyMax);
        const int32_t tx0 = std::clamp<int32_t>(static_cast<int32_t>(std::floor((dmin.x - bmin[0]) / tileWorld)), 0, tw - 1);
        const int32_t tx1 = std::clamp<int32_t>(static_cast<int32_t>(std::floor((dmax.x - bmin[0]) / tileWorld)), 0, tw - 1);
        const int32_t ty0 = std::clamp<int32_t>(static_cast<int32_t>(std::floor((dmin.z - bmin[2]) / tileWorld)), 0, th - 1);
        const int32_t ty1 = std::clamp<int32_t>(static_cast<int32_t>(std::floor((dmax.z - bmin[2]) / tileWorld)), 0, th - 1);

        std::vector<TriXzBounds> triBounds;
        std::vector<unsigned char> filteredAreas;
        std::vector<NavModifierInput> sortedMods;
        PrepareGeometryForProfile(input, profile, triBounds, filteredAreas, sortedMods);

        for (int32_t ty = ty0; ty <= ty1; ++ty) {
            for (int32_t tx = tx0; tx <= tx1; ++tx) {
                std::vector<NavBakeTileData> slot;
                if (!RasterizeAndBuildSingleTile(
                        input, triBounds, filteredAreas, profile, options, sortedMods,
                        bmin, bmax, tx, ty, cancelToken, slot)) {
                    if (outError) *outError = "Failed rebuilding dirty tile";
                    return false;
                }
                for (auto& td : slot) {
                    outTiles.push_back(std::move(td));
                }
            }
        }
        return true;
    }

} // namespace Kite::Navigation
