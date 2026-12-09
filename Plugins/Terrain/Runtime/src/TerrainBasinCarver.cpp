#include "TerrainRuntimeInternal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace KiteTerrain::detail {
namespace {

void PointToBasinPolygon(double lx,
                         double lz,
                         const Kite::SDK::Contracts::WaterBasinPolygonPointV1* pts,
                         std::uint32_t count,
                         bool& outInside,
                         float& outEdgeDist,
                         float& outLocalSlopeWidth) noexcept {
    outInside = false;
    outEdgeDist = std::numeric_limits<float>::max();
    outLocalSlopeWidth = 3.0f;
    if (!pts || count < 3u) {
        outEdgeDist = 0.0f;
        return;
    }

    bool inside = false;
    double minDistSq = std::numeric_limits<double>::max();
    float nearestSlope = 3.0f;

    for (std::uint32_t i = 0u, j = count - 1u; i < count; j = i++) {
        const double ax = pts[j].LocalX;
        const double az = pts[j].LocalZ;
        const double bx = pts[i].LocalX;
        const double bz = pts[i].LocalZ;

        const bool intersect = ((az > lz) != (bz > lz)) &&
                               (lx < (bx - ax) * (lz - az) / ((bz - az) + ((bz == az) ? 1e-12 : 0.0)) + ax);
        if (intersect) {
            inside = !inside;
        }

        const double ex = bx - ax;
        const double ez = bz - az;
        const double lenSq = ex * ex + ez * ez;
        double t = 0.0;
        if (lenSq > 1e-12) {
            t = std::clamp(((lx - ax) * ex + (lz - az) * ez) / lenSq, 0.0, 1.0);
        }
        const double px = ax + t * ex;
        const double pz = az + t * ez;
        const double dx = lx - px;
        const double dz = lz - pz;
        const double dSq = dx * dx + dz * dz;
        if (dSq < minDistSq) {
            minDistSq = dSq;
            const float sa = std::max(0.25f, pts[j].ShoreSlopeWidth);
            const float sb = std::max(0.25f, pts[i].ShoreSlopeWidth);
            nearestSlope = sa + static_cast<float>(t) * (sb - sa);
        }
    }

    outInside = inside;
    outEdgeDist = static_cast<float>(std::sqrt(minDistSq));
    outLocalSlopeWidth = nearestSlope;
}

float SmoothCosineFalloff01(float t) noexcept {
    const float c = std::clamp(t, 0.0f, 1.0f);
    return 0.5f * (1.0f + std::cos(c * 3.14159265359f));
}

bool CarveSingleTerrainBasin(TerrainRuntimeState& st,
                             NativeTerrain& terrain,
                             const double worldOriginD[3],
                             const Kite::SDK::Contracts::WaterBasinCarveRequestV1& req) {
    if (!terrain.Valid() || terrain.Width < 2u || terrain.Depth < 2u) {
        return false;
    }

    Kite::SDK::Transform tXf{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (st.Services && st.Services->GetTransform && terrain.EntityId != 0u) {
        (void)st.Services->GetTransform(st.Services->User, st.Owner, {terrain.SceneId, terrain.EntityId}, &tXf);
    }

    double polyMinX = req.Points[0].LocalX;
    double polyMaxX = req.Points[0].LocalX;
    double polyMinZ = req.Points[0].LocalZ;
    double polyMaxZ = req.Points[0].LocalZ;
    float maxEdgeSlope = std::max(0.5f, req.DefaultBlendWidth);
    for (std::uint32_t i = 0u; i < req.PointCount; ++i) {
        polyMinX = std::min<double>(polyMinX, req.Points[i].LocalX);
        polyMaxX = std::max<double>(polyMaxX, req.Points[i].LocalX);
        polyMinZ = std::min<double>(polyMinZ, req.Points[i].LocalZ);
        polyMaxZ = std::max<double>(polyMaxZ, req.Points[i].LocalZ);
        maxEdgeSlope = std::max(maxEdgeSlope, req.Points[i].ShoreSlopeWidth);
    }

    const double margin = static_cast<double>(maxEdgeSlope) + static_cast<double>(terrain.Spacing);
    const double worldPolyMinX = req.WorldCenterXZ[0] + polyMinX - margin;
    const double worldPolyMaxX = req.WorldCenterXZ[0] + polyMaxX + margin;
    const double worldPolyMinZ = req.WorldCenterXZ[1] + polyMinZ - margin;
    const double worldPolyMaxZ = req.WorldCenterXZ[1] + polyMaxZ + margin;

    const double terrMinX = worldOriginD[0] + static_cast<double>(tXf.Position[0]);
    const double terrMinZ = worldOriginD[2] + static_cast<double>(tXf.Position[2]);
    const double terrSpanX = static_cast<double>(terrain.Width - 1u) * static_cast<double>(terrain.Spacing) * tXf.Scale[0];
    const double terrSpanZ = static_cast<double>(terrain.Depth - 1u) * static_cast<double>(terrain.Spacing) * tXf.Scale[2];

    if (worldPolyMaxX < terrMinX || worldPolyMinX > (terrMinX + terrSpanX) ||
        worldPolyMaxZ < terrMinZ || worldPolyMinZ > (terrMinZ + terrSpanZ)) {
        return false;
    }

    terrain.EnsureRuntimeStorage(false);
    terrain.LayerStack.EnsureBaseCaptured(terrain);

    TerrainEditLayer* layer = (req.WaterEntityId != 0ull)
        ? terrain.LayerStack.FindLayerBySpline(req.WaterEntityId)
        : nullptr;
    if (layer) {
        if (layer->IsLocked() && (req.Flags & 1u) == 0u) {
            return false;
        }
        layer->HeightTiles.clear();
    } else {
        const std::string layerName = "WaterBasinCarve_" + std::to_string(req.WaterEntityId);
        const std::uint32_t layerId = terrain.LayerStack.CreateLayer(
            layerName.c_str(), TerrainEditLayerKind::SplineCarve,
            TerrainLayerBlendMode::Alpha, 1.0f, req.WaterEntityId);
        layer = terrain.LayerStack.FindLayer(layerId);
    }
    if (!layer) {
        return false;
    }

    // Target surface elevation in terrain's height array space (heights store offset from terrain.Elevation + tXf.Position[1]).
    const float localWaterHeight = static_cast<float>(
        req.WaterSurfaceY - worldOriginD[1] - static_cast<double>(tXf.Position[1]) - static_cast<double>(terrain.Elevation));
    const float targetCenterBedHeight = localWaterHeight - std::max(0.25f, req.BasinDepthMeters);

    float localMin3[3]{
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max()
    };
    float localMax3[3]{
        std::numeric_limits<float>::lowest(),
        std::numeric_limits<float>::lowest(),
        std::numeric_limits<float>::lowest()
    };

    bool anyWritten = false;
    for (std::uint32_t gz = 0u; gz < terrain.Depth; ++gz) {
        const float lz = static_cast<float>(gz) * terrain.Spacing;
        for (std::uint32_t gx = 0u; gx < terrain.Width; ++gx) {
            const float lx = static_cast<float>(gx) * terrain.Spacing;
            const float localPt[3]{lx, terrain.Elevation, lz};
            float sceneLocalPt[3]{};
            TransformPoint(tXf, localPt, sceneLocalPt);

            const double worldX = worldOriginD[0] + static_cast<double>(sceneLocalPt[0]);
            const double worldZ = worldOriginD[2] + static_cast<double>(sceneLocalPt[2]);
            if (worldX < worldPolyMinX || worldX > worldPolyMaxX ||
                worldZ < worldPolyMinZ || worldZ > worldPolyMaxZ) {
                continue;
            }

            const double relX = worldX - req.WorldCenterXZ[0];
            const double relZ = worldZ - req.WorldCenterXZ[1];
            bool inside = false;
            float edgeDist = 0.0f;
            float localSlopeW = 3.0f;
            PointToBasinPolygon(relX, relZ, req.Points, req.PointCount, inside, edgeDist, localSlopeW);

            const float blendW = std::max(0.5f, std::max(localSlopeW, req.DefaultBlendWidth));
            if (!inside && edgeDist > blendW) {
                continue;
            }

            const std::size_t vIdx = static_cast<std::size_t>(gz) * terrain.Width + gx;
            const float baseH = terrain.LayerStack.BaseHeights[vIdx];

            float desiredH = baseH;
            float mask01 = 0.0f;
            if (inside) {
                const float bankT = std::clamp(edgeDist / std::max(0.5f, localSlopeW), 0.0f, 1.0f);
                const float depthProfile = 0.25f + 0.75f * (1.0f - SmoothCosineFalloff01(bankT));
                const float bedH = localWaterHeight - std::max(0.25f, req.BasinDepthMeters) * depthProfile;
                desiredH = std::min(baseH, bedH);
                mask01 = (desiredH < baseH - 1e-4f) ? 1.0f : 0.0f;
            } else {
                const float rimFalloff = SmoothCosineFalloff01(edgeDist / blendW);
                const float shallowRimH = localWaterHeight + 0.15f;
                desiredH = std::min(baseH, shallowRimH + (baseH - shallowRimH) * (1.0f - rimFalloff));
                mask01 = (desiredH < baseH - 1e-4f) ? rimFalloff : 0.0f;
            }

            if (mask01 <= 0.004f) {
                continue;
            }

            const std::uint8_t maskU8 = static_cast<std::uint8_t>(
                std::clamp(std::llround(mask01 * 255.0f), 1ll, 255ll));
            if (terrain.LayerStack.WriteHeightDelta(terrain, layer->LayerId, gx, gz, desiredH, maskU8)) {
                localMin3[0] = std::min(localMin3[0], lx);
                localMax3[0] = std::max(localMax3[0], lx);
                localMin3[1] = std::min(localMin3[1], std::min(baseH, desiredH) + terrain.Elevation);
                localMax3[1] = std::max(localMax3[1], std::max(baseH, desiredH) + terrain.Elevation);
                localMin3[2] = std::min(localMin3[2], lz);
                localMax3[2] = std::max(localMax3[2], lz);
                anyWritten = true;
            }
        }
    }

    (void)targetCenterBedHeight;
    if (!anyWritten) {
        return false;
    }

    terrain.HasUnbakedRuntimeEdits = true;
    const auto affectedChunks = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
    terrain.LayerStack.RecompositeChunks(terrain, affectedChunks);
    TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
        st.Services, st.ProcGeoService, st.Owner, terrain, false, st.AssetIOService);
    if (terrain.Running) {
        TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, terrain, false);
    }
    NotifyTerrainModified(terrain, localMin3, localMax3, 0x1u);
    return true;
}

} // namespace

bool PluginBusCarveLakeBasin(void*, const Kite::SDK::Contracts::WaterBasinCarveRequestV1* request) noexcept {
    if (!request || request->StructSize != sizeof(Kite::SDK::Contracts::WaterBasinCarveRequestV1) ||
        request->Version != Kite::SDK::Version || request->SceneId == 0ull ||
        !request->Points || request->PointCount < 3u ||
        !std::isfinite(request->WorldCenterXZ[0]) || !std::isfinite(request->WorldCenterXZ[1]) ||
        !std::isfinite(request->WaterSurfaceY) || !std::isfinite(request->BasinDepthMeters) ||
        request->BasinDepthMeters <= 0.0f) {
        return false;
    }

    auto& st = RuntimeState();
    double worldOriginD[3]{0.0, 0.0, 0.0};
    if (st.WorldQueryService && st.WorldQueryService->StructSize >= Kite::SDK::kWorldQueryServiceV4Size &&
        st.WorldQueryService->GetWorldOriginD && st.Owner != 0ull) {
        (void)st.WorldQueryService->GetWorldOriginD(st.WorldQueryService->User, st.Owner, request->SceneId, worldOriginD);
    }

    std::vector<Data*> targets;
    {
        std::lock_guard<std::mutex> lock(st.InstancesMutex);
        for (const auto& entry : st.TrackedInstances) {
            if (entry.Entity.Scene == request->SceneId && entry.Instance) {
                targets.push_back(entry.Instance);
            }
        }
    }

    bool carvedAny = false;
    for (Data* terrain : targets) {
        if (terrain && CarveSingleTerrainBasin(st, *terrain, worldOriginD, *request)) {
            carvedAny = true;
        }
    }
    return carvedAny;
}

} // namespace KiteTerrain::detail
