#pragma once
#include <Kite/Export.hpp>
#include <Kite/UI/UITypes.hpp>
#include <glm/glm.hpp>

namespace Kite {

    struct UICanvasMappingDesc {
        glm::vec2 ReferenceResolution{ 1920.0f, 1080.0f };
        UICanvasScaleMode ScaleMode = UICanvasScaleMode::ScaleWithScreenSize;
        float MatchWidthOrHeight = 0.5f;
        glm::vec2 ViewportOrigin{ 0.0f, 0.0f };
        glm::vec2 ViewportSize{ 1920.0f, 1080.0f };
        glm::vec2 PhysicalSize{ 0.0f, 0.0f }; // {0, 0} derives ViewportSize * DPIScale
        float DPIScale = 1.0f;
    };

    /// @brief Single coordinate authority bridging Canvas Logical, Viewport/Preview, and Physical Render-Target spaces.
    struct UICanvasMapping {
        bool IsValid = false;
        glm::vec2 ReferenceResolution{ 1920.0f, 1080.0f };
        UICanvasScaleMode ScaleMode = UICanvasScaleMode::ScaleWithScreenSize;
        float MatchWidthOrHeight = 0.5f;
        float DPIScale = 1.0f;

        glm::vec2 ViewportOrigin{ 0.0f, 0.0f };
        glm::vec2 ViewportSize{ 0.0f, 0.0f };
        glm::vec2 ContentOrigin{ 0.0f, 0.0f };
        glm::vec2 ContentSize{ 0.0f, 0.0f };

        glm::vec2 PhysicalSize{ 0.0f, 0.0f };
        glm::vec2 PhysicalContentOrigin{ 0.0f, 0.0f };
        glm::vec2 PhysicalContentSize{ 0.0f, 0.0f };

        glm::vec2 LogicalSize{ 0.0f, 0.0f };
        glm::vec2 LogicalToViewportScale2{ 0.0f, 0.0f };
        float LogicalToViewportScale = 0.0f;
        float LogicalToPhysicalScale = 0.0f;
        float EffectiveScale = 0.0f;

        KITE_API static UICanvasMapping Build(const UICanvasMappingDesc& desc);

        UIRect LogicalBounds() const noexcept { return { 0.0f, 0.0f, LogicalSize.x, LogicalSize.y }; }

        KITE_API glm::vec2 LogicalToViewport(const glm::vec2& logicalPoint) const noexcept;
        KITE_API glm::vec2 ViewportToLogical(const glm::vec2& viewportPoint) const noexcept;
        KITE_API glm::vec2 LogicalToPhysical(const glm::vec2& logicalPoint) const noexcept;
        KITE_API glm::vec2 PhysicalToLogical(const glm::vec2& physicalPoint) const noexcept;
        KITE_API glm::vec2 ViewportToPhysical(const glm::vec2& viewportPoint) const noexcept;
        KITE_API glm::vec2 PhysicalToViewport(const glm::vec2& physicalPoint) const noexcept;

        KITE_API UIRect LogicalRectToViewport(const UIRect& rect) const noexcept;
        KITE_API UIRect LogicalRectToPhysical(const UIRect& rect) const noexcept;
        KITE_API UIRect ClampPhysicalScissor(const UIRect& physicalRect) const noexcept;

        KITE_API bool ContainsViewportPoint(const glm::vec2& viewportPoint) const noexcept;
        KITE_API bool ContainsPhysicalPoint(const glm::vec2& physicalPoint) const noexcept;
    };

} // namespace Kite
