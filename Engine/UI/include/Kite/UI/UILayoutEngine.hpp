#pragma once
#include <Kite/Export.hpp>
#include <Kite/UI/UICanvasMapping.hpp>
#include <Kite/UI/UIFont.hpp>
#include <Kite/UI/UIInstance.hpp>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite {

    /// @brief Deterministic two-pass RectTransform layout solver for Canvas2D node trees.
    class UILayoutEngine {
    public:
        KITE_API static glm::vec2 ClampSize(const glm::vec2& size, const glm::vec2& minSize, const glm::vec2& maxSize) noexcept;
        KITE_API static UIRect InsetRect(const UIRect& rect, const glm::vec4& insets) noexcept;
        KITE_API static UIRect ComputeAABBFromCorners(const glm::vec2 corners[4]) noexcept;
        KITE_API static glm::vec2 ResolvePivotScreenPos(const UIRect& rect, const glm::vec2& pivot) noexcept;
        KITE_API static void ComputeWorldCorners(const UIRect& rect, const RectTransform& transform, glm::vec2 outCorners[4]) noexcept;
        KITE_API static bool ContainsPointOBB(const UIRect& rect, const RectTransform& transform, const glm::vec2& logicalPoint) noexcept;
        KITE_API static glm::vec2 MeasureTextContent(std::string_view text, float fontSize, const std::shared_ptr<UIFont>& font);

        KITE_API static UIRect ArrangeNodeTransform(const RectTransform& transform,
                                           const glm::vec2& desiredSize,
                                           bool useDesiredX,
                                           bool useDesiredY,
                                           const glm::vec4& margin,
                                           const glm::vec2& minSize,
                                           const glm::vec2& maxSize,
                                           const UIRect& parentSlotRect) noexcept;

        KITE_API static void Solve(std::vector<UINodeInstance>& nodes,
                          UINodeUID rootUID,
                          const std::unordered_map<UINodeUID, size_t>& uidToIndex,
                          const UICanvasMapping& mapping,
                          const std::shared_ptr<UIFont>& defaultFont,
                          std::vector<size_t>& outDisplayOrder);
    };

} // namespace Kite
