#include <Kite/UI/UILayoutEngine.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

namespace Kite {

    namespace {
        float SafeNonNegative(float v) noexcept {
            return (std::isfinite(v) && v > 0.0f) ? v : 0.0f;
        }

        glm::vec2 SafeVec2NonNegative(const glm::vec2& v) noexcept {
            return { SafeNonNegative(v.x), SafeNonNegative(v.y) };
        }

        glm::vec4 SafeInsets(const glm::vec4& v) noexcept {
            return {
                std::isfinite(v.x) ? v.x : 0.0f,
                std::isfinite(v.y) ? v.y : 0.0f,
                std::isfinite(v.z) ? v.z : 0.0f,
                std::isfinite(v.w) ? v.w : 0.0f
            };
        }

        size_t FindNodeIndex(const std::unordered_map<UINodeUID, size_t>& uidToIndex,
                             const std::vector<UINodeInstance>& nodes,
                             UINodeUID uid) noexcept {
            const auto it = uidToIndex.find(uid);
            if (it == uidToIndex.end() || it->second >= nodes.size()) {
                return std::numeric_limits<size_t>::max();
            }
            return it->second;
        }

        glm::vec2 MeasureSubtree(std::vector<UINodeInstance>& nodes,
                                 const std::unordered_map<UINodeUID, size_t>& uidToIndex,
                                 size_t nodeIdx,
                                 const glm::vec2& logicalRootSize,
                                 const std::shared_ptr<UIFont>& defaultFont) {
            UINodeInstance& node = nodes[nodeIdx];
            if (!node.Visible) {
                node.DesiredSize = { 0.0f, 0.0f };
                return node.DesiredSize;
            }

            if (node.Type == UINodeType::Row || node.Type == UINodeType::Column) {
                float maxChildOuterW = 0.0f;
                float maxChildOuterH = 0.0f;
                float sumChildOuterW = 0.0f;
                float sumChildOuterH = 0.0f;
                int activeCount = 0;

                for (UINodeUID childUID : node.ChildUIDs) {
                    const size_t childIdx = FindNodeIndex(uidToIndex, nodes, childUID);
                    if (childIdx == std::numeric_limits<size_t>::max() || !nodes[childIdx].Visible) {
                        continue;
                    }
                    const glm::vec2 cSize = MeasureSubtree(nodes, uidToIndex, childIdx, logicalRootSize, defaultFont);
                    const glm::vec4 cMargin = SafeInsets(nodes[childIdx].Margin);
                    const float outerW = std::max(0.0f, cSize.x + cMargin.x + cMargin.z);
                    const float outerH = std::max(0.0f, cSize.y + cMargin.y + cMargin.w);
                    maxChildOuterW = std::max(maxChildOuterW, outerW);
                    maxChildOuterH = std::max(maxChildOuterH, outerH);
                    sumChildOuterW += outerW;
                    sumChildOuterH += outerH;
                    ++activeCount;
                }

                const glm::vec4 pad = SafeInsets(node.Padding);
                const float spacing = SafeNonNegative(node.Spacing);
                const float spacingTotal = (activeCount > 1) ? static_cast<float>(activeCount - 1) * spacing : 0.0f;

                glm::vec2 measured{ 0.0f, 0.0f };
                if (node.Type == UINodeType::Column) {
                    measured.x = pad.x + pad.z + maxChildOuterW;
                    measured.y = pad.y + pad.w + sumChildOuterH + spacingTotal;
                } else {
                    measured.x = pad.x + pad.z + sumChildOuterW + spacingTotal;
                    measured.y = pad.y + pad.w + maxChildOuterH;
                }

                if (!node.Transform.IsStretchedHorizontal() && node.Transform.SizeDelta.x > 0.0f) {
                    measured.x = std::max(measured.x, node.Transform.SizeDelta.x);
                }
                if (!node.Transform.IsStretchedVertical() && node.Transform.SizeDelta.y > 0.0f) {
                    measured.y = std::max(measured.y, node.Transform.SizeDelta.y);
                }

                node.DesiredSize = UILayoutEngine::ClampSize(measured, node.MinSize, node.MaxSize);
                return node.DesiredSize;
            }

            for (UINodeUID childUID : node.ChildUIDs) {
                const size_t childIdx = FindNodeIndex(uidToIndex, nodes, childUID);
                if (childIdx != std::numeric_limits<size_t>::max() && nodes[childIdx].Visible) {
                    MeasureSubtree(nodes, uidToIndex, childIdx, logicalRootSize, defaultFont);
                }
            }

            if (node.Type == UINodeType::Canvas) {
                node.DesiredSize = UILayoutEngine::ClampSize(SafeVec2NonNegative(logicalRootSize), node.MinSize, node.MaxSize);
                return node.DesiredSize;
            }

            if (node.Type == UINodeType::Text) {
                const auto& effectiveFont = node.ResolvedFont ? node.ResolvedFont : defaultFont;
                const glm::vec2 intrinsic = node.AutoSize
                    ? UILayoutEngine::MeasureTextContent(node.Text, node.FontSize, effectiveFont)
                    : glm::vec2(0.0f, 0.0f);
                const glm::vec2 base{
                    (!node.AutoSize || node.Transform.SizeDelta.x > 0.0f) ? SafeNonNegative(node.Transform.SizeDelta.x) : SafeNonNegative(intrinsic.x),
                    (!node.AutoSize || node.Transform.SizeDelta.y > 0.0f) ? SafeNonNegative(node.Transform.SizeDelta.y) : SafeNonNegative(intrinsic.y)
                };
                node.DesiredSize = UILayoutEngine::ClampSize(base, node.MinSize, node.MaxSize);
                return node.DesiredSize;
            }

            node.DesiredSize = UILayoutEngine::ClampSize(SafeVec2NonNegative(node.Transform.SizeDelta), node.MinSize, node.MaxSize);
            return node.DesiredSize;
        }

        void MarkHiddenSubtree(std::vector<UINodeInstance>& nodes,
                               const std::unordered_map<UINodeUID, size_t>& uidToIndex,
                               size_t nodeIdx,
                               bool parentEnabledInHierarchy) {
            UINodeInstance& node = nodes[nodeIdx];
            node.VisibleInHierarchy = false;
            node.EnabledInHierarchy = parentEnabledInHierarchy && node.Enabled;
            node.ComputedRect = {};
            node.EffectiveClipRect = {};
            node.HasClipRect = false;
            for (int i = 0; i < 4; ++i) node.WorldCorners[i] = { 0.0f, 0.0f };
            node.ScrollContentSize = { 0.0f, 0.0f };

            for (UINodeUID childUID : node.ChildUIDs) {
                const size_t childIdx = FindNodeIndex(uidToIndex, nodes, childUID);
                if (childIdx != std::numeric_limits<size_t>::max()) {
                    MarkHiddenSubtree(nodes, uidToIndex, childIdx, node.EnabledInHierarchy);
                }
            }
        }

        void ArrangeSubtree(std::vector<UINodeInstance>& nodes,
                            const std::unordered_map<UINodeUID, size_t>& uidToIndex,
                            size_t nodeIdx,
                            const UIRect& parentSlotRect,
                            bool isRoot,
                            bool parentVisibleInHierarchy,
                            bool parentEnabledInHierarchy,
                            bool parentHasClip,
                            const UIRect& parentClipRect) {
            UINodeInstance& node = nodes[nodeIdx];
            const bool visibleInHierarchy = parentVisibleInHierarchy && node.Visible;
            const bool enabledInHierarchy = parentEnabledInHierarchy && node.Enabled;

            if (!visibleInHierarchy) {
                MarkHiddenSubtree(nodes, uidToIndex, nodeIdx, parentEnabledInHierarchy);
                return;
            }

            node.VisibleInHierarchy = true;
            node.EnabledInHierarchy = enabledInHierarchy;
            node.HasClipRect = parentHasClip;
            node.EffectiveClipRect = parentClipRect;

            const bool isAutoText = (node.Type == UINodeType::Text && node.AutoSize);
            const bool useDesiredX = !isRoot && !node.Transform.IsStretchedHorizontal() &&
                (node.Type == UINodeType::Row || node.Type == UINodeType::Column || (isAutoText && node.Transform.SizeDelta.x <= 0.0f));
            const bool useDesiredY = !isRoot && !node.Transform.IsStretchedVertical() &&
                (node.Type == UINodeType::Row || node.Type == UINodeType::Column || (isAutoText && node.Transform.SizeDelta.y <= 0.0f));

            node.ComputedRect = UILayoutEngine::ArrangeNodeTransform(
                node.Transform,
                node.DesiredSize,
                useDesiredX,
                useDesiredY,
                node.Margin,
                node.MinSize,
                node.MaxSize,
                parentSlotRect);
            UILayoutEngine::ComputeWorldCorners(node.ComputedRect, node.Transform, node.WorldCorners);

            bool childHasClip = parentHasClip;
            UIRect childClipRect = parentClipRect;
            if (node.ClipChildren) {
                const UIRect selfClip = (std::abs(node.Transform.Rotation) < 1e-4f)
                    ? UILayoutEngine::ComputeAABBFromCorners(node.WorldCorners)
                    : node.ComputedRect;
                const UIRect cleanSelfClip{
                    selfClip.X,
                    selfClip.Y,
                    std::max(0.0f, selfClip.Width),
                    std::max(0.0f, selfClip.Height)
                };
                childClipRect = parentHasClip ? parentClipRect.Intersect(cleanSelfClip) : cleanSelfClip;
                childHasClip = true;
            }

            const UIRect contentRect = UILayoutEngine::InsetRect(node.ComputedRect, node.Padding);

            if (node.Type == UINodeType::Row || node.Type == UINodeType::Column) {
                const bool vertical = (node.Type == UINodeType::Column);
                const float spacing = SafeNonNegative(node.Spacing);
                float cursorX = contentRect.X;
                float cursorY = contentRect.Y;

                for (UINodeUID childUID : node.ChildUIDs) {
                    const size_t childIdx = FindNodeIndex(uidToIndex, nodes, childUID);
                    if (childIdx == std::numeric_limits<size_t>::max()) continue;

                    const UINodeInstance& childConst = nodes[childIdx];
                    if (!childConst.Visible) {
                        MarkHiddenSubtree(nodes, uidToIndex, childIdx, enabledInHierarchy);
                        continue;
                    }

                    const glm::vec4 cMargin = SafeInsets(childConst.Margin);
                    const float outerW = std::max(0.0f, childConst.DesiredSize.x + cMargin.x + cMargin.z);
                    const float outerH = std::max(0.0f, childConst.DesiredSize.y + cMargin.y + cMargin.w);
                    const float slotW = (vertical && childConst.Transform.IsStretchedHorizontal()) ? contentRect.Width : outerW;
                    const float slotH = (!vertical && childConst.Transform.IsStretchedVertical()) ? contentRect.Height : outerH;

                    const UIRect slotRect{ cursorX, cursorY, std::max(0.0f, slotW), std::max(0.0f, slotH) };
                    ArrangeSubtree(nodes, uidToIndex, childIdx, slotRect, false,
                                   true, enabledInHierarchy, childHasClip, childClipRect);

                    if (vertical) cursorY += outerH + spacing;
                    else cursorX += outerW + spacing;
                }
                return;
            }

            if (node.Type == UINodeType::ScrollView) {
                float maxRight = 0.0f;
                float maxBottom = 0.0f;

                for (UINodeUID childUID : node.ChildUIDs) {
                    const size_t childIdx = FindNodeIndex(uidToIndex, nodes, childUID);
                    if (childIdx == std::numeric_limits<size_t>::max()) continue;
                    ArrangeSubtree(nodes, uidToIndex, childIdx, contentRect, false,
                                   true, enabledInHierarchy, childHasClip, childClipRect);
                    const UINodeInstance& child = nodes[childIdx];
                    if (child.VisibleInHierarchy) {
                        const glm::vec4 cMargin = SafeInsets(child.Margin);
                        maxRight = std::max(maxRight, (child.ComputedRect.X + child.ComputedRect.Width + std::max(0.0f, cMargin.z)) - contentRect.X);
                        maxBottom = std::max(maxBottom, (child.ComputedRect.Y + child.ComputedRect.Height + std::max(0.0f, cMargin.w)) - contentRect.Y);
                    }
                }

                node.ScrollContentSize = { std::max(0.0f, maxRight), std::max(0.0f, maxBottom) };
                const float maxScrollX = node.HorizontalScroll
                    ? std::max(0.0f, node.ScrollContentSize.x - contentRect.Width)
                    : 0.0f;
                const float maxScrollY = node.VerticalScroll
                    ? std::max(0.0f, node.ScrollContentSize.y - contentRect.Height)
                    : 0.0f;
                node.ScrollOffset.x = std::isfinite(node.ScrollOffset.x) ? std::clamp(node.ScrollOffset.x, 0.0f, maxScrollX) : 0.0f;
                node.ScrollOffset.y = std::isfinite(node.ScrollOffset.y) ? std::clamp(node.ScrollOffset.y, 0.0f, maxScrollY) : 0.0f;

                if (std::abs(node.ScrollOffset.x) > 1e-4f || std::abs(node.ScrollOffset.y) > 1e-4f) {
                    const UIRect scrolledRect{
                        contentRect.X - node.ScrollOffset.x,
                        contentRect.Y - node.ScrollOffset.y,
                        contentRect.Width,
                        contentRect.Height
                    };
                    for (UINodeUID childUID : node.ChildUIDs) {
                        const size_t childIdx = FindNodeIndex(uidToIndex, nodes, childUID);
                        if (childIdx == std::numeric_limits<size_t>::max()) continue;
                        ArrangeSubtree(nodes, uidToIndex, childIdx, scrolledRect, false,
                                       true, enabledInHierarchy, childHasClip, childClipRect);
                    }
                }
                return;
            }

            node.ScrollContentSize = { 0.0f, 0.0f };
            for (UINodeUID childUID : node.ChildUIDs) {
                const size_t childIdx = FindNodeIndex(uidToIndex, nodes, childUID);
                if (childIdx != std::numeric_limits<size_t>::max()) {
                    ArrangeSubtree(nodes, uidToIndex, childIdx, contentRect, false,
                                   true, enabledInHierarchy, childHasClip, childClipRect);
                }
            }
        }

        void BuildDisplayOrderRecursive(std::vector<UINodeInstance>& nodes,
                                        const std::unordered_map<UINodeUID, size_t>& uidToIndex,
                                        size_t nodeIdx,
                                        std::vector<size_t>& outDisplayOrder) {
            if (!nodes[nodeIdx].VisibleInHierarchy) return;

            nodes[nodeIdx].DisplayOrder = static_cast<uint32_t>(outDisplayOrder.size());
            outDisplayOrder.push_back(nodeIdx);

            std::vector<size_t> orderedChildren;
            orderedChildren.reserve(nodes[nodeIdx].ChildUIDs.size());
            for (UINodeUID childUID : nodes[nodeIdx].ChildUIDs) {
                const size_t childIdx = FindNodeIndex(uidToIndex, nodes, childUID);
                if (childIdx != std::numeric_limits<size_t>::max() && nodes[childIdx].VisibleInHierarchy) {
                    orderedChildren.push_back(childIdx);
                }
            }

            std::stable_sort(orderedChildren.begin(), orderedChildren.end(),
                             [&](size_t a, size_t b) { return nodes[a].ZIndex < nodes[b].ZIndex; });

            for (size_t childIdx : orderedChildren) {
                BuildDisplayOrderRecursive(nodes, uidToIndex, childIdx, outDisplayOrder);
            }
        }
    } // namespace

    glm::vec2 UILayoutEngine::ClampSize(const glm::vec2& size, const glm::vec2& minSize, const glm::vec2& maxSize) noexcept {
        float minW = SafeNonNegative(minSize.x);
        float minH = SafeNonNegative(minSize.y);
        float w = std::max(SafeNonNegative(size.x), minW);
        float h = std::max(SafeNonNegative(size.y), minH);

        if (std::isfinite(maxSize.x) && maxSize.x > 0.0f) {
            w = std::min(w, std::max(minW, maxSize.x));
        }
        if (std::isfinite(maxSize.y) && maxSize.y > 0.0f) {
            h = std::min(h, std::max(minH, maxSize.y));
        }
        return { w, h };
    }

    UIRect UILayoutEngine::InsetRect(const UIRect& rect, const glm::vec4& insets) noexcept {
        const glm::vec4 safe = SafeInsets(insets);
        const float x = (std::isfinite(rect.X) ? rect.X : 0.0f) + safe.x;
        const float y = (std::isfinite(rect.Y) ? rect.Y : 0.0f) + safe.y;
        const float w = std::max(0.0f, SafeNonNegative(rect.Width) - safe.x - safe.z);
        const float h = std::max(0.0f, SafeNonNegative(rect.Height) - safe.y - safe.w);
        return { x, y, w, h };
    }

    UIRect UILayoutEngine::ComputeAABBFromCorners(const glm::vec2 corners[4]) noexcept {
        float minX = corners[0].x;
        float maxX = corners[0].x;
        float minY = corners[0].y;
        float maxY = corners[0].y;
        for (int i = 1; i < 4; ++i) {
            minX = std::min(minX, corners[i].x);
            maxX = std::max(maxX, corners[i].x);
            minY = std::min(minY, corners[i].y);
            maxY = std::max(maxY, corners[i].y);
        }
        return { minX, minY, std::max(0.0f, maxX - minX), std::max(0.0f, maxY - minY) };
    }

    glm::vec2 UILayoutEngine::ResolvePivotScreenPos(const UIRect& rect, const glm::vec2& pivot) noexcept {
        return {
            rect.X + pivot.x * rect.Width,
            rect.Y + pivot.y * rect.Height
        };
    }

    void UILayoutEngine::ComputeWorldCorners(const UIRect& rect, const RectTransform& transform, glm::vec2 outCorners[4]) noexcept {
        const glm::vec2 p0(rect.X, rect.Y);
        const glm::vec2 p1(rect.X + rect.Width, rect.Y);
        const glm::vec2 p2(rect.X + rect.Width, rect.Y + rect.Height);
        const glm::vec2 p3(rect.X, rect.Y + rect.Height);

        if (std::abs(transform.Rotation) < 1e-4f &&
            std::abs(transform.Scale.x - 1.0f) < 1e-4f &&
            std::abs(transform.Scale.y - 1.0f) < 1e-4f) {
            outCorners[0] = p0;
            outCorners[1] = p1;
            outCorners[2] = p2;
            outCorners[3] = p3;
            return;
        }

        const glm::vec2 pivotPos = ResolvePivotScreenPos(rect, transform.Pivot);
        const float rad = glm::radians(transform.Rotation);
        const float cosA = std::cos(rad);
        const float sinA = std::sin(rad);

        auto xform = [&](const glm::vec2& pt) -> glm::vec2 {
            const glm::vec2 d = (pt - pivotPos) * transform.Scale;
            return pivotPos + glm::vec2(d.x * cosA - d.y * sinA, d.x * sinA + d.y * cosA);
        };

        outCorners[0] = xform(p0);
        outCorners[1] = xform(p1);
        outCorners[2] = xform(p2);
        outCorners[3] = xform(p3);
    }

    bool UILayoutEngine::ContainsPointOBB(const UIRect& rect, const RectTransform& transform, const glm::vec2& logicalPoint) noexcept {
        if (!std::isfinite(logicalPoint.x) || !std::isfinite(logicalPoint.y) ||
            rect.Width <= 0.0f || rect.Height <= 0.0f ||
            std::abs(transform.Scale.x) <= 1e-6f || std::abs(transform.Scale.y) <= 1e-6f) {
            return false;
        }

        if (std::abs(transform.Rotation) < 1e-4f &&
            std::abs(transform.Scale.x - 1.0f) < 1e-4f &&
            std::abs(transform.Scale.y - 1.0f) < 1e-4f) {
            return rect.Contains(logicalPoint);
        }

        const glm::vec2 pivotPos = ResolvePivotScreenPos(rect, transform.Pivot);
        const glm::vec2 d = logicalPoint - pivotPos;
        const float rad = glm::radians(transform.Rotation);
        const float cosA = std::cos(rad);
        const float sinA = std::sin(rad);
        const glm::vec2 unrotated(d.x * cosA + d.y * sinA, -d.x * sinA + d.y * cosA);
        const glm::vec2 local = pivotPos + glm::vec2(unrotated.x / transform.Scale.x, unrotated.y / transform.Scale.y);
        return rect.Contains(local);
    }

    glm::vec2 UILayoutEngine::MeasureTextContent(std::string_view text, float fontSize, const std::shared_ptr<UIFont>& font) {
        const float safeFontSize = SafeNonNegative(fontSize);
        if (text.empty()) {
            return { 0.0f, safeFontSize * 1.25f };
        }
        if (font) {
            return font->MeasureText(std::string(text), safeFontSize);
        }
        return { static_cast<float>(text.size()) * safeFontSize * 0.58f, safeFontSize * 1.25f };
    }

    UIRect UILayoutEngine::ArrangeNodeTransform(const RectTransform& transform,
                                                const glm::vec2& desiredSize,
                                                bool useDesiredX,
                                                bool useDesiredY,
                                                const glm::vec4& margin,
                                                const glm::vec2& minSize,
                                                const glm::vec2& maxSize,
                                                const UIRect& parentSlotRect) noexcept {
        const UIRect effectiveParent = InsetRect(parentSlotRect, margin);
        RectTransform resolved = transform;
        if (useDesiredX) resolved.SizeDelta.x = desiredSize.x;
        if (useDesiredY) resolved.SizeDelta.y = desiredSize.y;

        const UIRect rawRect = resolved.ComputeRect(effectiveParent);
        const glm::vec2 clampedSize = ClampSize({ rawRect.Width, rawRect.Height }, minSize, maxSize);
        const glm::vec2 pivotScreen = resolved.GetPivotScreenPos(effectiveParent);

        return UIRect{
            pivotScreen.x - resolved.Pivot.x * clampedSize.x,
            pivotScreen.y - resolved.Pivot.y * clampedSize.y,
            clampedSize.x,
            clampedSize.y
        };
    }

    void UILayoutEngine::Solve(std::vector<UINodeInstance>& nodes,
                               UINodeUID rootUID,
                               const std::unordered_map<UINodeUID, size_t>& uidToIndex,
                               const UICanvasMapping& mapping,
                               const std::shared_ptr<UIFont>& defaultFont,
                               std::vector<size_t>& outDisplayOrder) {
        outDisplayOrder.clear();
        const size_t rootIdx = FindNodeIndex(uidToIndex, nodes, rootUID);
        if (rootIdx == std::numeric_limits<size_t>::max() || !mapping.IsValid) {
            for (auto& node : nodes) {
                node.DesiredSize = { 0.0f, 0.0f };
                node.ComputedRect = {};
                node.EffectiveClipRect = {};
                node.HasClipRect = false;
                node.VisibleInHierarchy = false;
                node.EnabledInHierarchy = false;
                node.DisplayOrder = 0;
                for (int i = 0; i < 4; ++i) node.WorldCorners[i] = { 0.0f, 0.0f };
                node.ScrollContentSize = { 0.0f, 0.0f };
            }
            return;
        }

        // Pass 1: Bottom-up Measure
        MeasureSubtree(nodes, uidToIndex, rootIdx, mapping.LogicalSize, defaultFont);

        // Pass 2: Top-down Arrange + Hierarchy Clip/Visibility + Scroll Clamping + OBB Corners
        ArrangeSubtree(nodes,
                       uidToIndex,
                       rootIdx,
                       mapping.LogicalBounds(),
                       true,
                       true,
                       true,
                       false,
                       UIRect{});

        // Pass 3: Deterministic Hierarchical Z-Order Display List
        outDisplayOrder.reserve(nodes.size());
        BuildDisplayOrderRecursive(nodes, uidToIndex, rootIdx, outDisplayOrder);
    }

} // namespace Kite
