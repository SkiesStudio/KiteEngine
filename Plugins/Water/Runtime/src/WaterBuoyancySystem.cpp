#include <KiteWater/WaterInternal.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace KiteWater {
namespace {

static std::uint64_t g_WakeFrameSceneId = 0ull;
static std::vector<Kite::SDK::WaterWakeStampPOD> g_WakeFrameStamps;

void RotatePointByQuat(const float q[4], const float v[3], float out[3]) noexcept {
    const float qw = q[0], qx = q[1], qy = q[2], qz = q[3];
    const float cx = 2.0f * (qy * v[2] - qz * v[1]);
    const float cy = 2.0f * (qz * v[0] - qx * v[2]);
    const float cz = 2.0f * (qx * v[1] - qy * v[0]);
    out[0] = v[0] + qw * cx + qy * cz - qz * cy;
    out[1] = v[1] + qw * cy + qz * cx - qx * cz;
    out[2] = v[2] + qw * cz + qx * cy - qy * cx;
}

void Cross3(const float a[3], const float b[3], float out[3]) noexcept {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

float SphereCapSubmergedFraction(double pontoonY, double radius, double waterY) noexcept {
    const double h = std::clamp(waterY - (pontoonY - radius), 0.0, 2.0 * radius);
    if (h <= 0.0 || radius <= 1e-5) return 0.0f;
    // Exact spherical cap ratio V_cap / V_sphere = h^2 * (3R - h) / (4 * R^3).
    const double denom = 4.0 * radius * radius * radius;
    return static_cast<float>(std::clamp((h * h * (3.0 * radius - h)) / denom, 0.0, 1.0));
}

} // namespace

void StepBuoyancyBatch(NativeBuoyancyComponent* const* instances,
                       const Kite::SDK::EntityRef* entities,
                       std::uint32_t count,
                       float dt) {
    auto& host = GetWaterHostContext();
    if (!instances || !entities || count == 0u || dt <= 0.0f ||
        !host.Runtime || !host.Runtime->BatchGetTransforms ||
        !host.Physics || !host.Physics->AddForceAtPosition ||
        host.OwnerId == 0ull) {
        return;
    }

    // Persistent scratch buffers avoid heap allocations on steady-state FixedControls steps.
    thread_local std::vector<Kite::SDK::Transform> tlTransforms;
    thread_local std::vector<double> tlQueryXZ;
    thread_local std::vector<Kite::SDK::WorldWaterSamplePOD> tlSamples;
    thread_local std::vector<std::uint32_t> tlPontoonCounts;

    tlTransforms.resize(count);
    tlPontoonCounts.resize(count);
    (void)host.Runtime->BatchGetTransforms(host.Runtime->User, host.OwnerId, entities, tlTransforms.data(), count);

    std::uint32_t totalPontoons = 0u;
    for (std::uint32_t i = 0u; i < count; ++i) {
        const auto* b = instances[i];
        const std::uint32_t pc = (b && b->Running) ? static_cast<std::uint32_t>(b->Pontoons.size()) : 0u;
        tlPontoonCounts[i] = pc;
        totalPontoons += pc;
    }
    if (totalPontoons == 0u) return;

    tlQueryXZ.resize(static_cast<std::size_t>(totalPontoons) * 2u);
    tlSamples.resize(totalPontoons);

    double sceneOriginD[3]{0.0, 0.0, 0.0};
    const std::uint64_t primarySceneId = entities[0].Scene;
    if (host.WorldQuery && host.WorldQuery->StructSize >= Kite::SDK::kWorldQueryServiceV4Size &&
        host.WorldQuery->GetWorldOriginD && primarySceneId != 0ull) {
        (void)host.WorldQuery->GetWorldOriginD(host.WorldQuery->User, host.OwnerId, primarySceneId, sceneOriginD);
    }

    std::uint32_t cursor = 0u;
    for (std::uint32_t i = 0u; i < count; ++i) {
        const auto* b = instances[i];
        const auto& xf = tlTransforms[i];
        const std::uint32_t pc = tlPontoonCounts[i];
        for (std::uint32_t p = 0u; p < pc; ++p) {
            const float localScaled[3]{
                b->Pontoons[p].LocalOffset[0] * xf.Scale[0],
                b->Pontoons[p].LocalOffset[1] * xf.Scale[1],
                b->Pontoons[p].LocalOffset[2] * xf.Scale[2]
            };
            float arm[3]{};
            RotatePointByQuat(xf.Rotation, localScaled, arm);
            tlQueryXZ[static_cast<std::size_t>(cursor) * 2u + 0u] =
                sceneOriginD[0] + static_cast<double>(xf.Position[0]) + static_cast<double>(arm[0]);
            tlQueryXZ[static_cast<std::size_t>(cursor) * 2u + 1u] =
                sceneOriginD[2] + static_cast<double>(xf.Position[2]) + static_cast<double>(arm[2]);

            auto& sample = tlSamples[cursor];
            sample = Kite::SDK::WorldWaterSamplePOD{};
            sample.StructSize = sizeof(sample);
            sample.Version = Kite::SDK::Version;
            ++cursor;
        }
    }

    // Prefer unified WorldQueryService (handles River > Lake > Ocean arbitration across Plugins/Spline & Plugins/Water).
    bool queried = false;
    if (host.WorldQuery && host.WorldQuery->StructSize >= Kite::SDK::kWorldQueryServiceV4Size &&
        host.WorldQuery->BatchSampleWaterSurfaceD && primarySceneId != 0ull) {
        const auto st = host.WorldQuery->BatchSampleWaterSurfaceD(
            host.WorldQuery->User, host.OwnerId, primarySceneId,
            tlQueryXZ.data(), totalPontoons, tlSamples.data());
        queried = (st == Kite::SDK::WorldQueryStatus::Ok || st == Kite::SDK::WorldQueryStatus::NotFound);
    }
    if (!queried) {
        (void)BatchEvaluateLocalWaterSpatialSurfaceD(
            primarySceneId, tlQueryXZ.data(), totalPontoons, tlSamples.data());
    }

    cursor = 0u;
    for (std::uint32_t i = 0u; i < count; ++i) {
        NativeBuoyancyComponent* b = instances[i];
        const std::uint32_t pc = tlPontoonCounts[i];
        if (!b || pc == 0u) continue;

        const Kite::SDK::EntityRef ent = entities[i];
        const auto& xf = tlTransforms[i];

        float linVel[3]{0.0f, 0.0f, 0.0f};
        float angVel[3]{0.0f, 0.0f, 0.0f};
        if (host.Physics->GetLinearVelocity) {
            (void)host.Physics->GetLinearVelocity(host.Physics->User, host.OwnerId, ent, linVel);
        }
        if (host.Physics->GetAngularVelocity) {
            (void)host.Physics->GetAngularVelocity(host.Physics->User, host.OwnerId, ent, angVel);
        }

        const float maxPontoonForce = b->MaxSubmersionForce / static_cast<float>(pc);
        float fracSum = 0.0f;
        std::uint32_t submergedCount = 0u;
        double lastH = b->LastWaterHeight;

        for (std::uint32_t p = 0u; p < pc; ++p) {
            const auto& pt = b->Pontoons[p];
            const auto& sample = tlSamples[cursor++];
            if (sample.Valid == 0u) continue;

            const float localScaled[3]{
                pt.LocalOffset[0] * xf.Scale[0],
                pt.LocalOffset[1] * xf.Scale[1],
                pt.LocalOffset[2] * xf.Scale[2]
            };
            float arm[3]{};
            RotatePointByQuat(xf.Rotation, localScaled, arm);
            const float worldPos[3]{
                xf.Position[0] + arm[0],
                xf.Position[1] + arm[1],
                xf.Position[2] + arm[2]
            };
            const double absPontoonY = sceneOriginD[1] + static_cast<double>(worldPos[1]);
            const double r = std::max(0.05, static_cast<double>(pt.Radius));
            const float subFrac = SphereCapSubmergedFraction(absPontoonY, r, sample.SurfaceHeightD);
            if (subFrac <= 0.0f) continue;

            fracSum += subFrac;
            ++submergedCount;
            lastH = sample.SurfaceHeightD;

            const double sphereVol = (4.0 / 3.0) * kWaterPiD * r * r * r;
            const double density = std::max(100.0, static_cast<double>(b->FluidDensity > 0.0f ? b->FluidDensity : sample.FluidDensity));
            const float buoyLift = static_cast<float>(
                std::min<double>(
                    static_cast<double>(maxPontoonForce),
                    density * kWaterGravityD * sphereVol * static_cast<double>(subFrac) *
                    static_cast<double>(pt.BuoyancyScale) * static_cast<double>(b->BuoyancyMultiplier)));

            float omegaCrossR[3]{};
            Cross3(angVel, arm, omegaCrossR);
            const float vWaterX = b->EnableCurrentDrag ? (sample.FlowVelocity[0] + sample.WaveVelocity[0]) : sample.WaveVelocity[0];
            const float vWaterY = sample.WaveVelocity[1];
            const float vWaterZ = b->EnableCurrentDrag ? (sample.FlowVelocity[2] + sample.WaveVelocity[2]) : sample.WaveVelocity[2];

            const float relVx = (linVel[0] + omegaCrossR[0]) - vWaterX;
            const float relVy = (linVel[1] + omegaCrossR[1]) - vWaterY;
            const float relVz = (linVel[2] + omegaCrossR[2]) - vWaterZ;

            const float dragArea = static_cast<float>(kWaterPiD * r * r) * subFrac * pt.DragScale;
            const float dragMag = b->LinearDragCoefficient * dragArea;

            // Hydrodynamic current + quadratic-linear damping applied right at the pontoon contact arm.
            const float relSpeed = std::sqrt(relVx * relVx + relVy * relVy + relVz * relVz);
            const float quadFactor = dragMag * (1.0f + 0.35f * std::min(relSpeed, 20.0f));
            const float fx = -relVx * quadFactor;
            const float fy = buoyLift - relVy * quadFactor * 1.35f;
            const float fz = -relVz * quadFactor;

            const float force3[3]{fx, fy, fz};
            (void)host.Physics->AddForceAtPosition(host.Physics->User, host.OwnerId, ent, force3, worldPos);
        }

        const float avgSub = fracSum / static_cast<float>(pc);
        b->LastSubmergedFraction = avgSub;
        b->LastSubmergedPontoonCount = submergedCount;
        b->LastWaterHeight = lastH;
        b->WasSubmerged = (submergedCount > 0u);

        if (submergedCount > 0u && host.Physics->AddTorque) {
            // Upright keel stabilization torque + angular water damping.
            const float upLocal[3]{0.0f, 1.0f, 0.0f};
            float bodyUp[3]{0.0f, 1.0f, 0.0f};
            RotatePointByQuat(xf.Rotation, upLocal, bodyUp);
            const float worldUp[3]{0.0f, 1.0f, 0.0f};
            float righting[3]{};
            Cross3(bodyUp, worldUp, righting);

            const float angularDamp = -b->AngularDragCoefficient * avgSub * 25.0f;
            const float keelStrength = b->KeelAlignmentStrength * avgSub * 35.0f;
            const float torque3[3]{
                righting[0] * keelStrength + angVel[0] * angularDamp,
                angVel[1] * angularDamp * 0.7f,
                righting[2] * keelStrength + angVel[2] * angularDamp
            };
            (void)host.Physics->AddTorque(host.Physics->User, host.OwnerId, ent, torque3);
        }
    }
}

void StepWakeEmitterBatch(NativeWakeEmitterComponent* const* instances,
                          const Kite::SDK::EntityRef* entities,
                          std::uint32_t count,
                          float dt) {
    auto& host = GetWaterHostContext();
    if (!instances || !entities || count == 0u || !host.Runtime || !host.Runtime->BatchGetTransforms ||
        !host.ProcGeo || !host.ProcGeo->SetWaterWakeStamps || host.OwnerId == 0ull) {
        return;
    }

    thread_local std::vector<Kite::SDK::Transform> tlTransforms;
    thread_local std::vector<double> tlQueryXZ;
    thread_local std::vector<Kite::SDK::WorldWaterSamplePOD> tlWaterSamples;
    thread_local std::vector<Kite::SDK::WaterWakeStampPOD> tlStamps;

    tlTransforms.resize(count);
    (void)host.Runtime->BatchGetTransforms(host.Runtime->User, host.OwnerId, entities, tlTransforms.data(), count);

    double sceneOriginD[3]{0.0, 0.0, 0.0};
    const std::uint64_t sceneId = entities[0].Scene;
    if (host.WorldQuery && host.WorldQuery->StructSize >= Kite::SDK::kWorldQueryServiceV4Size &&
        host.WorldQuery->GetWorldOriginD && sceneId != 0ull) {
        (void)host.WorldQuery->GetWorldOriginD(host.WorldQuery->User, host.OwnerId, sceneId, sceneOriginD);
    }

    tlQueryXZ.resize(static_cast<std::size_t>(count) * 2u);
    tlWaterSamples.resize(count);
    for (std::uint32_t i = 0u; i < count; ++i) {
        const auto* w = instances[i];
        const auto& xf = tlTransforms[i];
        float off[3]{};
        if (w) RotatePointByQuat(xf.Rotation, w->LocalOffset.data(), off);
        tlQueryXZ[static_cast<std::size_t>(i) * 2u + 0u] = sceneOriginD[0] + xf.Position[0] + off[0];
        tlQueryXZ[static_cast<std::size_t>(i) * 2u + 1u] = sceneOriginD[2] + xf.Position[2] + off[2];
        tlWaterSamples[i] = Kite::SDK::WorldWaterSamplePOD{};
        tlWaterSamples[i].StructSize = sizeof(Kite::SDK::WorldWaterSamplePOD);
        tlWaterSamples[i].Version = Kite::SDK::Version;
    }

    bool queried = false;
    if (host.WorldQuery && host.WorldQuery->StructSize >= Kite::SDK::kWorldQueryServiceV4Size &&
        host.WorldQuery->BatchSampleWaterSurfaceD && sceneId != 0ull) {
        const auto st = host.WorldQuery->BatchSampleWaterSurfaceD(
            host.WorldQuery->User, host.OwnerId, sceneId, tlQueryXZ.data(), count, tlWaterSamples.data());
        queried = (st == Kite::SDK::WorldQueryStatus::Ok || st == Kite::SDK::WorldQueryStatus::NotFound);
    }
    if (!queried) {
        (void)BatchEvaluateLocalWaterSpatialSurfaceD(sceneId, tlQueryXZ.data(), count, tlWaterSamples.data());
    }

    tlStamps.clear();
    if (g_WakeFrameSceneId != sceneId) {
        g_WakeFrameSceneId = sceneId;
        g_WakeFrameStamps.clear();
    }
    for (std::uint32_t i = 0u; i < count; ++i) {
        NativeWakeEmitterComponent* w = instances[i];
        if (!w || !w->Running) continue;

        const auto& xf = tlTransforms[i];
        const auto& ws = tlWaterSamples[i];
        float off[3]{};
        RotatePointByQuat(xf.Rotation, w->LocalOffset.data(), off);
        const double absPos[3]{
            sceneOriginD[0] + xf.Position[0] + off[0],
            sceneOriginD[1] + xf.Position[1] + off[1],
            sceneOriginD[2] + xf.Position[2] + off[2]
        };

        float vx = 0.0f, vz = 0.0f;
        if (host.Physics && host.Physics->GetLinearVelocity) {
            float v3[3]{};
            if (host.Physics->GetLinearVelocity(host.Physics->User, host.OwnerId, entities[i], v3) ==
                Kite::SDK::PhysicsStatus::Ok) {
                vx = v3[0];
                vz = v3[2];
            }
        } else if (w->HasLastPosition && dt > 1e-4f) {
            vx = static_cast<float>((absPos[0] - w->LastPositionD[0]) / dt);
            vz = static_cast<float>((absPos[2] - w->LastPositionD[2]) / dt);
        }
        w->LastPositionD = {absPos[0], absPos[1], absPos[2]};
        w->HasLastPosition = true;

        const bool inWaterBand = (ws.Valid != 0u) &&
            (absPos[1] <= ws.SurfaceHeightD + static_cast<double>(w->RadiusMeters)) &&
            (absPos[1] >= ws.SurfaceHeightD - static_cast<double>(std::max(ws.WaterDepth, 2.0f)));
        const bool entered = !w->WasSubmerged && inWaterBand && w->EmitOnWaterEntry;
        w->WasSubmerged = inWaterBand;

        const float speed = std::hypot(vx, vz);
        w->AccumulatorSeconds += std::max(0.0f, dt);
        const bool timerReady = w->EmitContinuously && inWaterBand &&
                                (speed >= w->MinSpeedMetersPerSec) &&
                                (w->AccumulatorSeconds >= w->EmissionIntervalSeconds);
        const bool burstReady = (w->PendingBurstCount > 0u);

        if (entered || timerReady || burstReady) {
            if (timerReady) w->AccumulatorSeconds = 0.0f;
            if (burstReady) --w->PendingBurstCount;

            Kite::SDK::WaterWakeStampPOD stamp{};
            stamp.StructSize = sizeof(stamp);
            stamp.Version = Kite::SDK::Version;
            stamp.WorldPositionD[0] = absPos[0];
            stamp.WorldPositionD[1] = (ws.Valid != 0u) ? ws.SurfaceHeightD : absPos[1];
            stamp.WorldPositionD[2] = absPos[2];
            stamp.RadiusMeters = w->RadiusMeters;
            stamp.VelocityXZ[0] = vx;
            stamp.VelocityXZ[1] = vz;
            stamp.Strength = w->ImpulseStrength * (entered ? 1.75f : (0.35f + w->KelvinWakeFactor * std::min(speed, 12.0f) * 0.15f));
            stamp.TurbidityDeposit = w->TurbidityDeposit;
            stamp.Flags = entered ? 1u : 2u;
            tlStamps.push_back(stamp);
            g_WakeFrameStamps.push_back(stamp);
        }
    }

    (void)host.ProcGeo->SetWaterWakeStamps(
        host.ProcGeo->User, host.OwnerId, sceneId,
        g_WakeFrameStamps.empty() ? nullptr : g_WakeFrameStamps.data(),
        static_cast<std::uint32_t>(g_WakeFrameStamps.size()));
}

void ResetWakeFrameStamps(std::uint64_t sceneId) {
    if (sceneId == 0ull || g_WakeFrameSceneId == sceneId) {
        g_WakeFrameStamps.clear();
        if (sceneId == 0ull) {
            std::vector<Kite::SDK::WaterWakeStampPOD>().swap(g_WakeFrameStamps);
            g_WakeFrameSceneId = 0ull;
        }
    }
    auto& host = GetWaterHostContext();
    if (sceneId != 0ull && host.ProcGeo && host.ProcGeo->SetWaterWakeStamps && host.OwnerId != 0ull) {
        (void)host.ProcGeo->SetWaterWakeStamps(host.ProcGeo->User, host.OwnerId, sceneId, nullptr, 0u);
    }
}

} // namespace KiteWater
