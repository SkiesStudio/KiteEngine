#include <Axle/UI/UIInstance.hpp>
#include <Axle/UI/UINode.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <type_traits>

namespace Axle {

    namespace {
        UIRect ArrangeNodeRect(const UINodeInstance& node, const UIRect& parentRect) {
            if (node.UseRectTransform) {
                return node.Transform.ComputeRect(parentRect);
            }
            float w = (node.DesiredSize.x > 0.0f) ? node.DesiredSize.x : node.Size.x;
            float h = (node.DesiredSize.y > 0.0f) ? node.DesiredSize.y : node.Size.y;
            float x = parentRect.X + node.Position.x + node.Margin.x;
            float y = parentRect.Y + node.Position.y + node.Margin.y;
            switch (node.Anchor) {
                case UIAnchor::TopLeft:
                    break;
                case UIAnchor::TopCenter:
                    x = parentRect.X + (parentRect.Width - w) * 0.5f + node.Position.x;
                    y = parentRect.Y + node.Position.y + node.Margin.y;
                    break;
                case UIAnchor::TopRight:
                    x = parentRect.X + parentRect.Width - w - node.Margin.z + node.Position.x;
                    y = parentRect.Y + node.Position.y + node.Margin.y;
                    break;
                case UIAnchor::CenterLeft:
                    x = parentRect.X + node.Position.x + node.Margin.x;
                    y = parentRect.Y + (parentRect.Height - h) * 0.5f + node.Position.y;
                    break;
                case UIAnchor::Center:
                    x = parentRect.X + (parentRect.Width - w) * 0.5f + node.Position.x;
                    y = parentRect.Y + (parentRect.Height - h) * 0.5f + node.Position.y;
                    break;
                case UIAnchor::CenterRight:
                    x = parentRect.X + parentRect.Width - w - node.Margin.z + node.Position.x;
                    y = parentRect.Y + (parentRect.Height - h) * 0.5f + node.Position.y;
                    break;
                case UIAnchor::BottomLeft:
                    x = parentRect.X + node.Position.x + node.Margin.x;
                    y = parentRect.Y + parentRect.Height - h - node.Margin.w + node.Position.y;
                    break;
                case UIAnchor::BottomCenter:
                    x = parentRect.X + (parentRect.Width - w) * 0.5f + node.Position.x;
                    y = parentRect.Y + parentRect.Height - h - node.Margin.w + node.Position.y;
                    break;
                case UIAnchor::BottomRight:
                    x = parentRect.X + parentRect.Width - w - node.Margin.z + node.Position.x;
                    y = parentRect.Y + parentRect.Height - h - node.Margin.w + node.Position.y;
                    break;
                case UIAnchor::TopStretch:
                    x = parentRect.X + node.Margin.x;
                    y = parentRect.Y + node.Position.y + node.Margin.y;
                    w = std::max(0.0f, parentRect.Width - node.Margin.x - node.Margin.z);
                    break;
                case UIAnchor::BottomStretch:
                    x = parentRect.X + node.Margin.x;
                    y = parentRect.Y + parentRect.Height - h - node.Margin.w + node.Position.y;
                    w = std::max(0.0f, parentRect.Width - node.Margin.x - node.Margin.z);
                    break;
                case UIAnchor::StretchAll:
                    x = parentRect.X + node.Margin.x;
                    y = parentRect.Y + node.Margin.y;
                    w = std::max(0.0f, parentRect.Width - node.Margin.x - node.Margin.z);
                    h = std::max(0.0f, parentRect.Height - node.Margin.y - node.Margin.w);
                    break;
            }
            return UIRect{ x, y, w, h };
        }

        void ApplyBoundProperty(UINodeInstance& node, std::string_view propName, const UIDataValue& value) {
            if (propName == "visible") {
                if (const auto* b = std::get_if<bool>(&value)) node.Visible = *b;
                else if (const auto* i = std::get_if<int32_t>(&value)) node.Visible = (*i != 0);
                else if (const auto* f = std::get_if<float>(&value)) node.Visible = (*f != 0.0f);
                else if (const auto* s = std::get_if<std::string>(&value)) node.Visible = (*s == "true" || *s == "1");
                return;
            }
            if (propName == "enabled") {
                if (const auto* b = std::get_if<bool>(&value)) node.Enabled = *b;
                else if (const auto* i = std::get_if<int32_t>(&value)) node.Enabled = (*i != 0);
                return;
            }
            if (propName == "text") {
                if (const auto* s = std::get_if<std::string>(&value)) node.Text = *s;
                else if (const auto* i = std::get_if<int32_t>(&value)) node.Text = std::to_string(*i);
                else if (const auto* f = std::get_if<float>(&value)) {
                    char buf[32]; snprintf(buf, sizeof(buf), "%.1f", *f); node.Text = buf;
                } else if (const auto* b = std::get_if<bool>(&value)) node.Text = *b ? "true" : "false";
                return;
            }
            if (propName == "value") {
                float v = 0.0f;
                if (const auto* f = std::get_if<float>(&value)) v = *f;
                else if (const auto* i = std::get_if<int32_t>(&value)) v = static_cast<float>(*i);
                else if (const auto* b = std::get_if<bool>(&value)) v = *b ? 1.0f : 0.0f;
                node.ProgressValue = std::clamp(v, 0.0f, 1.0f);
                node.GaugeValue = std::clamp(v, 0.0f, 1.0f);
                return;
            }
            if (propName == "color" || propName == "backgroundColor" || propName == "fillColor" || propName == "tintColor") {
                glm::vec4 col(1.0f);
                if (const auto* v = std::get_if<glm::vec4>(&value)) col = *v;
                else if (const auto* s = std::get_if<std::string>(&value)) col = UINode::ParseHexColor(*s);
                if (propName == "fillColor") node.FillColor = col;
                else if (propName == "backgroundColor") {
                    node.Style.BackgroundColor = col;
                    node.BackgroundColor = col;
                } else if (propName == "tintColor") {
                    node.TintColor = col;
                } else {
                    node.Style.BackgroundColor = col;
                    node.TextColor = col;
                    node.GaugeColor = col;
                    node.NormalColor = col;
                }
            }
        }
    } // namespace

    UIInstance::UIInstance() {
        m_DefaultFont = std::make_shared<UIFont>();
    }

    UIInstance::UIInstance(std::shared_ptr<const UIDocumentDef> definition)
        : UIInstance() {
        SetDefinition(std::move(definition));
    }

    void UIInstance::SetDefinition(std::shared_ptr<const UIDocumentDef> definition) {
        m_Definition = std::move(definition);
        RebuildFromDefinition();
    }

    std::shared_ptr<UIInstance> UIInstance::Clone() const {
        auto copy = std::make_shared<UIInstance>(m_Definition);
        copy->SetDefaultFont(m_DefaultFont);
        return copy;
    }

    void UIInstance::RebuildFromDefinition() {
        m_RootUID = kInvalidNodeUID;
        m_Nodes.clear();
        m_UIDToIndex.clear();
        m_IDToIndex.clear();
        m_BindingStates.clear();
        m_CapturedNodeUID = kInvalidNodeUID;
        m_FocusedNodeUID = kInvalidNodeUID;
        m_LayoutDirty = true;

        if (!m_Definition) return;

        m_RootUID = m_Definition->RootUID;
        m_Nodes.reserve(m_Definition->Nodes.size());
        for (size_t i = 0; i < m_Definition->Nodes.size(); ++i) {
            const UINodeDef& src = m_Definition->Nodes[i];
            UINodeInstance dst;
            dst.UID = src.UID;
            dst.Type = src.Type;
            dst.ID = src.ID;
            dst.ParentUID = src.ParentUID;
            dst.ChildUIDs = src.ChildUIDs;
            dst.Visible = src.Visible;
            dst.Enabled = src.Enabled;
            dst.RaycastTarget = src.RaycastTarget;
            dst.ClipChildren = src.ClipChildren;
            dst.ZIndex = src.ZIndex;
            dst.UseRectTransform = src.UseRectTransform;
            dst.Anchor = src.Anchor;
            dst.Position = src.Position;
            dst.Size = src.Size;
            dst.Margin = src.Margin;
            dst.Padding = src.Padding;
            dst.MinSize = src.MinSize;
            dst.MaxSize = src.MaxSize;
            dst.Transform = src.Transform;
            dst.ReferenceResolution = src.ReferenceResolution;
            dst.ScaleMode = src.ScaleMode;
            dst.MatchWidthOrHeight = src.MatchWidthOrHeight;
            dst.Style = src.Style;
            dst.Text = src.Text;
            dst.FontPath = src.FontPath;
            dst.FontSize = src.FontSize;
            dst.TextColor = src.TextColor;
            dst.AutoSize = src.AutoSize;
            dst.TextAlign = src.TextAlign;
            dst.TexturePath = src.TexturePath;
            dst.TintColor = src.TintColor;
            dst.NormalColor = src.NormalColor;
            dst.HoverColor = src.HoverColor;
            dst.PressedColor = src.PressedColor;
            dst.DisabledColor = src.DisabledColor;
            dst.OnClickAction = src.OnClickAction;
            dst.NavUp = src.NavUp;
            dst.NavDown = src.NavDown;
            dst.NavLeft = src.NavLeft;
            dst.NavRight = src.NavRight;
            dst.ProgressValue = src.ProgressValue;
            dst.FillColor = src.FillColor;
            dst.BackgroundColor = src.BackgroundColor;
            dst.CornerRadius = src.CornerRadius;
            dst.GaugeValue = src.GaugeValue;
            dst.StartAngle = src.StartAngle;
            dst.EndAngle = src.EndAngle;
            dst.Thickness = src.Thickness;
            dst.GaugeColor = src.GaugeColor;
            dst.TrackColor = src.TrackColor;
            dst.ShowTicks = src.ShowTicks;
            dst.TickCount = src.TickCount;
            dst.ThresholdValue = src.ThresholdValue;
            dst.ThresholdColor = src.ThresholdColor;
            dst.Spacing = src.Spacing;
            dst.HorizontalScroll = src.HorizontalScroll;
            dst.VerticalScroll = src.VerticalScroll;
            dst.ShowScrollbar = src.ShowScrollbar;
            dst.ScrollSensitivity = src.ScrollSensitivity;

            m_UIDToIndex[dst.UID] = i;
            if (!dst.ID.empty()) {
                m_IDToIndex[dst.ID] = i;
            }
            m_Nodes.push_back(std::move(dst));
        }

        m_BindingStates.reserve(m_Definition->Bindings.size());
        for (const auto& binding : m_Definition->Bindings) {
            m_BindingStates.push_back(BindingRuntimeState{ binding, {}, false });
        }
    }

    UINodeInstance* UIInstance::FindNode(UINodeUID uid) {
        const auto it = m_UIDToIndex.find(uid);
        return (it != m_UIDToIndex.end()) ? &m_Nodes[it->second] : nullptr;
    }

    const UINodeInstance* UIInstance::FindNode(UINodeUID uid) const {
        const auto it = m_UIDToIndex.find(uid);
        return (it != m_UIDToIndex.end()) ? &m_Nodes[it->second] : nullptr;
    }

    UINodeInstance* UIInstance::FindNodeByID(std::string_view id) {
        if (id.empty()) return nullptr;
        const auto it = m_IDToIndex.find(std::string(id));
        return (it != m_IDToIndex.end()) ? &m_Nodes[it->second] : nullptr;
    }

    const UINodeInstance* UIInstance::FindNodeByID(std::string_view id) const {
        if (id.empty()) return nullptr;
        const auto it = m_IDToIndex.find(std::string(id));
        return (it != m_IDToIndex.end()) ? &m_Nodes[it->second] : nullptr;
    }

    void UIInstance::ClearInteractionState() {
        m_CapturedNodeUID = kInvalidNodeUID;
        m_FocusedNodeUID = kInvalidNodeUID;
        for (auto& node : m_Nodes) {
            node.IsHovered = false;
            node.IsPressed = false;
            node.IsFocused = false;
        }
    }

    glm::vec2 UIInstance::MeasureRecursive(UINodeInstance& node) {
        if (node.Type == UINodeType::Row || node.Type == UINodeType::Column) {
            float maxChildW = 0.0f, maxChildH = 0.0f;
            float sumChildW = 0.0f, sumChildH = 0.0f;
            int activeCount = 0;
            for (UINodeUID childUID : node.ChildUIDs) {
                if (auto* child = FindNode(childUID); child && child->Visible) {
                    const glm::vec2 cSize = MeasureRecursive(*child);
                    maxChildW = std::max(maxChildW, cSize.x);
                    maxChildH = std::max(maxChildH, cSize.y);
                    sumChildW += cSize.x;
                    sumChildH += cSize.y;
                    ++activeCount;
                }
            }
            const float spacingTotal = (activeCount > 1) ? static_cast<float>(activeCount - 1) * node.Spacing : 0.0f;
            if (node.Type == UINodeType::Column) {
                node.DesiredSize.x = node.Padding.x + node.Padding.z + maxChildW;
                node.DesiredSize.y = node.Padding.y + node.Padding.w + sumChildH + spacingTotal;
            } else {
                node.DesiredSize.x = node.Padding.x + node.Padding.z + sumChildW + spacingTotal;
                node.DesiredSize.y = node.Padding.y + node.Padding.w + maxChildH;
            }
            if (node.Size.x > 0.0f) node.DesiredSize.x = std::max(node.DesiredSize.x, node.Size.x);
            if (node.Size.y > 0.0f) node.DesiredSize.y = std::max(node.DesiredSize.y, node.Size.y);
            return node.DesiredSize;
        }

        if (node.Type == UINodeType::Text) {
            if (node.AutoSize && m_DefaultFont) {
                node.DesiredSize = m_DefaultFont->MeasureText(node.Text, node.FontSize);
            } else if (node.AutoSize && !node.Text.empty()) {
                node.DesiredSize = glm::vec2(static_cast<float>(node.Text.length()) * node.FontSize * 0.58f, node.FontSize * 1.25f);
            } else {
                node.DesiredSize = node.Size;
            }
            if (node.Size.x > 0.0f) node.DesiredSize.x = node.Size.x;
            if (node.Size.y > 0.0f) node.DesiredSize.y = node.Size.y;
        } else {
            node.DesiredSize = node.Size;
        }

        for (UINodeUID childUID : node.ChildUIDs) {
            if (auto* child = FindNode(childUID); child && child->Visible) {
                MeasureRecursive(*child);
            }
        }
        return node.DesiredSize;
    }

    void UIInstance::ArrangeRecursive(UINodeInstance& node, const UIRect& parentRect) {
        node.ComputedRect = ArrangeNodeRect(node, parentRect);
        if (node.Type == UINodeType::Row || node.Type == UINodeType::Column) {
            float currentX = node.ComputedRect.X + node.Padding.x;
            float currentY = node.ComputedRect.Y + node.Padding.y;
            for (UINodeUID childUID : node.ChildUIDs) {
                auto* child = FindNode(childUID);
                if (!child || !child->Visible) continue;
                const float cw = (child->DesiredSize.x > 0.0f) ? child->DesiredSize.x : child->Size.x;
                const float ch = (child->DesiredSize.y > 0.0f) ? child->DesiredSize.y : child->Size.y;
                ArrangeRecursive(*child, UIRect{ currentX, currentY, cw, ch });
                if (node.Type == UINodeType::Column) currentY += ch + node.Spacing;
                else currentX += cw + node.Spacing;
            }
            return;
        }
        for (UINodeUID childUID : node.ChildUIDs) {
            if (auto* child = FindNode(childUID); child && child->Visible) {
                ArrangeRecursive(*child, node.ComputedRect);
            }
        }
    }

    void UIInstance::UpdateLayout(const glm::vec2& viewportSize, bool force) {
        auto* root = FindNode(m_RootUID);
        if (!root) return;
        if (!m_LayoutDirty && !force && viewportSize == m_LastLayoutViewportSize) {
            return;
        }
        const float refW = (root->ReferenceResolution.x > 0.0f) ? root->ReferenceResolution.x : 1920.0f;
        const float refH = (root->ReferenceResolution.y > 0.0f) ? root->ReferenceResolution.y : 1080.0f;
        m_ComputedDPIScale = std::min(viewportSize.x / refW, viewportSize.y / refH);
        if (m_ComputedDPIScale <= 0.0f) m_ComputedDPIScale = 1.0f;

        MeasureRecursive(*root);
        ArrangeRecursive(*root, UIRect{ 0.0f, 0.0f, refW, refH });
        m_LayoutDirty = false;
        m_LastLayoutViewportSize = viewportSize;
    }

    void UIInstance::Render(Canvas2D& canvas) {
        if (const auto* root = FindNode(m_RootUID)) {
            RenderRecursive(*root, canvas);
        }
    }

    void UIInstance::RenderRecursive(const UINodeInstance& node, Canvas2D& canvas) {
        if (!node.Visible) return;
        switch (node.Type) {
            case UINodeType::Panel:
                canvas.DrawRect(node.ComputedRect, node.Style);
                break;
            case UINodeType::Button: {
                UIStyle style = node.Style;
                if (!node.Enabled) style.BackgroundColor = node.DisabledColor;
                else if (node.IsPressed) style.BackgroundColor = node.PressedColor;
                else if (node.IsHovered || node.IsFocused) style.BackgroundColor = node.HoverColor;
                else style.BackgroundColor = node.NormalColor;
                canvas.DrawRect(node.ComputedRect, style);
                break;
            }
            case UINodeType::Text:
                if (!node.Text.empty() && m_DefaultFont) {
                    canvas.DrawTextString(node.Text, m_DefaultFont, node.ComputedRect, node.FontSize, node.TextColor);
                }
                break;
            case UINodeType::Image:
                if (!node.TexturePath.empty()) canvas.DrawImage(node.ComputedRect, node.TexturePath, node.TintColor);
                else canvas.DrawSprite(node.ComputedRect, node.BindlessTextureIndex, node.TintColor);
                break;
            case UINodeType::ProgressBar: {
                canvas.DrawRect(node.ComputedRect, UIStyle{ node.BackgroundColor, glm::vec4(0.0f), node.CornerRadius, 0.0f });
                const float fillW = node.ComputedRect.Width * std::clamp(node.ProgressValue, 0.0f, 1.0f);
                if (fillW > 0.0f) {
                    canvas.DrawRect(UIRect{ node.ComputedRect.X, node.ComputedRect.Y, fillW, node.ComputedRect.Height },
                                    UIStyle{ node.FillColor, glm::vec4(0.0f), node.CornerRadius, 0.0f });
                }
                break;
            }
            case UINodeType::RadialGauge: {
                const float clamped = std::clamp(node.GaugeValue, 0.0f, 1.0f);
                const glm::vec4 activeColor = (node.ThresholdValue < 1.0f && clamped >= node.ThresholdValue)
                    ? node.ThresholdColor : node.GaugeColor;
                canvas.DrawRadialArc(node.ComputedRect, node.StartAngle, node.EndAngle, clamped, node.Thickness, activeColor, node.TrackColor);
                break;
            }
            case UINodeType::Canvas:
            case UINodeType::Row:
            case UINodeType::Column:
            case UINodeType::ScrollView:
                break;
        }
        for (UINodeUID childUID : node.ChildUIDs) {
            if (const auto* child = FindNode(childUID)) {
                RenderRecursive(*child, canvas);
            }
        }
    }

    void UIInstance::EvaluateBindings(const UIDataContext& context) {
        for (auto& state : m_BindingStates) {
            UINodeInstance* target = FindNode(state.Def.TargetNodeUID);
            if (!target) continue;
            const UIDataValue* val = context.Get(state.Def.SourceKey);
            if (!val) continue;
            if (state.HasEvaluated && (*val == state.LastValue)) continue;

            state.LastValue = *val;
            state.HasEvaluated = true;

            if (state.Def.Type == UIBindingType::Direct) {
                ApplyBoundProperty(*target, state.Def.PropertyName, *val);
            } else if (state.Def.Type == UIBindingType::Interpolated) {
                std::string result = state.Def.TemplateText;
                const std::string placeholder = "{" + state.Def.SourceKey + "}";
                const size_t pos = result.find(placeholder);
                if (pos != std::string::npos) {
                    std::string rep;
                    std::visit([&](auto&& arg) {
                        using T = std::decay_t<decltype(arg)>;
                        if constexpr (std::is_same_v<T, float>) {
                            char buf[32]; snprintf(buf, sizeof(buf), "%.1f", arg); rep = buf;
                        } else if constexpr (std::is_same_v<T, int32_t>) {
                            rep = std::to_string(arg);
                        } else if constexpr (std::is_same_v<T, bool>) {
                            rep = arg ? "true" : "false";
                        } else if constexpr (std::is_same_v<T, std::string>) {
                            rep = arg;
                        }
                    }, *val);
                    result.replace(pos, placeholder.length(), rep);
                    ApplyBoundProperty(*target, state.Def.PropertyName, result);
                }
            } else if (state.Def.Type == UIBindingType::Ternary) {
                bool cond = false;
                std::visit([&](auto&& arg) {
                    using T = std::decay_t<decltype(arg)>;
                    if constexpr (std::is_same_v<T, bool>) cond = arg;
                    else if constexpr (std::is_same_v<T, int32_t>) cond = (arg != 0);
                    else if constexpr (std::is_same_v<T, float>) cond = (arg > 0.0f);
                    else if constexpr (std::is_same_v<T, std::string>) cond = (arg == "true" || arg == "1");
                }, *val);
                ApplyBoundProperty(*target, state.Def.PropertyName, cond ? state.Def.TrueValue : state.Def.FalseValue);
            }

            if (state.Def.PropertyName == "text" || state.Def.PropertyName == "visible") {
                MarkLayoutDirty();
            }
        }
    }

    bool UIInstance::IsVisibleInHierarchy(const UINodeInstance& node) const {
        const UINodeInstance* current = &node;
        while (current) {
            if (!current->Visible) return false;
            current = FindNode(current->ParentUID);
        }
        return true;
    }

    bool UIInstance::ProcessInput(const glm::vec2& mousePos, bool mouseDown, bool mouseClicked, const UIDataContext& context) {
        bool handled = false;
        for (auto it = m_Nodes.rbegin(); it != m_Nodes.rend(); ++it) {
            if (it->Type != UINodeType::Button) continue;
            if (!IsVisibleInHierarchy(*it) || !it->Enabled) {
                it->IsHovered = false;
                it->IsPressed = false;
                continue;
            }
            if (!handled && it->ComputedRect.Contains(mousePos)) {
                it->IsHovered = true;
                it->IsPressed = mouseDown;
                if (mouseClicked && !it->OnClickAction.empty()) {
                    context.TriggerAction(it->OnClickAction);
                }
                handled = true;
            } else {
                it->IsHovered = false;
                it->IsPressed = false;
            }
        }
        return handled;
    }

    bool UIInstance::NavigateFocus(std::string_view direction) {
        UINodeInstance* currentFocus = nullptr;
        UINodeInstance* firstButton = nullptr;
        for (auto& node : m_Nodes) {
            if (node.Type != UINodeType::Button || !IsVisibleInHierarchy(node) || !node.Enabled) continue;
            if (!firstButton) firstButton = &node;
            if (node.IsFocused) {
                currentFocus = &node;
                break;
            }
        }
        if (!currentFocus) {
            if (firstButton) {
                firstButton->IsFocused = true;
                m_FocusedNodeUID = firstButton->UID;
                return true;
            }
            return false;
        }

        std::string targetID;
        if (direction == "Up") targetID = currentFocus->NavUp;
        else if (direction == "Down") targetID = currentFocus->NavDown;
        else if (direction == "Left") targetID = currentFocus->NavLeft;
        else if (direction == "Right") targetID = currentFocus->NavRight;
        if (targetID.empty()) return false;

        UINodeInstance* target = FindNodeByID(targetID);
        if (target && target->Type == UINodeType::Button && IsVisibleInHierarchy(*target) && target->Enabled) {
            currentFocus->IsFocused = false;
            target->IsFocused = true;
            m_FocusedNodeUID = target->UID;
            return true;
        }
        return false;
    }

    bool UIInstance::ActivateFocusedButton(const UIDataContext& context) {
        for (const auto& node : m_Nodes) {
            if (node.Type == UINodeType::Button && IsVisibleInHierarchy(node) && node.Enabled && node.IsFocused) {
                if (!node.OnClickAction.empty()) {
                    return context.TriggerAction(node.OnClickAction);
                }
                return true;
            }
        }
        return false;
    }

} // namespace Axle
