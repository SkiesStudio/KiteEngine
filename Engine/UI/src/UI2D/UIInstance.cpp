#include <Axle/UI/UIInstance.hpp>
#include <Axle/UI/UILayoutEngine.hpp>
#include <Axle/UI/UINode.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <type_traits>

namespace Axle {

    namespace {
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
        m_DisplayOrder.clear();
        m_BindingStates.clear();
        m_CapturedNodeUID = kInvalidNodeUID;
        m_FocusedNodeUID = kInvalidNodeUID;
        m_LayoutDirty = true;
        m_LastMapping = UICanvasMapping{};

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

    namespace {
        bool MappingMatches(const UICanvasMapping& a, const UICanvasMapping& b) noexcept {
            return a.IsValid == b.IsValid &&
                   a.ScaleMode == b.ScaleMode &&
                   a.LogicalSize == b.LogicalSize &&
                   a.ViewportSize == b.ViewportSize &&
                   a.PhysicalSize == b.PhysicalSize &&
                   a.ContentOrigin == b.ContentOrigin &&
                   std::abs(a.LogicalToPhysicalScale - b.LogicalToPhysicalScale) <= 1e-6f &&
                   std::abs(a.MatchWidthOrHeight - b.MatchWidthOrHeight) <= 1e-6f;
        }

        void DrawNodeInstance(const UINodeInstance& node, Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) {
            switch (node.Type) {
                case UINodeType::Panel:
                    canvas.DrawRect(node.ComputedRect, node.Style);
                    break;
                case UINodeType::Button: {
                    UIStyle style = node.Style;
                    if (!node.EnabledInHierarchy) style.BackgroundColor = node.DisabledColor;
                    else if (node.IsPressed) style.BackgroundColor = node.PressedColor;
                    else if (node.IsHovered || node.IsFocused) style.BackgroundColor = node.HoverColor;
                    else style.BackgroundColor = node.NormalColor;
                    canvas.DrawRect(node.ComputedRect, style);
                    break;
                }
                case UINodeType::Text:
                    if (!node.Text.empty() && defaultFont) {
                        canvas.DrawTextString(node.Text, defaultFont, node.ComputedRect, node.FontSize, node.TextColor);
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
                case UINodeType::ScrollView:
                    if (node.Style.BackgroundColor.a > 0.0f || node.Style.BorderWidth > 0.0f) {
                        canvas.DrawRect(node.ComputedRect, node.Style);
                    }
                    break;
                case UINodeType::Canvas:
                case UINodeType::Row:
                case UINodeType::Column:
                    break;
            }
        }
    } // namespace

    void UIInstance::UpdateLayout(const glm::vec2& viewportSize, bool force) {
        UICanvasMappingDesc desc;
        if (const auto* root = FindNode(m_RootUID)) {
            desc.ReferenceResolution = root->ReferenceResolution;
            desc.ScaleMode = root->ScaleMode;
            desc.MatchWidthOrHeight = root->MatchWidthOrHeight;
        }
        desc.ViewportSize = viewportSize;
        UpdateLayout(UICanvasMapping::Build(desc), force);
    }

    void UIInstance::UpdateLayout(const UICanvasMapping& mapping, bool force) {
        if (!FindNode(m_RootUID)) {
            m_DisplayOrder.clear();
            m_LastMapping = mapping;
            return;
        }
        if (!m_LayoutDirty && !force && MappingMatches(m_LastMapping, mapping)) {
            return;
        }

        UILayoutEngine::Solve(m_Nodes, m_RootUID, m_UIDToIndex, mapping, m_DefaultFont, m_DisplayOrder);
        m_LastMapping = mapping;
        m_LayoutDirty = false;
    }

    void UIInstance::Render(Canvas2D& canvas) {
        for (size_t idx : m_DisplayOrder) {
            if (idx >= m_Nodes.size()) continue;
            const UINodeInstance& node = m_Nodes[idx];
            if (!node.VisibleInHierarchy) continue;

            if (node.HasClipRect) {
                if (node.EffectiveClipRect.Width <= 0.0f || node.EffectiveClipRect.Height <= 0.0f) {
                    continue;
                }
                canvas.PushClipRect(node.EffectiveClipRect);
            }
            DrawNodeInstance(node, canvas, m_DefaultFont);
            if (node.HasClipRect) {
                canvas.PopClipRect();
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

    bool UIInstance::ProcessInput(const glm::vec2& mousePos, bool mouseDown, bool mouseClicked, const UIDataContext& context) {
        if (m_LayoutDirty && m_LastMapping.IsValid) {
            UpdateLayout(m_LastMapping, true);
        }
        bool handled = false;
        for (auto it = m_DisplayOrder.rbegin(); it != m_DisplayOrder.rend(); ++it) {
            const size_t idx = *it;
            if (idx >= m_Nodes.size()) continue;
            UINodeInstance& node = m_Nodes[idx];
            if (node.Type != UINodeType::Button) continue;

            if (!node.VisibleInHierarchy || !node.EnabledInHierarchy) {
                node.IsHovered = false;
                node.IsPressed = false;
                continue;
            }

            const bool insideClip = !node.HasClipRect ||
                (node.EffectiveClipRect.Width > 0.0f &&
                 node.EffectiveClipRect.Height > 0.0f &&
                 node.EffectiveClipRect.Contains(mousePos));
            const bool insideOBB = insideClip &&
                UILayoutEngine::ContainsPointOBB(node.ComputedRect, node.Transform, mousePos);

            if (!handled && insideOBB) {
                node.IsHovered = true;
                node.IsPressed = mouseDown;
                if (mouseClicked && !node.OnClickAction.empty()) {
                    context.TriggerAction(node.OnClickAction);
                }
                handled = true;
            } else {
                node.IsHovered = false;
                node.IsPressed = false;
            }
        }
        return handled;
    }

    bool UIInstance::NavigateFocus(std::string_view direction) {
        UINodeInstance* currentFocus = nullptr;
        UINodeInstance* firstButton = nullptr;
        for (auto& node : m_Nodes) {
            const bool visible = node.VisibleInHierarchy && node.Visible;
            const bool enabled = node.EnabledInHierarchy && node.Enabled;
            if (node.Type != UINodeType::Button || !visible || !enabled) continue;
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
        if (target && target->Type == UINodeType::Button &&
            target->VisibleInHierarchy && target->Visible &&
            target->EnabledInHierarchy && target->Enabled) {
            currentFocus->IsFocused = false;
            target->IsFocused = true;
            m_FocusedNodeUID = target->UID;
            return true;
        }
        return false;
    }

    bool UIInstance::ActivateFocusedButton(const UIDataContext& context) {
        for (const auto& node : m_Nodes) {
            if (node.Type == UINodeType::Button &&
                node.VisibleInHierarchy && node.Visible &&
                node.EnabledInHierarchy && node.Enabled &&
                node.IsFocused) {
                if (!node.OnClickAction.empty()) {
                    return context.TriggerAction(node.OnClickAction);
                }
                return true;
            }
        }
        return false;
    }

} // namespace Axle
