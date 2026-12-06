#include "SplineRuntimeInternal.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

using KiteSpline::Runtime::Data;
using KiteSpline::Runtime::JunctionData;
using KiteSpline::Runtime::WaterRibbonData;

KITE_PLUGIN_EXPORT float* kite_spline_width(void* value) noexcept {
    return value ? &static_cast<Data*>(value)->Width : nullptr;
}
KITE_PLUGIN_EXPORT float* kite_spline_step(void* value) noexcept {
    return value ? &static_cast<Data*>(value)->Step : nullptr;
}
KITE_PLUGIN_EXPORT void kite_spline_mark_dirty(void* value) noexcept {
    if (value) static_cast<Data*>(value)->GeometryDirty = true;
}
KITE_PLUGIN_EXPORT void kite_spline_rebuild_now(void* value) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        data->GeometryDirty = true;
        KiteSpline::Runtime::RebuildSplinePresentation(*data, data->Running);
    }
}
KITE_PLUGIN_EXPORT void kite_spline_notify_modified(void* value) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        KiteSpline::Runtime::NotifySplineModifiedImpl(*data);
    }
}
KITE_PLUGIN_EXPORT bool kite_spline_poll_transform_change(void* value) noexcept {
    return value ? KiteSpline::Runtime::PollSplineTransformChange(*static_cast<Data*>(value)) : false;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_point_count(void* value) noexcept {
    const auto* data = static_cast<const Data*>(value);
    return data ? static_cast<std::uint32_t>(data->ControlPoints.size()) : 0u;
}
KITE_PLUGIN_EXPORT bool kite_spline_get_point(void* value,
                                              std::uint32_t idx,
                                              float* outPos3,
                                              float* outTanIn3,
                                              float* outTanOut3,
                                              float* outWidth,
                                              float* outRollDeg) noexcept {
    const auto* data = static_cast<const Data*>(value);
    if (!data || idx >= data->ControlPoints.size()) return false;
    const auto& cp = data->ControlPoints[idx];
    if (outPos3) std::memcpy(outPos3, cp.Position.data(), sizeof(float) * 3u);
    if (outTanIn3) std::memcpy(outTanIn3, cp.TangentIn.data(), sizeof(float) * 3u);
    if (outTanOut3) std::memcpy(outTanOut3, cp.TangentOut.data(), sizeof(float) * 3u);
    if (outWidth) *outWidth = cp.Width;
    if (outRollDeg) *outRollDeg = cp.RollDeg;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_spline_set_point(void* value,
                                              std::uint32_t idx,
                                              const float* pos3,
                                              const float* tanIn3,
                                              const float* tanOut3,
                                              float width,
                                              float rollDeg) noexcept {
    auto* data = static_cast<Data*>(value);
    if (!data || idx >= data->ControlPoints.size()) return false;
    auto& cp = data->ControlPoints[idx];
    if (pos3) std::memcpy(cp.Position.data(), pos3, sizeof(float) * 3u);
    if (tanIn3) std::memcpy(cp.TangentIn.data(), tanIn3, sizeof(float) * 3u);
    if (tanOut3) std::memcpy(cp.TangentOut.data(), tanOut3, sizeof(float) * 3u);
    if (std::isfinite(width) && width > 0.0f && width <= 100000.0f) cp.Width = width;
    if (std::isfinite(rollDeg) && std::abs(rollDeg) <= 3600.0f) cp.RollDeg = rollDeg;
    data->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_spline_insert_point(void* value,
                                                 std::uint32_t idx,
                                                 const float* pos3) noexcept {
    auto* data = static_cast<Data*>(value);
    if (!data || !pos3 || data->ControlPoints.size() >= 4096u) return false;
    KiteSpline::SplineControlPoint cp{};
    std::memcpy(cp.Position.data(), pos3, sizeof(float) * 3u);
    cp.Width = data->Width;
    cp.TangentMode = KiteSpline::SplineKnotTangentMode::Auto;
    const std::size_t insertPos = std::min<std::size_t>(idx, data->ControlPoints.size());
    data->ControlPoints.insert(data->ControlPoints.begin() + static_cast<std::ptrdiff_t>(insertPos), cp);
    KiteSpline::AutoComputeKnotTangents(*data);
    data->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_spline_remove_point(void* value, std::uint32_t idx) noexcept {
    auto* data = static_cast<Data*>(value);
    if (!data || data->ControlPoints.size() <= 2u || idx >= data->ControlPoints.size()) return false;
    data->ControlPoints.erase(data->ControlPoints.begin() + static_cast<std::ptrdiff_t>(idx));
    KiteSpline::AutoComputeKnotTangents(*data);
    data->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_point_tangent_mode(const void* value, std::uint32_t idx) noexcept {
    const auto* data = static_cast<const Data*>(value);
    if (!data || idx >= data->ControlPoints.size()) return 0u;
    return static_cast<std::uint32_t>(data->ControlPoints[idx].TangentMode);
}
KITE_PLUGIN_EXPORT bool kite_spline_set_point_tangent_mode(void* value,
                                                           std::uint32_t idx,
                                                           std::uint32_t mode) noexcept {
    auto* data = static_cast<Data*>(value);
    if (!data || idx >= data->ControlPoints.size() ||
        mode > static_cast<std::uint32_t>(KiteSpline::SplineKnotTangentMode::Free)) {
        return false;
    }
    data->ControlPoints[idx].TangentMode = static_cast<KiteSpline::SplineKnotTangentMode>(mode);
    KiteSpline::EnforceKnotTangentConstraint(data->ControlPoints[idx], true);
    if (data->ControlPoints[idx].TangentMode == KiteSpline::SplineKnotTangentMode::Auto) {
        KiteSpline::AutoComputeKnotTangents(*data);
    }
    data->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_spline_split_at_distance(void* value,
                                                      float localDistance,
                                                      std::uint32_t* outIdx) noexcept {
    auto* data = static_cast<Data*>(value);
    if (!data || !std::isfinite(localDistance)) return false;
    return KiteSpline::InsertPointOnSegment(*data, localDistance, outIdx);
}
KITE_PLUGIN_EXPORT void kite_spline_reverse(void* value) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        KiteSpline::ReverseSpline(*data);
    }
}
KITE_PLUGIN_EXPORT bool kite_spline_resample(void* value, float spacingMeters) noexcept {
    auto* data = static_cast<Data*>(value);
    return data ? KiteSpline::ResampleUniform(*data, spacingMeters) : false;
}
KITE_PLUGIN_EXPORT bool kite_spline_simplify(void* value, float epsilonMeters) noexcept {
    auto* data = static_cast<Data*>(value);
    return data ? KiteSpline::SimplifyRDP(*data, epsilonMeters) : false;
}
KITE_PLUGIN_EXPORT bool kite_spline_smooth(void* value, std::uint32_t iterations, float factor) noexcept {
    auto* data = static_cast<Data*>(value);
    return data ? KiteSpline::SmoothPositions(*data, iterations, factor) : false;
}
KITE_PLUGIN_EXPORT void kite_spline_get_cache_stats(std::uint64_t* outWorldBuilds,
                                                    std::uint64_t* outWorldHits,
                                                    std::uint64_t* outMeshReads,
                                                    std::uint64_t* outMeshHits) noexcept {
    if (outWorldBuilds) *outWorldBuilds = KiteSpline::Runtime::CacheStats.WorldTableBuilds;
    if (outWorldHits) *outWorldHits = KiteSpline::Runtime::CacheStats.WorldTableHits;
    if (outMeshReads) *outMeshReads = KiteSpline::Runtime::CacheStats.SourceMeshDiskReads;
    if (outMeshHits) *outMeshHits = KiteSpline::Runtime::CacheStats.SourceMeshCacheHits;
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_mode(void* value) noexcept {
    const auto* data = static_cast<const Data*>(value);
    return data ? static_cast<std::uint32_t>(data->Mode) : 0u;
}
KITE_PLUGIN_EXPORT void kite_spline_set_mode(void* value, std::uint32_t mode) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        if (mode <= static_cast<std::uint32_t>(KiteSpline::SplineInterpolationMode::Hermite)) {
            data->Mode = static_cast<KiteSpline::SplineInterpolationMode>(mode);
            data->GeometryDirty = true;
        }
    }
}
KITE_PLUGIN_EXPORT bool kite_spline_get_closed(void* value) noexcept {
    const auto* data = static_cast<const Data*>(value);
    return data ? data->ClosedLoop : false;
}
KITE_PLUGIN_EXPORT void kite_spline_set_closed(void* value, bool closed) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        data->ClosedLoop = closed;
        data->GeometryDirty = true;
    }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_profile(void* value) noexcept {
    const auto* data = static_cast<const Data*>(value);
    return data ? static_cast<std::uint32_t>(data->ProfileKind) : 0u;
}
KITE_PLUGIN_EXPORT void kite_spline_set_profile(void* value, std::uint32_t profileKind) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        if (profileKind <= static_cast<std::uint32_t>(KiteSpline::SplineProfileKind::CustomPolyline)) {
            data->ProfileKind = static_cast<KiteSpline::SplineProfileKind>(profileKind);
            data->GeometryDirty = true;
        }
    }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_deformer_mesh(void* value, char* outBuf, std::uint32_t cap) noexcept {
    const auto* data = static_cast<const Data*>(value);
    if (!data) return 0u;
    if (outBuf && cap > 0u) {
        const std::uint32_t n = static_cast<std::uint32_t>(std::min<std::size_t>(data->DeformerMeshPath.size(), cap - 1u));
        if (n > 0u) std::memcpy(outBuf, data->DeformerMeshPath.data(), n);
        outBuf[n] = '\0';
    }
    return static_cast<std::uint32_t>(data->DeformerMeshPath.size());
}
KITE_PLUGIN_EXPORT void kite_spline_set_deformer_mesh(void* value, const char* path) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        data->DeformerMeshPath = path ? path : "";
        data->GeometryDirty = true;
    }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_serialize_snapshot(void* value, char* outBuf, std::uint32_t cap) noexcept {
    try {
        const auto* data = static_cast<const Data*>(value);
        if (!data) return 0u;
        const std::string text = data->Write();
        if (outBuf && cap > 0u) {
            const std::uint32_t n = static_cast<std::uint32_t>(std::min<std::size_t>(text.size(), cap - 1u));
            if (n > 0u) std::memcpy(outBuf, text.data(), n);
            outBuf[n] = '\0';
        }
        return static_cast<std::uint32_t>(text.size());
    } catch (...) {
        return 0u;
    }
}
KITE_PLUGIN_EXPORT bool kite_spline_apply_snapshot(void* value, const char* text, std::uint32_t len) noexcept {
    try {
        auto* data = static_cast<Data*>(value);
        if (!data || !text || len == 0u) return false;
        Data parsed;
        if (!parsed.Read(std::string(text, len))) return false;
        parsed.Running = data->Running;
        parsed.SceneId = data->SceneId;
        parsed.EntityId = data->EntityId;
        parsed.RenderProxyId = data->RenderProxyId;
        parsed.DeformerProxyId = data->DeformerProxyId;
        parsed.PhysicsBodyId = data->PhysicsBodyId;
        parsed.DeformerPhysicsBodyId = data->DeformerPhysicsBodyId;
        parsed.GeometryRevision = data->GeometryRevision;
        parsed.LastWorldTransformHash = data->LastWorldTransformHash;
        parsed.HasLastWorldTransformHash = data->HasLastWorldTransformHash;
        *data = std::move(parsed);
        KiteSpline::Runtime::NotifySplineModifiedImpl(*data);
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT bool kite_junction_set_topology(void* value, std::uint8_t topology) noexcept {
    auto* j = static_cast<JunctionData*>(value);
    if (!j || topology > 3u) return false;
    j->Topology = static_cast<KiteSpline::JunctionTopology>(topology);
    j->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_junction_add_arm(void* value,
                                              std::uint64_t splineEntityUUID,
                                              std::uint8_t attachEnd,
                                              float width,
                                              float fallbackAngleDeg,
                                              float rollDeg) noexcept {
    auto* j = static_cast<JunctionData*>(value);
    if (!j || j->Arms.size() >= 8u) return false;
    KiteSpline::JunctionArm arm{};
    arm.SplineEntityUUID = splineEntityUUID;
    arm.AttachEnd = attachEnd ? 1u : 0u;
    arm.Width = (std::isfinite(width) && width > 0.25f) ? width : j->DefaultWidth;
    arm.FallbackAngleDeg = std::isfinite(fallbackAngleDeg) ? fallbackAngleDeg : 0.0f;
    arm.RollDeg = std::isfinite(rollDeg) ? rollDeg : 0.0f;
    j->Arms.push_back(arm);
    j->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_junction_set_fillet(void* value, float filletRadius, float innerIslandRadius) noexcept {
    auto* j = static_cast<JunctionData*>(value);
    if (!j || !std::isfinite(filletRadius) || filletRadius < 0.1f) return false;
    j->FilletRadius = filletRadius;
    if (std::isfinite(innerIslandRadius) && innerIslandRadius >= 0.0f) {
        j->InnerIslandRadius = innerIslandRadius;
    }
    j->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT void kite_junction_rebuild_now(void* value) noexcept {
    if (auto* j = static_cast<JunctionData*>(value)) {
        KiteSpline::Runtime::NotifyJunctionModifiedImpl(*j);
    }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_junction_get_vertex_count(const void* value) noexcept {
    return value ? static_cast<const JunctionData*>(value)->CachedVertexCount : 0u;
}
KITE_PLUGIN_EXPORT std::uint32_t kite_junction_get_index_count(const void* value) noexcept {
    return value ? static_cast<const JunctionData*>(value)->CachedIndexCount : 0u;
}
KITE_PLUGIN_EXPORT std::uint8_t kite_junction_get_topology(const void* value) noexcept {
    return value ? static_cast<std::uint8_t>(static_cast<const JunctionData*>(value)->Topology) : 0u;
}
KITE_PLUGIN_EXPORT float* kite_junction_fillet_ptr(void* value) noexcept {
    return value ? &static_cast<JunctionData*>(value)->FilletRadius : nullptr;
}
KITE_PLUGIN_EXPORT float* kite_junction_island_ptr(void* value) noexcept {
    return value ? &static_cast<JunctionData*>(value)->InnerIslandRadius : nullptr;
}

KITE_PLUGIN_EXPORT void kite_water_rebuild_now(void* value) noexcept {
    if (auto* w = static_cast<WaterRibbonData*>(value)) {
        KiteSpline::Runtime::RebuildWaterRibbonPresentation(*w);
    }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_water_get_vertex_count(const void* value) noexcept {
    return value ? static_cast<const WaterRibbonData*>(value)->CachedVertexCount : 0u;
}
KITE_PLUGIN_EXPORT std::uint32_t kite_water_get_index_count(const void* value) noexcept {
    return value ? static_cast<const WaterRibbonData*>(value)->CachedIndexCount : 0u;
}
KITE_PLUGIN_EXPORT float* kite_water_width_ptr(void* value) noexcept { return value ? &static_cast<WaterRibbonData*>(value)->Width : nullptr; }
KITE_PLUGIN_EXPORT float* kite_water_depth_ptr(void* value) noexcept { return value ? &static_cast<WaterRibbonData*>(value)->Depth : nullptr; }
KITE_PLUGIN_EXPORT float* kite_water_flow_speed_ptr(void* value) noexcept { return value ? &static_cast<WaterRibbonData*>(value)->FlowSpeed : nullptr; }
KITE_PLUGIN_EXPORT float* kite_water_buoyancy_ptr(void* value) noexcept { return value ? &static_cast<WaterRibbonData*>(value)->BuoyancyDensity : nullptr; }
KITE_PLUGIN_EXPORT float* kite_water_drag_ptr(void* value) noexcept { return value ? &static_cast<WaterRibbonData*>(value)->DragCoefficient : nullptr; }

#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
#endif

KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    try {
        using namespace KiteSpline::Runtime;
        if (!host || host->struct_size != sizeof(*host) ||
            host->abi_version != Kite::PluginRuntime::kPluginAbiVersion || !host->get_service) {
            return false;
        }
        Services = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        if (!Services || Services != KiteRuntimeHost_GetV1()) return false;
        Owner = host->owner_id;

        ProcGeoService = static_cast<const Kite::SDK::ProceduralGeometryService*>(
            host->get_service(host->user_data, Kite::SDK::ProceduralGeometryServiceId, sizeof(Kite::SDK::ProceduralGeometryService)));
        PhysicsService = static_cast<const Kite::SDK::PhysicsService*>(
            host->get_service(host->user_data, Kite::SDK::PhysicsServiceId, sizeof(Kite::SDK::PhysicsService)));
        AssetIOService = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        BusService = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        WorldQueryService = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));
        NavService = static_cast<const Kite::SDK::NavigationService*>(
            host->get_service(host->user_data, Kite::SDK::NavigationServiceId, sizeof(Kite::SDK::NavigationService)));

        Kite::SDK::ComponentType splineType{};
        Kite::SDK::ComponentType followerType{};
        RegisterSplineComponentHooks(splineType, followerType);
        if (!Services->RegisterComponent(Services->User, Owner, &splineType)) return false;
        if (!Services->RegisterComponent(Services->User, Owner, &followerType)) return false;

        Kite::SDK::ComponentType junctionType{};
        Kite::SDK::ComponentType waterType{};
        RegisterJunctionAndWaterHooks(junctionType, waterType);
        if (!Services->RegisterComponent(Services->User, Owner, &junctionType)) return false;
        if (!Services->RegisterComponent(Services->User, Owner, &waterType)) return false;

        RegisterBusAndQueryProviders();
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    using namespace KiteSpline::Runtime;
    UnregisterBusAndQueryProviders();
    SceneWaterRibbons.clear();
    SceneJunctions.clear();
    SceneSplines.clear();
    ClearAllSplineCaches();
    NavService = nullptr;
    WorldQueryService = nullptr;
    AssetIOService = nullptr;
    ProcGeoService = nullptr;
    PhysicsService = nullptr;
    BusService = nullptr;
    Services = nullptr;
    Owner = 0u;
}
