#include <Axle/UI/UICanvasMapping.hpp>
#include <algorithm>
#include <cmath>

namespace Axle {

    namespace {
        bool IsFinitePositive(float v) noexcept {
            return std::isfinite(v) && v > 0.0f;
        }

        bool IsFiniteVec2Positive(const glm::vec2& v) noexcept {
            return IsFinitePositive(v.x) && IsFinitePositive(v.y);
        }

        bool IsFiniteVec2(const glm::vec2& v) noexcept {
            return std::isfinite(v.x) && std::isfinite(v.y);
        }
    } // namespace

    UICanvasMapping UICanvasMapping::Build(const UICanvasMappingDesc& desc) {
        UICanvasMapping m;
        m.ScaleMode = desc.ScaleMode;
        m.MatchWidthOrHeight = std::isfinite(desc.MatchWidthOrHeight)
            ? std::clamp(desc.MatchWidthOrHeight, 0.0f, 1.0f)
            : 0.5f;
        m.ViewportOrigin = IsFiniteVec2(desc.ViewportOrigin) ? desc.ViewportOrigin : glm::vec2(0.0f);
        m.ContentOrigin = m.ViewportOrigin;

        if (!IsFiniteVec2Positive(desc.ReferenceResolution) || !IsFinitePositive(desc.DPIScale)) {
            return m;
        }
        m.ReferenceResolution = desc.ReferenceResolution;
        m.DPIScale = desc.DPIScale;

        const bool hasViewport = IsFiniteVec2Positive(desc.ViewportSize);
        const bool hasExplicitPhysical = IsFiniteVec2Positive(desc.PhysicalSize);
        if (!hasViewport) {
            return m;
        }

        m.ViewportSize = desc.ViewportSize;
        m.PhysicalSize = hasExplicitPhysical ? desc.PhysicalSize : (desc.ViewportSize * desc.DPIScale);
        if (!IsFiniteVec2Positive(m.PhysicalSize)) {
            return m;
        }

        const float refW = m.ReferenceResolution.x;
        const float refH = m.ReferenceResolution.y;

        switch (m.ScaleMode) {
            case UICanvasScaleMode::ScaleWithScreenSize: {
                const float sx = m.PhysicalSize.x / refW;
                const float sy = m.PhysicalSize.y / refH;
                const float effectiveScale = std::pow(sx, 1.0f - m.MatchWidthOrHeight) * std::pow(sy, m.MatchWidthOrHeight);
                if (!IsFinitePositive(effectiveScale)) return UICanvasMapping{};

                m.LogicalToPhysicalScale = effectiveScale;
                m.EffectiveScale = effectiveScale;
                m.LogicalSize = m.PhysicalSize / effectiveScale;
                m.ContentOrigin = m.ViewportOrigin;
                m.ContentSize = m.ViewportSize;
                m.PhysicalContentOrigin = { 0.0f, 0.0f };
                m.PhysicalContentSize = m.PhysicalSize;
                break;
            }
            case UICanvasScaleMode::ConstantPixelSize: {
                m.LogicalToPhysicalScale = m.DPIScale;
                m.EffectiveScale = m.DPIScale;
                m.LogicalSize = m.PhysicalSize / m.DPIScale;
                m.ContentOrigin = m.ViewportOrigin;
                m.ContentSize = m.ViewportSize;
                m.PhysicalContentOrigin = { 0.0f, 0.0f };
                m.PhysicalContentSize = m.PhysicalSize;
                break;
            }
            case UICanvasScaleMode::LetterboxFit: {
                const float vpScale = std::min(m.ViewportSize.x / refW, m.ViewportSize.y / refH);
                const float physScale = std::min(m.PhysicalSize.x / refW, m.PhysicalSize.y / refH);
                if (!IsFinitePositive(vpScale) || !IsFinitePositive(physScale)) return UICanvasMapping{};

                m.LogicalSize = m.ReferenceResolution;
                m.ContentSize = m.LogicalSize * vpScale;
                m.ContentOrigin = m.ViewportOrigin + (m.ViewportSize - m.ContentSize) * 0.5f;
                m.PhysicalContentSize = m.LogicalSize * physScale;
                m.PhysicalContentOrigin = (m.PhysicalSize - m.PhysicalContentSize) * 0.5f;
                m.LogicalToPhysicalScale = physScale;
                m.EffectiveScale = physScale;
                break;
            }
        }

        if (!IsFiniteVec2Positive(m.LogicalSize) || !IsFiniteVec2Positive(m.ContentSize)) {
            return UICanvasMapping{};
        }

        m.LogicalToViewportScale2 = {
            m.ContentSize.x / m.LogicalSize.x,
            m.ContentSize.y / m.LogicalSize.y
        };
        m.LogicalToViewportScale = std::min(m.LogicalToViewportScale2.x, m.LogicalToViewportScale2.y);
        m.IsValid = IsFinitePositive(m.LogicalToViewportScale) && IsFinitePositive(m.LogicalToPhysicalScale);
        if (!m.IsValid) {
            return UICanvasMapping{};
        }
        return m;
    }

    glm::vec2 UICanvasMapping::LogicalToViewport(const glm::vec2& logicalPoint) const noexcept {
        if (!IsValid) return ContentOrigin;
        return ContentOrigin + logicalPoint * LogicalToViewportScale2;
    }

    glm::vec2 UICanvasMapping::ViewportToLogical(const glm::vec2& viewportPoint) const noexcept {
        if (!IsValid || LogicalToViewportScale2.x <= 1e-6f || LogicalToViewportScale2.y <= 1e-6f) {
            return { 0.0f, 0.0f };
        }
        return (viewportPoint - ContentOrigin) / LogicalToViewportScale2;
    }

    glm::vec2 UICanvasMapping::LogicalToPhysical(const glm::vec2& logicalPoint) const noexcept {
        if (!IsValid) return { 0.0f, 0.0f };
        return PhysicalContentOrigin + logicalPoint * LogicalToPhysicalScale;
    }

    glm::vec2 UICanvasMapping::PhysicalToLogical(const glm::vec2& physicalPoint) const noexcept {
        if (!IsValid || LogicalToPhysicalScale <= 1e-6f) {
            return { 0.0f, 0.0f };
        }
        return (physicalPoint - PhysicalContentOrigin) / LogicalToPhysicalScale;
    }

    glm::vec2 UICanvasMapping::ViewportToPhysical(const glm::vec2& viewportPoint) const noexcept {
        return LogicalToPhysical(ViewportToLogical(viewportPoint));
    }

    glm::vec2 UICanvasMapping::PhysicalToViewport(const glm::vec2& physicalPoint) const noexcept {
        return LogicalToViewport(PhysicalToLogical(physicalPoint));
    }

    UIRect UICanvasMapping::LogicalRectToViewport(const UIRect& rect) const noexcept {
        if (!IsValid) return { ContentOrigin.x, ContentOrigin.y, 0.0f, 0.0f };
        const glm::vec2 tl = LogicalToViewport({ rect.X, rect.Y });
        return {
            tl.x,
            tl.y,
            std::max(0.0f, rect.Width) * LogicalToViewportScale2.x,
            std::max(0.0f, rect.Height) * LogicalToViewportScale2.y
        };
    }

    UIRect UICanvasMapping::LogicalRectToPhysical(const UIRect& rect) const noexcept {
        if (!IsValid) return {};
        const glm::vec2 tl = LogicalToPhysical({ rect.X, rect.Y });
        return {
            tl.x,
            tl.y,
            std::max(0.0f, rect.Width) * LogicalToPhysicalScale,
            std::max(0.0f, rect.Height) * LogicalToPhysicalScale
        };
    }

    UIRect UICanvasMapping::ClampPhysicalScissor(const UIRect& physicalRect) const noexcept {
        if (!IsValid) return {};
        const UIRect targetBounds{ 0.0f, 0.0f, PhysicalSize.x, PhysicalSize.y };
        return physicalRect.Intersect(targetBounds);
    }

    bool UICanvasMapping::ContainsViewportPoint(const glm::vec2& viewportPoint) const noexcept {
        if (!IsValid) return false;
        const UIRect contentRect{ ContentOrigin.x, ContentOrigin.y, ContentSize.x, ContentSize.y };
        return contentRect.Contains(viewportPoint);
    }

    bool UICanvasMapping::ContainsPhysicalPoint(const glm::vec2& physicalPoint) const noexcept {
        if (!IsValid) return false;
        const UIRect contentRect{ PhysicalContentOrigin.x, PhysicalContentOrigin.y, PhysicalContentSize.x, PhysicalContentSize.y };
        return contentRect.Contains(physicalPoint);
    }

} // namespace Axle
