#pragma once
#include <Axle/UI/UITypes.hpp>
#include <glm/glm.hpp>

namespace Axle {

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

        static UICanvasMapping Build(const UICanvasMappingDesc& desc);

        UIRect LogicalBounds() const noexcept { return { 0.0f, 0.0f, LogicalSize.x, LogicalSize.y }; }

        glm::vec2 LogicalToViewport(const glm::vec2& logicalPoint) const noexcept;
        glm::vec2 ViewportToLogical(const glm::vec2& viewportPoint) const noexcept;
        glm::vec2 LogicalToPhysical(const glm::vec2& logicalPoint) const noexcept;
        glm::vec2 PhysicalToLogical(const glm::vec2& physicalPoint) const noexcept;
        glm::vec2 ViewportToPhysical(const glm::vec2& viewportPoint) const noexcept;
        glm::vec2 PhysicalToViewport(const glm::vec2& physicalPoint) const noexcept;

        UIRect LogicalRectToViewport(const UIRect& rect) const noexcept;
        UIRect LogicalRectToPhysical(const UIRect& rect) const noexcept;
        UIRect ClampPhysicalScissor(const UIRect& physicalRect) const noexcept;

        bool ContainsViewportPoint(const glm::vec2& viewportPoint) const noexcept;
        bool ContainsPhysicalPoint(const glm::vec2& physicalPoint) const noexcept;
    };

} // namespace Axle
