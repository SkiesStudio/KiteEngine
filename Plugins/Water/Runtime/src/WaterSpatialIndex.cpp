#include <KiteWater/WaterInternal.hpp>
#include <KiteWater/WaterGeometry.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <vector>

namespace KiteWater {
namespace {

std::mutex g_WaterMutex;
std::vector<NativeOceanWater*> g_Oceans;
std::vector<NativeLakeWater*> g_Lakes;
std::vector<NativeWaterVolume*> g_Volumes;
std::vector<NativeBuoyancyComponent*> g_Buoyancies;
std::vector<NativeWakeEmitterComponent*> g_Wakes;

struct SceneWindCacheEntry {
    std::uint64_t SceneId = 0ull;
    float WindX = 2.0f;
    float WindZ = 1.5f;
    double SimTime = 0.0;
    bool AdvancedThisFrame = false;
};

std::vector<SceneWindCacheEntry> g_SceneWindCache;

void ErasePtr(auto& vec, auto* ptr) {
    vec.erase(std::remove(vec.begin(), vec.end(), ptr), vec.end());
}

void QuerySceneWindXZ(std::uint64_t sceneId, float& outWX, float& outWZ, double& outTimeSec) noexcept {
    outWX = 2.0f;
    outWZ = 1.5f;
    outTimeSec = GetWaterHostContext().AccumulatedTimeSeconds;
    for (const auto& e : g_SceneWindCache) {
        if (e.SceneId == sceneId) {
            outWX = e.WindX;
            outWZ = e.WindZ;
            outTimeSec = e.SimTime;
            return;
        }
    }
}

void PointToPolygonMetrics(float lx,
                           float lz,
                           const std::vector<LakeBoundaryPoint>& poly,
                           bool& outInside,
                           float& outMinEdgeDist) noexcept {
    outInside = false;
    outMinEdgeDist = std::numeric_limits<float>::max();
    const std::size_t n = poly.size();
    if (n < 3u) {
        outMinEdgeDist = 0.0f;
        return;
    }

    bool inside = false;
    double minDistSq = std::numeric_limits<double>::max();
    for (std::size_t i = 0u, j = n - 1u; i < n; j = i++) {
        const double ax = poly[j].LocalX;
        const double az = poly[j].LocalZ;
        const double bx = poly[i].LocalX;
        const double bz = poly[i].LocalZ;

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
            t = std::clamp(((static_cast<double>(lx) - ax) * ex + (static_cast<double>(lz) - az) * ez) / lenSq, 0.0, 1.0);
        }
        const double px = ax + t * ex;
        const double pz = az + t * ez;
        const double dx = static_cast<double>(lx) - px;
        const double dz = static_cast<double>(lz) - pz;
        const double dSq = dx * dx + dz * dz;
        if (dSq < minDistSq) {
            minDistSq = dSq;
        }
    }
    outInside = inside;
    outMinEdgeDist = static_cast<float>(std::sqrt(minDistSq));
}

void InitWaterSamplePOD(Kite::SDK::WorldWaterSamplePOD& out) noexcept {
    const std::uint32_t savedSize = out.StructSize;
    out = {};
    out.StructSize = (savedSize != 0u) ? savedSize : static_cast<std::uint32_t>(sizeof(out));
    out.Version = Kite::SDK::Version;
    out.Normal[1] = 1.0f;
    out.FluidDensity = 1000.0f;
    out.ShoreDistanceMeters = 1000.0f;
}

bool EvaluateSingleUnlocked(std::uint64_t sceneId,
                            double worldX,
                            double worldZ,
                            float windX,
                            float windZ,
                            double simTime,
                            Kite::SDK::WorldWaterSamplePOD& outSample) noexcept {
    InitWaterSamplePOD(outSample);

    // Priority within KiteWater spatial index: Volume (explicit pocket/channel, Priority) -> Lake -> Ocean.
    // Note: External river ribbons register at River priority (BodyKind = 2) inside WorldQueryRegistry.
    const NativeWaterVolume* bestVol = nullptr;
    for (const NativeWaterVolume* vol : g_Volumes) {
        if (!vol || vol->SceneId != sceneId || !vol->Active || !vol->AffectsBuoyancy) continue;
        const double dx = worldX - vol->WorldCenterD[0];
        const double dz = worldZ - vol->WorldCenterD[2];
        // Rotate inverse by Y/3D quaternion when needed; axis-aligned quick check uses rotated inverse:
        const float qw = vol->WorldRotation[0], qx = -vol->WorldRotation[1], qy = -vol->WorldRotation[2], qz = -vol->WorldRotation[3];
        const double v[3]{dx, 0.0, dz};
        const double crossX = 2.0 * (qy * v[2] - qz * v[1]);
        const double crossY = 2.0 * (qz * v[0] - qx * v[2]);
        const double crossZ = 2.0 * (qx * v[1] - qy * v[0]);
        const double lx = v[0] + qw * crossX + qy * crossZ - qz * crossY;
        const double lz = v[2] + qw * crossZ + qx * crossY - qy * crossX;
        if (std::abs(lx) <= static_cast<double>(vol->HalfExtents[0]) &&
            std::abs(lz) <= static_cast<double>(vol->HalfExtents[2])) {
            if (!bestVol || vol->Priority > bestVol->Priority) {
                bestVol = vol;
            }
        }
    }

    const NativeLakeWater* bestLake = nullptr;
    float bestLakeShoreDist = 0.0f;
    for (const NativeLakeWater* lake : g_Lakes) {
        if (!lake || lake->SceneId != sceneId || !lake->Visible || !lake->Valid()) continue;
        const float lx = static_cast<float>(worldX - lake->WorldCenterXZ[0]);
        const float lz = static_cast<float>(worldZ - lake->WorldCenterXZ[1]);
        bool inside = false;
        float shoreDist = 0.0f;
        PointToPolygonMetrics(lx, lz, lake->BoundaryPoints, inside, shoreDist);
        if (inside) {
            bestLake = lake;
            bestLakeShoreDist = shoreDist;
            break;
        }
    }

    const NativeOceanWater* bestOcean = nullptr;
    for (const NativeOceanWater* ocean : g_Oceans) {
        if (!ocean || ocean->SceneId != sceneId || !ocean->Visible || !ocean->Valid()) continue;
        const double r = std::hypot(worldX, worldZ);
        if (ocean->InfiniteHorizon || r <= static_cast<double>(ocean->ClipmapRadiusMeters)) {
            bestOcean = ocean;
            break;
        }
    }

    if (bestLake) {
        const float shoreBlend = std::clamp(
            bestLakeShoreDist / std::max(0.1f, bestLake->ShorelineWidth), 0.0f, 1.0f);
        const GerstnerSpectrumParams spec = BuildGerstnerSpectrum(
            bestLake->WaveAmplitude, bestLake->WaveWavelength, bestLake->WaveSteepness,
            0.35f, 0.35f, 25.0f, 4u, windX, windZ);
        const WaterWaveSample wave = EvaluateGerstnerAtWorldXZ(spec, worldX, worldZ, simTime, shoreBlend);

        outSample.Valid = 1u;
        outSample.BodyKind = static_cast<std::uint8_t>(WaterBodyKind::Lake);
        outSample.SurfaceHeightD = bestLake->WorldElevationY + wave.SurfaceHeightOffset;
        outSample.WaterDepth = bestLake->DepthMeters * std::clamp(bestLakeShoreDist / std::max(1.0f, bestLake->BasinCarveBlendWidth), 0.05f, 1.0f);
        outSample.FluidDensity = bestVol ? bestVol->FluidDensity : 1000.0f;
        outSample.Turbidity = (bestVol && bestVol->TurbidityOverride >= 0.0f) ? bestVol->TurbidityOverride : bestLake->Optics.Turbidity;
        outSample.ShoreDistanceMeters = bestLakeShoreDist;
        outSample.Normal[0] = wave.Normal[0];
        outSample.Normal[1] = wave.Normal[1];
        outSample.Normal[2] = wave.Normal[2];
        if (bestVol && bestVol->EnableCurrentForce) {
            outSample.FlowVelocity[0] = bestVol->FlowVelocity[0];
            outSample.FlowVelocity[1] = bestVol->FlowVelocity[1];
            outSample.FlowVelocity[2] = bestVol->FlowVelocity[2];
        }
        outSample.WaveVelocity[0] = wave.OrbitalVelocity[0];
        outSample.WaveVelocity[1] = wave.OrbitalVelocity[1];
        outSample.WaveVelocity[2] = wave.OrbitalVelocity[2];
        outSample.WaterEntityUUID = bestLake->EntityId;
        return true;
    }

    if (bestVol) {
        outSample.Valid = 1u;
        outSample.BodyKind = static_cast<std::uint8_t>(WaterBodyKind::Volume);
        outSample.SurfaceHeightD = bestVol->WorldCenterD[1] + static_cast<double>(bestVol->HalfExtents[1]);
        outSample.WaterDepth = bestVol->HalfExtents[1] * 2.0f;
        outSample.FluidDensity = bestVol->FluidDensity;
        outSample.Turbidity = (bestVol->TurbidityOverride >= 0.0f) ? bestVol->TurbidityOverride : 0.25f;
        outSample.ShoreDistanceMeters = 10.0f;
        if (bestVol->EnableCurrentForce) {
            outSample.FlowVelocity[0] = bestVol->FlowVelocity[0];
            outSample.FlowVelocity[1] = bestVol->FlowVelocity[1];
            outSample.FlowVelocity[2] = bestVol->FlowVelocity[2];
        }
        outSample.WaterEntityUUID = bestVol->EntityId;
        return true;
    }

    if (bestOcean) {
        const GerstnerSpectrumParams spec = BuildGerstnerSpectrum(
            bestOcean->SwellAmplitude, bestOcean->SwellWavelength, bestOcean->SwellSteepness,
            bestOcean->Choppiness, bestOcean->WindCoupling, bestOcean->WindDirectionDeg,
            bestOcean->WaveOctaves, windX, windZ);
        const WaterWaveSample wave = EvaluateGerstnerAtWorldXZ(spec, worldX, worldZ, simTime, 1.0);

        outSample.Valid = 1u;
        outSample.BodyKind = static_cast<std::uint8_t>(WaterBodyKind::Ocean);
        outSample.SurfaceHeightD = bestOcean->SeaLevelY + wave.SurfaceHeightOffset;
        outSample.WaterDepth = 100.0f;
        outSample.FluidDensity = bestVol ? bestVol->FluidDensity : 1025.0f;
        outSample.Turbidity = (bestVol && bestVol->TurbidityOverride >= 0.0f) ? bestVol->TurbidityOverride : bestOcean->Optics.Turbidity;
        outSample.ShoreDistanceMeters = 1000.0f;
        outSample.Normal[0] = wave.Normal[0];
        outSample.Normal[1] = wave.Normal[1];
        outSample.Normal[2] = wave.Normal[2];
        if (bestVol && bestVol->EnableCurrentForce) {
            outSample.FlowVelocity[0] = bestVol->FlowVelocity[0];
            outSample.FlowVelocity[1] = bestVol->FlowVelocity[1];
            outSample.FlowVelocity[2] = bestVol->FlowVelocity[2];
        }
        outSample.WaveVelocity[0] = wave.OrbitalVelocity[0];
        outSample.WaveVelocity[1] = wave.OrbitalVelocity[1];
        outSample.WaveVelocity[2] = wave.OrbitalVelocity[2];
        outSample.WaterEntityUUID = bestOcean->EntityId;
        return true;
    }

    return false;
}

} // namespace

WaterRuntimeHostContext& GetWaterHostContext() noexcept {
    static WaterRuntimeHostContext s_Ctx{};
    return s_Ctx;
}

void TrackOceanComponent(NativeOceanWater* comp) {
    if (!comp) return;
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    if (std::find(g_Oceans.begin(), g_Oceans.end(), comp) == g_Oceans.end()) {
        g_Oceans.push_back(comp);
    }
}

void UntrackOceanComponent(NativeOceanWater* comp) {
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    ErasePtr(g_Oceans, comp);
}

void TrackLakeComponent(NativeLakeWater* comp) {
    if (!comp) return;
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    if (std::find(g_Lakes.begin(), g_Lakes.end(), comp) == g_Lakes.end()) {
        g_Lakes.push_back(comp);
    }
}

void UntrackLakeComponent(NativeLakeWater* comp) {
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    ErasePtr(g_Lakes, comp);
}

void TrackVolumeComponent(NativeWaterVolume* comp) {
    if (!comp) return;
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    if (std::find(g_Volumes.begin(), g_Volumes.end(), comp) == g_Volumes.end()) {
        g_Volumes.push_back(comp);
    }
}

void UntrackVolumeComponent(NativeWaterVolume* comp) {
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    ErasePtr(g_Volumes, comp);
}

void TrackBuoyancyComponent(NativeBuoyancyComponent* comp) {
    if (!comp) return;
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    if (std::find(g_Buoyancies.begin(), g_Buoyancies.end(), comp) == g_Buoyancies.end()) {
        g_Buoyancies.push_back(comp);
    }
}

void UntrackBuoyancyComponent(NativeBuoyancyComponent* comp) {
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    ErasePtr(g_Buoyancies, comp);
}

void TrackWakeComponent(NativeWakeEmitterComponent* comp) {
    if (!comp) return;
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    if (std::find(g_Wakes.begin(), g_Wakes.end(), comp) == g_Wakes.end()) {
        g_Wakes.push_back(comp);
    }
}

void UntrackWakeComponent(NativeWakeEmitterComponent* comp) {
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    ErasePtr(g_Wakes, comp);
}

void ClearAllTrackedWaterState() {
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    g_Oceans.clear();
    g_Lakes.clear();
    g_Volumes.clear();
    g_Buoyancies.clear();
    g_Wakes.clear();
    g_SceneWindCache.clear();
    ResetWakeFrameStamps(0ull);
}

void AdvanceWaterSceneFrame(std::uint64_t sceneId, float dt) {
    if (sceneId == 0ull) return;
    double updatedTime = 0.0;
    {
        std::lock_guard<std::mutex> lock(g_WaterMutex);
        SceneWindCacheEntry* entry = nullptr;
        for (auto& e : g_SceneWindCache) {
            if (e.SceneId == sceneId) {
                entry = &e;
                break;
            }
        }
        if (!entry) {
            g_SceneWindCache.push_back({sceneId, 2.0f, 1.5f, 0.0, false});
            entry = &g_SceneWindCache.back();
        }
        if (entry->AdvancedThisFrame) return;
        entry->AdvancedThisFrame = true;
        entry->SimTime += static_cast<double>(std::max(0.0f, dt));
        updatedTime = entry->SimTime;
    }
    ResetWakeFrameStamps(sceneId);
    SyncWaterSceneSimulationState(sceneId, updatedTime);
    SyncOceanAndLakeBodiesToRenderer(sceneId);
}

void FinishWaterSceneFrame(std::uint64_t sceneId) {
    if (sceneId == 0ull) return;
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    for (auto& e : g_SceneWindCache) {
        if (e.SceneId == sceneId) {
            e.AdvancedThisFrame = false;
            return;
        }
    }
}

void SyncWaterSceneSimulationState(std::uint64_t sceneId, double simTimeSeconds) {
    auto& host = GetWaterHostContext();
    float wx = 2.0f;
    float wz = 1.5f;
    if (host.Environment && host.Environment->SampleWind && host.OwnerId != 0ull && sceneId != 0ull) {
        const float origin3[3]{0.0f, 0.0f, 0.0f};
        Kite::SDK::WindSamplePOD windSample{};
        if (host.Environment->SampleWind(
                host.Environment->User, host.OwnerId, sceneId, origin3, 0xFFFFFFFFu, &windSample) ==
            Kite::SDK::EnvironmentStatus::Ok) {
            wx = windSample.Velocity[0];
            wz = windSample.Velocity[2];
        }
    }

    double worldOriginD[3]{0.0, 0.0, 0.0};
    if (host.WorldQuery && host.WorldQuery->StructSize >= Kite::SDK::kWorldQueryServiceV4Size &&
        host.WorldQuery->GetWorldOriginD && host.OwnerId != 0ull && sceneId != 0ull) {
        (void)host.WorldQuery->GetWorldOriginD(host.WorldQuery->User, host.OwnerId, sceneId, worldOriginD);
    }

    std::lock_guard<std::mutex> lock(g_WaterMutex);
    bool found = false;
    for (auto& e : g_SceneWindCache) {
        if (e.SceneId == sceneId) {
            e.WindX = wx;
            e.WindZ = wz;
            e.SimTime = simTimeSeconds;
            found = true;
            break;
        }
    }
    if (!found) {
        g_SceneWindCache.push_back({sceneId, wx, wz, simTimeSeconds});
    }

    for (NativeLakeWater* lake : g_Lakes) {
        if (!lake || lake->SceneId != sceneId || !host.Runtime || !host.Runtime->GetTransform) continue;
        Kite::SDK::Transform xf{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
        if (host.Runtime->GetTransform(host.Runtime->User, host.OwnerId, {sceneId, lake->EntityId}, &xf)) {
            lake->WorldCenterXZ[0] = worldOriginD[0] + static_cast<double>(xf.Position[0]);
            lake->WorldCenterXZ[1] = worldOriginD[2] + static_cast<double>(xf.Position[2]);
            lake->WorldElevationY = (std::abs(lake->ElevationY) > 1e-4)
                ? lake->ElevationY
                : (worldOriginD[1] + static_cast<double>(xf.Position[1]));
        }
    }
    for (NativeWaterVolume* vol : g_Volumes) {
        if (!vol || vol->SceneId != sceneId || !host.Runtime || !host.Runtime->GetTransform) continue;
        Kite::SDK::Transform xf{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
        if (host.Runtime->GetTransform(host.Runtime->User, host.OwnerId, {sceneId, vol->EntityId}, &xf)) {
            vol->WorldCenterD[0] = worldOriginD[0] + static_cast<double>(xf.Position[0]);
            vol->WorldCenterD[1] = worldOriginD[1] + static_cast<double>(xf.Position[1]);
            vol->WorldCenterD[2] = worldOriginD[2] + static_cast<double>(xf.Position[2]);
            vol->WorldRotation = {xf.Rotation[0], xf.Rotation[1], xf.Rotation[2], xf.Rotation[3]};
        }
    }
}

void SyncOceanAndLakeBodiesToRenderer(std::uint64_t sceneId) {
    auto& host = GetWaterHostContext();
    if (!host.ProcGeo || !host.ProcGeo->UpsertWaterBody || host.OwnerId == 0ull || sceneId == 0ull) return;

    double worldOriginD[3]{0.0, 0.0, 0.0};
    if (host.WorldQuery && host.WorldQuery->StructSize >= Kite::SDK::kWorldQueryServiceV4Size &&
        host.WorldQuery->GetWorldOriginD) {
        (void)host.WorldQuery->GetWorldOriginD(host.WorldQuery->User, host.OwnerId, sceneId, worldOriginD);
    }

    double observerWorldX = worldOriginD[0];
    double observerWorldZ = worldOriginD[2];
    if (host.SimScale && host.SimScale->GetPrimaryObserverPosition &&
        host.SimScale->StructSize >= sizeof(Kite::SDK::SimulationScaleService)) {
        float obsPos3[3]{};
        std::uint8_t hasObs = 0u;
        if (host.SimScale->GetPrimaryObserverPosition(
                host.SimScale->User, host.OwnerId, sceneId, obsPos3, &hasObs) ==
                Kite::SDK::SimulationScaleStatus::Ok &&
            hasObs != 0u && std::isfinite(obsPos3[0]) && std::isfinite(obsPos3[2])) {
            observerWorldX = worldOriginD[0] + static_cast<double>(obsPos3[0]);
            observerWorldZ = worldOriginD[2] + static_cast<double>(obsPos3[2]);
        }
    }

    auto fillOptics = [](const WaterOpticalSettings& opt, Kite::SDK::WaterBodyDescPOD& desc) {
        std::copy_n(opt.AbsorptionRGB.data(), 3, desc.AbsorptionRGB);
        std::copy_n(opt.ScatterRGB.data(), 3, desc.ScatterRGB);
        desc.Turbidity = opt.Turbidity;
        desc.SubsurfaceStrength = opt.SubsurfaceStrength;
        desc.IndexOfRefraction = opt.IndexOfRefraction;
        desc.RefractionDistortion = opt.RefractionDistortion;
        desc.NormalStrength = opt.NormalStrength;
        desc.Roughness = opt.Roughness;
        desc.FoamDepthFadeMeters = opt.FoamDepthFadeMeters;
        desc.FoamCrestThreshold = opt.FoamCrestThreshold;
        desc.CausticsIntensity = opt.CausticsIntensity;
        desc.ShorelineWetnessHeight = opt.ShorelineWetnessHeight;
    };

    auto uploadWaterMeshProxy = [&](std::uint64_t attachedEntityId,
                                    std::uint64_t& proxyId,
                                    const WaterBuiltMesh& built,
                                    const char* materialPath,
                                    bool visible) {
        if (!host.ProcGeo || !host.ProcGeo->CreateMeshProxy || !host.ProcGeo->UpdateMeshProxy ||
            built.Vertices.empty() || built.Indices.empty()) {
            return;
        }
        const float localPos[3]{
            static_cast<float>(built.SnappedOriginD[0] - worldOriginD[0]),
            static_cast<float>(built.SnappedOriginD[1] - worldOriginD[1]),
            static_cast<float>(built.SnappedOriginD[2] - worldOriginD[2])
        };
        const float rotId[4]{1.0f, 0.0f, 0.0f, 0.0f};
        const float sclOne[3]{1.0f, 1.0f, 1.0f};
        if (proxyId == 0ull) {
            Kite::SDK::ProceduralMeshProxyDescPOD pdesc{};
            pdesc.StructSize = sizeof(pdesc);
            pdesc.Version = Kite::SDK::Version;
            pdesc.AttachedEntity = {sceneId, attachedEntityId};
            std::memcpy(pdesc.Position, localPos, sizeof(localPos));
            std::memcpy(pdesc.RotationWxyz, rotId, sizeof(rotId));
            std::memcpy(pdesc.Scale, sclOne, sizeof(sclOne));
            std::memcpy(pdesc.LocalBoundsMin, built.LocalBoundsMin, sizeof(built.LocalBoundsMin));
            std::memcpy(pdesc.LocalBoundsMax, built.LocalBoundsMax, sizeof(built.LocalBoundsMax));
            pdesc.UseEntityTransform = 0u;
            pdesc.Visible = visible ? 1u : 0u;
            pdesc.CastsShadows = 0u;
            pdesc.MaterialPath = (materialPath && materialPath[0] != '\0') ? materialPath : nullptr;
            (void)host.ProcGeo->CreateMeshProxy(
                host.ProcGeo->User, host.OwnerId, sceneId, &pdesc, &proxyId);
        }
        if (proxyId != 0ull) {
            Kite::SDK::ProceduralMeshLODDescPOD lod0{};
            lod0.StructSize = sizeof(lod0);
            lod0.Version = Kite::SDK::Version;
            lod0.Vertices = built.Vertices.data();
            lod0.VertexCount = static_cast<std::uint32_t>(built.Vertices.size());
            lod0.Indices = built.Indices.data();
            lod0.IndexCount = static_cast<std::uint32_t>(built.Indices.size());
            lod0.MaxDistance = 100000.0f;
            (void)host.ProcGeo->UpdateMeshProxy(
                host.ProcGeo->User, host.OwnerId, sceneId, proxyId, &lod0);
            if (host.ProcGeo->SetProxyTransformAndBounds) {
                (void)host.ProcGeo->SetProxyTransformAndBounds(
                    host.ProcGeo->User, host.OwnerId, sceneId, proxyId,
                    localPos, rotId, sclOne, built.LocalBoundsMin, built.LocalBoundsMax, false);
            }
            if (host.ProcGeo->SetProxyVisibility) {
                (void)host.ProcGeo->SetProxyVisibility(
                    host.ProcGeo->User, host.OwnerId, sceneId, proxyId, visible, false);
            }
        }
    };

    std::vector<NativeOceanWater*> sceneOceans;
    std::vector<NativeLakeWater*> sceneLakes;
    {
        std::lock_guard<std::mutex> lock(g_WaterMutex);
        for (NativeOceanWater* ocean : g_Oceans) {
            if (ocean && ocean->SceneId == sceneId && ocean->Valid()) sceneOceans.push_back(ocean);
        }
        for (NativeLakeWater* lake : g_Lakes) {
            if (lake && lake->SceneId == sceneId && lake->Valid()) sceneLakes.push_back(lake);
        }
    }

    for (NativeOceanWater* ocean : sceneOceans) {
        const float cellStep = std::clamp(ocean->ClipmapBaseCellMeters, 0.25f, 16.0f);
        const bool observerMoved = !ocean->HasClipmapOrigin ||
            std::abs(observerWorldX - ocean->LastClipmapSnapOriginD[0]) > static_cast<double>(cellStep) * 4.0 ||
            std::abs(observerWorldZ - ocean->LastClipmapSnapOriginD[1]) > static_cast<double>(cellStep) * 4.0;
        if (ocean->ClipmapProxyId == 0ull || ocean->BuiltClipmapRevision != ocean->ContentRevision || observerMoved) {
            WaterBuiltMesh clipMesh;
            if (BuildOceanClipmapMesh(*ocean, observerWorldX, observerWorldZ, clipMesh)) {
                uploadWaterMeshProxy(ocean->EntityId, ocean->ClipmapProxyId, clipMesh,
                                     ocean->MaterialPath.c_str(), ocean->Visible);
                ocean->LastClipmapSnapOriginD[0] = clipMesh.SnappedOriginD[0];
                ocean->LastClipmapSnapOriginD[1] = clipMesh.SnappedOriginD[2];
                ocean->HasClipmapOrigin = true;
                ocean->BuiltClipmapRevision = ocean->ContentRevision;
            }
        }

        Kite::SDK::WaterBodyDescPOD desc{};
        desc.StructSize = sizeof(desc);
        desc.Version = Kite::SDK::Version;
        desc.Kind = Kite::SDK::WaterBodyKindPOD::Ocean;
        desc.Flags = Kite::SDK::WaterBodyFlagActive |
                     (ocean->Visible ? Kite::SDK::WaterBodyFlagVisible : 0u) |
                     (ocean->InfiniteHorizon ? Kite::SDK::WaterBodyFlagInfiniteHorizon : 0u) |
                     (ocean->EnableFFT ? Kite::SDK::WaterBodyFlagEnableFFT : 0u) |
                     (ocean->EnableReflections ? Kite::SDK::WaterBodyFlagEnableReflections : 0u) |
                     (ocean->EnableCaustics ? Kite::SDK::WaterBodyFlagEnableCaustics : 0u) |
                     Kite::SDK::WaterBodyFlagAffectsCameraUnderwater;
        desc.EntityHandle = ocean->EntityId;
        desc.MeshProxyId = ocean->ClipmapProxyId;
        desc.ContentRevision = ocean->ContentRevision;
        desc.WorldOriginD[0] = ocean->HasClipmapOrigin ? ocean->LastClipmapSnapOriginD[0] : worldOriginD[0];
        desc.WorldOriginD[1] = ocean->SeaLevelY;
        desc.WorldOriginD[2] = ocean->HasClipmapOrigin ? ocean->LastClipmapSnapOriginD[1] : worldOriginD[2];
        desc.BoundsMin[0] = -ocean->ClipmapRadiusMeters;
        desc.BoundsMin[1] = -200.0f;
        desc.BoundsMin[2] = -ocean->ClipmapRadiusMeters;
        desc.BoundsMax[0] = ocean->ClipmapRadiusMeters;
        desc.BoundsMax[1] = 25.0f;
        desc.BoundsMax[2] = ocean->ClipmapRadiusMeters;
        desc.SwellAmplitude = ocean->SwellAmplitude;
        desc.SwellWavelength = ocean->SwellWavelength;
        desc.SwellSteepness = ocean->SwellSteepness;
        desc.Choppiness = ocean->Choppiness;
        desc.WindCoupling = ocean->WindCoupling;
        desc.WindDirectionDeg = ocean->WindDirectionDeg;
        desc.WaveOctaves = ocean->WaveOctaves;
        desc.ClipmapRadiusMeters = ocean->ClipmapRadiusMeters;
        desc.ClipmapBaseCellMeters = ocean->ClipmapBaseCellMeters;
        desc.ClipmapRingCount = ocean->ClipmapRingCount;
        desc.DepthMeters = 200.0f;
        desc.FluidDensity = 1025.0f;
        desc.MaterialPath = ocean->MaterialPath.empty() ? nullptr : ocean->MaterialPath.c_str();
        fillOptics(ocean->Optics, desc);
        std::uint64_t outId = ocean->RendererWaterId;
        if (host.ProcGeo->UpsertWaterBody(
                host.ProcGeo->User, host.OwnerId, sceneId, ocean->RendererWaterId, &desc, &outId) ==
            Kite::SDK::ProceduralGeometryStatus::Ok) {
            ocean->RendererWaterId = outId;
        }
    }

    for (NativeLakeWater* lake : sceneLakes) {
        if (lake->CarveTerrainBasin && lake->BakedBasinCarveRevision != lake->ContentRevision) {
            if (CarveLakeBasinIntoTerrain(*lake, host.Bus, host.OwnerId, false)) {
                lake->BakedBasinCarveRevision = lake->ContentRevision;
                lake->GeometryDirty = true;
            }
        }
        if (lake->RenderProxyId == 0ull || lake->BuiltMeshRevision != lake->ContentRevision || lake->GeometryDirty) {
            WaterBuiltMesh lakeMesh;
            if (BuildLakeBasinMesh(*lake, host.WorldQuery, host.OwnerId, lakeMesh)) {
                uploadWaterMeshProxy(lake->EntityId, lake->RenderProxyId, lakeMesh,
                                     lake->MaterialPath.c_str(), lake->Visible);
                lake->BuiltMeshRevision = lake->ContentRevision;
                lake->GeometryDirty = false;
            }
        }

        float minX = 0.0f, minZ = 0.0f, maxX = 0.0f, maxZ = 0.0f;
        for (std::size_t i = 0u; i < lake->BoundaryPoints.size(); ++i) {
            const float x = lake->BoundaryPoints[i].LocalX;
            const float z = lake->BoundaryPoints[i].LocalZ;
            if (i == 0u) { minX = maxX = x; minZ = maxZ = z; }
            else {
                minX = std::min(minX, x); maxX = std::max(maxX, x);
                minZ = std::min(minZ, z); maxZ = std::max(maxZ, z);
            }
        }
        Kite::SDK::WaterBodyDescPOD desc{};
        desc.StructSize = sizeof(desc);
        desc.Version = Kite::SDK::Version;
        desc.Kind = Kite::SDK::WaterBodyKindPOD::Lake;
        desc.Flags = Kite::SDK::WaterBodyFlagActive |
                     (lake->Visible ? Kite::SDK::WaterBodyFlagVisible : 0u) |
                     (lake->EnableReflections ? Kite::SDK::WaterBodyFlagEnableReflections : 0u) |
                     (lake->EnableCaustics ? Kite::SDK::WaterBodyFlagEnableCaustics : 0u) |
                     Kite::SDK::WaterBodyFlagAffectsCameraUnderwater;
        desc.EntityHandle = lake->EntityId;
        desc.MeshProxyId = lake->RenderProxyId;
        desc.ContentRevision = lake->ContentRevision;
        desc.WorldOriginD[0] = lake->WorldCenterXZ[0];
        desc.WorldOriginD[1] = lake->WorldElevationY;
        desc.WorldOriginD[2] = lake->WorldCenterXZ[1];
        desc.BoundsMin[0] = minX; desc.BoundsMin[1] = -lake->DepthMeters; desc.BoundsMin[2] = minZ;
        desc.BoundsMax[0] = maxX; desc.BoundsMax[1] = lake->WaveAmplitude + 1.0f; desc.BoundsMax[2] = maxZ;
        desc.SwellAmplitude = lake->WaveAmplitude;
        desc.SwellWavelength = lake->WaveWavelength;
        desc.SwellSteepness = lake->WaveSteepness;
        desc.Choppiness = 0.35f;
        desc.WindCoupling = 0.35f;
        desc.WaveOctaves = 4u;
        desc.DepthMeters = lake->DepthMeters;
        desc.ShorelineWidth = lake->ShorelineWidth;
        desc.FluidDensity = 1000.0f;
        desc.MaterialPath = lake->MaterialPath.empty() ? nullptr : lake->MaterialPath.c_str();
        fillOptics(lake->Optics, desc);
        std::uint64_t outId = lake->RendererWaterId;
        if (host.ProcGeo->UpsertWaterBody(
                host.ProcGeo->User, host.OwnerId, sceneId, lake->RendererWaterId, &desc, &outId) ==
            Kite::SDK::ProceduralGeometryStatus::Ok) {
            lake->RendererWaterId = outId;
        }
    }
}

bool EvaluateLocalWaterSpatialSurfaceD(std::uint64_t sceneId,
                                       double worldX,
                                       double worldZ,
                                       Kite::SDK::WorldWaterSamplePOD* outSample) noexcept {
    if (!outSample) return false;
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    float wx = 2.0f, wz = 1.5f;
    double simTime = 0.0;
    QuerySceneWindXZ(sceneId, wx, wz, simTime);
    return EvaluateSingleUnlocked(sceneId, worldX, worldZ, wx, wz, simTime, *outSample);
}

std::uint32_t BatchEvaluateLocalWaterSpatialSurfaceD(std::uint64_t sceneId,
                                                     const double* worldXZ2,
                                                     std::uint32_t count,
                                                     Kite::SDK::WorldWaterSamplePOD* outSamples) noexcept {
    if (!worldXZ2 || !outSamples || count == 0u) return 0u;
    std::lock_guard<std::mutex> lock(g_WaterMutex);
    float wx = 2.0f, wz = 1.5f;
    double simTime = 0.0;
    QuerySceneWindXZ(sceneId, wx, wz, simTime);
    std::uint32_t validCount = 0u;
    for (std::uint32_t i = 0u; i < count; ++i) {
        const double x = worldXZ2[static_cast<std::size_t>(i) * 2u + 0u];
        const double z = worldXZ2[static_cast<std::size_t>(i) * 2u + 1u];
        if (EvaluateSingleUnlocked(sceneId, x, z, wx, wz, simTime, outSamples[i])) {
            ++validCount;
        }
    }
    return validCount;
}

} // namespace KiteWater
