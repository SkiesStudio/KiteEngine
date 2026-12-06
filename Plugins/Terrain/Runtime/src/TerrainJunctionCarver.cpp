#include "TerrainSplineCarverInternal.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_set>
#include <vector>

namespace KiteTerrain::detail {

namespace {

float ComputeJunctionExcessDist(const Kite::SDK::Contracts::SplineJunctionFootprintV1& fp,
                                float wx,
                                float wz,
                                const std::array<float, 8>& armSlopes,
                                float& outTargetWorldY) noexcept {
    outTargetWorldY = fp.Center[1];
    const float dx = wx - fp.Center[0];
    const float dz = wz - fp.Center[2];
    const float distC = std::hypot(dx, dz);

    // Roundabout inner island preservation
    if (fp.InnerIslandRadius > 0.1f && distC < fp.InnerIslandRadius) {
        return std::numeric_limits<float>::max();
    }

    const float coreR = std::max(2.0f, fp.Radius * 0.72f);
    float bestExcess = (fp.InnerIslandRadius > 0.1f)
        ? std::max(0.0f, distC - std::max(coreR, fp.Radius))
        : std::max(0.0f, distC - coreR);

    const float reach = std::max(coreR, fp.Radius * 1.15f);
    const std::uint8_t nArms = std::min<std::uint8_t>(fp.ArmCount, 8u);
    float slopeWeightSum = 0.0f;
    float slopeDeltaSum = 0.0f;
    for (std::uint8_t i = 0u; i < nArms; ++i) {
        const float dirX = fp.ArmDirsXZ[i][0];
        const float dirZ = fp.ArmDirsXZ[i][1];
        const float proj = dx * dirX + dz * dirZ;
        if (proj < 0.0f || proj > reach) continue;
        const float lat = std::abs(dx * (-dirZ) + dz * dirX);
        const float hw = std::max(0.5f, fp.ArmWidths[i] * 0.5f);
        bestExcess = std::min(bestExcess, std::max(0.0f, lat - hw));
        if (std::abs(armSlopes[i]) > 1e-5f) {
            const float armW = std::clamp(proj / std::max(1.0f, reach), 0.0f, 1.0f) *
                std::exp(-(lat * lat) / std::max(1.0f, hw * hw));
            slopeWeightSum += armW;
            slopeDeltaSum += armW * (proj * armSlopes[i]);
        }
    }
    if (slopeWeightSum > 1e-5f) {
        outTargetWorldY += slopeDeltaSum / std::max(1.0f, slopeWeightSum);
    }
    return bestExcess;
}

void QueryJunctionArmSlopes(const Kite::SDK::Contracts::SplineJunctionFootprintV1& fp,
                            const Kite::SDK::Contracts::SplineCurveInterfaceV1* splineApi,
                            std::uint64_t sceneId,
                            std::array<float, 8>& outSlopes) noexcept {
    outSlopes.fill(0.0f);
    if (!splineApi || !splineApi->ClosestPoint || sceneId == 0u) return;
    const std::uint8_t nArms = std::min<std::uint8_t>(fp.ArmCount, 8u);
    const float sampleStep = std::clamp(fp.Radius * 0.8f, 2.0f, 8.0f);
    for (std::uint8_t i = 0u; i < nArms; ++i) {
        if (fp.ArmSplineUUIDs[i] == 0u) continue;
        Kite::SDK::Contracts::SplineSampleV1 s0{}, s1{};
        s0.StructSize = sizeof(s0); s0.Version = Kite::SDK::Version;
        s1.StructSize = sizeof(s1); s1.Version = Kite::SDK::Version;
        const float q0[3]{fp.Center[0], fp.Center[1], fp.Center[2]};
        if (!splineApi->ClosestPoint(splineApi->User, sceneId, fp.ArmSplineUUIDs[i], q0, &s0) || !s0.Valid) {
            continue;
        }
        const float q1[3]{
            s0.Position[0] + fp.ArmDirsXZ[i][0] * sampleStep,
            s0.Position[1],
            s0.Position[2] + fp.ArmDirsXZ[i][1] * sampleStep
        };
        if (splineApi->ClosestPoint(splineApi->User, sceneId, fp.ArmSplineUUIDs[i], q1, &s1) && s1.Valid) {
            const float ds = std::hypot(s1.Position[0] - s0.Position[0], s1.Position[2] - s0.Position[2]);
            if (ds > 0.25f) {
                outSlopes[i] = std::clamp((s1.Position[1] - s0.Position[1]) / ds, -1.0f, 1.0f);
            }
        }
    }
}

} // namespace

bool PopulateJunctionLayerTiles(const Kite::SDK::RuntimeServices* services,
                                const Kite::SDK::Contracts::SplineJunctionFootprintV1& fp,
                                const Kite::SDK::Contracts::SplineCurveInterfaceV1* splineApi,
                                std::uint64_t owner,
                                NativeTerrain& terrain,
                                TerrainEditLayer& layer,
                                float outLocalMin3[3],
                                float outLocalMax3[3],
                                std::uint32_t& outModMask) {
    outModMask = 0u;
    outLocalMin3[0] = outLocalMin3[1] = outLocalMin3[2] = std::numeric_limits<float>::max();
    outLocalMax3[0] = outLocalMax3[1] = outLocalMax3[2] = std::numeric_limits<float>::lowest();
    layer.HeightTiles.clear();
    layer.SplatTiles.clear();
    if (fp.Valid == 0u || fp.Radius <= 0.1f) return false;

    const auto mode = static_cast<SplineCarveMode>(std::min<std::uint8_t>(layer.CarveMode, 4u));
    const float embank = (mode == SplineCarveMode::RiverChannel)
        ? std::max(0.25f, layer.CarveRiverBankSlope)
        : std::max(0.0f, layer.CarveEmbankmentWidth);
    const float reach = fp.Radius * 1.2f + embank;
    const float jMinX = fp.Center[0] - reach;
    const float jMaxX = fp.Center[0] + reach;
    const float jMinZ = fp.Center[2] - reach;
    const float jMaxZ = fp.Center[2] + reach;

    std::array<float, 8> armSlopes{};
    QueryJunctionArmSlopes(fp, splineApi, terrain.SceneId, armSlopes);

    Kite::SDK::Transform xf{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (services && services->GetTransform && terrain.EntityId != 0u) {
        (void)services->GetTransform(services->User, owner, {terrain.SceneId, terrain.EntityId}, &xf);
    }

    float lMinX = std::numeric_limits<float>::max(), lMaxX = std::numeric_limits<float>::lowest();
    float lMinZ = std::numeric_limits<float>::max(), lMaxZ = std::numeric_limits<float>::lowest();
    const float wYLo = fp.Center[1] - 30.0f, wYHi = fp.Center[1] + 30.0f;
    for (int ix = 0; ix < 2; ++ix) {
        for (int iy = 0; iy < 2; ++iy) {
            for (int iz = 0; iz < 2; ++iz) {
                const float wc[3]{ix ? jMaxX : jMinX, iy ? wYHi : wYLo, iz ? jMaxZ : jMinZ};
                float lc[3]{};
                CarverWorldToLocal(xf, wc, lc);
                lMinX = std::min(lMinX, lc[0]); lMaxX = std::max(lMaxX, lc[0]);
                lMinZ = std::min(lMinZ, lc[2]); lMaxZ = std::max(lMaxZ, lc[2]);
            }
        }
    }
    const float invSp = (terrain.Spacing > 1e-5f) ? (1.0f / terrain.Spacing) : 1.0f;
    const std::uint32_t minVx = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(std::floor(lMinX * invSp)) - 1, 0, static_cast<int>(terrain.Width) - 1));
    const std::uint32_t maxVx = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(std::ceil(lMaxX * invSp)) + 1, 0, static_cast<int>(terrain.Width) - 1));
    const std::uint32_t minVz = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(std::floor(lMinZ * invSp)) - 1, 0, static_cast<int>(terrain.Depth) - 1));
    const std::uint32_t maxVz = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(std::ceil(lMaxZ * invSp)) + 1, 0, static_cast<int>(terrain.Depth) - 1));

    const auto& baseHeights = (terrain.LayerStack.Initialized &&
                               terrain.LayerStack.BaseHeights.size() == terrain.Heights.size())
        ? terrain.LayerStack.BaseHeights
        : terrain.Heights;

    bool anyWritten = false;
    for (std::uint32_t z = minVz; z <= maxVz; ++z) {
        const float lz = static_cast<float>(z) * terrain.Spacing;
        for (std::uint32_t x = minVx; x <= maxVx; ++x) {
            const float lx = static_cast<float>(x) * terrain.Spacing;
            const std::size_t idx = static_cast<std::size_t>(z) * terrain.Width + x;
            const float baseH = baseHeights[idx];
            const float localPt[3]{lx, terrain.Elevation + baseH, lz};
            float worldPt[3]{};
            CarverTransformPoint(xf, localPt, worldPt);

            if (worldPt[0] < jMinX || worldPt[0] > jMaxX || worldPt[2] < jMinZ || worldPt[2] > jMaxZ) continue;
            float baseTargetW = fp.Center[1];
            const float excess = ComputeJunctionExcessDist(fp, worldPt[0], worldPt[2], armSlopes, baseTargetW);
            if (excess > embank) continue;

            float blend = 1.0f;
            if (excess > 0.0f) {
                if (embank <= 1e-4f) continue;
                const float t = std::clamp(excess / embank, 0.0f, 1.0f);
                blend = 0.5f * (1.0f + std::cos(t * 3.14159265359f));
            }
            const std::uint8_t maskU8 = static_cast<std::uint8_t>(std::clamp(std::llround(blend * 255.0f), 0ll, 255ll));
            if (maskU8 == 0u) continue;

            float targetWorldY = baseTargetW + layer.CarveHeightOffset;
            if (mode == SplineCarveMode::RiverChannel && excess <= 0.0f) {
                targetWorldY -= std::max(0.1f, layer.CarveRiverDepth);
            }
            const float targetWorldPt[3]{worldPt[0], targetWorldY, worldPt[2]};
            float targetLocalPt[3]{};
            CarverWorldToLocal(xf, targetWorldPt, targetLocalPt);
            float targetLocalH = targetLocalPt[1] - terrain.Elevation;

            if (mode == SplineCarveMode::RaiseOnly && targetLocalH <= baseH) continue;
            if (mode == SplineCarveMode::LowerOnly && targetLocalH >= baseH) continue;
            if (mode == SplineCarveMode::BridgeClearance) {
                const float clearanceLocalH = targetLocalH - std::max(0.5f, layer.CarveBridgeClearance);
                if (baseH <= clearanceLocalH) continue;
                targetLocalH = clearanceLocalH;
            }

            if (terrain.LayerStack.WriteHeightDelta(terrain, layer.LayerId, x, z, targetLocalH, maskU8)) {
                outModMask |= 0x3u;
                CarverExpandBounds3(outLocalMin3, outLocalMax3,
                                    lx - terrain.Spacing, terrain.Elevation + std::min(baseH, targetLocalH), lz - terrain.Spacing,
                                    lx + terrain.Spacing, terrain.Elevation + std::max(baseH, targetLocalH), lz + terrain.Spacing);
                anyWritten = true;
            }
        }
    }

    if (layer.CarveRoadLayerIndex >= 0 &&
        static_cast<std::uint32_t>(layer.CarveRoadLayerIndex) < terrain.Layers.size()) {
        terrain.LayerStack.EnsureBaseSplatsCaptured(terrain);
        const std::uint32_t activeLayers = static_cast<std::uint32_t>(std::min<std::size_t>(terrain.Layers.size(), 8u));
        const std::uint32_t roadLayer = static_cast<std::uint32_t>(layer.CarveRoadLayerIndex);
        const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
        const std::uint32_t cxCount = terrain.ChunksX();
        const std::uint32_t czCount = terrain.ChunksZ();
        const std::uint32_t res = terrain.SplatResolutionPerChunk;
        const std::uint32_t minCx = (cxCount > 0u) ? std::min(minVx / step, cxCount - 1u) : 0u;
        const std::uint32_t maxCx = (cxCount > 0u) ? std::min(maxVx / step, cxCount - 1u) : 0u;
        const std::uint32_t minCz = (czCount > 0u) ? std::min(minVz / step, czCount - 1u) : 0u;
        const std::uint32_t maxCz = (czCount > 0u) ? std::min(maxVz / step, czCount - 1u) : 0u;

        std::array<float, 8> fw{};
        fw[roadLayer] = 1.0f;
        const auto roadWeights = CarverQuantizeWeights(fw, activeLayers);
        const float paintFalloff = std::max(0.25f, embank * 0.5f);

        for (std::uint32_t cz = minCz; cz <= maxCz && cz < czCount; ++cz) {
            const float cMinZ = static_cast<float>(cz * step) * terrain.Spacing;
            const std::uint32_t endZ = std::min((cz + 1u) * step, terrain.Depth - 1u);
            const float spanZ = static_cast<float>(std::max(1u, endZ - cz * step)) * terrain.Spacing;
            for (std::uint32_t cx = minCx; cx <= maxCx && cx < cxCount; ++cx) {
                const float cMinX = static_cast<float>(cx * step) * terrain.Spacing;
                const std::uint32_t endX = std::min((cx + 1u) * step, terrain.Width - 1u);
                const float spanX = static_cast<float>(std::max(1u, endX - cx * step)) * terrain.Spacing;
                const std::uint32_t chunkIdx = cz * cxCount + cx;

                for (std::uint32_t py = 0u; py < res; ++py) {
                    const float lz = cMinZ + (static_cast<float>(py) / static_cast<float>(std::max(1u, res - 1u))) * spanZ;
                    for (std::uint32_t px = 0u; px < res; ++px) {
                        const float lx = cMinX + (static_cast<float>(px) / static_cast<float>(std::max(1u, res - 1u))) * spanX;
                        const float localPt[3]{lx, terrain.Elevation, lz};
                        float worldPt[3]{};
                        CarverTransformPoint(xf, localPt, worldPt);

                        if (worldPt[0] < jMinX || worldPt[0] > jMaxX || worldPt[2] < jMinZ || worldPt[2] > jMaxZ) continue;
                        float ignY = 0.0f;
                        const float excess = ComputeJunctionExcessDist(fp, worldPt[0], worldPt[2], armSlopes, ignY);
                        if (excess > paintFalloff) continue;

                        float alpha = 1.0f;
                        if (excess > 0.0f) {
                            const float t = std::clamp(excess / paintFalloff, 0.0f, 1.0f);
                            alpha = 0.5f * (1.0f + std::cos(t * 3.14159265359f));
                        }
                        const std::uint8_t maskU8 = static_cast<std::uint8_t>(std::clamp(std::llround(alpha * 255.0f), 0ll, 255ll));
                        if (maskU8 == 0u) continue;
                        if (terrain.LayerStack.WriteSplatDelta(terrain, layer.LayerId, chunkIdx, px, py, roadWeights.data(), maskU8)) {
                            outModMask |= 0x4u;
                            CarverExpandBounds3(outLocalMin3, outLocalMax3,
                                                lx - terrain.Spacing, terrain.Elevation - 1.0f, lz - terrain.Spacing,
                                                lx + terrain.Spacing, terrain.Elevation + 1.0f, lz + terrain.Spacing);
                            anyWritten = true;
                        }
                    }
                }
            }
        }
    }
    return anyWritten;
}

} // namespace KiteTerrain::detail

namespace KiteTerrain {

bool TerrainSplineCarver::CarveJunctionIntoTerrain(const Kite::SDK::RuntimeServices* services,
                                                   const Kite::SDK::PluginBusService* bus,
                                                   std::uint64_t owner,
                                                   NativeTerrain& terrain,
                                                   std::uint64_t junctionEntityId,
                                                   const SplineCarveSettings& settings,
                                                   SplineCarveUndoSnapshot& outSnapshot) {
    outSnapshot = {};
    outSnapshot.SceneId = terrain.SceneId;
    outSnapshot.EntityId = terrain.EntityId;
    if (!services || !bus || !bus->QueryPluginInterface || owner == 0u ||
        terrain.SceneId == 0u || !terrain.Valid()) {
        return false;
    }

    const auto* junctionApi = static_cast<const Kite::SDK::Contracts::SplineJunctionInterfaceV1*>(
        bus->QueryPluginInterface(
            bus->User, owner, Kite::SDK::Contracts::kSplineJunctionInterfaceV1,
            sizeof(Kite::SDK::Contracts::SplineJunctionInterfaceV1)));
    if (!junctionApi || !junctionApi->GetJunctionFootprint) return false;

    const auto* splineApi = static_cast<const Kite::SDK::Contracts::SplineCurveInterfaceV1*>(
        bus->QueryPluginInterface(
            bus->User, owner, Kite::SDK::Contracts::kSplineCurveInterfaceV1,
            sizeof(Kite::SDK::Contracts::SplineCurveInterfaceV1)));

    std::uint64_t targetJunction = junctionEntityId;
    if (targetJunction == 0u && junctionApi->ListSceneJunctions) {
        std::uint64_t ids[1]{0u};
        if (junctionApi->ListSceneJunctions(junctionApi->User, terrain.SceneId, ids, 1u) > 0u) {
            targetJunction = ids[0];
        }
    }
    if (targetJunction == 0u) return false;

    Kite::SDK::Contracts::SplineJunctionFootprintV1 fp{};
    fp.StructSize = sizeof(fp);
    fp.Version = Kite::SDK::Version;
    if (!junctionApi->GetJunctionFootprint(junctionApi->User, terrain.SceneId, targetJunction, &fp) ||
        fp.Valid == 0u) {
        return false;
    }

    terrain.EnsureRuntimeStorage(false);
    terrain.LayerStack.EnsureBaseCaptured(terrain);

    TerrainEditLayer* layer = terrain.LayerStack.FindLayerBySpline(targetJunction);
    std::vector<std::uint32_t> oldAffected;
    const bool createdNew = (layer == nullptr);
    if (layer) {
        if (layer->IsLocked()) return false;
        outSnapshot.HadBeforeLayer = true;
        outSnapshot.BeforeLayer = *layer;
        oldAffected = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
    } else {
        const std::string layerName = "JunctionCarve_" + std::to_string(targetJunction);
        const std::uint32_t id = terrain.LayerStack.CreateLayer(
            layerName.c_str(), TerrainEditLayerKind::SplineCarve, TerrainLayerBlendMode::Alpha, 1.0f, targetJunction);
        layer = terrain.LayerStack.FindLayer(id);
    }
    if (!layer) return false;

    layer->CarveEmbankmentWidth = settings.EmbankmentWidth;
    layer->CarveRoadLayerIndex = settings.RoadLayerIndex;
    layer->CarveHeightOffset = settings.HeightOffset;
    layer->CarveMode = static_cast<std::uint8_t>(settings.Mode);
    layer->CarveBankLayerIndex = settings.BankLayerIndex;
    layer->CarveRiverDepth = settings.RiverDepthMeters;
    layer->CarveRiverBankSlope = settings.RiverBankSlopeWidth;
    layer->CarveBridgeClearance = settings.BridgeClearanceMeters;
    layer->CarvePunchTunnelPortals = settings.PunchTunnelPortals;
    layer->CarveFoliageMargin = settings.FoliageExclusionExtraMargin;

    if (!detail::PopulateJunctionLayerTiles(services, fp, splineApi, owner, terrain, *layer,
                                            outSnapshot.BoundsMin, outSnapshot.BoundsMax, outSnapshot.ModificationMask)) {
        if (createdNew) (void)terrain.LayerStack.RemoveLayer(layer->LayerId);
        else if (outSnapshot.HadBeforeLayer) *layer = outSnapshot.BeforeLayer;
        return false;
    }

    detail::CaptureCarveEntityTransforms(services, owner, terrain, targetJunction, *layer);

    std::vector<std::uint32_t> newAffected = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
    std::unordered_set<std::uint32_t> unionSet(oldAffected.begin(), oldAffected.end());
    unionSet.insert(newAffected.begin(), newAffected.end());
    outSnapshot.AffectedChunks.assign(unionSet.begin(), unionSet.end());
    std::sort(outSnapshot.AffectedChunks.begin(), outSnapshot.AffectedChunks.end());

    outSnapshot.HasAfterLayer = true;
    outSnapshot.AfterLayer = *layer;
    terrain.LayerStack.RecompositeChunks(terrain, outSnapshot.AffectedChunks);

    Kite::SDK::Transform tXf{{0, 0, 0}, {1, 0, 0, 0}, {1, 1, 1}};
    if (services->GetTransform && terrain.EntityId != 0u) {
        (void)services->GetTransform(services->User, owner, {terrain.SceneId, terrain.EntityId}, &tXf);
    }
    float wMin[3]{}, wMax[3]{};
    detail::ComputeWorldBoundsFromLocal(tXf, outSnapshot.BoundsMin, outSnapshot.BoundsMax, wMin, wMax);
    detail::PublishFoliageExclusionCorridor(
        bus, owner, terrain.SceneId, targetJunction,
        fp.Radius + settings.EmbankmentWidth + settings.FoliageExclusionExtraMargin, 10.0f, wMin, wMax);
    return !outSnapshot.IsEmpty();
}

bool TerrainSplineCarver::RefreshLinkedSplineLayer(const Kite::SDK::RuntimeServices* services,
                                                   const Kite::SDK::PluginBusService* bus,
                                                   std::uint64_t owner,
                                                   NativeTerrain& terrain,
                                                   std::uint64_t splineEntityId,
                                                   float outLocalMin3[3],
                                                   float outLocalMax3[3],
                                                   std::uint32_t& outModMask) {
    outModMask = 0u;
    if (splineEntityId == 0u || !terrain.Valid()) return false;

    TerrainEditLayer* layer = terrain.LayerStack.FindLayerBySpline(splineEntityId);
    if (!layer || layer->IsLocked()) return false;

    const std::vector<std::uint32_t> oldChunks = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
    const std::uint32_t layerId = layer->LayerId;

    const Kite::SDK::Contracts::SplineCurveInterfaceV1* splineApi = nullptr;
    if (bus && bus->QueryPluginInterface && owner != 0u) {
        splineApi = static_cast<const Kite::SDK::Contracts::SplineCurveInterfaceV1*>(
            bus->QueryPluginInterface(
                bus->User, owner, Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                sizeof(Kite::SDK::Contracts::SplineCurveInterfaceV1)));
    }

    Kite::SDK::Transform tXf{{0, 0, 0}, {1, 0, 0, 0}, {1, 1, 1}};
    if (services && services->GetTransform && terrain.EntityId != 0u) {
        (void)services->GetTransform(services->User, owner, {terrain.SceneId, terrain.EntityId}, &tXf);
    }

    float len = 0.0f;
    const bool splineAlive = splineApi && splineApi->GetTotalLength &&
        splineApi->GetTotalLength(splineApi->User, terrain.SceneId, splineEntityId, &len) && len > 1e-4f;

    if (!splineAlive) {
        const Kite::SDK::Contracts::SplineJunctionInterfaceV1* junctionApi = nullptr;
        if (bus && bus->QueryPluginInterface && owner != 0u) {
            junctionApi = static_cast<const Kite::SDK::Contracts::SplineJunctionInterfaceV1*>(
                bus->QueryPluginInterface(
                    bus->User, owner, Kite::SDK::Contracts::kSplineJunctionInterfaceV1,
                    sizeof(Kite::SDK::Contracts::SplineJunctionInterfaceV1)));
        }
        Kite::SDK::Contracts::SplineJunctionFootprintV1 fp{};
        fp.StructSize = sizeof(fp);
        fp.Version = Kite::SDK::Version;
        if (junctionApi && junctionApi->GetJunctionFootprint &&
            junctionApi->GetJunctionFootprint(junctionApi->User, terrain.SceneId, splineEntityId, &fp) &&
            fp.Valid != 0u) {
            if (!detail::PopulateJunctionLayerTiles(services, fp, splineApi, owner, terrain, *layer,
                                                    outLocalMin3, outLocalMax3, outModMask)) {
                layer->HeightTiles.clear(); layer->SplatTiles.clear();
                terrain.LayerStack.RecompositeChunks(terrain, oldChunks);
                outModMask = 0x7u;
                return true;
            }
            detail::CaptureCarveEntityTransforms(services, owner, terrain, splineEntityId, *layer);
            std::vector<std::uint32_t> newChunks = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
            std::unordered_set<std::uint32_t> unionSet(oldChunks.begin(), oldChunks.end());
            unionSet.insert(newChunks.begin(), newChunks.end());
            std::vector<std::uint32_t> unionChunks(unionSet.begin(), unionSet.end());
            std::sort(unionChunks.begin(), unionChunks.end());
            terrain.LayerStack.RecompositeChunks(terrain, unionChunks);
            outModMask |= 0x3u;
            float wMin[3]{}, wMax[3]{};
            detail::ComputeWorldBoundsFromLocal(tXf, outLocalMin3, outLocalMax3, wMin, wMax);
            detail::PublishFoliageExclusionCorridor(
                bus, owner, terrain.SceneId, splineEntityId,
                fp.Radius + layer->CarveEmbankmentWidth + layer->CarveFoliageMargin, 10.0f, wMin, wMax);
            return true;
        }

        (void)terrain.LayerStack.RemoveLayer(layerId);
        if (!oldChunks.empty()) terrain.LayerStack.RecompositeChunks(terrain, oldChunks);
        else terrain.LayerStack.RecompositeAll(terrain);
        outLocalMin3[0] = 0.0f; outLocalMin3[1] = terrain.Elevation + terrain.MinHeight; outLocalMin3[2] = 0.0f;
        outLocalMax3[0] = static_cast<float>(terrain.Width > 0u ? terrain.Width - 1u : 0u) * terrain.Spacing;
        outLocalMax3[1] = terrain.Elevation + terrain.MaxHeight;
        outLocalMax3[2] = static_cast<float>(terrain.Depth > 0u ? terrain.Depth - 1u : 0u) * terrain.Spacing;
        outModMask = 0x7u;
        float wMin[3]{}, wMax[3]{};
        detail::ComputeWorldBoundsFromLocal(tXf, outLocalMin3, outLocalMax3, wMin, wMax);
        detail::PublishFoliageExclusionCorridor(bus, owner, terrain.SceneId, splineEntityId, 0.0f, 0.0f, wMin, wMax);
        return true;
    }

    if (!detail::PopulateSplineLayerTiles(services, splineApi, owner, terrain, splineEntityId, *layer,
                                          outLocalMin3, outLocalMax3, outModMask, nullptr)) {
        layer->HeightTiles.clear(); layer->SplatTiles.clear();
        terrain.LayerStack.RecompositeChunks(terrain, oldChunks);
        outModMask = 0x7u;
        return true;
    }

    detail::CaptureCarveEntityTransforms(services, owner, terrain, splineEntityId, *layer);
    std::vector<std::uint32_t> newChunks = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
    std::unordered_set<std::uint32_t> unionSet(oldChunks.begin(), oldChunks.end());
    unionSet.insert(newChunks.begin(), newChunks.end());
    std::vector<std::uint32_t> unionChunks(unionSet.begin(), unionSet.end());
    std::sort(unionChunks.begin(), unionChunks.end());
    terrain.LayerStack.RecompositeChunks(terrain, unionChunks);
    outModMask |= 0x3u;
    float wMin[3]{}, wMax[3]{};
    detail::ComputeWorldBoundsFromLocal(tXf, outLocalMin3, outLocalMax3, wMin, wMax);
    detail::PublishFoliageExclusionCorridor(
        bus, owner, terrain.SceneId, splineEntityId,
        4.0f + layer->CarveEmbankmentWidth + layer->CarveFoliageMargin, 10.0f, wMin, wMax);
    return true;
}

} // namespace KiteTerrain
