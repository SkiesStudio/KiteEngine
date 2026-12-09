#include "SplineRuntimeInternal.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace KiteSpline::Runtime {
namespace {

std::vector<std::uint64_t> g_WaterBoostedEntities;

void RotateVectorByQuat(const float q[4], const float v[3], float out[3]) noexcept {
    const float qw = q[0], qx = q[1], qy = q[2], qz = q[3];
    const float cx = 2.0f * (qy * v[2] - qz * v[1]);
    const float cy = 2.0f * (qz * v[0] - qx * v[2]);
    const float cz = 2.0f * (qx * v[1] - qy * v[0]);
    out[0] = v[0] + qw * cx + qy * cz - qz * cy;
    out[1] = v[1] + qw * cy + qz * cx - qx * cz;
    out[2] = v[2] + qw * cz + qx * cy - qy * cx;
}

void RotateVectorInverseByQuat(const float q[4], const float v[3], float out[3]) noexcept {
    const float conj[4]{q[0], -q[1], -q[2], -q[3]};
    RotateVectorByQuat(conj, v, out);
}

void* JunctionCreate(void*, Kite::SDK::EntityRef entity, const char* bytes, std::uint32_t count) {
    try {
        auto value = std::make_unique<JunctionData>();
        if (count && (!bytes || !value->Read(std::string(bytes, count)))) return nullptr;
        value->SceneId = entity.Scene;
        value->EntityId = entity.Entity;
        if (entity.Scene != 0u && entity.Entity != 0u) {
            SceneJunctions[{entity.Scene, entity.Entity}] = value.get();
            RebuildJunctionPresentation(*value, false);
        }
        return value.release();
    } catch (...) {
        return nullptr;
    }
}

void JunctionDestroy(void*, void* value) {
    auto* data = static_cast<JunctionData*>(value);
    std::uint64_t rmScene = 0u, rmEnt = 0u;
    if (data) {
        rmScene = data->SceneId;
        rmEnt = data->EntityId;
        DestroyJunctionRuntimeHandles(*data);
        if (data->SceneId != 0u && data->EntityId != 0u) {
            const auto it = SceneJunctions.find({data->SceneId, data->EntityId});
            if (it != SceneJunctions.end() && it->second == data) SceneJunctions.erase(it);
        }
    }
    delete data;
    if (rmScene != 0u && rmEnt != 0u && BusService && BusService->PublishPluginEvent && Owner != 0u) {
        Kite::SDK::Contracts::SplineModifiedEventV1 ev{
            sizeof(Kite::SDK::Contracts::SplineModifiedEventV1), Kite::SDK::Version, rmScene, rmEnt, {0,0,0}, {0,0,0}};
        BusService->PublishPluginEvent(
            BusService->User, Owner, rmScene, Kite::SDK::Contracts::kSplineModifiedEventTopic, &ev, sizeof(ev));
    }
}

bool JunctionSerialize(void*, const void* value, Kite::SDK::TextSink sink, void* user) {
    try {
        if (!value || !sink) return false;
        const std::string text = static_cast<const JunctionData*>(value)->Write();
        return !text.empty() && sink(user, text.data(), static_cast<std::uint32_t>(text.size()));
    } catch (...) {
        return false;
    }
}

void* JunctionClone(void*,
                    const void* value,
                    Kite::SDK::EntityRef destination,
                    const Kite::SDK::EntityRemap* remaps,
                    std::uint32_t remapCount) {
    try {
        if (!value) return nullptr;
        auto copy = std::make_unique<JunctionData>(*static_cast<const JunctionData*>(value));
        copy->Running = false;
        copy->SceneId = destination.Scene;
        copy->EntityId = destination.Entity;
        copy->RenderProxyId = 0u;
        copy->PhysicsBodyId = 0u;
        copy->GeometryDirty = true;
        copy->RemapEntities(remaps, remapCount);
        if (destination.Scene != 0u && destination.Entity != 0u) {
            SceneJunctions[{destination.Scene, destination.Entity}] = copy.get();
            RebuildJunctionPresentation(*copy, false);
        }
        return copy.release();
    } catch (...) {
        return nullptr;
    }
}

void JunctionStart(void*, void* value, Kite::SDK::EntityRef entity) {
    auto* data = static_cast<JunctionData*>(value);
    data->Running = true;
    data->SceneId = entity.Scene;
    data->EntityId = entity.Entity;
    RebuildJunctionPresentation(*data, true);
}

void JunctionStop(void*, void* value, Kite::SDK::EntityRef) {
    auto* data = static_cast<JunctionData*>(value);
    data->Running = false;
    if (PhysicsService && PhysicsService->DestroyPluginBody && data->SceneId != 0u && data->PhysicsBodyId != 0u) {
        PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, data->SceneId, data->PhysicsBodyId);
        data->PhysicsBodyId = 0u;
    }
}

void JunctionUpdate(void*, void* value, Kite::SDK::EntityRef, Kite::SDK::Phase phase, float) {
    if (!Services || !value || phase != Kite::SDK::Phase::Late) return;
    auto& data = *static_cast<JunctionData*>(value);
    if (data.Running && data.GeometryDirty) {
        RebuildJunctionPresentation(data, true);
    }
}

void* WaterRibbonCreate(void*, Kite::SDK::EntityRef entity, const char* bytes, std::uint32_t count) {
    try {
        auto value = std::make_unique<WaterRibbonData>();
        if (count && (!bytes || !value->Read(std::string(bytes, count)))) return nullptr;
        value->SceneId = entity.Scene;
        value->EntityId = entity.Entity;
        if (entity.Scene != 0u && entity.Entity != 0u) {
            SceneWaterRibbons[{entity.Scene, entity.Entity}] = value.get();
            RebuildWaterRibbonPresentation(*value);
        }
        return value.release();
    } catch (...) {
        return nullptr;
    }
}

void WaterRibbonDestroy(void*, void* value) {
    auto* data = static_cast<WaterRibbonData*>(value);
    if (data) {
        DestroyWaterRibbonRuntimeHandles(*data);
        if (data->SceneId != 0u && data->EntityId != 0u) {
            const auto it = SceneWaterRibbons.find({data->SceneId, data->EntityId});
            if (it != SceneWaterRibbons.end() && it->second == data) SceneWaterRibbons.erase(it);
        }
    }
    delete data;
}

bool WaterRibbonSerialize(void*, const void* value, Kite::SDK::TextSink sink, void* user) {
    try {
        if (!value || !sink) return false;
        const std::string text = static_cast<const WaterRibbonData*>(value)->Write();
        return !text.empty() && sink(user, text.data(), static_cast<std::uint32_t>(text.size()));
    } catch (...) {
        return false;
    }
}

void* WaterRibbonClone(void*,
                       const void* value,
                       Kite::SDK::EntityRef destination,
                       const Kite::SDK::EntityRemap* remaps,
                       std::uint32_t remapCount) {
    try {
        if (!value) return nullptr;
        auto copy = std::make_unique<WaterRibbonData>(*static_cast<const WaterRibbonData*>(value));
        copy->Running = false;
        copy->SceneId = destination.Scene;
        copy->EntityId = destination.Entity;
        copy->RenderProxyId = 0u;
        copy->RendererWaterId = 0u;
        copy->SensorBodyId = 0u;
        copy->GeometryDirty = true;
        copy->RemapEntities(remaps, remapCount);
        if (destination.Scene != 0u && destination.Entity != 0u) {
            SceneWaterRibbons[{destination.Scene, destination.Entity}] = copy.get();
            RebuildWaterRibbonPresentation(*copy);
        }
        return copy.release();
    } catch (...) {
        return nullptr;
    }
}

void WaterRibbonStart(void*, void* value, Kite::SDK::EntityRef entity) {
    auto* data = static_cast<WaterRibbonData*>(value);
    data->Running = true;
    data->SceneId = entity.Scene;
    data->EntityId = entity.Entity;
    RebuildWaterRibbonPresentation(*data);
}

void WaterRibbonStop(void*, void* value, Kite::SDK::EntityRef) {
    auto* data = static_cast<WaterRibbonData*>(value);
    data->Running = false;
    if (PhysicsService && PhysicsService->DestroyPluginBody && data->SceneId != 0u && data->SensorBodyId != 0u) {
        PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, data->SceneId, data->SensorBodyId);
        data->SensorBodyId = 0u;
    }
}

void WaterRibbonUpdate(void*, void* value, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float) {
    if (!Services || !value) return;
    auto& data = *static_cast<WaterRibbonData*>(value);
    if (!data.Running || !data.Valid()) return;

    if (phase == Kite::SDK::Phase::FixedControls && data.EnableSensor && PhysicsService &&
        PhysicsService->OverlapSphere && PhysicsService->AddForce && !data.CachedSegments.empty()) {
        g_WaterBoostedEntities.clear();
        Kite::SDK::EntityRef hits[32]{};
        for (std::size_t si = 0u; si < data.CachedSegments.size(); si += 2u) {
            const auto& seg = data.CachedSegments[si];
            const float probeCenter[3]{
                seg.WorldCenter[0], seg.WorldCenter[1] - seg.Depth * 0.45f, seg.WorldCenter[2]
            };
            const float probeR = std::max(seg.HalfWidth, seg.Depth * 0.6f) + 0.5f;
            std::uint32_t hitCount = 0u;
            if (PhysicsService->OverlapSphere(
                    PhysicsService->User, Owner, entity.Scene,
                    probeCenter, probeR, 0xFFFFFFFFu, /*ignoreTriggers=*/true,
                    hits, 32u, &hitCount) != Kite::SDK::PhysicsStatus::Ok || hitCount == 0u) {
                continue;
            }
            const std::uint32_t n = std::min<std::uint32_t>(hitCount, 32u);
            for (std::uint32_t h = 0u; h < n; ++h) {
                const Kite::SDK::EntityRef& target = hits[h];
                if (target.Entity == 0u || target.Entity == entity.Entity) continue;
                // Entities carrying kite.water/Buoyancy are driven by multi-pontoon Wave+Current buoyancy.
                if (Services->GetComponent &&
                    Services->GetComponent(Services->User, Owner, target, "kite.water/Buoyancy") != nullptr) {
                    continue;
                }
                if (std::find(g_WaterBoostedEntities.begin(), g_WaterBoostedEntities.end(), target.Entity) !=
                    g_WaterBoostedEntities.end()) {
                    continue;
                }
                Kite::SDK::Transform bXf{};
                if (!Services->GetTransform(Services->User, Owner, target, &bXf)) continue;
                const float estHeight = std::clamp(std::abs(bXf.Scale[1]), 0.25f, 8.0f);
                const float halfH = estHeight * 0.5f;
                if (bXf.Position[1] - halfH > seg.WorldCenter[1] + 0.35f ||
                    bXf.Position[1] + halfH < seg.WorldCenter[1] - seg.Depth - 1.0f) {
                    continue;
                }
                g_WaterBoostedEntities.push_back(target.Entity);
                const float approxVol = std::clamp(
                    std::abs(bXf.Scale[0] * bXf.Scale[1] * bXf.Scale[2]), 0.25f, 64.0f);
                const float submerged = std::clamp(
                    (seg.WorldCenter[1] + halfH * 0.35f - (bXf.Position[1] - halfH)) / std::max(0.25f, estHeight),
                    0.05f, 1.0f);

                // Volume-aware Archimedes upward lift: F_b = rho * g * V_displaced (scaled for Kite kg-units)
                const float buoyForceY = std::max(15.0f, data.BuoyancyDensity * 9.81f * approxVol * submerged * 0.0025f);

                float bodyVel[3]{0.0f, 0.0f, 0.0f};
                if (PhysicsService->GetLinearVelocity) {
                    (void)PhysicsService->GetLinearVelocity(PhysicsService->User, Owner, target, bodyVel);
                } else if (Services->GetLinearVelocity) {
                    (void)Services->GetLinearVelocity(Services->User, Owner, target, bodyVel);
                }
                const float relVelX = bodyVel[0] - seg.TangentXZ[0] * data.FlowSpeed;
                const float relVelY = bodyVel[1];
                const float relVelZ = bodyVel[2] - seg.TangentXZ[1] * data.FlowSpeed;
                const float dragScale = data.DragCoefficient * submerged * std::cbrt(approxVol) * 3.0f;
                const float force3[3]{
                    -relVelX * dragScale,
                    buoyForceY - relVelY * dragScale * 0.65f,
                    -relVelZ * dragScale
                };
                (void)PhysicsService->AddForce(PhysicsService->User, Owner, target, force3);
            }
        }
        return;
    }

    if (phase != Kite::SDK::Phase::Late) return;
    if (data.GeometryDirty) {
        RebuildWaterRibbonPresentation(data);
    }
    if (Services->SubmitDebugLines && !data.CachedSegments.empty()) {
        std::vector<Kite::SDK::DebugLineDesc> flowLines;
        const std::size_t stride = std::max<std::size_t>(1u, data.CachedSegments.size() / 16u);
        for (std::size_t i = 0u; i < data.CachedSegments.size(); i += stride) {
            const auto& seg = data.CachedSegments[i];
            const float arrowLen = std::clamp(std::abs(data.FlowSpeed) * 0.9f, 0.8f, 3.0f);
            Kite::SDK::DebugLineDesc shaft{};
            shaft.From[0] = seg.WorldCenter[0];
            shaft.From[1] = seg.WorldCenter[1] + 0.15f;
            shaft.From[2] = seg.WorldCenter[2];
            shaft.To[0] = seg.WorldCenter[0] + seg.TangentXZ[0] * arrowLen;
            shaft.To[1] = seg.WorldCenter[1] + 0.15f;
            shaft.To[2] = seg.WorldCenter[2] + seg.TangentXZ[1] * arrowLen;
            shaft.Color[0] = 0.15f; shaft.Color[1] = 0.78f; shaft.Color[2] = 1.0f; shaft.Color[3] = 1.0f;
            shaft.DepthTest = 1u;
            flowLines.push_back(shaft);
        }
        if (!flowLines.empty()) {
            Services->SubmitDebugLines(
                Services->User, Owner, entity.Scene, "WaterFlow",
                flowLines.data(), static_cast<std::uint32_t>(flowLines.size()));
        }
    }
}

} // namespace

std::vector<KiteSpline::ResolvedJunctionArm> ResolveJunctionArmsWorldToLocal(const JunctionData& junction) {
    Kite::SDK::Transform jXf{{0,0,0},{1,0,0,0},{1,1,1}};
    if (Services && Services->GetTransform && junction.SceneId != 0u && junction.EntityId != 0u) {
        (void)Services->GetTransform(Services->User, Owner, {junction.SceneId, junction.EntityId}, &jXf);
    }

    std::vector<KiteSpline::ResolvedJunctionArm> resolved;
    for (const auto& arm : junction.Arms) {
        KiteSpline::ResolvedJunctionArm ra{};
        ra.SplineEntityUUID = arm.SplineEntityUUID;
        ra.Width = (arm.Width > 0.0f) ? arm.Width : junction.DefaultWidth;
        ra.RollDeg = arm.RollDeg;
        ra.Crosswalk = arm.Crosswalk;

        const auto* st = (arm.SplineEntityUUID != 0u)
            ? GetOrBuildWorldSplineTable(junction.SceneId, arm.SplineEntityUUID) : nullptr;
        if (st) {
            const float len = st->TotalLength();
            const KiteSpline::SplineFrameSample sample = st->SampleAtDistance(arm.AttachEnd == 0u ? 0.0f : len);
            const float worldDelta[3]{
                sample.Position[0] - jXf.Position[0],
                sample.Position[1] - jXf.Position[1],
                sample.Position[2] - jXf.Position[2]
            };
            float localDelta[3]{};
            RotateVectorInverseByQuat(jXf.Rotation, worldDelta, localDelta);
            if (std::abs(jXf.Scale[0]) > 1e-4f) localDelta[0] /= jXf.Scale[0];
            if (std::abs(jXf.Scale[1]) > 1e-4f) localDelta[1] /= jXf.Scale[1];
            if (std::abs(jXf.Scale[2]) > 1e-4f) localDelta[2] /= jXf.Scale[2];

            float dx = localDelta[0];
            float dz = localDelta[2];
            const float dist = std::hypot(dx, dz);
            if (dist > 0.25f) {
                dx /= dist;
                dz /= dist;
            } else {
                const float sign = (arm.AttachEnd == 0u) ? 1.0f : -1.0f;
                const float worldDir[3]{sample.Tangent[0] * sign, sample.Tangent[1] * sign, sample.Tangent[2] * sign};
                float localDir[3]{};
                RotateVectorInverseByQuat(jXf.Rotation, worldDir, localDir);
                dx = localDir[0];
                dz = localDir[2];
            }
            const float dLen = std::hypot(dx, dz);
            if (dLen > 1e-4f) {
                ra.OutDirXZ[0] = dx / dLen;
                ra.OutDirXZ[1] = dz / dLen;
            } else {
                const float rad = arm.FallbackAngleDeg * (3.14159265359f / 180.0f);
                ra.OutDirXZ[0] = std::cos(rad);
                ra.OutDirXZ[1] = std::sin(rad);
            }
            ra.EndPosOffsetY = localDelta[1];
            if (sample.Width > 0.25f) ra.Width = sample.Width;
        } else {
            const float rad = arm.FallbackAngleDeg * (3.14159265359f / 180.0f);
            ra.OutDirXZ[0] = std::cos(rad);
            ra.OutDirXZ[1] = std::sin(rad);
        }
        resolved.push_back(ra);
    }
    return KiteSpline::SplineJunctionBuilder::BuildDefaultOrSortedArms(junction, resolved);
}

void DestroyJunctionRuntimeHandles(JunctionData& junction) {
    if (ProcGeoService && ProcGeoService->DestroyMeshProxy && junction.SceneId != 0u && junction.RenderProxyId != 0u) {
        ProcGeoService->DestroyMeshProxy(ProcGeoService->User, Owner, junction.SceneId, junction.RenderProxyId);
        junction.RenderProxyId = 0u;
    }
    if (PhysicsService && PhysicsService->DestroyPluginBody && junction.SceneId != 0u && junction.PhysicsBodyId != 0u) {
        PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, junction.SceneId, junction.PhysicsBodyId);
        junction.PhysicsBodyId = 0u;
    }
}

void RebuildJunctionPresentation(JunctionData& junction, bool buildPhysicsIfReady) {
    if (!junction.Valid() || junction.SceneId == 0u || junction.EntityId == 0u) return;

    const auto arms = ResolveJunctionArmsWorldToLocal(junction);
    const std::uint32_t tagId = ComputeSplineSurfaceTagId(junction.SurfaceTag);
    KiteSpline::BuiltJunctionMesh built{};
    if (!KiteSpline::SplineJunctionBuilder::Build(junction, arms, tagId, built)) {
        return;
    }
    junction.CachedVertexCount = static_cast<std::uint32_t>(built.Vertices.size());
    junction.CachedIndexCount = static_cast<std::uint32_t>(built.Indices.size());
    junction.CachedOuterRadius = built.ComputedOuterRadius;
    std::memcpy(junction.CachedBoundsMin.data(), built.LocalBoundsMin, sizeof(built.LocalBoundsMin));
    std::memcpy(junction.CachedBoundsMax.data(), built.LocalBoundsMax, sizeof(built.LocalBoundsMax));

    if (ProcGeoService) {
        if (junction.RenderProxyId == 0u && ProcGeoService->CreateMeshProxy) {
            Kite::SDK::ProceduralMeshProxyDescPOD desc{};
            desc.StructSize = sizeof(desc);
            desc.Version = Kite::SDK::Version;
            desc.AttachedEntity = {junction.SceneId, junction.EntityId};
            desc.RotationWxyz[0] = 1.0f;
            desc.Scale[0] = desc.Scale[1] = desc.Scale[2] = 1.0f;
            std::memcpy(desc.LocalBoundsMin, built.LocalBoundsMin, sizeof(desc.LocalBoundsMin));
            std::memcpy(desc.LocalBoundsMax, built.LocalBoundsMax, sizeof(desc.LocalBoundsMax));
            desc.UseEntityTransform = 1u;
            desc.Visible = 1u;
            desc.CastsShadows = 1u;
            desc.MaterialPath = junction.MaterialPath.empty() ? nullptr : junction.MaterialPath.c_str();
            ProcGeoService->CreateMeshProxy(
                ProcGeoService->User, Owner, junction.SceneId, &desc, &junction.RenderProxyId);
        }
        if (junction.RenderProxyId != 0u && ProcGeoService->UpdateMeshProxy) {
            Kite::SDK::ProceduralMeshLODDescPOD lod0{};
            lod0.StructSize = sizeof(lod0);
            lod0.Version = Kite::SDK::Version;
            lod0.Vertices = built.Vertices.data();
            lod0.VertexCount = static_cast<std::uint32_t>(built.Vertices.size());
            lod0.Indices = built.Indices.data();
            lod0.IndexCount = static_cast<std::uint32_t>(built.Indices.size());
            lod0.MaxDistance = 400.0f;
            ProcGeoService->UpdateMeshProxy(ProcGeoService->User, Owner, junction.SceneId, junction.RenderProxyId, &lod0);
            const float pos[3]{0.0f, 0.0f, 0.0f}, rot[4]{1.0f, 0.0f, 0.0f, 0.0f}, scl[3]{1.0f, 1.0f, 1.0f};
            ProcGeoService->SetProxyTransformAndBounds(
                ProcGeoService->User, Owner, junction.SceneId, junction.RenderProxyId,
                pos, rot, scl, built.LocalBoundsMin, built.LocalBoundsMax, true);
            if (ProcGeoService->SetProxyMaterialAndOverrides) {
                ProcGeoService->SetProxyMaterialAndOverrides(
                    ProcGeoService->User, Owner, junction.SceneId, junction.RenderProxyId,
                    junction.MaterialPath.empty() ? nullptr : junction.MaterialPath.c_str(),
                    nullptr, 0u, nullptr, 0u);
            }
            ProcGeoService->SetProxyVisibility(
                ProcGeoService->User, Owner, junction.SceneId, junction.RenderProxyId, true, true);
        }
    }

    if (buildPhysicsIfReady && junction.GenerateCollider) {
        CreateOrReplaceStaticMeshCollider(
            junction.SceneId, junction.EntityId,
            built.PhysicsVerticesXYZ, built.PhysicsIndices, &built.PhysicsSurfaceTagIds,
            junction.PhysicsBodyId);
    } else if (!junction.GenerateCollider && PhysicsService && PhysicsService->DestroyPluginBody &&
               junction.PhysicsBodyId != 0u) {
        PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, junction.SceneId, junction.PhysicsBodyId);
        junction.PhysicsBodyId = 0u;
    }

    junction.GeometryDirty = false;
}

void NotifyJunctionModifiedImpl(JunctionData& junction) {
    if (!junction.Valid()) return;
    RebuildJunctionPresentation(junction, junction.Running);
    if (junction.SceneId == 0u || junction.EntityId == 0u) return;

    Kite::SDK::Transform xf{{0,0,0},{1,0,0,0},{1,1,1}};
    if (Services && Services->GetTransform) {
        (void)Services->GetTransform(Services->User, Owner, {junction.SceneId, junction.EntityId}, &xf);
    }
    const float wmin[3]{
        xf.Position[0] - junction.CachedOuterRadius,
        xf.Position[1] + junction.CachedBoundsMin[1] - 1.0f,
        xf.Position[2] - junction.CachedOuterRadius
    };
    const float wmax[3]{
        xf.Position[0] + junction.CachedOuterRadius,
        xf.Position[1] + junction.CachedBoundsMax[1] + 1.0f,
        xf.Position[2] + junction.CachedOuterRadius
    };
    if (NavService && NavService->InvalidateWalkableBounds) {
        NavService->InvalidateWalkableBounds(NavService->User, Owner, junction.SceneId, wmin, wmax);
    }
    if (BusService && BusService->PublishPluginEvent) {
        Kite::SDK::Contracts::SplineModifiedEventV1 ev{};
        ev.StructSize = sizeof(ev);
        ev.Version = Kite::SDK::Version;
        ev.SceneId = junction.SceneId;
        ev.EntityId = junction.EntityId;
        std::memcpy(ev.BoundsMin, wmin, sizeof(wmin));
        std::memcpy(ev.BoundsMax, wmax, sizeof(wmax));
        BusService->PublishPluginEvent(
            BusService->User, Owner, junction.SceneId,
            Kite::SDK::Contracts::kSplineModifiedEventTopic, &ev, sizeof(ev));
    }
}

bool SnapConnectedArmsToJunctionImpl(JunctionData& junction) {
    if (!junction.Valid() || junction.SceneId == 0u || junction.EntityId == 0u) return false;
    RebuildJunctionPresentation(junction, junction.Running);

    Kite::SDK::Transform jXf{{0,0,0},{1,0,0,0},{1,1,1}};
    if (Services && Services->GetTransform) {
        (void)Services->GetTransform(Services->User, Owner, {junction.SceneId, junction.EntityId}, &jXf);
    }

    const auto sortedArms = ResolveJunctionArmsWorldToLocal(junction);
    const float reach = std::max(junction.CachedOuterRadius, junction.DefaultWidth * 0.65f + junction.FilletRadius);
    bool snappedAny = false;

    for (const auto& arm : junction.Arms) {
        if (arm.SplineEntityUUID == 0u) continue;
        const auto sIt = SceneSplines.find({junction.SceneId, arm.SplineEntityUUID});
        if (sIt == SceneSplines.end() || !sIt->second || sIt->second->ControlPoints.size() < 2u) continue;
        Data& sp = *sIt->second;

        float dirXZ[2]{1.0f, 0.0f};
        bool foundDir = false;
        for (const auto& rArm : sortedArms) {
            if (rArm.SplineEntityUUID == arm.SplineEntityUUID) {
                dirXZ[0] = rArm.OutDirXZ[0];
                dirXZ[1] = rArm.OutDirXZ[1];
                foundDir = true;
                break;
            }
        }
        if (!foundDir) continue;

        const float localApron[3]{
            dirXZ[0] * reach * jXf.Scale[0],
            0.0f,
            dirXZ[1] * reach * jXf.Scale[2]
        };
        float rotWorld[3]{};
        RotateVectorByQuat(jXf.Rotation, localApron, rotWorld);
        const float worldSnap[3]{
            jXf.Position[0] + rotWorld[0],
            jXf.Position[1] + rotWorld[1],
            jXf.Position[2] + rotWorld[2]
        };

        Kite::SDK::Transform spXf{{0,0,0},{1,0,0,0},{1,1,1}};
        if (Services && Services->GetTransform) {
            (void)Services->GetTransform(Services->User, Owner, {junction.SceneId, arm.SplineEntityUUID}, &spXf);
        }
        const float rel[3]{
            worldSnap[0] - spXf.Position[0],
            worldSnap[1] - spXf.Position[1],
            worldSnap[2] - spXf.Position[2]
        };
        float unrot[3]{};
        RotateVectorInverseByQuat(spXf.Rotation, rel, unrot);
        if (std::abs(spXf.Scale[0]) > 1e-4f) unrot[0] /= spXf.Scale[0];
        if (std::abs(spXf.Scale[1]) > 1e-4f) unrot[1] /= spXf.Scale[1];
        if (std::abs(spXf.Scale[2]) > 1e-4f) unrot[2] /= spXf.Scale[2];

        const std::size_t idx = (arm.AttachEnd == 0u) ? 0u : (sp.ControlPoints.size() - 1u);
        std::memcpy(sp.ControlPoints[idx].Position.data(), unrot, sizeof(unrot));
        KiteSpline::AutoComputeKnotTangents(sp);
        sp.GeometryDirty = true;
        NotifySplineModifiedImpl(sp);
        snappedAny = true;
    }
    return snappedAny;
}

void DestroyWaterRibbonRuntimeHandles(WaterRibbonData& ribbon) {
    if (ProcGeoService && ProcGeoService->DestroyWaterBody && ribbon.SceneId != 0u && ribbon.RendererWaterId != 0u) {
        ProcGeoService->DestroyWaterBody(ProcGeoService->User, Owner, ribbon.SceneId, ribbon.RendererWaterId);
        ribbon.RendererWaterId = 0u;
    }
    if (ProcGeoService && ProcGeoService->DestroyMeshProxy && ribbon.SceneId != 0u && ribbon.RenderProxyId != 0u) {
        ProcGeoService->DestroyMeshProxy(ProcGeoService->User, Owner, ribbon.SceneId, ribbon.RenderProxyId);
        ribbon.RenderProxyId = 0u;
    }
    if (PhysicsService && PhysicsService->DestroyPluginBody && ribbon.SceneId != 0u && ribbon.SensorBodyId != 0u) {
        PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, ribbon.SceneId, ribbon.SensorBodyId);
        ribbon.SensorBodyId = 0u;
    }
}

void RebuildWaterRibbonPresentation(WaterRibbonData& ribbon) {
    if (!ribbon.Valid() || ribbon.SceneId == 0u || ribbon.EntityId == 0u) return;
    const std::uint64_t splineEid = (ribbon.TargetSplineEntityUUID != 0u)
        ? ribbon.TargetSplineEntityUUID : ribbon.EntityId;
    const auto it = SceneSplines.find({ribbon.SceneId, splineEid});
    if (it == SceneSplines.end() || !it->second || !it->second->Valid()) return;

    Kite::SDK::Transform ribbonXf{{0,0,0},{1,0,0,0},{1,1,1}};
    Kite::SDK::Transform splineXf{{0,0,0},{1,0,0,0},{1,1,1}};
    if (Services && Services->GetTransform) {
        (void)Services->GetTransform(Services->User, Owner, {ribbon.SceneId, ribbon.EntityId}, &ribbonXf);
        (void)Services->GetTransform(Services->User, Owner, {ribbon.SceneId, splineEid}, &splineXf);
    }

    KiteSpline::BuiltWaterRibbonMesh built{};
    if (!KiteSpline::SplineWaterRibbonBuilder::Build(
            ribbon, *it->second, ribbonXf, splineXf, WorldQueryService, Owner,
            ComputeSplineSurfaceTagId(ribbon.SurfaceTag), built)) {
        return;
    }

    ribbon.CachedVertexCount = static_cast<std::uint32_t>(built.Vertices.size());
    ribbon.CachedIndexCount = static_cast<std::uint32_t>(built.Indices.size());
    ribbon.CachedSegments = std::move(built.WorldSegments);
    std::memcpy(ribbon.CachedBoundsMin.data(), built.LocalBoundsMin, sizeof(built.LocalBoundsMin));
    std::memcpy(ribbon.CachedBoundsMax.data(), built.LocalBoundsMax, sizeof(built.LocalBoundsMax));

    if (ProcGeoService) {
        if (ribbon.RenderProxyId == 0u && ProcGeoService->CreateMeshProxy) {
            Kite::SDK::ProceduralMeshProxyDescPOD desc{};
            desc.StructSize = sizeof(desc);
            desc.Version = Kite::SDK::Version;
            desc.AttachedEntity = {ribbon.SceneId, ribbon.EntityId};
            desc.RotationWxyz[0] = 1.0f;
            desc.Scale[0] = desc.Scale[1] = desc.Scale[2] = 1.0f;
            std::memcpy(desc.LocalBoundsMin, built.LocalBoundsMin, sizeof(desc.LocalBoundsMin));
            std::memcpy(desc.LocalBoundsMax, built.LocalBoundsMax, sizeof(desc.LocalBoundsMax));
            desc.UseEntityTransform = 1u;
            desc.Visible = 1u;
            desc.CastsShadows = 0u;
            desc.MaterialPath = ribbon.MaterialPath.empty() ? nullptr : ribbon.MaterialPath.c_str();
            ProcGeoService->CreateMeshProxy(
                ProcGeoService->User, Owner, ribbon.SceneId, &desc, &ribbon.RenderProxyId);
        }
        if (ribbon.RenderProxyId != 0u && ProcGeoService->UpdateMeshProxy) {
            Kite::SDK::ProceduralMeshLODDescPOD lod0{};
            lod0.StructSize = sizeof(lod0);
            lod0.Version = Kite::SDK::Version;
            lod0.Vertices = built.Vertices.data();
            lod0.VertexCount = static_cast<std::uint32_t>(built.Vertices.size());
            lod0.Indices = built.Indices.data();
            lod0.IndexCount = static_cast<std::uint32_t>(built.Indices.size());
            lod0.MaxDistance = 600.0f;
            ProcGeoService->UpdateMeshProxy(ProcGeoService->User, Owner, ribbon.SceneId, ribbon.RenderProxyId, &lod0);
            const float pos[3]{0,0,0}, rot[4]{1,0,0,0}, scl[3]{1,1,1};
            ProcGeoService->SetProxyTransformAndBounds(
                ProcGeoService->User, Owner, ribbon.SceneId, ribbon.RenderProxyId,
                pos, rot, scl, built.LocalBoundsMin, built.LocalBoundsMax, true);
            if (ProcGeoService->SetProxyMaterialAndOverrides) {
                ProcGeoService->SetProxyMaterialAndOverrides(
                    ProcGeoService->User, Owner, ribbon.SceneId, ribbon.RenderProxyId,
                    ribbon.MaterialPath.empty() ? nullptr : ribbon.MaterialPath.c_str(),
                    nullptr, 0u, nullptr, 0u);
            }
            ProcGeoService->SetProxyVisibility(
                ProcGeoService->User, Owner, ribbon.SceneId, ribbon.RenderProxyId, true, false);
        }
        if (ProcGeoService->StructSize >= offsetof(Kite::SDK::ProceduralGeometryService, SetWaterWakeStamps) +
                                              sizeof(ProcGeoService->SetWaterWakeStamps) &&
            ProcGeoService->UpsertWaterBody) {
            double sceneOriginD[3]{0.0, 0.0, 0.0};
            if (WorldQueryService && WorldQueryService->StructSize >= Kite::SDK::kWorldQueryServiceV4Size &&
                WorldQueryService->GetWorldOriginD) {
                (void)WorldQueryService->GetWorldOriginD(WorldQueryService->User, Owner, ribbon.SceneId, sceneOriginD);
            }
            Kite::SDK::WaterBodyDescPOD wb{};
            wb.StructSize = sizeof(wb);
            wb.Version = Kite::SDK::Version;
            wb.Kind = Kite::SDK::WaterBodyKindPOD::River;
            wb.Flags = Kite::SDK::WaterBodyFlagActive | Kite::SDK::WaterBodyFlagVisible |
                       Kite::SDK::WaterBodyFlagEnableReflections | Kite::SDK::WaterBodyFlagEnableCaustics |
                       Kite::SDK::WaterBodyFlagAffectsCameraUnderwater;
            wb.EntityHandle = ribbon.EntityId;
            wb.MeshProxyId = ribbon.RenderProxyId;
            wb.WorldOriginD[0] = sceneOriginD[0] + ribbonXf.Position[0];
            wb.WorldOriginD[1] = sceneOriginD[1] + ribbonXf.Position[1] + ribbon.SurfaceOffsetY;
            wb.WorldOriginD[2] = sceneOriginD[2] + ribbonXf.Position[2];
            std::memcpy(wb.BoundsMin, built.LocalBoundsMin, sizeof(wb.BoundsMin));
            std::memcpy(wb.BoundsMax, built.LocalBoundsMax, sizeof(wb.BoundsMax));
            wb.SwellAmplitude = 0.08f;
            wb.SwellWavelength = 4.0f;
            wb.SwellSteepness = 0.25f;
            wb.Choppiness = 0.25f;
            wb.WaveOctaves = 3u;
            wb.DepthMeters = ribbon.Depth;
            wb.ShorelineWidth = ribbon.ShorelineBlendWidth;
            wb.FlowSpeed = ribbon.FlowSpeed;
            wb.FluidDensity = ribbon.BuoyancyDensity;
            wb.AbsorptionRGB[0] = 0.35f; wb.AbsorptionRGB[1] = 0.14f; wb.AbsorptionRGB[2] = 0.08f;
            wb.ScatterRGB[0] = 0.04f; wb.ScatterRGB[1] = 0.16f; wb.ScatterRGB[2] = 0.14f;
            wb.Turbidity = 0.28f;
            wb.SubsurfaceStrength = 0.55f;
            wb.IndexOfRefraction = 1.333f;
            wb.RefractionDistortion = 0.3f;
            wb.NormalStrength = 1.0f;
            wb.Roughness = 0.05f;
            wb.FoamDepthFadeMeters = 1.0f;
            wb.FoamCrestThreshold = 0.6f;
            wb.CausticsIntensity = 0.9f;
            wb.ShorelineWetnessHeight = 0.35f;
            wb.MaterialPath = ribbon.MaterialPath.empty() ? nullptr : ribbon.MaterialPath.c_str();
            std::uint64_t outId = ribbon.RendererWaterId;
            if (ProcGeoService->UpsertWaterBody(
                    ProcGeoService->User, Owner, ribbon.SceneId, ribbon.RendererWaterId, &wb, &outId) ==
                Kite::SDK::ProceduralGeometryStatus::Ok) {
                ribbon.RendererWaterId = outId;
            }
        }
    }

    if (ribbon.Running && ribbon.EnableSensor && !built.SensorVerticesXYZ.empty() && !built.SensorIndices.empty()) {
        CreateOrReplaceStaticMeshCollider(
            ribbon.SceneId, ribbon.EntityId,
            built.SensorVerticesXYZ, built.SensorIndices, &built.SensorSurfaceTagIds,
            ribbon.SensorBodyId, /*isTrigger=*/true);
    } else if ((!ribbon.Running || !ribbon.EnableSensor) && PhysicsService && PhysicsService->DestroyPluginBody &&
               ribbon.SensorBodyId != 0u) {
        PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, ribbon.SceneId, ribbon.SensorBodyId);
        ribbon.SensorBodyId = 0u;
    }

    ribbon.GeometryDirty = false;
}

void RegisterJunctionAndWaterHooks(Kite::SDK::ComponentType& outJunction,
                                   Kite::SDK::ComponentType& outWater) {
    outJunction = {};
    outJunction.StructSize = sizeof(outJunction);
    outJunction.TypeId = "kite.spline/Junction";
    outJunction.Schema = 1;
    outJunction.Required = true;
    outJunction.ContainsEntityReferences = true;
    outJunction.Create = JunctionCreate;
    outJunction.Destroy = JunctionDestroy;
    outJunction.Serialize = JunctionSerialize;
    outJunction.Clone = JunctionClone;
    outJunction.Start = JunctionStart;
    outJunction.Stop = JunctionStop;
    outJunction.Update = JunctionUpdate;

    outWater = {};
    outWater.StructSize = sizeof(outWater);
    outWater.TypeId = "kite.spline/WaterRibbon";
    outWater.Schema = 1;
    outWater.Required = true;
    outWater.ContainsEntityReferences = true;
    outWater.Create = WaterRibbonCreate;
    outWater.Destroy = WaterRibbonDestroy;
    outWater.Serialize = WaterRibbonSerialize;
    outWater.Clone = WaterRibbonClone;
    outWater.Start = WaterRibbonStart;
    outWater.Stop = WaterRibbonStop;
    outWater.Update = WaterRibbonUpdate;
}

} // namespace KiteSpline::Runtime
