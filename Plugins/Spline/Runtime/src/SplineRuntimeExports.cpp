#include "SplineRuntimeInternal.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

using KiteSpline::Runtime::Data;
using KiteSpline::Runtime::FollowerData;
using KiteSpline::Runtime::JunctionData;
using KiteSpline::Runtime::WaterRibbonData;
using KiteSpline::Runtime::ScatterData;

namespace {

std::uint32_t CopyStringOut(const std::string& src, char* outBuf, std::uint32_t cap) noexcept {
    if (outBuf && cap > 0u) {
        const std::uint32_t n = static_cast<std::uint32_t>(std::min<std::size_t>(src.size(), cap - 1u));
        if (n > 0u) std::memcpy(outBuf, src.data(), n);
        outBuf[n] = '\0';
    }
    return static_cast<std::uint32_t>(src.size());
}

} // namespace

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

// ---- Wave 1: Overlay Query, Tangent Handles & Extended 4-Component Exports ----
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_sample_curve_polyline(void* value,
                                                                   std::uint32_t maxSamples,
                                                                   float* outPosXYZ,
                                                                   float* outRightXYZ,
                                                                   float* outTanXYZ,
                                                                   float* outWidths) noexcept {
    const auto* data = static_cast<const Data*>(value);
    if (!data || maxSamples < 2u) return 0u;
    const auto* table = KiteSpline::Runtime::GetOrBuildLocalSplineTable(*data);
    if (!table || table->Entries().size() < 2u) return 0u;
    const std::uint32_t count = std::min<std::uint32_t>(
        maxSamples, std::max<std::uint32_t>(2u, static_cast<std::uint32_t>(table->Entries().size())));
    const float totalLen = table->TotalLength();
    for (std::uint32_t i = 0u; i < count; ++i) {
        const float d = (i + 1u == count) ? totalLen : (static_cast<float>(i) / static_cast<float>(count - 1u)) * totalLen;
        const KiteSpline::SplineFrameSample s = table->SampleAtDistance(d);
        if (outPosXYZ) std::memcpy(outPosXYZ + i * 3u, s.Position, sizeof(float) * 3u);
        if (outRightXYZ) std::memcpy(outRightXYZ + i * 3u, s.Right, sizeof(float) * 3u);
        if (outTanXYZ) std::memcpy(outTanXYZ + i * 3u, s.Tangent, sizeof(float) * 3u);
        if (outWidths) outWidths[i] = s.Width;
    }
    return count;
}

KITE_PLUGIN_EXPORT bool kite_spline_closest_local_distance(void* value,
                                                           const float* localPos3,
                                                           float* outDist,
                                                           float* outClosestLocal3) noexcept {
    const auto* data = static_cast<const Data*>(value);
    if (!data || !localPos3) return false;
    const auto* table = KiteSpline::Runtime::GetOrBuildLocalSplineTable(*data);
    if (!table || table->Entries().empty()) return false;
    const KiteSpline::SplineFrameSample s = table->ClosestPoint(localPos3);
    if (outDist) *outDist = s.Distance;
    if (outClosestLocal3) std::memcpy(outClosestLocal3, s.Position, sizeof(float) * 3u);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_spline_set_point_tangent_handle(void* value,
                                                             std::uint32_t idx,
                                                             bool isOut,
                                                             const float* vec3) noexcept {
    auto* data = static_cast<Data*>(value);
    if (!data || idx >= data->ControlPoints.size() || !vec3) return false;
    auto& cp = data->ControlPoints[idx];
    if (!std::isfinite(vec3[0]) || !std::isfinite(vec3[1]) || !std::isfinite(vec3[2])) return false;
    std::array<float, 3>& dst = isOut ? cp.TangentOut : cp.TangentIn;
    dst = {vec3[0], vec3[1], vec3[2]};
    if (cp.TangentMode == KiteSpline::SplineKnotTangentMode::Auto) {
        cp.TangentMode = KiteSpline::SplineKnotTangentMode::Mirrored;
    }
    KiteSpline::EnforceKnotTangentConstraint(cp, isOut);
    data->GeometryDirty = true;
    return true;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_material(const void* value, char* outBuf, std::uint32_t cap) noexcept {
    return value ? CopyStringOut(static_cast<const Data*>(value)->MaterialPath, outBuf, cap) : 0u;
}
KITE_PLUGIN_EXPORT void kite_spline_set_material(void* value, const char* path) noexcept {
    if (auto* d = static_cast<Data*>(value)) { d->MaterialPath = path ? path : ""; d->GeometryDirty = true; }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_material_slot_count(const void* value) noexcept {
    return value ? static_cast<std::uint32_t>(static_cast<const Data*>(value)->MaterialSlots.size()) : 0u;
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_material_slot(const void* value, std::uint32_t idx, char* outBuf, std::uint32_t cap) noexcept {
    const auto* d = static_cast<const Data*>(value);
    return (d && idx < d->MaterialSlots.size()) ? CopyStringOut(d->MaterialSlots[idx], outBuf, cap) : 0u;
}
KITE_PLUGIN_EXPORT bool kite_spline_set_material_slot(void* value, std::uint32_t idx, const char* path) noexcept {
    auto* d = static_cast<Data*>(value);
    if (!d || idx >= d->MaterialSlots.size()) return false;
    d->MaterialSlots[idx] = path ? path : "";
    d->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_spline_add_material_slot(void* value, const char* path) noexcept {
    auto* d = static_cast<Data*>(value);
    if (!d || d->MaterialSlots.size() >= 32u) return false;
    d->MaterialSlots.emplace_back(path ? path : "");
    d->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_spline_remove_material_slot(void* value, std::uint32_t idx) noexcept {
    auto* d = static_cast<Data*>(value);
    if (!d || idx >= d->MaterialSlots.size()) return false;
    d->MaterialSlots.erase(d->MaterialSlots.begin() + static_cast<std::ptrdiff_t>(idx));
    d->GeometryDirty = true;
    return true;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_custom_profile_count(const void* value) noexcept {
    return value ? static_cast<std::uint32_t>(static_cast<const Data*>(value)->CustomProfile.size()) : 0u;
}
KITE_PLUGIN_EXPORT bool kite_spline_get_custom_profile_vertex(const void* value, std::uint32_t idx,
                                                              float* outX, float* outY, float* outU, std::uint32_t* outSlot) noexcept {
    const auto* d = static_cast<const Data*>(value);
    if (!d || idx >= d->CustomProfile.size()) return false;
    const auto& pv = d->CustomProfile[idx];
    if (outX) *outX = pv.OffsetX;
    if (outY) *outY = pv.OffsetY;
    if (outU) *outU = pv.U;
    if (outSlot) *outSlot = pv.MaterialSlot;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_spline_set_custom_profile_vertex(void* value, std::uint32_t idx,
                                                              float x, float y, float u, std::uint32_t slot) noexcept {
    auto* d = static_cast<Data*>(value);
    if (!d || idx >= d->CustomProfile.size() || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(u)) return false;
    d->CustomProfile[idx] = {x, y, u, slot};
    d->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_spline_add_custom_profile_vertex(void* value, float x, float y, float u, std::uint32_t slot) noexcept {
    auto* d = static_cast<Data*>(value);
    if (!d || d->CustomProfile.size() >= 256u || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(u)) return false;
    d->CustomProfile.push_back({x, y, u, slot});
    d->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_spline_remove_custom_profile_vertex(void* value, std::uint32_t idx) noexcept {
    auto* d = static_cast<Data*>(value);
    if (!d || idx >= d->CustomProfile.size()) return false;
    d->CustomProfile.erase(d->CustomProfile.begin() + static_cast<std::ptrdiff_t>(idx));
    d->GeometryDirty = true;
    return true;
}

KITE_PLUGIN_EXPORT float* kite_spline_uv_tile_ptr(void* value) noexcept { return value ? &static_cast<Data*>(value)->UVTileLength : nullptr; }
KITE_PLUGIN_EXPORT float* kite_spline_curvature_tol_ptr(void* value) noexcept { return value ? &static_cast<Data*>(value)->CurvatureTolerance : nullptr; }
KITE_PLUGIN_EXPORT float* kite_spline_tension_ptr(void* value) noexcept { return value ? &static_cast<Data*>(value)->Tension : nullptr; }
KITE_PLUGIN_EXPORT float* kite_spline_chunk_length_ptr(void* value) noexcept { return value ? &static_cast<Data*>(value)->ChunkLength : nullptr; }
KITE_PLUGIN_EXPORT float* kite_spline_crease_angle_ptr(void* value) noexcept { return value ? &static_cast<Data*>(value)->CreaseAngleDeg : nullptr; }
KITE_PLUGIN_EXPORT float* kite_spline_deformer_spacing_ptr(void* value) noexcept { return value ? &static_cast<Data*>(value)->DeformerSpacing : nullptr; }

KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_bool_flags(const void* value) noexcept {
    const auto* d = static_cast<const Data*>(value);
    if (!d) return 0u;
    std::uint32_t f = 0u;
    if (d->EnableExtrusion) f |= 1u << 0;
    if (d->GenerateCollider) f |= 1u << 1;
    if (d->ExportNavRoad) f |= 1u << 2;
    if (d->StartCap) f |= 1u << 3;
    if (d->EndCap) f |= 1u << 4;
    if (d->DeformerScaleToWidth) f |= 1u << 5;
    return f;
}
KITE_PLUGIN_EXPORT void kite_spline_set_bool_flags(void* value, std::uint32_t flags) noexcept {
    auto* d = static_cast<Data*>(value);
    if (!d) return;
    d->EnableExtrusion = (flags & (1u << 0)) != 0u;
    d->GenerateCollider = (flags & (1u << 1)) != 0u;
    d->ExportNavRoad = (flags & (1u << 2)) != 0u;
    d->StartCap = (flags & (1u << 3)) != 0u;
    d->EndCap = (flags & (1u << 4)) != 0u;
    d->DeformerScaleToWidth = (flags & (1u << 5)) != 0u;
    d->GeometryDirty = true;
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_forward_axis(const void* value) noexcept {
    return value ? static_cast<std::uint32_t>(static_cast<const Data*>(value)->ForwardAxis) : 0u;
}
KITE_PLUGIN_EXPORT void kite_spline_set_forward_axis(void* value, std::uint32_t axis) noexcept {
    if (auto* d = static_cast<Data*>(value); d && axis <= 5u) {
        d->ForwardAxis = static_cast<KiteSpline::SplineForwardAxis>(axis);
        d->GeometryDirty = true;
    }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_deformer_axis(const void* value) noexcept {
    return value ? static_cast<std::uint32_t>(static_cast<const Data*>(value)->DeformerAxis) : 0u;
}
KITE_PLUGIN_EXPORT void kite_spline_set_deformer_axis(void* value, std::uint32_t axis) noexcept {
    if (auto* d = static_cast<Data*>(value); d && axis <= 4u) {
        d->DeformerAxis = static_cast<KiteSpline::SplineDeformAxis>(axis);
        d->GeometryDirty = true;
    }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_render_proxy_count(const void* value) noexcept {
    const auto* d = static_cast<const Data*>(value);
    return d ? static_cast<std::uint32_t>(d->ChunkRenderProxyIds.size()) : 0u;
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_deformer_proxy_count(const void* value) noexcept {
    const auto* d = static_cast<const Data*>(value);
    return d ? static_cast<std::uint32_t>(d->DeformerChunkProxyIds.size()) : 0u;
}

// SplineFollower exports
KITE_PLUGIN_EXPORT std::uint64_t kite_follower_get_target_uuid(const void* value) noexcept {
    return value ? static_cast<const FollowerData*>(value)->TargetSplineEntityUUID : 0u;
}
KITE_PLUGIN_EXPORT void kite_follower_set_target_uuid(void* value, std::uint64_t uuid) noexcept {
    if (auto* f = static_cast<FollowerData*>(value)) f->TargetSplineEntityUUID = uuid;
}
KITE_PLUGIN_EXPORT float* kite_follower_speed_ptr(void* value) noexcept { return value ? &static_cast<FollowerData*>(value)->Speed : nullptr; }
KITE_PLUGIN_EXPORT float* kite_follower_distance_ptr(void* value) noexcept { return value ? &static_cast<FollowerData*>(value)->Distance : nullptr; }
KITE_PLUGIN_EXPORT float* kite_follower_lateral_ptr(void* value) noexcept { return value ? &static_cast<FollowerData*>(value)->LateralOffset : nullptr; }
KITE_PLUGIN_EXPORT float* kite_follower_vertical_ptr(void* value) noexcept { return value ? &static_cast<FollowerData*>(value)->VerticalOffset : nullptr; }
KITE_PLUGIN_EXPORT std::uint32_t kite_follower_get_loop_mode(const void* value) noexcept {
    return value ? static_cast<const FollowerData*>(value)->LoopMode : 1u;
}
KITE_PLUGIN_EXPORT void kite_follower_set_loop_mode(void* value, std::uint32_t mode) noexcept {
    if (auto* f = static_cast<FollowerData*>(value); f && mode <= 2u) f->LoopMode = mode;
}
KITE_PLUGIN_EXPORT std::uint32_t kite_follower_get_flags(const void* value) noexcept {
    const auto* f = static_cast<const FollowerData*>(value);
    return f ? ((f->AlignToTangent ? 1u : 0u) |
                (f->ApplyBanking ? 2u : 0u) |
                (f->UseKinematicPhysics ? 4u : 0u) |
                (f->PreviewInEditMode ? 8u : 0u)) : 0u;
}
KITE_PLUGIN_EXPORT void kite_follower_set_flags(void* value, std::uint32_t flags) noexcept {
    if (auto* f = static_cast<FollowerData*>(value)) {
        f->AlignToTangent = (flags & 1u) != 0u;
        f->ApplyBanking = (flags & 2u) != 0u;
        f->UseKinematicPhysics = (flags & 4u) != 0u;
        f->PreviewInEditMode = (flags & 8u) != 0u;
    }
}
KITE_PLUGIN_EXPORT float* kite_follower_duration_ptr(void* value) noexcept { return value ? &static_cast<FollowerData*>(value)->Duration : nullptr; }
KITE_PLUGIN_EXPORT float* kite_follower_progress_ptr(void* value) noexcept { return value ? &static_cast<FollowerData*>(value)->NormalizedProgress : nullptr; }
KITE_PLUGIN_EXPORT std::uint32_t kite_follower_get_ease_mode(const void* value) noexcept {
    return value ? static_cast<const FollowerData*>(value)->EaseMode : 0u;
}
KITE_PLUGIN_EXPORT void kite_follower_set_ease_mode(void* value, std::uint32_t mode) noexcept {
    if (auto* f = static_cast<FollowerData*>(value); f && mode <= 3u) f->EaseMode = mode;
}
KITE_PLUGIN_EXPORT std::uint32_t kite_follower_get_forward_axis(const void* value) noexcept {
    return value ? static_cast<const FollowerData*>(value)->ForwardAxis : 0u;
}
KITE_PLUGIN_EXPORT void kite_follower_set_forward_axis(void* value, std::uint32_t axis) noexcept {
    if (auto* f = static_cast<FollowerData*>(value); f && axis <= 5u) f->ForwardAxis = axis;
}
KITE_PLUGIN_EXPORT bool kite_follower_apply_preview(void* value, std::uint64_t sceneId, std::uint64_t entityId) noexcept {
    using namespace KiteSpline::Runtime;
    auto* f = static_cast<FollowerData*>(value);
    if (!f || !Services || sceneId == 0u || entityId == 0u || f->TargetSplineEntityUUID == 0u) return false;
    const auto* table = GetOrBuildWorldSplineTable(sceneId, f->TargetSplineEntityUUID);
    if (!table) return false;
    Kite::SDK::Transform xf{};
    if (!Services->GetTransform(Services->User, Owner, {sceneId, entityId}, &xf)) return false;
    const float eased = FollowerData::EvaluateEase(
        f->NormalizedProgress, static_cast<KiteSpline::SplineEaseMode>(f->EaseMode));
    f->Distance = std::clamp(f->NormalizedProgress, 0.0f, 1.0f) * table->TotalLength();
    f->EvaluateAtNormalizedProgress(*table, (f->Duration > 1e-4f) ? eased : f->NormalizedProgress, xf);
    return Services->SetTransform(Services->User, Owner, {sceneId, entityId}, &xf);
}

// Extended Junction exports
KITE_PLUGIN_EXPORT float* kite_junction_default_width_ptr(void* value) noexcept { return value ? &static_cast<JunctionData*>(value)->DefaultWidth : nullptr; }
KITE_PLUGIN_EXPORT std::uint32_t kite_junction_get_material(const void* value, char* outBuf, std::uint32_t cap) noexcept {
    return value ? CopyStringOut(static_cast<const JunctionData*>(value)->MaterialPath, outBuf, cap) : 0u;
}
KITE_PLUGIN_EXPORT void kite_junction_set_material(void* value, const char* path) noexcept {
    if (auto* j = static_cast<JunctionData*>(value)) { j->MaterialPath = path ? path : ""; j->GeometryDirty = true; }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_junction_get_surface_tag(const void* value, char* outBuf, std::uint32_t cap) noexcept {
    return value ? CopyStringOut(static_cast<const JunctionData*>(value)->SurfaceTag, outBuf, cap) : 0u;
}
KITE_PLUGIN_EXPORT void kite_junction_set_surface_tag(void* value, const char* tag) noexcept {
    if (auto* j = static_cast<JunctionData*>(value)) { j->SurfaceTag = (tag && tag[0]) ? tag : "Asphalt"; j->GeometryDirty = true; }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_junction_get_flags(const void* value) noexcept {
    const auto* j = static_cast<const JunctionData*>(value);
    return j ? ((j->GenerateCollider ? 1u : 0u) | (j->ExportNavRoad ? 2u : 0u)) : 0u;
}
KITE_PLUGIN_EXPORT void kite_junction_set_flags(void* value, std::uint32_t flags) noexcept {
    if (auto* j = static_cast<JunctionData*>(value)) {
        j->GenerateCollider = (flags & 1u) != 0u;
        j->ExportNavRoad = (flags & 2u) != 0u;
        j->GeometryDirty = true;
    }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_junction_get_arm_count(const void* value) noexcept {
    return value ? static_cast<std::uint32_t>(static_cast<const JunctionData*>(value)->Arms.size()) : 0u;
}
KITE_PLUGIN_EXPORT bool kite_junction_get_arm(const void* value, std::uint32_t idx, std::uint64_t* outSplineUuid,
                                              std::uint8_t* outAttachEnd, float* outWidth, float* outFallbackDeg,
                                              float* outRollDeg, std::uint8_t* outCrosswalk) noexcept {
    const auto* j = static_cast<const JunctionData*>(value);
    if (!j || idx >= j->Arms.size()) return false;
    const auto& arm = j->Arms[idx];
    if (outSplineUuid) *outSplineUuid = arm.SplineEntityUUID;
    if (outAttachEnd) *outAttachEnd = arm.AttachEnd;
    if (outWidth) *outWidth = arm.Width;
    if (outFallbackDeg) *outFallbackDeg = arm.FallbackAngleDeg;
    if (outRollDeg) *outRollDeg = arm.RollDeg;
    if (outCrosswalk) *outCrosswalk = arm.Crosswalk ? 1u : 0u;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_junction_set_arm(void* value, std::uint32_t idx, std::uint64_t splineUuid,
                                              std::uint8_t attachEnd, float width, float fallbackDeg,
                                              float rollDeg, std::uint8_t crosswalk) noexcept {
    auto* j = static_cast<JunctionData*>(value);
    if (!j || idx >= j->Arms.size() || !std::isfinite(width) || !std::isfinite(fallbackDeg) || !std::isfinite(rollDeg)) {
        return false;
    }
    auto& arm = j->Arms[idx];
    arm.SplineEntityUUID = splineUuid;
    arm.AttachEnd = attachEnd ? 1u : 0u;
    arm.Width = std::max(0.25f, width);
    arm.FallbackAngleDeg = fallbackDeg;
    arm.RollDeg = rollDeg;
    arm.Crosswalk = (crosswalk != 0u);
    j->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_junction_remove_arm(void* value, std::uint32_t idx) noexcept {
    auto* j = static_cast<JunctionData*>(value);
    if (!j || idx >= j->Arms.size()) return false;
    j->Arms.erase(j->Arms.begin() + static_cast<std::ptrdiff_t>(idx));
    j->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_junction_snap_connected_arms(void* value) noexcept {
    auto* j = static_cast<JunctionData*>(value);
    return j ? KiteSpline::Runtime::SnapConnectedArmsToJunctionImpl(*j) : false;
}

// Extended WaterRibbon exports
KITE_PLUGIN_EXPORT std::uint64_t kite_water_get_target_uuid(const void* value) noexcept {
    return value ? static_cast<const WaterRibbonData*>(value)->TargetSplineEntityUUID : 0u;
}
KITE_PLUGIN_EXPORT void kite_water_set_target_uuid(void* value, std::uint64_t uuid) noexcept {
    if (auto* w = static_cast<WaterRibbonData*>(value)) { w->TargetSplineEntityUUID = uuid; w->GeometryDirty = true; }
}
KITE_PLUGIN_EXPORT float* kite_water_shoreline_ptr(void* value) noexcept { return value ? &static_cast<WaterRibbonData*>(value)->ShorelineBlendWidth : nullptr; }
KITE_PLUGIN_EXPORT float* kite_water_surface_offset_ptr(void* value) noexcept { return value ? &static_cast<WaterRibbonData*>(value)->SurfaceOffsetY : nullptr; }
KITE_PLUGIN_EXPORT std::uint32_t kite_water_get_material(const void* value, char* outBuf, std::uint32_t cap) noexcept {
    return value ? CopyStringOut(static_cast<const WaterRibbonData*>(value)->MaterialPath, outBuf, cap) : 0u;
}
KITE_PLUGIN_EXPORT void kite_water_set_material(void* value, const char* path) noexcept {
    if (auto* w = static_cast<WaterRibbonData*>(value)) { w->MaterialPath = path ? path : ""; w->GeometryDirty = true; }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_water_get_surface_tag(const void* value, char* outBuf, std::uint32_t cap) noexcept {
    return value ? CopyStringOut(static_cast<const WaterRibbonData*>(value)->SurfaceTag, outBuf, cap) : 0u;
}
KITE_PLUGIN_EXPORT void kite_water_set_surface_tag(void* value, const char* tag) noexcept {
    if (auto* w = static_cast<WaterRibbonData*>(value)) { w->SurfaceTag = (tag && tag[0]) ? tag : "Water"; w->GeometryDirty = true; }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_water_get_flags(const void* value) noexcept {
    const auto* w = static_cast<const WaterRibbonData*>(value);
    return w ? ((w->EnableSensor ? 1u : 0u) | (w->ExportNavWater ? 2u : 0u)) : 0u;
}
KITE_PLUGIN_EXPORT void kite_water_set_flags(void* value, std::uint32_t flags) noexcept {
    if (auto* w = static_cast<WaterRibbonData*>(value)) {
        w->EnableSensor = (flags & 1u) != 0u;
        w->ExportNavWater = (flags & 2u) != 0u;
        w->GeometryDirty = true;
    }
}

// SplineScatter exports
KITE_PLUGIN_EXPORT std::uint64_t kite_scatter_get_target_uuid(const void* value) noexcept {
    return value ? static_cast<const ScatterData*>(value)->TargetSplineEntityUUID : 0u;
}
KITE_PLUGIN_EXPORT void kite_scatter_set_target_uuid(void* value, std::uint64_t uuid) noexcept {
    if (auto* s = static_cast<ScatterData*>(value)) { s->TargetSplineEntityUUID = uuid; s->GeometryDirty = true; }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_scatter_get_mode(const void* value) noexcept {
    return value ? static_cast<const ScatterData*>(value)->DistributionMode : 0u;
}
KITE_PLUGIN_EXPORT void kite_scatter_set_mode(void* value, std::uint32_t mode) noexcept {
    if (auto* s = static_cast<ScatterData*>(value); s && mode <= 1u) { s->DistributionMode = mode; s->GeometryDirty = true; }
}
KITE_PLUGIN_EXPORT float* kite_scatter_spacing_ptr(void* value) noexcept { return value ? &static_cast<ScatterData*>(value)->Spacing : nullptr; }
KITE_PLUGIN_EXPORT float* kite_scatter_density_ptr(void* value) noexcept { return value ? &static_cast<ScatterData*>(value)->Density : nullptr; }
KITE_PLUGIN_EXPORT std::uint32_t* kite_scatter_seed_ptr(void* value) noexcept { return value ? &static_cast<ScatterData*>(value)->Seed : nullptr; }
KITE_PLUGIN_EXPORT float* kite_scatter_scale_min_ptr(void* value) noexcept { return value ? &static_cast<ScatterData*>(value)->ScaleMin : nullptr; }
KITE_PLUGIN_EXPORT float* kite_scatter_scale_max_ptr(void* value) noexcept { return value ? &static_cast<ScatterData*>(value)->ScaleMax : nullptr; }
KITE_PLUGIN_EXPORT float* kite_scatter_jitter_ptr(void* value) noexcept { return value ? &static_cast<ScatterData*>(value)->PositionJitter : nullptr; }
KITE_PLUGIN_EXPORT float* kite_scatter_yaw_random_ptr(void* value) noexcept { return value ? &static_cast<ScatterData*>(value)->YawRandomDeg : nullptr; }
KITE_PLUGIN_EXPORT float* kite_scatter_cull_dist_ptr(void* value) noexcept { return value ? &static_cast<ScatterData*>(value)->CullDistance : nullptr; }
KITE_PLUGIN_EXPORT std::uint32_t kite_scatter_get_flags(const void* value) noexcept {
    const auto* s = static_cast<const ScatterData*>(value);
    return s ? ((s->AlignToSpline ? 1u : 0u) | (s->SnapToTerrain ? 2u : 0u) | (s->Visible ? 4u : 0u)) : 0u;
}
KITE_PLUGIN_EXPORT void kite_scatter_set_flags(void* value, std::uint32_t flags) noexcept {
    if (auto* s = static_cast<ScatterData*>(value)) {
        s->AlignToSpline = (flags & 1u) != 0u;
        s->SnapToTerrain = (flags & 2u) != 0u;
        s->Visible = (flags & 4u) != 0u;
        s->GeometryDirty = true;
    }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_scatter_get_mesh(const void* value, char* outBuf, std::uint32_t cap) noexcept {
    return value ? CopyStringOut(static_cast<const ScatterData*>(value)->MeshPath, outBuf, cap) : 0u;
}
KITE_PLUGIN_EXPORT void kite_scatter_set_mesh(void* value, const char* path) noexcept {
    if (auto* s = static_cast<ScatterData*>(value)) { s->MeshPath = path ? path : ""; s->GeometryDirty = true; }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_scatter_get_material(const void* value, char* outBuf, std::uint32_t cap) noexcept {
    return value ? CopyStringOut(static_cast<const ScatterData*>(value)->MaterialPath, outBuf, cap) : 0u;
}
KITE_PLUGIN_EXPORT void kite_scatter_set_material(void* value, const char* path) noexcept {
    if (auto* s = static_cast<ScatterData*>(value)) { s->MaterialPath = path ? path : ""; s->GeometryDirty = true; }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_scatter_get_instance_count(const void* value) noexcept {
    return value ? static_cast<const ScatterData*>(value)->LastInstanceCount : 0u;
}
KITE_PLUGIN_EXPORT std::uint64_t kite_scatter_get_batch_id(const void* value) noexcept {
    return value ? static_cast<const ScatterData*>(value)->BatchId : 0u;
}
KITE_PLUGIN_EXPORT void kite_scatter_rebuild_now(void* value) noexcept {
    if (auto* s = static_cast<ScatterData*>(value)) KiteSpline::Runtime::RebuildSplineScatterPresentation(*s);
}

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

        Kite::SDK::ComponentType scatterType{};
        RegisterScatterHook(scatterType);
        if (!Services->RegisterComponent(Services->User, Owner, &scatterType)) return false;

        RegisterBusAndQueryProviders();
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    using namespace KiteSpline::Runtime;
    UnregisterBusAndQueryProviders();
    SceneScatters.clear();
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
