#include <Axle/RectTransformGizmo.hpp>
#include <Axle/UI/UILayoutEngine.hpp>
#include <algorithm>
#include <cmath>
#include <string>

namespace Axle {

    static inline ImVec2 ToIm(const glm::vec2& v) { return ImVec2(v.x, v.y); }
    static inline glm::vec2 ToGlm(const ImVec2& v) { return glm::vec2(v.x, v.y); }

    void RectTransformGizmo::ResetInteraction() {
        m_ActiveHandle = Gizmo2DHandle::None;
        m_HoveredHandle = Gizmo2DHandle::None;
        m_TransactionOpen = false;
        m_TransactionTargetUID = kInvalidNodeUID;
    }

    void RectTransformGizmo::DrawCanvasBoundsOutline(const UICanvasMapping& mapping, ImDrawList* drawList) const {
        if (!mapping.IsValid || !m_Settings.ShowCanvasBounds) return;
        if (!drawList) drawList = ImGui::GetWindowDrawList();
        if (!drawList) return;

        const ImVec2 cMin = ToIm(mapping.LogicalToViewport({ 0.0f, 0.0f }));
        const ImVec2 cMax = ToIm(mapping.LogicalToViewport(mapping.LogicalSize));
        drawList->AddRect(cMin, cMax, m_Settings.CanvasColor, 0.0f, 0, 1.5f);

        const std::string label = "Canvas (" +
            std::to_string(static_cast<int>(std::round(mapping.LogicalSize.x))) + " x " +
            std::to_string(static_cast<int>(std::round(mapping.LogicalSize.y))) + ")";
        drawList->AddText(ImVec2(cMin.x + 8.0f, cMin.y + 6.0f), m_Settings.CanvasColor, label.c_str());
    }

    Gizmo2DHandle RectTransformGizmo::HitTest(
        const UICanvasMapping& mapping,
        const UIRect& parentRect,
        const RectTransform& transform,
        const glm::vec2& mouseViewportPos
    ) const {
        if (!mapping.IsValid) return Gizmo2DHandle::None;

        const UIRect r = transform.ComputeRect(parentRect);

        // 1. Check Pivot
        if (m_Settings.ShowPivotCrosshair) {
            const glm::vec2 pivotLogical = transform.GetPivotScreenPos(parentRect);
            const glm::vec2 pivotScreen = mapping.LogicalToViewport(pivotLogical);
            if (glm::distance(mouseViewportPos, pivotScreen) <= 9.0f) {
                return Gizmo2DHandle::Pivot;
            }
        }

        // 2. Check 4 Anchor Petals
        if (m_Settings.ShowAnchorPetals) {
            const glm::vec2 parentPos(parentRect.X, parentRect.Y);
            const glm::vec2 parentSize(parentRect.Width, parentRect.Height);
            const glm::vec2 aMin = mapping.LogicalToViewport(parentPos + transform.AnchorMin * parentSize);
            const glm::vec2 aMax = mapping.LogicalToViewport(parentPos + transform.AnchorMax * parentSize);

            const glm::vec2 anchorTL = aMin;
            const glm::vec2 anchorTR(aMax.x, aMin.y);
            const glm::vec2 anchorBR = aMax;
            const glm::vec2 anchorBL(aMin.x, aMax.y);

            const float kAnchorHitRadius = 9.0f;
            if (glm::distance(mouseViewportPos, anchorTL) <= kAnchorHitRadius) return Gizmo2DHandle::Anchor_TL;
            if (glm::distance(mouseViewportPos, anchorTR) <= kAnchorHitRadius) return Gizmo2DHandle::Anchor_TR;
            if (glm::distance(mouseViewportPos, anchorBR) <= kAnchorHitRadius) return Gizmo2DHandle::Anchor_BR;
            if (glm::distance(mouseViewportPos, anchorBL) <= kAnchorHitRadius) return Gizmo2DHandle::Anchor_BL;
        }

        // 3. Check 8 Resize Handles (in OBB-transformed corner space)
        glm::vec2 logicalCorners[4]{};
        UILayoutEngine::ComputeWorldCorners(r, transform, logicalCorners);
        const glm::vec2 p0 = mapping.LogicalToViewport(logicalCorners[0]);
        const glm::vec2 p1 = mapping.LogicalToViewport(logicalCorners[1]);
        const glm::vec2 p2 = mapping.LogicalToViewport(logicalCorners[2]);
        const glm::vec2 p3 = mapping.LogicalToViewport(logicalCorners[3]);

        if (m_Settings.ShowResizeHandles) {
            const float kHandleHitRadius = 7.0f;
            if (glm::distance(mouseViewportPos, p0) <= kHandleHitRadius) return Gizmo2DHandle::Corner_TL;
            if (glm::distance(mouseViewportPos, p1) <= kHandleHitRadius) return Gizmo2DHandle::Corner_TR;
            if (glm::distance(mouseViewportPos, p2) <= kHandleHitRadius) return Gizmo2DHandle::Corner_BR;
            if (glm::distance(mouseViewportPos, p3) <= kHandleHitRadius) return Gizmo2DHandle::Corner_BL;

            const glm::vec2 midT = (p0 + p1) * 0.5f;
            const glm::vec2 midR = (p1 + p2) * 0.5f;
            const glm::vec2 midB = (p2 + p3) * 0.5f;
            const glm::vec2 midL = (p3 + p0) * 0.5f;

            if (glm::distance(mouseViewportPos, midT) <= kHandleHitRadius) return Gizmo2DHandle::Edge_T;
            if (glm::distance(mouseViewportPos, midR) <= kHandleHitRadius) return Gizmo2DHandle::Edge_R;
            if (glm::distance(mouseViewportPos, midB) <= kHandleHitRadius) return Gizmo2DHandle::Edge_B;
            if (glm::distance(mouseViewportPos, midL) <= kHandleHitRadius) return Gizmo2DHandle::Edge_L;
        }

        // 4. Check Body inside rotated/scaled OBB
        if (UILayoutEngine::ContainsPointOBB(r, transform, mapping.ViewportToLogical(mouseViewportPos))) {
            return Gizmo2DHandle::Body;
        }

        return Gizmo2DHandle::None;
    }

    bool RectTransformGizmo::DrawGizmo(
        const UICanvasMapping& mapping,
        const UIRect& parentRect,
        RectTransform& targetTransform,
        bool isViewportHovered,
        bool* outModified,
        bool* outBeganDrag,
        bool* outCommittedDrag
    ) {
        if (outModified) *outModified = false;
        if (outBeganDrag) *outBeganDrag = false;
        if (outCommittedDrag) *outCommittedDrag = false;
        if (!mapping.IsValid) return false;

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        if (!drawList) return false;

        const glm::vec2 mousePosGlm = ToGlm(ImGui::GetMousePos());
        DrawCanvasBoundsOutline(mapping, drawList);

        const UIRect r = targetTransform.ComputeRect(parentRect);
        glm::vec2 logicalCorners[4]{};
        UILayoutEngine::ComputeWorldCorners(r, targetTransform, logicalCorners);
        const glm::vec2 p0 = mapping.LogicalToViewport(logicalCorners[0]);
        const glm::vec2 p1 = mapping.LogicalToViewport(logicalCorners[1]);
        const glm::vec2 p2 = mapping.LogicalToViewport(logicalCorners[2]);
        const glm::vec2 p3 = mapping.LogicalToViewport(logicalCorners[3]);

        const glm::vec2 midT = (p0 + p1) * 0.5f;
        const glm::vec2 midR = (p1 + p2) * 0.5f;
        const glm::vec2 midB = (p2 + p3) * 0.5f;
        const glm::vec2 midL = (p3 + p0) * 0.5f;

        const glm::vec2 parentPos(parentRect.X, parentRect.Y);
        const glm::vec2 parentSize(parentRect.Width, parentRect.Height);
        const glm::vec2 safeParentSize(std::max(1.0f, parentRect.Width), std::max(1.0f, parentRect.Height));
        const glm::vec2 aMin = mapping.LogicalToViewport(parentPos + targetTransform.AnchorMin * parentSize);
        const glm::vec2 aMax = mapping.LogicalToViewport(parentPos + targetTransform.AnchorMax * parentSize);

        const glm::vec2 anchorTL = aMin;
        const glm::vec2 anchorTR(aMax.x, aMin.y);
        const glm::vec2 anchorBR = aMax;
        const glm::vec2 anchorBL(aMin.x, aMax.y);

        const glm::vec2 pivotLogical = targetTransform.GetPivotScreenPos(parentRect);
        const glm::vec2 pivotScreen = mapping.LogicalToViewport(pivotLogical);

        if (m_ActiveHandle == Gizmo2DHandle::None) {
            if (isViewportHovered) {
                m_HoveredHandle = HitTest(mapping, parentRect, targetTransform, mousePosGlm);
            } else {
                m_HoveredHandle = Gizmo2DHandle::None;
            }
        }

        bool modified = false;
        if (isViewportHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (m_HoveredHandle != Gizmo2DHandle::None) {
                m_ActiveHandle = m_HoveredHandle;
                m_DragStartMousePos = mousePosGlm;
                m_InitialTransform = targetTransform;
                m_InitialRect = r;
                if (outBeganDrag) *outBeganDrag = true;
            }
        }

        if (m_ActiveHandle != Gizmo2DHandle::None) {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                glm::vec2 mouseDeltaCanvas =
                    mapping.ViewportToLogical(mousePosGlm) - mapping.ViewportToLogical(m_DragStartMousePos);

                const glm::vec2 snapStep = ComputeSnapIncrement(parentRect);
                if (m_Settings.SnapToGrid) {
                    if (snapStep.x > 0.0f) {
                        mouseDeltaCanvas.x = glm::round(mouseDeltaCanvas.x / snapStep.x) * snapStep.x;
                    }
                    if (snapStep.y > 0.0f) {
                        mouseDeltaCanvas.y = glm::round(mouseDeltaCanvas.y / snapStep.y) * snapStep.y;
                    }
                }

                switch (m_ActiveHandle) {
                    case Gizmo2DHandle::Body:
                        targetTransform.AnchoredPosition = m_InitialTransform.AnchoredPosition + mouseDeltaCanvas;
                        modified = true;
                        break;
                    case Gizmo2DHandle::Corner_BR: {
                        UIRect tr = m_InitialRect;
                        tr.Width = std::max(10.0f, m_InitialRect.Width + mouseDeltaCanvas.x);
                        tr.Height = std::max(10.0f, m_InitialRect.Height + mouseDeltaCanvas.y);
                        targetTransform.SetRect(tr, parentRect);
                        modified = true;
                        break;
                    }
                    case Gizmo2DHandle::Corner_TL: {
                        UIRect tr = m_InitialRect;
                        tr.X = m_InitialRect.X + mouseDeltaCanvas.x;
                        tr.Y = m_InitialRect.Y + mouseDeltaCanvas.y;
                        tr.Width = std::max(10.0f, m_InitialRect.Width - mouseDeltaCanvas.x);
                        tr.Height = std::max(10.0f, m_InitialRect.Height - mouseDeltaCanvas.y);
                        targetTransform.SetRect(tr, parentRect);
                        modified = true;
                        break;
                    }
                    case Gizmo2DHandle::Corner_TR: {
                        UIRect tr = m_InitialRect;
                        tr.Y = m_InitialRect.Y + mouseDeltaCanvas.y;
                        tr.Width = std::max(10.0f, m_InitialRect.Width + mouseDeltaCanvas.x);
                        tr.Height = std::max(10.0f, m_InitialRect.Height - mouseDeltaCanvas.y);
                        targetTransform.SetRect(tr, parentRect);
                        modified = true;
                        break;
                    }
                    case Gizmo2DHandle::Corner_BL: {
                        UIRect tr = m_InitialRect;
                        tr.X = m_InitialRect.X + mouseDeltaCanvas.x;
                        tr.Width = std::max(10.0f, m_InitialRect.Width - mouseDeltaCanvas.x);
                        tr.Height = std::max(10.0f, m_InitialRect.Height + mouseDeltaCanvas.y);
                        targetTransform.SetRect(tr, parentRect);
                        modified = true;
                        break;
                    }
                    case Gizmo2DHandle::Edge_R: {
                        UIRect tr = m_InitialRect;
                        tr.Width = std::max(10.0f, m_InitialRect.Width + mouseDeltaCanvas.x);
                        targetTransform.SetRect(tr, parentRect);
                        modified = true;
                        break;
                    }
                    case Gizmo2DHandle::Edge_L: {
                        UIRect tr = m_InitialRect;
                        tr.X = m_InitialRect.X + mouseDeltaCanvas.x;
                        tr.Width = std::max(10.0f, m_InitialRect.Width - mouseDeltaCanvas.x);
                        targetTransform.SetRect(tr, parentRect);
                        modified = true;
                        break;
                    }
                    case Gizmo2DHandle::Edge_B: {
                        UIRect tr = m_InitialRect;
                        tr.Height = std::max(10.0f, m_InitialRect.Height + mouseDeltaCanvas.y);
                        targetTransform.SetRect(tr, parentRect);
                        modified = true;
                        break;
                    }
                    case Gizmo2DHandle::Edge_T: {
                        UIRect tr = m_InitialRect;
                        tr.Y = m_InitialRect.Y + mouseDeltaCanvas.y;
                        tr.Height = std::max(10.0f, m_InitialRect.Height - mouseDeltaCanvas.y);
                        targetTransform.SetRect(tr, parentRect);
                        modified = true;
                        break;
                    }
                    case Gizmo2DHandle::Pivot: {
                        const glm::vec2 newPivotPos = m_InitialTransform.GetPivotScreenPos(parentRect) + mouseDeltaCanvas;
                        targetTransform.Pivot.x = glm::clamp((newPivotPos.x - m_InitialRect.X) / std::max(1.0f, m_InitialRect.Width), 0.0f, 1.0f);
                        targetTransform.Pivot.y = glm::clamp((newPivotPos.y - m_InitialRect.Y) / std::max(1.0f, m_InitialRect.Height), 0.0f, 1.0f);
                        targetTransform.SetRect(m_InitialRect, parentRect);
                        modified = true;
                        break;
                    }
                    case Gizmo2DHandle::Anchor_TL: {
                        const glm::vec2 normDelta = mouseDeltaCanvas / safeParentSize;
                        targetTransform.AnchorMin.x = glm::clamp(m_InitialTransform.AnchorMin.x + normDelta.x, 0.0f, targetTransform.AnchorMax.x);
                        targetTransform.AnchorMin.y = glm::clamp(m_InitialTransform.AnchorMin.y + normDelta.y, 0.0f, targetTransform.AnchorMax.y);
                        targetTransform.SetRect(m_InitialRect, parentRect);
                        modified = true;
                        break;
                    }
                    case Gizmo2DHandle::Anchor_TR: {
                        const glm::vec2 normDelta = mouseDeltaCanvas / safeParentSize;
                        targetTransform.AnchorMax.x = glm::clamp(m_InitialTransform.AnchorMax.x + normDelta.x, targetTransform.AnchorMin.x, 1.0f);
                        targetTransform.AnchorMin.y = glm::clamp(m_InitialTransform.AnchorMin.y + normDelta.y, 0.0f, targetTransform.AnchorMax.y);
                        targetTransform.SetRect(m_InitialRect, parentRect);
                        modified = true;
                        break;
                    }
                    case Gizmo2DHandle::Anchor_BR: {
                        const glm::vec2 normDelta = mouseDeltaCanvas / safeParentSize;
                        targetTransform.AnchorMax.x = glm::clamp(m_InitialTransform.AnchorMax.x + normDelta.x, targetTransform.AnchorMin.x, 1.0f);
                        targetTransform.AnchorMax.y = glm::clamp(m_InitialTransform.AnchorMax.y + normDelta.y, targetTransform.AnchorMin.y, 1.0f);
                        targetTransform.SetRect(m_InitialRect, parentRect);
                        modified = true;
                        break;
                    }
                    case Gizmo2DHandle::Anchor_BL: {
                        const glm::vec2 normDelta = mouseDeltaCanvas / safeParentSize;
                        targetTransform.AnchorMin.x = glm::clamp(m_InitialTransform.AnchorMin.x + normDelta.x, 0.0f, targetTransform.AnchorMax.x);
                        targetTransform.AnchorMax.y = glm::clamp(m_InitialTransform.AnchorMax.y + normDelta.y, targetTransform.AnchorMin.y, 1.0f);
                        targetTransform.SetRect(m_InitialRect, parentRect);
                        modified = true;
                        break;
                    }
                    default:
                        break;
                }
            } else {
                m_ActiveHandle = Gizmo2DHandle::None;
                if (outCommittedDrag) *outCommittedDrag = true;
            }
        }

        const Gizmo2DHandle currentHandle = (m_ActiveHandle != Gizmo2DHandle::None) ? m_ActiveHandle : m_HoveredHandle;
        switch (currentHandle) {
            case Gizmo2DHandle::Corner_TL:
            case Gizmo2DHandle::Corner_BR: ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE); break;
            case Gizmo2DHandle::Corner_TR:
            case Gizmo2DHandle::Corner_BL: ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNESW); break;
            case Gizmo2DHandle::Edge_T:
            case Gizmo2DHandle::Edge_B:    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS); break;
            case Gizmo2DHandle::Edge_L:
            case Gizmo2DHandle::Edge_R:    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW); break;
            case Gizmo2DHandle::Body:      ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll); break;
            case Gizmo2DHandle::Pivot:
            case Gizmo2DHandle::Anchor_TL:
            case Gizmo2DHandle::Anchor_TR:
            case Gizmo2DHandle::Anchor_BR:
            case Gizmo2DHandle::Anchor_BL: ImGui::SetMouseCursor(ImGuiMouseCursor_Hand); break;
            default: break;
        }

        drawList->AddQuadFilled(ToIm(p0), ToIm(p1), ToIm(p2), ToIm(p3), m_Settings.BoundsFillColor);
        drawList->AddQuad(ToIm(p0), ToIm(p1), ToIm(p2), ToIm(p3), m_Settings.BoundsColor, 2.0f);

        if (m_Settings.ShowResizeHandles) {
            auto drawHandle = [&](const glm::vec2& pt, Gizmo2DHandle h) {
                const bool isHover = (m_HoveredHandle == h || m_ActiveHandle == h);
                const ImU32 col = isHover ? m_Settings.HandleHoverColor : m_Settings.HandleColor;
                const float s = 4.0f;
                drawList->AddRectFilled(ImVec2(pt.x - s, pt.y - s), ImVec2(pt.x + s, pt.y + s), col);
                drawList->AddRect(ImVec2(pt.x - s, pt.y - s), ImVec2(pt.x + s, pt.y + s), IM_COL32(15, 23, 42, 255), 0.0f, 0, 1.2f);
            };
            drawHandle(p0, Gizmo2DHandle::Corner_TL);
            drawHandle(p1, Gizmo2DHandle::Corner_TR);
            drawHandle(p2, Gizmo2DHandle::Corner_BR);
            drawHandle(p3, Gizmo2DHandle::Corner_BL);
            drawHandle(midT, Gizmo2DHandle::Edge_T);
            drawHandle(midR, Gizmo2DHandle::Edge_R);
            drawHandle(midB, Gizmo2DHandle::Edge_B);
            drawHandle(midL, Gizmo2DHandle::Edge_L);
        }

        if (m_Settings.ShowAnchorPetals) {
            if (targetTransform.IsStretched()) {
                drawList->AddLine(ToIm(anchorTL), ToIm(anchorTR), m_Settings.AnchorColor, 1.0f);
                drawList->AddLine(ToIm(anchorTR), ToIm(anchorBR), m_Settings.AnchorColor, 1.0f);
                drawList->AddLine(ToIm(anchorBR), ToIm(anchorBL), m_Settings.AnchorColor, 1.0f);
                drawList->AddLine(ToIm(anchorBL), ToIm(anchorTL), m_Settings.AnchorColor, 1.0f);
            }

            auto drawPetal = [&](const glm::vec2& pt, glm::vec2 dir, Gizmo2DHandle h) {
                const bool isHover = (m_HoveredHandle == h || m_ActiveHandle == h);
                const ImU32 col = isHover ? m_Settings.HandleHoverColor : m_Settings.AnchorColor;
                const glm::vec2 perp(-dir.y, dir.x);
                const glm::vec2 tip = pt + dir * 8.0f;
                const glm::vec2 base1 = pt + perp * 5.0f;
                const glm::vec2 base2 = pt - perp * 5.0f;
                drawList->AddTriangleFilled(ToIm(tip), ToIm(base1), ToIm(base2), col);
                drawList->AddTriangle(ToIm(tip), ToIm(base1), ToIm(base2), IM_COL32(15, 23, 42, 255), 1.0f);
            };

            const glm::vec2 centerAnchor = (anchorTL + anchorBR) * 0.5f;
            auto getDir = [&](const glm::vec2& p) {
                const glm::vec2 d = centerAnchor - p;
                return (glm::length(d) < 1.0f) ? glm::vec2(1.0f, 0.0f) : glm::normalize(d);
            };
            drawPetal(anchorTL, getDir(anchorTL), Gizmo2DHandle::Anchor_TL);
            drawPetal(anchorTR, getDir(anchorTR), Gizmo2DHandle::Anchor_TR);
            drawPetal(anchorBR, getDir(anchorBR), Gizmo2DHandle::Anchor_BR);
            drawPetal(anchorBL, getDir(anchorBL), Gizmo2DHandle::Anchor_BL);
        }

        if (m_Settings.ShowPivotCrosshair) {
            const bool isPivotHover = (m_HoveredHandle == Gizmo2DHandle::Pivot || m_ActiveHandle == Gizmo2DHandle::Pivot);
            const ImU32 pivotCol = isPivotHover ? m_Settings.HandleHoverColor : m_Settings.PivotColor;
            drawList->AddCircleFilled(ToIm(pivotScreen), 4.5f, pivotCol);
            drawList->AddCircle(ToIm(pivotScreen), 7.0f, IM_COL32(255, 255, 255, 230), 16, 1.2f);
            drawList->AddCircle(ToIm(pivotScreen), 8.0f, IM_COL32(15, 23, 42, 255), 16, 1.0f);
            drawList->AddLine(ImVec2(pivotScreen.x - 10.0f, pivotScreen.y), ImVec2(pivotScreen.x - 3.0f, pivotScreen.y), pivotCol, 1.5f);
            drawList->AddLine(ImVec2(pivotScreen.x + 3.0f, pivotScreen.y), ImVec2(pivotScreen.x + 10.0f, pivotScreen.y), pivotCol, 1.5f);
            drawList->AddLine(ImVec2(pivotScreen.x, pivotScreen.y - 10.0f), ImVec2(pivotScreen.x, pivotScreen.y - 3.0f), pivotCol, 1.5f);
            drawList->AddLine(ImVec2(pivotScreen.x, pivotScreen.y + 3.0f), ImVec2(pivotScreen.x, pivotScreen.y + 10.0f), pivotCol, 1.5f);
        }

        if (outModified) *outModified = modified;
        return (m_ActiveHandle != Gizmo2DHandle::None || m_HoveredHandle != Gizmo2DHandle::None);
    }

    bool RectTransformGizmo::DrawGizmoForSession(
        const UICanvasMapping& mapping,
        const UIRect& parentRect,
        UINodeUID targetNodeUID,
        UICanvasSession& session,
        bool isViewportHovered
    ) {
        if (m_TransactionOpen && m_TransactionTargetUID != targetNodeUID) {
            session.CommitTransaction();
            m_TransactionOpen = false;
            m_TransactionTargetUID = kInvalidNodeUID;
            ResetInteraction();
        }

        const UINodeDef* node = session.FindNode(targetNodeUID);
        if (!node) {
            DrawCanvasBoundsOutline(mapping);
            return false;
        }

        RectTransform rt = node->Transform;
        bool modified = false;
        bool began = false;
        bool committed = false;

        const bool interacting = DrawGizmo(mapping, parentRect, rt, isViewportHovered, &modified, &began, &committed);
        if (began) {
            const std::string label = "Gizmo Edit " + (node->ID.empty() ? std::string(UINodeTypeToString(node->Type)) : node->ID);
            session.BeginTransaction(label);
            m_TransactionOpen = true;
            m_TransactionTargetUID = targetNodeUID;
        }
        if (modified) {
            session.SetNodeTransform(targetNodeUID, rt);
        }
        if (committed && m_TransactionOpen) {
            session.CommitTransaction();
            m_TransactionOpen = false;
            m_TransactionTargetUID = kInvalidNodeUID;
        }
        return interacting;
    }

    glm::vec2 RectTransformGizmo::ComputeSnapIncrement(const UIRect& parentRect) const {
        if (!m_Settings.SnapToGrid) {
            return glm::vec2(0.0f);
        }
        if (m_Settings.SnapIsPercentage && m_Settings.SnapPercent > 0.0f) {
            return glm::vec2(
                parentRect.Width * (m_Settings.SnapPercent / 100.0f),
                parentRect.Height * (m_Settings.SnapPercent / 100.0f)
            );
        }
        const float inc = (m_Settings.SnapIncrement > 0.0f) ? m_Settings.SnapIncrement : 1.0f;
        return glm::vec2(inc, inc);
    }

} // namespace Axle
