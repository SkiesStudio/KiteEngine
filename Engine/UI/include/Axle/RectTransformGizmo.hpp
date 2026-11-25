#pragma once
#include <Axle/UI/UITypes.hpp>
#include <Axle/UI/UICanvasMapping.hpp>
#include <Axle/UI/UICanvasSession.hpp>
#include <Axle/UI/RectTransform.hpp>
#include <glm/glm.hpp>
#include <imgui.h>

namespace Axle {

    enum class Gizmo2DHandle : uint32_t {
        None = 0,
        Body,            // Translate entire element
        Corner_TL,       // Resize Top-Left
        Corner_TR,       // Resize Top-Right
        Corner_BR,       // Resize Bottom-Right
        Corner_BL,       // Resize Bottom-Left
        Edge_T,          // Resize Top
        Edge_B,          // Resize Bottom
        Edge_L,          // Resize Left
        Edge_R,          // Resize Right
        Pivot,           // Reposition Pivot
        Anchor_TL,       // Anchor Min/Max Top-Left petal
        Anchor_TR,       // Anchor Min/Max Top-Right petal
        Anchor_BR,       // Anchor Min/Max Bottom-Right petal
        Anchor_BL        // Anchor Min/Max Bottom-Left petal
    };

    struct RectTransformGizmoSettings {
        bool  ShowCanvasBounds   = true;
        bool  ShowAnchorPetals   = true;
        bool  ShowPivotCrosshair = true;
        bool  ShowResizeHandles  = true;
        bool  SnapToGrid         = false;
        bool  SnapIsPercentage   = false;     // false = Pixel increment, true = Percentage increment
        float SnapIncrement      = 10.0f;     // Grid increment in canvas pixels
        float SnapPercent        = 5.0f;      // Grid increment in percentage
        ImU32 CanvasColor        = IM_COL32(100, 116, 139, 140);
        ImU32 BoundsColor        = IM_COL32(56, 189, 248, 255);
        ImU32 BoundsFillColor    = IM_COL32(56, 189, 248, 25);
        ImU32 HandleColor        = IM_COL32(255, 255, 255, 255);
        ImU32 HandleHoverColor   = IM_COL32(251, 191, 36, 255);
        ImU32 PivotColor         = IM_COL32(14, 165, 233, 255);
        ImU32 AnchorColor        = IM_COL32(236, 72, 153, 255);
    };

    /// @brief Instanced 2D RectTransform gizmo widget driven by UICanvasMapping and UICanvasSession transactions.
    class RectTransformGizmo {
    public:
        RectTransformGizmo() = default;

        void ResetInteraction();

        /// @brief Draw passive canvas reference bounds outline aligned to UICanvasMapping.
        void DrawCanvasBoundsOutline(const UICanvasMapping& mapping, ImDrawList* drawList = nullptr) const;

        /// @brief Interactive 2D gizmo overlay operating over an instanced UICanvasMapping.
        bool DrawGizmo(
            const UICanvasMapping& mapping,
            const UIRect& parentRect,
            RectTransform& targetTransform,
            bool isViewportHovered,
            bool* outModified = nullptr,
            bool* outBeganDrag = nullptr,
            bool* outCommittedDrag = nullptr
        );

        /// @brief Transaction-safe Canvas Studio gizmo collapsing continuous handle drags into one undo step.
        bool DrawGizmoForSession(
            const UICanvasMapping& mapping,
            const UIRect& parentRect,
            UINodeUID targetNodeUID,
            UICanvasSession& session,
            bool isViewportHovered
        );

        /// @brief Headless hit-test evaluator operating in viewport space via UICanvasMapping.
        Gizmo2DHandle HitTest(
            const UICanvasMapping& mapping,
            const UIRect& parentRect,
            const RectTransform& transform,
            const glm::vec2& mouseViewportPos
        ) const;

        bool IsUsing() const noexcept { return m_ActiveHandle != Gizmo2DHandle::None; }
        bool IsOver() const noexcept { return m_HoveredHandle != Gizmo2DHandle::None; }
        Gizmo2DHandle GetActiveHandle() const noexcept { return m_ActiveHandle; }
        Gizmo2DHandle GetHoveredHandle() const noexcept { return m_HoveredHandle; }

        RectTransformGizmoSettings& GetSettings() noexcept { return m_Settings; }
        const RectTransformGizmoSettings& GetSettings() const noexcept { return m_Settings; }

        /// @brief Calculate effective canvas snap step based on pixel or percentage settings.
        glm::vec2 ComputeSnapIncrement(const UIRect& parentRect) const;

    private:
        RectTransformGizmoSettings m_Settings{};
        Gizmo2DHandle m_ActiveHandle = Gizmo2DHandle::None;
        Gizmo2DHandle m_HoveredHandle = Gizmo2DHandle::None;

        glm::vec2 m_DragStartMousePos{ 0.0f };
        RectTransform m_InitialTransform{};
        UIRect m_InitialRect{};
        bool m_TransactionOpen = false;
        UINodeUID m_TransactionTargetUID = kInvalidNodeUID;
    };

} // namespace Axle
