#include "SplineRuntimeInternal.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace KiteSpline::Runtime {
namespace {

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
        std::vector<std::uint64_t> boostedEntities;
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
                if (std::find(boostedEntities.begin(), boostedEntities.end(), target.Entity) != boostedEntities.end()) {
                    continue;
                }
                Kite::SDK::Transform bXf{};
                if (!Services->GetTransform(Services->User, Owner, target, &bXf)) continue;
                if (bXf.Position[1] > seg.WorldCenter[1] + 0.5f ||
                    bXf.Position[1] < seg.WorldCenter[1] - seg.Depth - 1.0f) {
                    continue;
                }
                boostedEntities.push_back(target.Entity);
                const float submerged = std::clamp(
                    (seg.WorldCenter[1] + 0.35f - bXf.Position[1]) / std::max(0.5f, seg.Depth),
                    0.15f, 1.0f);
                const float buoyForceY = std::max(15.0f, data.BuoyancyDensity * 0.025f * submerged);
                const float flowPush = data.FlowSpeed * data.DragCoefficient * submerged * 2.5f;
                const float force3[3]{
                    seg.TangentXZ[0] * flowPush, buoyForceY, seg.TangentXZ[1] * flowPush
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
            float dx = sample.Position[0] - jXf.Position[0];
            float dz = sample.Position[2] - jXf.Position[2];
            const float dist = std::hypot(dx, dz);
            if (dist > 0.25f) {
                dx /= dist;
                dz /= dist;
            } else {
                const float sign = (arm.AttachEnd == 0u) ? 1.0f : -1.0f;
                dx = sample.Tangent[0] * sign;
                dz = sample.Tangent[2] * sign;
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
            ra.EndPosOffsetY = sample.Position[1] - jXf.Position[1];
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

void DestroyWaterRibbonRuntimeHandles(WaterRibbonData& ribbon) {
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
            ProcGeoService->SetProxyVisibility(
                ProcGeoService->User, Owner, ribbon.SceneId, ribbon.RenderProxyId, true, false);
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
