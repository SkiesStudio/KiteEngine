#include "SplineEditorInternal.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace KiteSpline::Editor {
namespace {

float DistanceRayToPoint(const float origin[3], const float dir[3], const float pt[3], float& outT) {
    const float ox = pt[0] - origin[0], oy = pt[1] - origin[1], oz = pt[2] - origin[2];
    outT = ox * dir[0] + oy * dir[1] + oz * dir[2];
    if (outT < 0.0f) return 1e20f;
    const float cx = origin[0] + dir[0] * outT - pt[0];
    const float cy = origin[1] + dir[1] * outT - pt[1];
    const float cz = origin[2] + dir[2] * outT - pt[2];
    return std::sqrt(cx * cx + cy * cy + cz * cz);
}

bool RaycastOrGroundPlane(std::uint64_t sceneId,
                          const Kite::SDK::ViewportMouseStatePOD& mouse,
                          float fallbackPlaneY,
                          float outWorld3[3]) {
    if (ViewportToolsSvc && ViewportToolsSvc->RaycastViewport) {
        Kite::SDK::ViewportRayHitPOD hit{};
        if (ViewportToolsSvc->RaycastViewport(
                ViewportToolsSvc->User, EditorOwner, sceneId,
                mouse.RayOrigin, mouse.RayDirection, 5000.0f, &hit) ==
                Kite::SDK::EditorViewportToolStatus::Ok &&
            hit.Hit) {
            outWorld3[0] = hit.Position[0];
            outWorld3[1] = hit.Position[1];
            outWorld3[2] = hit.Position[2];
            return true;
        }
    }
    const float dy = mouse.RayDirection[1];
    if (std::abs(dy) <= 1e-5f) return false;
    const float t = (fallbackPlaneY - mouse.RayOrigin[1]) / dy;
    if (!std::isfinite(t) || t <= 0.0f || t >= 5000.0f) return false;
    outWorld3[0] = mouse.RayOrigin[0] + mouse.RayDirection[0] * t;
    outWorld3[1] = fallbackPlaneY;
    outWorld3[2] = mouse.RayOrigin[2] + mouse.RayDirection[2] * t;
    return true;
}

float ComputeDefaultPlaneY(void* comp, const Kite::SDK::Transform& entityXf) {
    const std::uint32_t count = kite_spline_get_point_count(comp);
    if (count > 0u) {
        float localPt[3]{};
        const std::uint32_t refIdx = std::min(ToolState.SelectedPoint, count - 1u);
        if (kite_spline_get_point(comp, refIdx, localPt, nullptr, nullptr, nullptr, nullptr)) {
            float worldPt[3]{};
            LocalToWorld(entityXf, localPt, worldPt);
            return worldPt[1];
        }
    }
    return entityXf.Position[1];
}

bool PickControlPointHandle(void* comp,
                            const Kite::SDK::Transform& entityXf,
                            const Kite::SDK::ViewportMouseStatePOD& mouse,
                            std::uint32_t& outIdx,
                            float& outWorldY) {
    outIdx = UINT32_MAX;
    float bestErr = 1e20f;
    const std::uint32_t count = kite_spline_get_point_count(comp);
    for (std::uint32_t i = 0u; i < count; ++i) {
        float localPt[3]{};
        if (!kite_spline_get_point(comp, i, localPt, nullptr, nullptr, nullptr, nullptr)) continue;
        float worldPt[3]{};
        LocalToWorld(entityXf, localPt, worldPt);
        float tRay = 0.0f;
        const float dist = DistanceRayToPoint(mouse.RayOrigin, mouse.RayDirection, worldPt, tRay);
        const float pickR = std::clamp(tRay * 0.045f, 0.35f, 2.5f);
        if (dist <= pickR && dist < bestErr) {
            bestErr = dist;
            outIdx = i;
            outWorldY = worldPt[1];
        }
    }
    return outIdx != UINT32_MAX;
}

bool IsPointSelected(std::uint32_t idx) {
    if (idx == ToolState.SelectedPoint) return true;
    return std::find(ToolState.SelectedPoints.begin(), ToolState.SelectedPoints.end(), idx) !=
           ToolState.SelectedPoints.end();
}

void SelectSinglePoint(std::uint32_t idx) {
    ToolState.SelectedPoint = idx;
    ToolState.SelectedPoints.assign(1u, idx);
}

void AppendDebugLine(std::vector<Kite::SDK::DebugLineDesc>& lines,
                     const float from[3],
                     const float to[3],
                     const float rgba[4],
                     bool depthTest) {
    Kite::SDK::DebugLineDesc l{};
    l.From[0] = from[0]; l.From[1] = from[1]; l.From[2] = from[2];
    l.To[0] = to[0]; l.To[1] = to[1]; l.To[2] = to[2];
    l.Color[0] = rgba[0]; l.Color[1] = rgba[1]; l.Color[2] = rgba[2]; l.Color[3] = rgba[3];
    l.DepthTest = depthTest ? 1u : 0u;
    lines.push_back(l);
}

std::uint64_t g_LastCaptureScene = 0u;
std::uint64_t g_LastCaptureSelected = 0u;

} // namespace

bool ToolIsActive(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID) {
    g_LastCaptureScene = sceneId;
    g_LastCaptureSelected = selectedEntityUUID;
    return FindSelectedSplineComponent(sceneId, selectedEntityUUID) != nullptr;
}

bool ToolWantsCapture(void*, std::uint64_t sceneId, const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (!mouse) return false;
    if (ToolState.ActiveDrag != DragHandleKind::None || ToolState.GizmoActiveLastFrame) return true;
    if ((mouse->KeyFlags & Kite::SDK::kViewportKeyFlagDeletePressed) != 0u) return true;
    if ((mouse->ShiftHeld != 0u || mouse->CtrlHeld != 0u) && mouse->LeftPressed != 0u) return true;
    if (mouse->AltHeld != 0u && mouse->LeftPressed != 0u && g_LastCaptureScene == sceneId && g_LastCaptureSelected != 0u) {
        if (void* comp = FindSelectedSplineComponent(sceneId, g_LastCaptureSelected)) {
            Kite::SDK::Transform xf{};
            GetEntityWorldTransform(sceneId, g_LastCaptureSelected, xf);
            std::uint32_t hitIdx = 0u;
            float hitY = 0.0f;
            return PickControlPointHandle(comp, xf, *mouse, hitIdx, hitY);
        }
    }
    return false;
}

bool ToolOnViewportEvent(void*,
                         std::uint64_t sceneId,
                         std::uint64_t selectedEntityUUID,
                         const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (!mouse) return false;
    void* comp = FindSelectedSplineComponent(sceneId, selectedEntityUUID);
    if (!comp) {
        ToolState.ActiveDrag = DragHandleKind::None;
        ToolState.DragStartSnapshot.clear();
        return false;
    }

    Kite::SDK::Transform entityXf{};
    GetEntityWorldTransform(sceneId, selectedEntityUUID, entityXf);
    const std::uint32_t count = kite_spline_get_point_count(comp);
    const std::uint32_t mode = kite_spline_get_mode(comp);

    if ((mouse->KeyFlags & Kite::SDK::kViewportKeyFlagEscapePressed) != 0u) {
        ToolState.ActiveDrag = DragHandleKind::None;
        ToolState.DragStartSnapshot.clear();
        ToolState.SelectedPoints.clear();
        if (count > 0u) {
            ToolState.SelectedPoint = std::min(ToolState.SelectedPoint, count - 1u);
            ToolState.SelectedPoints.push_back(ToolState.SelectedPoint);
        }
        return false;
    }

    if ((mouse->KeyFlags & Kite::SDK::kViewportKeyFlagDeletePressed) != 0u && count > 2u) {
        std::vector<std::uint32_t> targets = ToolState.SelectedPoints;
        if (ToolState.SelectedPoint < count &&
            std::find(targets.begin(), targets.end(), ToolState.SelectedPoint) == targets.end()) {
            targets.push_back(ToolState.SelectedPoint);
        }
        std::sort(targets.rbegin(), targets.rend());
        targets.erase(std::unique(targets.begin(), targets.end()), targets.end());

        std::string before = CaptureSnapshot(comp);
        std::uint32_t curCount = count;
        bool removedAny = false;
        for (std::uint32_t idx : targets) {
            if (curCount <= 2u) break;
            if (idx < curCount && kite_spline_remove_point(comp, idx)) {
                --curCount;
                removedAny = true;
            }
        }
        if (removedAny) {
            SelectSinglePoint(std::min(ToolState.SelectedPoint, curCount - 1u));
            kite_spline_notify_modified(comp);
            std::string after = CaptureSnapshot(comp);
            PushUndoSnapshot(sceneId, selectedEntityUUID, "Delete Spline Point", std::move(before), after);
            ToolState.UndoAnchor = {sceneId, selectedEntityUUID, comp, std::move(after)};
            return true;
        }
    }

    if (mouse->LeftPressed != 0u) {
        const float defaultPlaneY = ComputeDefaultPlaneY(comp, entityXf);

        if (mouse->ShiftHeld != 0u) {
            float worldHit[3]{};
            if (RaycastOrGroundPlane(sceneId, *mouse, defaultPlaneY, worldHit)) {
                if (ToolState.SnapMode == SurfaceSnapMode::Terrain) {
                    SnapPointToTerrainWorld(sceneId, worldHit);
                }
                float localPt[3]{};
                WorldToLocal(entityXf, worldHit, localPt);
                std::string before = CaptureSnapshot(comp);
                if (kite_spline_insert_point(comp, count, localPt)) {
                    SelectSinglePoint(count);
                    kite_spline_notify_modified(comp);
                    std::string after = CaptureSnapshot(comp);
                    PushUndoSnapshot(sceneId, selectedEntityUUID, "Spline Add Point", std::move(before), after);
                    ToolState.UndoAnchor = {sceneId, selectedEntityUUID, comp, std::move(after)};
                    return true;
                }
            }
            return false;
        }

        if (mouse->CtrlHeld != 0u) {
            // 1. Check control point toggle-select first if Ctrl+Click lands right on a knot
            std::uint32_t hitIdx = UINT32_MAX;
            float hitY = 0.0f;
            if (PickControlPointHandle(comp, entityXf, *mouse, hitIdx, hitY)) {
                ToolState.SelectedPoint = hitIdx;
                const auto it = std::find(ToolState.SelectedPoints.begin(), ToolState.SelectedPoints.end(), hitIdx);
                if (it != ToolState.SelectedPoints.end() && ToolState.SelectedPoints.size() > 1u) {
                    ToolState.SelectedPoints.erase(it);
                } else if (it == ToolState.SelectedPoints.end()) {
                    ToolState.SelectedPoints.push_back(hitIdx);
                }
                return true;
            }
            // 2. Mid-segment split along closest curve distance
            float worldHit[3]{};
            if (RaycastOrGroundPlane(sceneId, *mouse, defaultPlaneY, worldHit)) {
                float localHit[3]{}, closestLocal[3]{};
                float splitDist = 0.0f;
                WorldToLocal(entityXf, worldHit, localHit);
                if (kite_spline_closest_local_distance(comp, localHit, &splitDist, closestLocal)) {
                    std::string before = CaptureSnapshot(comp);
                    std::uint32_t insertedIdx = 0u;
                    if (kite_spline_split_at_distance(comp, splitDist, &insertedIdx)) {
                        SelectSinglePoint(insertedIdx);
                        kite_spline_notify_modified(comp);
                        std::string after = CaptureSnapshot(comp);
                        PushUndoSnapshot(sceneId, selectedEntityUUID, "Spline Split Segment", std::move(before), after);
                        ToolState.UndoAnchor = {sceneId, selectedEntityUUID, comp, std::move(after)};
                        return true;
                    }
                }
            }
            return false;
        }

        // Check TangentIn / TangentOut handle pick first for selected knot in Bezier/Hermite modes
        if ((mode == 2u || mode == 3u) && ToolState.SelectedPoint < count) {
            float localPt[3]{}, tin[3]{}, tout[3]{};
            if (kite_spline_get_point(comp, ToolState.SelectedPoint, localPt, tin, tout, nullptr, nullptr)) {
                const float lIn[3]{localPt[0] + tin[0], localPt[1] + tin[1], localPt[2] + tin[2]};
                const float lOut[3]{localPt[0] + tout[0], localPt[1] + tout[1], localPt[2] + tout[2]};
                float wIn[3]{}, wOut[3]{};
                LocalToWorld(entityXf, lIn, wIn);
                LocalToWorld(entityXf, lOut, wOut);
                float tIn = 0.0f, tOut = 0.0f;
                const float dIn = DistanceRayToPoint(mouse->RayOrigin, mouse->RayDirection, wIn, tIn);
                const float dOut = DistanceRayToPoint(mouse->RayOrigin, mouse->RayDirection, wOut, tOut);
                const float rIn = std::clamp(tIn * 0.04f, 0.25f, 2.0f);
                const float rOut = std::clamp(tOut * 0.04f, 0.25f, 2.0f);
                const bool hitIn = (dIn <= rIn);
                const bool hitOut = (dOut <= rOut);
                if (hitIn || hitOut) {
                    const bool chooseOut = hitOut && (!hitIn || dOut <= dIn);
                    ToolState.ActiveDrag = chooseOut ? DragHandleKind::TangentOut : DragHandleKind::TangentIn;
                    ToolState.DragPlaneY = chooseOut ? wOut[1] : wIn[1];
                    ToolState.IsExtrudeDrag = false;
                    ToolState.DragStartSnapshot = CaptureSnapshot(comp);
                    return true;
                }
            }
        }

        // Control point picking (+ Alt+Drag extrude)
        if (!ToolState.GizmoActiveLastFrame) {
            std::uint32_t hitIdx = UINT32_MAX;
            float hitY = 0.0f;
            if (PickControlPointHandle(comp, entityXf, *mouse, hitIdx, hitY)) {
                ToolState.IsExtrudeDrag = false;
                if (mouse->AltHeld != 0u) {
                    float localPt[3]{};
                    if (kite_spline_get_point(comp, hitIdx, localPt, nullptr, nullptr, nullptr, nullptr)) {
                        ToolState.DragStartSnapshot = CaptureSnapshot(comp);
                        const std::uint32_t insertAt = (hitIdx + 1u == count) ? count : (hitIdx + 1u);
                        if (kite_spline_insert_point(comp, insertAt, localPt)) {
                            SelectSinglePoint(insertAt);
                            ToolState.ActiveDrag = DragHandleKind::Point;
                            ToolState.DragPlaneY = hitY;
                            ToolState.IsExtrudeDrag = true;
                            kite_spline_notify_modified(comp);
                            return true;
                        }
                        ToolState.DragStartSnapshot.clear();
                    }
                }
                SelectSinglePoint(hitIdx);
                ToolState.ActiveDrag = DragHandleKind::Point;
                ToolState.DragPlaneY = hitY;
                ToolState.DragStartSnapshot = CaptureSnapshot(comp);
                return true;
            }
        }
    }

    if (ToolState.ActiveDrag != DragHandleKind::None && mouse->LeftDown != 0u && ToolState.SelectedPoint < count) {
        float worldPt[3]{};
        bool haveWorld = false;
        if (ToolState.ActiveDrag == DragHandleKind::Point && ToolState.SnapMode == SurfaceSnapMode::AnySurface &&
            ViewportToolsSvc && ViewportToolsSvc->RaycastViewport) {
            Kite::SDK::ViewportRayHitPOD hit{};
            if (ViewportToolsSvc->RaycastViewport(
                    ViewportToolsSvc->User, EditorOwner, sceneId,
                    mouse->RayOrigin, mouse->RayDirection, 5000.0f, &hit) ==
                    Kite::SDK::EditorViewportToolStatus::Ok &&
                hit.Hit) {
                worldPt[0] = hit.Position[0]; worldPt[1] = hit.Position[1]; worldPt[2] = hit.Position[2];
                haveWorld = true;
            }
        }
        if (!haveWorld) {
            const float dy = mouse->RayDirection[1];
            if (std::abs(dy) > 1e-5f) {
                const float t = (ToolState.DragPlaneY - mouse->RayOrigin[1]) / dy;
                if (t > 0.0f && t < 5000.0f) {
                    worldPt[0] = mouse->RayOrigin[0] + mouse->RayDirection[0] * t;
                    worldPt[1] = ToolState.DragPlaneY;
                    worldPt[2] = mouse->RayOrigin[2] + mouse->RayDirection[2] * t;
                    haveWorld = true;
                }
            }
        }
        if (haveWorld) {
            if (ToolState.ActiveDrag == DragHandleKind::Point && ToolState.SnapMode == SurfaceSnapMode::Terrain) {
                SnapPointToTerrainWorld(sceneId, worldPt);
            }
            float localTarget[3]{};
            WorldToLocal(entityXf, worldPt, localTarget);
            if (ToolState.ActiveDrag == DragHandleKind::Point) {
                kite_spline_set_point(comp, ToolState.SelectedPoint, localTarget, nullptr, nullptr,
                                      -1.0f, std::numeric_limits<float>::quiet_NaN());
            } else {
                float knotLocal[3]{};
                if (kite_spline_get_point(comp, ToolState.SelectedPoint, knotLocal, nullptr, nullptr, nullptr, nullptr)) {
                    const float handleVec[3]{
                        localTarget[0] - knotLocal[0],
                        localTarget[1] - knotLocal[1],
                        localTarget[2] - knotLocal[2]
                    };
                    kite_spline_set_point_tangent_handle(
                        comp, ToolState.SelectedPoint, ToolState.ActiveDrag == DragHandleKind::TangentOut, handleVec);
                }
            }
            kite_spline_notify_modified(comp);
        }
        return true;
    }

    if (ToolState.ActiveDrag != DragHandleKind::None && mouse->LeftReleased != 0u) {
        const char* label = ToolState.IsExtrudeDrag
            ? "Extrude Spline Point"
            : ((ToolState.ActiveDrag == DragHandleKind::Point) ? "Move Spline Point" : "Edit Spline Tangent");
        ToolState.ActiveDrag = DragHandleKind::None;
        ToolState.IsExtrudeDrag = false;
        std::string after = CaptureSnapshot(comp);
        PushUndoSnapshot(sceneId, selectedEntityUUID, label, std::move(ToolState.DragStartSnapshot), after);
        ToolState.DragStartSnapshot.clear();
        ToolState.UndoAnchor = {sceneId, selectedEntityUUID, comp, std::move(after)};
        return true;
    }

    return false;
}

void ToolOnDrawOverlay(void*,
                       std::uint64_t sceneId,
                       std::uint64_t selectedEntityUUID,
                       const Kite::SDK::ViewportMouseStatePOD*) {
    if (!ViewportToolsSvc) return;
    void* comp = FindSelectedSplineComponent(sceneId, selectedEntityUUID);
    if (!comp) return;

    Kite::SDK::Transform entityXf{};
    GetEntityWorldTransform(sceneId, selectedEntityUUID, entityXf);
    const std::uint32_t count = kite_spline_get_point_count(comp);
    const std::uint32_t mode = kite_spline_get_mode(comp);

    // 1. Batched interpolated curve, width corridor & direction chevrons via DrawOverlayLines
    constexpr std::uint32_t kMaxCurveSamples = 128u;
    std::vector<float> posBuf(kMaxCurveSamples * 3u);
    std::vector<float> rightBuf(kMaxCurveSamples * 3u);
    std::vector<float> tanBuf(kMaxCurveSamples * 3u);
    std::vector<float> widthBuf(kMaxCurveSamples);
    const std::uint32_t sampled = kite_spline_sample_curve_polyline(
        comp, kMaxCurveSamples, posBuf.data(), rightBuf.data(), tanBuf.data(), widthBuf.data());

    std::vector<Kite::SDK::DebugLineDesc> overlayLines;
    if (sampled >= 2u) {
        overlayLines.reserve(sampled * 4u);
        static constexpr float kCurveCol[4]{0.15f, 0.85f, 1.0f, 1.0f};
        static constexpr float kCorridorCol[4]{0.10f, 0.65f, 0.55f, 0.75f};
        static constexpr float kChevronCol[4]{0.95f, 0.90f, 0.25f, 1.0f};
        const std::uint32_t chevronStride = std::max<std::uint32_t>(1u, sampled / 12u);

        float prevW[3]{}, prevL[3]{}, prevR[3]{};
        for (std::uint32_t i = 0u; i < sampled; ++i) {
            const float* lp = &posBuf[i * 3u];
            const float* lr = &rightBuf[i * 3u];
            const float* lt = &tanBuf[i * 3u];
            const float hw = widthBuf[i] * 0.5f;
            const float liftY = 0.04f;
            const float localCenter[3]{lp[0], lp[1] + liftY, lp[2]};
            const float localLeft[3]{lp[0] - lr[0] * hw, lp[1] - lr[1] * hw + liftY, lp[2] - lr[2] * hw};
            const float localRight[3]{lp[0] + lr[0] * hw, lp[1] + lr[1] * hw + liftY, lp[2] + lr[2] * hw};

            float wCenter[3]{}, wLeft[3]{}, wRight[3]{};
            LocalToWorld(entityXf, localCenter, wCenter);
            LocalToWorld(entityXf, localLeft, wLeft);
            LocalToWorld(entityXf, localRight, wRight);

            if (i > 0u) {
                AppendDebugLine(overlayLines, prevW, wCenter, kCurveCol, true);
                AppendDebugLine(overlayLines, prevL, wLeft, kCorridorCol, true);
                AppendDebugLine(overlayLines, prevR, wRight, kCorridorCol, true);
            }
            if ((i % chevronStride) == 0u) {
                const float cLen = std::clamp(hw * 0.45f, 0.4f, 1.6f);
                const float tipL[3]{lp[0] + lt[0] * cLen * 0.5f, lp[1] + lt[1] * cLen * 0.5f + liftY, lp[2] + lt[2] * cLen * 0.5f};
                const float wingLL[3]{lp[0] - lt[0] * cLen * 0.5f - lr[0] * cLen * 0.6f, lp[1] - lt[1] * cLen * 0.5f - lr[1] * cLen * 0.6f + liftY, lp[2] - lt[2] * cLen * 0.5f - lr[2] * cLen * 0.6f};
                const float wingRL[3]{lp[0] - lt[0] * cLen * 0.5f + lr[0] * cLen * 0.6f, lp[1] - lt[1] * cLen * 0.5f + lr[1] * cLen * 0.6f + liftY, lp[2] - lt[2] * cLen * 0.5f + lr[2] * cLen * 0.6f};
                float wTip[3]{}, wWL[3]{}, wWR[3]{};
                LocalToWorld(entityXf, tipL, wTip);
                LocalToWorld(entityXf, wingLL, wWL);
                LocalToWorld(entityXf, wingRL, wWR);
                AppendDebugLine(overlayLines, wWL, wTip, kChevronCol, true);
                AppendDebugLine(overlayLines, wWR, wTip, kChevronCol, true);
            }
            std::copy(wCenter, wCenter + 3, prevW);
            std::copy(wLeft, wLeft + 3, prevL);
            std::copy(wRight, wRight + 3, prevR);
        }
    }

    // 2. Control points & X-Ray tangent arms
    static constexpr float kColSel[4]{1.0f, 0.85f, 0.15f, 1.0f};
    static constexpr float kColNorm[4]{0.2f, 0.85f, 1.0f, 1.0f};
    static constexpr float kColTan[4]{0.95f, 0.4f, 0.9f, 1.0f};

    for (std::uint32_t i = 0u; i < count; ++i) {
        float localPt[3]{}, tin[3]{}, tout[3]{};
        if (!kite_spline_get_point(comp, i, localPt, tin, tout, nullptr, nullptr)) continue;
        float worldPt[3]{};
        LocalToWorld(entityXf, localPt, worldPt);
        const bool selected = IsPointSelected(i);
        if (ViewportToolsSvc->DrawGizmoHandle) {
            ViewportToolsSvc->DrawGizmoHandle(ViewportToolsSvc->User, EditorOwner, sceneId, worldPt,
                                              selected ? 0.45f : 0.3f, selected ? kColSel : kColNorm, 0u);
        }
        if (selected && (mode == 2u || mode == 3u)) {
            const float localIn[3]{localPt[0] + tin[0], localPt[1] + tin[1], localPt[2] + tin[2]};
            const float localOut[3]{localPt[0] + tout[0], localPt[1] + tout[1], localPt[2] + tout[2]};
            float wIn[3]{}, wOut[3]{};
            LocalToWorld(entityXf, localIn, wIn);
            LocalToWorld(entityXf, localOut, wOut);
            AppendDebugLine(overlayLines, worldPt, wIn, kColTan, false);
            AppendDebugLine(overlayLines, worldPt, wOut, kColTan, false);
            if (ViewportToolsSvc->DrawGizmoHandle) {
                ViewportToolsSvc->DrawGizmoHandle(ViewportToolsSvc->User, EditorOwner, sceneId, wIn, 0.2f, kColTan, 2u);
                ViewportToolsSvc->DrawGizmoHandle(ViewportToolsSvc->User, EditorOwner, sceneId, wOut, 0.2f, kColTan, 2u);
            }
        }
    }

    if (!overlayLines.empty() && HasViewportToolDrawOverlayLines()) {
        ViewportToolsSvc->DrawOverlayLines(ViewportToolsSvc->User, EditorOwner, sceneId,
                                           overlayLines.data(), static_cast<std::uint32_t>(overlayLines.size()));
    }

    // 3. Host 3D XYZ gizmo on primary selected control point (vertical Y editing + coalesced Undo)
    if (ToolState.ActiveDrag == DragHandleKind::None && ToolState.SelectedPoint < count &&
        HasViewportToolManipulatePointGizmo()) {
        float localPt[3]{};
        if (kite_spline_get_point(comp, ToolState.SelectedPoint, localPt, nullptr, nullptr, nullptr, nullptr)) {
            float worldPt[3]{};
            LocalToWorld(entityXf, localPt, worldPt);
            std::uint8_t gizActive = 0u, gizFinished = 0u;
            const bool gizChanged = ViewportToolsSvc->ManipulatePointGizmo(
                ViewportToolsSvc->User, EditorOwner, sceneId, 0u, worldPt, &gizActive, &gizFinished);
            ToolState.GizmoActiveLastFrame = (gizActive != 0u);
            if ((gizActive != 0u || gizChanged) && ToolState.GizmoDragStartSnapshot.empty()) {
                ToolState.GizmoDragStartSnapshot = CaptureSnapshot(comp);
            }
            if (gizChanged) {
                if (ToolState.SnapMode == SurfaceSnapMode::Terrain) {
                    SnapPointToTerrainWorld(sceneId, worldPt);
                }
                float nextLocal[3]{};
                WorldToLocal(entityXf, worldPt, nextLocal);
                kite_spline_set_point(comp, ToolState.SelectedPoint, nextLocal, nullptr, nullptr,
                                      -1.0f, std::numeric_limits<float>::quiet_NaN());
                kite_spline_notify_modified(comp);
            }
            if (gizFinished != 0u && !ToolState.GizmoDragStartSnapshot.empty()) {
                std::string after = CaptureSnapshot(comp);
                PushUndoSnapshot(sceneId, selectedEntityUUID, "Move Spline Point (Gizmo)",
                                 std::move(ToolState.GizmoDragStartSnapshot), after);
                ToolState.GizmoDragStartSnapshot.clear();
                ToolState.UndoAnchor = {sceneId, selectedEntityUUID, comp, std::move(after)};
            } else if (gizActive == 0u && !gizChanged) {
                ToolState.GizmoDragStartSnapshot.clear();
            }
        }
    } else {
        ToolState.GizmoActiveLastFrame = false;
    }
}

void OnSplineModeDeactivated(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    if (ToolState.ActiveDrag != DragHandleKind::None && ctx) {
        if (void* comp = FindSelectedSplineComponent(ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID)) {
            PushUndoSnapshot(ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID,
                             "Move Spline Point", std::move(ToolState.DragStartSnapshot), CaptureSnapshot(comp));
        }
    }
    if (!ToolState.GizmoDragStartSnapshot.empty() && ctx) {
        if (void* comp = FindSelectedSplineComponent(ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID)) {
            PushUndoSnapshot(ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID,
                             "Move Spline Point (Gizmo)", std::move(ToolState.GizmoDragStartSnapshot), CaptureSnapshot(comp));
        }
    }
    ToolState.ActiveDrag = DragHandleKind::None;
    ToolState.GizmoActiveLastFrame = false;
    ToolState.IsExtrudeDrag = false;
    ToolState.DragStartSnapshot.clear();
    ToolState.GizmoDragStartSnapshot.clear();
}

} // namespace KiteSpline::Editor
