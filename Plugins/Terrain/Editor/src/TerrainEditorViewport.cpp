#include "TerrainEditorInternal.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace KiteTerrainEditor::detail {

namespace {

bool RaycastTerrainFiltered(std::uint64_t sceneId,
                            std::uint64_t terrainEntityId,
                            void* comp,
                            const Kite::SDK::ViewportMouseStatePOD& mouse,
                            float outWorldHit[3],
                            float outWorldNormal[3]) noexcept {
    auto& st = EdState();
    if (st.ViewportTools && st.ViewportTools->RaycastViewport) {
        Kite::SDK::ViewportRayHitPOD hit{};
        if (st.ViewportTools->RaycastViewport(
                st.ViewportTools->User, st.Owner, sceneId,
                mouse.RayOrigin, mouse.RayDirection, 5000.0f, &hit) ==
                Kite::SDK::EditorViewportToolStatus::Ok &&
            hit.Hit != 0u && hit.EntityUUID == terrainEntityId) {
            std::memcpy(outWorldHit, hit.Position, sizeof(hit.Position));
            std::memcpy(outWorldNormal, hit.Normal, sizeof(hit.Normal));
            return true;
        }
    }

    Kite::SDK::Transform xf{};
    GetEntityTransform(sceneId, terrainEntityId, xf);
    float localOrig[3]{};
    float localDir[3]{};
    WorldToLocal(xf, mouse.RayOrigin, localOrig);
    WorldToLocalDir(xf, mouse.RayDirection, localDir);

    float localHit[3]{};
    float localNorm[3]{0.0f, 1.0f, 0.0f};
    if (!kite_terrain_raycast_local(comp, localOrig, localDir, 5000.0f, localHit, localNorm)) {
        return false;
    }
    LocalToWorld(xf, localHit, outWorldHit);
    RotateLocalToWorldDir(xf, localNorm, outWorldNormal);
    const float nLen = std::sqrt(outWorldNormal[0] * outWorldNormal[0] +
                                 outWorldNormal[1] * outWorldNormal[1] +
                                 outWorldNormal[2] * outWorldNormal[2]);
    if (nLen > 1e-5f) {
        outWorldNormal[0] /= nLen;
        outWorldNormal[1] /= nLen;
        outWorldNormal[2] /= nLen;
    } else {
        outWorldNormal[0] = 0.0f; outWorldNormal[1] = 1.0f; outWorldNormal[2] = 0.0f;
    }
    return true;
}

float StepRealDt(TerrainEditorState& st) noexcept {
    const auto now = std::chrono::steady_clock::now();
    float dt = 0.016f;
    if (st.HasLastStrokeTime) {
        dt = std::chrono::duration<float>(now - st.LastStrokeTime).count();
    }
    st.LastStrokeTime = now;
    st.HasLastStrokeTime = true;
    return std::clamp(dt, 0.004f, 0.1f);
}

void ResetTransientStrokeFlags(TerrainEditorState& st) noexcept {
    st.StrokeActive = false;
    st.ActiveDelta = {};
    st.HasLastStrokeLocalXZ = false;
    st.HasLastDeformWorldXZ = false;
    st.HasLastStrokeTime = false;
    st.Brush.HasRampStart = false;
    st.Brush.HasRampEnd = false;
}

bool PushViewportDeformStamp(TerrainEditorState& st, void* comp, const float worldPos[3], bool isTrack, bool invert) noexcept {
    if (!comp) return false;
    const double wx = static_cast<double>(worldPos[0]);
    const double wy = static_cast<double>(worldPos[1]);
    const double wz = static_cast<double>(worldPos[2]);
    const double prevX = (isTrack && st.HasLastDeformWorldXZ) ? st.LastDeformWorldPos[0] : wx;
    const double prevY = (isTrack && st.HasLastDeformWorldXZ) ? st.LastDeformWorldPos[1] : wy;
    const double prevZ = (isTrack && st.HasLastDeformWorldXZ) ? st.LastDeformWorldPos[2] : wz;
    st.LastDeformWorldPos = {wx, wy, wz};
    st.HasLastDeformWorldXZ = true;

    const float radius = isTrack ? std::clamp(st.Brush.Radius * 0.25f, 0.35f, 6.0f) : std::clamp(st.Brush.Radius * 0.5f, 0.8f, 24.0f);
    const float depthSign = invert ? 1.0f : -1.0f;
    const float depthDelta = depthSign * std::clamp(st.Brush.Strength * (isTrack ? 0.08f : 0.45f), 0.05f, 6.0f);
    const float rimHeight = isTrack ? 0.06f : (invert ? 0.0f : std::clamp(std::abs(depthDelta) * 0.22f, 0.05f, 1.5f));
    const std::uint32_t kind = isTrack ? 1u : 0u;
    const std::uint32_t flags = isTrack ? 0x2u : 0x3u;
    const bool pushed = kite_terrain_push_deform_stamp(
        comp, wx, wy, wz, prevX, prevY, prevZ, radius, depthDelta, rimHeight, 1.0f, kind, flags, true);
    if (pushed && !isTrack) {
        (void)kite_terrain_pump_physics_deform(comp, 4u, false);
    }
    return pushed;
}

} // namespace

bool ToolIsActive(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID) {
    if (EdState().SculptEnabled == 0u || sceneId == 0u || selectedEntityUUID == 0u) {
        return false;
    }
    return LookupTerrainComp(sceneId, selectedEntityUUID) != nullptr;
}

bool ToolWantsCapture(void*, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (EdState().SculptEnabled == 0u || !mouse) {
        return false;
    }
    return mouse->Hovered != 0u && mouse->AltHeld == 0u;
}

bool ToolOnViewportEvent(void*,
                         std::uint64_t sceneId,
                         std::uint64_t selectedEntityUUID,
                         const Kite::SDK::ViewportMouseStatePOD* mouse) {
    auto& st = EdState();
    if (!mouse || !st.ViewportTools || st.SculptEnabled == 0u) return false;
    void* comp = LookupTerrainComp(sceneId, selectedEntityUUID);
    if (!comp) return false;

    (void)kite_terrain_flush_pending_spline_refreshes(sceneId, false);

    if ((mouse->KeyFlags & Kite::SDK::kViewportKeyFlagBracketLeftPressed) != 0u) {
        st.Brush.Radius = std::clamp(st.Brush.Radius * 0.85f, 0.5f, 256.0f);
    }
    if ((mouse->KeyFlags & Kite::SDK::kViewportKeyFlagBracketRightPressed) != 0u) {
        st.Brush.Radius = std::clamp(st.Brush.Radius * 1.18f, 0.5f, 256.0f);
    }

    if (mouse->LeftReleased != 0u && st.StrokeActive) {
        if (KiteTerrainEditor::TerrainBrushEngine::EndStrokeCommit(comp, st.ActiveDelta)) {
            PushDeltaUndo(sceneId, selectedEntityUUID, "Terrain Sculpt Stroke", std::move(st.ActiveDelta));
        }
        ResetTransientStrokeFlags(st);
        return true;
    }

    if (mouse->AltHeld != 0u) return false;

    if (!RaycastTerrainFiltered(sceneId, selectedEntityUUID, comp, *mouse,
                                st.HoverWorldPos.data(), st.HoverWorldNormal.data())) {
        st.HasHoverHit = false;
        return false;
    }
    st.HasHoverHit = true;

    Kite::SDK::Transform xf{};
    GetEntityTransform(sceneId, selectedEntityUUID, xf);
    float localHit[3]{};
    WorldToLocal(xf, st.HoverWorldPos.data(), localHit);

    float spacing = 1.0f, elevation = 0.0f;
    (void)kite_terrain_get_dimensions(comp, nullptr, nullptr, nullptr, nullptr, nullptr, &spacing, &elevation);
    const float localRelY = localHit[1] - elevation;

    // Ctrl+Click eyedropper samples height directly into FlattenHeight
    if (mouse->LeftPressed != 0u && mouse->CtrlHeld != 0u) {
        st.Brush.FlattenHeight = localRelY;
        return true;
    }

    const bool invert = (mouse->ShiftHeld != 0u);
    if (mouse->LeftPressed != 0u) {
        st.ActiveSceneId = sceneId;
        st.ActiveEntityId = selectedEntityUUID;
        st.StrokeActive = true;
        st.ActiveDelta = {};
        st.ActiveDelta.SceneId = sceneId;
        st.ActiveDelta.EntityId = selectedEntityUUID;
        st.LastStrokeLocalXZ = {localHit[0], localHit[2]};
        st.HasLastStrokeLocalXZ = true;
        st.LastStrokeTime = std::chrono::steady_clock::now();
        st.HasLastStrokeTime = true;
        if (st.Brush.Mode == KiteTerrainEditor::TerrainBrushMode::Ramp) {
            st.Brush.HasRampStart = true;
            st.Brush.HasRampEnd = false;
            st.Brush.RampStartLocal = {localHit[0], localRelY, localHit[2]};
        }
        if (st.Brush.Mode == KiteTerrainEditor::TerrainBrushMode::DeformCrater ||
            st.Brush.Mode == KiteTerrainEditor::TerrainBrushMode::DeformTrack) {
            return PushViewportDeformStamp(
                st, comp, st.HoverWorldPos.data(),
                st.Brush.Mode == KiteTerrainEditor::TerrainBrushMode::DeformTrack, invert);
        }
        return KiteTerrainEditor::TerrainBrushEngine::ApplyDab(
            comp, st.Brush, st.HasAlphaStamp ? &st.AlphaStamp : nullptr,
            localHit[0], localHit[2], 0.016f, invert, st.ActiveDelta);
    }

    if (mouse->LeftDown != 0u && st.StrokeActive) {
        if (st.Brush.Mode == KiteTerrainEditor::TerrainBrushMode::DeformTrack) {
            const double dx = static_cast<double>(st.HoverWorldPos[0]) - st.LastDeformWorldPos[0];
            const double dz = static_cast<double>(st.HoverWorldPos[2]) - st.LastDeformWorldPos[2];
            if (!st.HasLastDeformWorldXZ || (dx * dx + dz * dz) >= 0.16) {
                return PushViewportDeformStamp(st, comp, st.HoverWorldPos.data(), true, invert);
            }
            return false;
        }
        if (st.Brush.Mode == KiteTerrainEditor::TerrainBrushMode::DeformCrater) {
            return false;
        }
        const float dt = StepRealDt(st);
        if (st.Brush.Mode == KiteTerrainEditor::TerrainBrushMode::Ramp && st.Brush.HasRampStart) {
            st.Brush.HasRampEnd = true;
            st.Brush.RampEndLocal = {localHit[0], localRelY, localHit[2]};
        }
        const float fromX = st.HasLastStrokeLocalXZ ? st.LastStrokeLocalXZ[0] : localHit[0];
        const float fromZ = st.HasLastStrokeLocalXZ ? st.LastStrokeLocalXZ[1] : localHit[2];
        st.LastStrokeLocalXZ = {localHit[0], localHit[2]};
        st.HasLastStrokeLocalXZ = true;
        return KiteTerrainEditor::TerrainBrushEngine::ApplyStrokeSegment(
            comp, st.Brush, st.HasAlphaStamp ? &st.AlphaStamp : nullptr,
            fromX, fromZ, localHit[0], localHit[2], dt, invert, st.ActiveDelta);
    }
    return false;
}

void ToolOnDrawOverlay(void*,
                       std::uint64_t sceneId,
                       std::uint64_t selectedEntityUUID,
                       const Kite::SDK::ViewportMouseStatePOD* mouse) {
    auto& st = EdState();
    if (!st.ViewportTools || st.SculptEnabled == 0u) return;
    void* comp = LookupTerrainComp(sceneId, selectedEntityUUID);
    if (!comp) return;

    if (st.ViewportTools->DrawBrushDecalRing && st.HasHoverHit) {
        const float color[4]{0.2f, 0.9f, 0.4f, 0.9f};
        const float innerR = std::max(0.1f, st.Brush.Radius * (1.0f - st.Brush.Falloff));
        st.ViewportTools->DrawBrushDecalRing(
            st.ViewportTools->User, st.Owner, sceneId,
            st.HoverWorldPos.data(), st.HoverWorldNormal.data(),
            innerR, st.Brush.Radius, color);
    }

    if (st.DebugOverlayMask != 0u && st.ViewportTools->DrawOverlayLines && mouse) {
        const std::uint32_t needed = kite_terrain_build_debug_overlay_lines(
            comp, mouse->RayOrigin, st.DebugOverlayMask, nullptr, 0u);
        if (needed > 0u) {
            st.ScratchOverlayLines.resize(needed);
            const std::uint32_t written = kite_terrain_build_debug_overlay_lines(
                comp, mouse->RayOrigin, st.DebugOverlayMask, st.ScratchOverlayLines.data(), needed);
            if (written > 0u) {
                st.ViewportTools->DrawOverlayLines(
                    st.ViewportTools->User, st.Owner, sceneId, st.ScratchOverlayLines.data(), written);
            }
        }
    }
}

} // namespace KiteTerrainEditor::detail

KITE_PLUGIN_EXPORT void kite_terrain_editor_set_brush_mode(std::int32_t mode) noexcept {
    auto& st = KiteTerrainEditor::detail::EdState();
    st.SculptEnabled = 1u;
    st.Brush.Mode = static_cast<KiteTerrainEditor::TerrainBrushMode>(std::clamp(mode, 0, 11));
}

KITE_PLUGIN_EXPORT void kite_terrain_editor_set_brush_params(float radius,
                                                             float strength,
                                                             float falloff,
                                                             float flattenHeight,
                                                             std::int32_t targetLayer,
                                                             float noiseFreq,
                                                             float stampRotDeg) noexcept {
    auto& st = KiteTerrainEditor::detail::EdState();
    st.Brush.Radius = std::max(0.25f, radius);
    st.Brush.Strength = strength;
    st.Brush.Falloff = std::clamp(falloff, 0.0f, 1.0f);
    st.Brush.FlattenHeight = flattenHeight;
    st.Brush.TargetLayerIndex = std::clamp(targetLayer, 0, 7);
    st.Brush.NoiseFrequency = std::max(0.001f, noiseFreq);
    st.Brush.StampRotationDeg = stampRotDeg;
}

KITE_PLUGIN_EXPORT void kite_terrain_editor_set_brush_params_ex(float terraceStepHeight,
                                                                float terraceSharpness,
                                                                float erosionTalusDeg,
                                                                float strokeSpacingFraction) noexcept {
    auto& st = KiteTerrainEditor::detail::EdState();
    st.Brush.TerraceStepHeight = std::max(0.25f, terraceStepHeight);
    st.Brush.TerraceSharpness = std::clamp(terraceSharpness, 0.05f, 0.99f);
    st.Brush.ErosionTalusAngleDeg = std::clamp(erosionTalusDeg, 5.0f, 80.0f);
    st.Brush.StrokeSpacingFraction = std::clamp(strokeSpacingFraction, 0.05f, 1.0f);
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_apply_dab_local(std::uint64_t sceneId,
                                                            std::uint64_t entityId,
                                                            float localX,
                                                            float localZ,
                                                            float dt,
                                                            bool invert) noexcept {
    auto& st = KiteTerrainEditor::detail::EdState();
    void* comp = KiteTerrainEditor::detail::LookupTerrainComp(sceneId, entityId);
    if (!comp) return false;
    if (!st.StrokeActive || st.ActiveSceneId != sceneId || st.ActiveEntityId != entityId) {
        st.ActiveSceneId = sceneId;
        st.ActiveEntityId = entityId;
        st.StrokeActive = true;
        st.ActiveDelta = {};
        st.ActiveDelta.SceneId = sceneId;
        st.ActiveDelta.EntityId = entityId;
        if (st.Brush.Mode == KiteTerrainEditor::TerrainBrushMode::Ramp && !st.Brush.HasRampStart) {
            float elev = 0.0f, spacing = 1.0f;
            std::uint32_t w = 0u, d = 0u;
            (void)kite_terrain_get_dimensions(comp, &w, &d, nullptr, nullptr, nullptr, &spacing, &elev);
            float h = 0.0f;
            if (spacing > 1e-4f && w > 0u && d > 0u) {
                const std::uint32_t vx = std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(0.0f, localX / spacing)), w - 1u);
                const std::uint32_t vz = std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(0.0f, localZ / spacing)), d - 1u);
                (void)kite_terrain_get_height(comp, vx, vz, &h);
            }
            st.Brush.HasRampStart = true;
            st.Brush.HasRampEnd = false;
            st.Brush.RampStartLocal = {localX, h, localZ};
        }
    }
    return KiteTerrainEditor::TerrainBrushEngine::ApplyDab(
        comp, st.Brush, st.HasAlphaStamp ? &st.AlphaStamp : nullptr,
        localX, localZ, dt, invert, st.ActiveDelta);
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_apply_stroke_segment_local(std::uint64_t sceneId,
                                                                       std::uint64_t entityId,
                                                                       float fromX,
                                                                       float fromZ,
                                                                       float toX,
                                                                       float toZ,
                                                                       float dt,
                                                                       bool invert) noexcept {
    auto& st = KiteTerrainEditor::detail::EdState();
    void* comp = KiteTerrainEditor::detail::LookupTerrainComp(sceneId, entityId);
    if (!comp) return false;
    if (!st.StrokeActive || st.ActiveSceneId != sceneId || st.ActiveEntityId != entityId) {
        st.ActiveSceneId = sceneId;
        st.ActiveEntityId = entityId;
        st.StrokeActive = true;
        st.ActiveDelta = {};
        st.ActiveDelta.SceneId = sceneId;
        st.ActiveDelta.EntityId = entityId;
    }
    return KiteTerrainEditor::TerrainBrushEngine::ApplyStrokeSegment(
        comp, st.Brush, st.HasAlphaStamp ? &st.AlphaStamp : nullptr,
        fromX, fromZ, toX, toZ, dt, invert, st.ActiveDelta);
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_end_stroke(std::uint64_t sceneId,
                                                                 std::uint64_t entityId) noexcept {
    auto& st = KiteTerrainEditor::detail::EdState();
    void* comp = KiteTerrainEditor::detail::LookupTerrainComp(sceneId, entityId);
    if (!comp || !st.StrokeActive || st.ActiveDelta.IsEmpty()) {
        KiteTerrainEditor::detail::ResetTransientStrokeFlags(st);
        return 0u;
    }
    if (!KiteTerrainEditor::TerrainBrushEngine::EndStrokeCommit(comp, st.ActiveDelta)) {
        KiteTerrainEditor::detail::ResetTransientStrokeFlags(st);
        return 0u;
    }
    const std::uint32_t bytes = st.ActiveDelta.EstimatedBytes();
    KiteTerrainEditor::detail::PushDeltaUndo(sceneId, entityId, "Terrain Sculpt Stroke", std::move(st.ActiveDelta));
    KiteTerrainEditor::detail::ResetTransientStrokeFlags(st);
    return bytes;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_sample_eyedropper(std::uint64_t sceneId,
                                                              std::uint64_t entityId,
                                                              float localX,
                                                              float localZ,
                                                              float* outHeight) noexcept {
    void* comp = KiteTerrainEditor::detail::LookupTerrainComp(sceneId, entityId);
    if (!comp) return false;
    std::uint32_t w = 0u, d = 0u;
    float spacing = 1.0f, elev = 0.0f;
    if (!kite_terrain_get_dimensions(comp, &w, &d, nullptr, nullptr, nullptr, &spacing, &elev) ||
        w < 2u || d < 2u || spacing <= 1e-5f) {
        return false;
    }
    const std::uint32_t vx = std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(0.0f, std::round(localX / spacing))), w - 1u);
    const std::uint32_t vz = std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(0.0f, std::round(localZ / spacing))), d - 1u);
    float h = 0.0f;
    if (!kite_terrain_get_height(comp, vx, vz, &h)) return false;
    KiteTerrainEditor::detail::EdState().Brush.FlattenHeight = h;
    if (outHeight) *outHeight = h;
    return true;
}

KITE_PLUGIN_EXPORT void kite_terrain_editor_set_debug_overlay_mask(std::uint32_t mask) noexcept {
    KiteTerrainEditor::detail::EdState().DebugOverlayMask = mask;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_set_elevation(std::uint64_t sceneId,
                                                            std::uint64_t entityId,
                                                            float elevation) noexcept {
    void* comp = KiteTerrainEditor::detail::LookupTerrainComp(sceneId, entityId);
    if (!comp) return false;
    const float* cur = kite_terrain_elevation(comp);
    const float oldVal = cur ? *cur : 0.0f;
    if (!kite_terrain_set_elevation(comp, elevation)) return false;
    if (std::abs(elevation - oldVal) > 1e-5f) {
        KiteTerrainEditor::detail::PushFloatPropertyUndo(sceneId, entityId, false, oldVal, elevation);
    }
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_set_spacing(std::uint64_t sceneId,
                                                          std::uint64_t entityId,
                                                          float spacing) noexcept {
    void* comp = KiteTerrainEditor::detail::LookupTerrainComp(sceneId, entityId);
    if (!comp) return false;
    const float* cur = kite_terrain_spacing(comp);
    const float oldVal = cur ? *cur : 1.0f;
    if (!kite_terrain_set_spacing(comp, spacing)) return false;
    if (std::abs(spacing - oldVal) > 1e-5f) {
        KiteTerrainEditor::detail::PushFloatPropertyUndo(sceneId, entityId, true, oldVal, spacing);
    }
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_load_alpha_stamp(const char* virtualPath) noexcept {
    auto& st = KiteTerrainEditor::detail::EdState();
    st.HasAlphaStamp = KiteTerrainEditor::TerrainBrushEngine::LoadAlphaStamp(
        st.AssetIO, st.Owner, virtualPath, st.AlphaStamp);
    return st.HasAlphaStamp;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_run_autosplat(std::uint64_t sceneId,
                                                                    std::uint64_t entityId) noexcept {
    void* comp = KiteTerrainEditor::detail::LookupTerrainComp(sceneId, entityId);
    if (!comp) return 0u;
    KiteTerrainEditor::TerrainStrokeDelta delta{};
    delta.SceneId = sceneId;
    delta.EntityId = entityId;
    if (!KiteTerrainEditor::TerrainAutoSplat::GenerateFromHeightAndSlope(comp, delta)) {
        return 0u;
    }
    const std::uint32_t bytes = delta.EstimatedBytes();
    KiteTerrainEditor::detail::PushDeltaUndo(sceneId, entityId, "Terrain Auto-Splat", std::move(delta));
    return bytes;
}
