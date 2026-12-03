#include <Kite/UI/UIInstance.hpp>
#include <Kite/UI/UILayoutEngine.hpp>
#include <Kite/UI/UINode.hpp>
#include <Kite/UI/UIFont.hpp>
#include <Kite/Path.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/Log.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <type_traits>

namespace Kite {

    namespace {
        std::string TrimViewCopy(std::string_view sv) {
            while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
            while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
            return std::string(sv);
        }

        std::string FormatUIDataValue(const UIDataValue& value) {
            std::string rep;
            std::visit([&](auto&& arg) {
                using T = std::decay_t<decltype(arg)>;
                if constexpr (std::is_same_v<T, float>) {
                    char buf[32];
                    snprintf(buf, sizeof(buf), "%.1f", arg);
                    rep = buf;
                } else if constexpr (std::is_same_v<T, int32_t>) {
                    rep = std::to_string(arg);
                } else if constexpr (std::is_same_v<T, bool>) {
                    rep = arg ? "true" : "false";
                } else if constexpr (std::is_same_v<T, std::string>) {
                    rep = arg;
                } else if constexpr (std::is_same_v<T, glm::vec4>) {
                    char buf[16];
                    auto toByte = [](float c) -> unsigned {
                        return static_cast<unsigned>(std::clamp(std::round(c * 255.0f), 0.0f, 255.0f));
                    };
                    snprintf(buf, sizeof(buf), "#%02X%02X%02X%02X", toByte(arg.r), toByte(arg.g), toByte(arg.b), toByte(arg.a));
                    rep = buf;
                }
            }, value);
            return rep;
        }

        UIDataValue ParseFallbackUIDataValue(std::string_view propName, std::string_view rawFallback) {
            const std::string trimmed = TrimViewCopy(rawFallback);
            if (propName == "visible" || propName == "enabled") {
                return (trimmed == "true" || trimmed == "1");
            }
            if (propName == "value" || propName == "width" || propName == "height") {
                char* endPtr = nullptr;
                const float parsed = std::strtof(trimmed.c_str(), &endPtr);
                if (endPtr && endPtr != trimmed.c_str()) return parsed;
            }
            if (propName.find("Color") != std::string_view::npos || propName == "color") {
                if (!trimmed.empty() && trimmed.front() == '#') {
                    return UINode::ParseHexColor(trimmed);
                }
            }
            return trimmed;
        }

        bool EvalConditionTruthiness(const UIDataValue& val) {
            bool cond = false;
            std::visit([&](auto&& arg) {
                using T = std::decay_t<decltype(arg)>;
                if constexpr (std::is_same_v<T, bool>) cond = arg;
                else if constexpr (std::is_same_v<T, int32_t>) cond = (arg != 0);
                else if constexpr (std::is_same_v<T, float>) cond = (arg > 0.0f);
                else if constexpr (std::is_same_v<T, std::string>) cond = (arg == "true" || arg == "1");
            }, val);
            return cond;
        }

        float ExtractFloatOr(const UIDataValue& value, float fallback) {
            if (const auto* f = std::get_if<float>(&value)) return std::isfinite(*f) ? *f : fallback;
            if (const auto* i = std::get_if<int32_t>(&value)) return static_cast<float>(*i);
            if (const auto* b = std::get_if<bool>(&value)) return *b ? 1.0f : 0.0f;
            if (const auto* s = std::get_if<std::string>(&value)) {
                char* endPtr = nullptr;
                const float parsed = std::strtof(s->c_str(), &endPtr);
                if (endPtr && endPtr != s->c_str() && std::isfinite(parsed)) return parsed;
            }
            return fallback;
        }

        bool ApplyBoundProperty(UINodeInstance& node, std::string_view propName, const UIDataValue& value) {
            if (propName == "visible") {
                bool nextVisible = node.Visible;
                if (const auto* b = std::get_if<bool>(&value)) nextVisible = *b;
                else if (const auto* i = std::get_if<int32_t>(&value)) nextVisible = (*i != 0);
                else if (const auto* f = std::get_if<float>(&value)) nextVisible = (*f != 0.0f);
                else if (const auto* s = std::get_if<std::string>(&value)) nextVisible = (*s == "true" || *s == "1");
                if (nextVisible == node.Visible) return false;
                node.Visible = nextVisible;
                if (!node.Visible) {
                    node.IsHovered = false;
                    node.IsPressed = false;
                    node.IsFocused = false;
                }
                return true;
            }
            if (propName == "enabled") {
                bool nextEnabled = node.Enabled;
                if (const auto* b = std::get_if<bool>(&value)) nextEnabled = *b;
                else if (const auto* i = std::get_if<int32_t>(&value)) nextEnabled = (*i != 0);
                else if (const auto* f = std::get_if<float>(&value)) nextEnabled = (*f != 0.0f);
                else if (const auto* s = std::get_if<std::string>(&value)) nextEnabled = (*s == "true" || *s == "1");
                if (nextEnabled == node.Enabled) return false;
                node.Enabled = nextEnabled;
                if (!node.Enabled) {
                    node.IsHovered = false;
                    node.IsPressed = false;
                    node.IsFocused = false;
                }
                return true;
            }
            if (propName == "text") {
                const std::string nextText = FormatUIDataValue(value);
                if (nextText == node.Text) return false;
                node.Text = nextText;
                return node.AutoSize;
            }
            if (propName == "font" || propName == "fontPath") {
                const std::string nextFont = FormatUIDataValue(value);
                if (nextFont == node.FontPath) return false;
                node.FontPath = nextFont;
                node.ResolvedFont = nextFont.empty()
                    ? nullptr
                    : UIFontCache::ResolveFont(node.FontPath, node.FontOptional);
                return node.AutoSize;
            }
            if (propName == "value") {
                const float v = std::clamp(ExtractFloatOr(value, node.ProgressValue), 0.0f, 1.0f);
                node.ProgressValue = v;
                node.GaugeValue = v;
                return false;
            }
            if (propName == "width") {
                const float w = std::max(0.0f, ExtractFloatOr(value, node.Transform.SizeDelta.x));
                if (std::abs(w - node.Transform.SizeDelta.x) <= 1e-4f) return false;
                node.Transform.SizeDelta.x = w;
                return true;
            }
            if (propName == "height") {
                const float h = std::max(0.0f, ExtractFloatOr(value, node.Transform.SizeDelta.y));
                if (std::abs(h - node.Transform.SizeDelta.y) <= 1e-4f) return false;
                node.Transform.SizeDelta.y = h;
                return true;
            }
            if (propName == "color" || propName == "backgroundColor" || propName == "fillColor" ||
                propName == "tintColor" || propName == "borderColor" || propName == "normalColor" ||
                propName == "hoverColor" || propName == "pressedColor" || propName == "disabledColor" ||
                propName == "gaugeColor" || propName == "trackColor" || propName == "thresholdColor") {
                glm::vec4 col(1.0f);
                if (const auto* v = std::get_if<glm::vec4>(&value)) col = *v;
                else if (const auto* s = std::get_if<std::string>(&value)) col = UINode::ParseHexColor(*s);
                if (propName == "fillColor") node.FillColor = col;
                else if (propName == "backgroundColor") {
                    node.Style.BackgroundColor = col;
                    node.BackgroundColor = col;
                } else if (propName == "tintColor") {
                    node.TintColor = col;
                } else if (propName == "borderColor") {
                    node.Style.BorderColor = col;
                } else if (propName == "normalColor") {
                    node.NormalColor = col;
                } else if (propName == "hoverColor") {
                    node.HoverColor = col;
                } else if (propName == "pressedColor") {
                    node.PressedColor = col;
                } else if (propName == "disabledColor") {
                    node.DisabledColor = col;
                } else if (propName == "gaugeColor") {
                    node.GaugeColor = col;
                } else if (propName == "trackColor") {
                    node.TrackColor = col;
                } else if (propName == "thresholdColor") {
                    node.ThresholdColor = col;
                } else {
                    node.Style.BackgroundColor = col;
                    node.TextColor = col;
                    node.GaugeColor = col;
                    node.NormalColor = col;
                }
                return false;
            }
            return false;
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
        m_ResourceDiagnostics.clear();
        m_MissingRequiredResource = false;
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
            dst.FontOptional = src.FontOptional;
            dst.TexturePath = src.TexturePath;
            dst.TintColor = src.TintColor;
            dst.ImageOptional = src.ImageOptional;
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

            if (dst.Type == UINodeType::Text && !dst.FontPath.empty()) {
                std::string fontDiag;
                bool missingRequired = false;
                dst.ResolvedFont = UIFontCache::ResolveFont(dst.FontPath, dst.FontOptional, &fontDiag, &missingRequired);
                if (!fontDiag.empty()) {
                    UIValidationDiagnostic diag;
                    diag.Message = fontDiag;
                    diag.NodeUID = dst.UID;
                    diag.IsWarning = !missingRequired;
                    m_ResourceDiagnostics.push_back(std::move(diag));
                    if (missingRequired) {
                        m_MissingRequiredResource = true;
                        KITE_CORE_ERROR("UIInstance node '{0}' missing required font '{1}': {2}", dst.ID, dst.FontPath, fontDiag);
                    } else {
                        KITE_CORE_WARN("UIInstance node '{0}' missing optional font '{1}' (using default fallback): {2}", dst.ID, dst.FontPath, fontDiag);
                    }
                }
            }

            if (dst.Type == UINodeType::Image && !dst.TexturePath.empty() &&
                !RuntimeRenderTargetRegistry::IsRuntimeTargetPath(dst.TexturePath)) {
                const ImageSourceData imgData = ImageTextureCache::Resolve(PathFromUtf8(dst.TexturePath), {});
                if (!imgData.Image) {
                    const std::string msg = "Missing UI image '" + dst.TexturePath + "'" +
                        (imgData.Error.empty() ? std::string{} : (": " + imgData.Error));
                    UIValidationDiagnostic diag;
                    diag.Message = msg;
                    diag.NodeUID = dst.UID;
                    diag.IsWarning = dst.ImageOptional;
                    m_ResourceDiagnostics.push_back(std::move(diag));
                    if (!dst.ImageOptional) {
                        m_MissingRequiredResource = true;
                        KITE_CORE_ERROR("UIInstance node '{0}' {1}", dst.ID, msg);
                    } else {
                        KITE_CORE_WARN("UIInstance node '{0}' {1} (using solid-tint fallback)", dst.ID, msg);
                    }
                }
            }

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
                case UINodeType::Text: {
                    const auto& effectiveFont = node.ResolvedFont ? node.ResolvedFont : defaultFont;
                    if (!node.Text.empty() && effectiveFont) {
                        canvas.DrawTextString(node.Text, effectiveFont, node.ComputedRect, node.FontSize, node.TextColor);
                    }
                    break;
                }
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
        bool layoutInvalidated = false;
        for (auto& state : m_BindingStates) {
            UINodeInstance* target = FindNode(state.Def.TargetNodeUID);
            if (!target) continue;

            if (state.Def.Type == UIBindingType::Interpolated) {
                std::string result;
                const std::string& tmpl = state.Def.TemplateText;
                result.reserve(tmpl.size() + 32);
                size_t cursor = 0;
                while (cursor < tmpl.size()) {
                    const size_t openPos = tmpl.find('{', cursor);
                    if (openPos == std::string::npos) {
                        result.append(tmpl, cursor, tmpl.size() - cursor);
                        break;
                    }
                    result.append(tmpl, cursor, openPos - cursor);
                    const size_t closePos = tmpl.find('}', openPos + 1);
                    if (closePos == std::string::npos) {
                        result.append(tmpl, openPos, tmpl.size() - openPos);
                        break;
                    }
                    const std::string_view tokenView(tmpl.data() + openPos + 1, closePos - openPos - 1);
                    const size_t nullCoalesce = tokenView.find("??");
                    const std::string key = TrimViewCopy(
                        nullCoalesce != std::string_view::npos ? tokenView.substr(0, nullCoalesce) : tokenView);
                    const UIDataValue* resolved = !key.empty() ? context.Get(key) : nullptr;
                    if (resolved) {
                        result += FormatUIDataValue(*resolved);
                    } else if (nullCoalesce != std::string_view::npos) {
                        result += TrimViewCopy(tokenView.substr(nullCoalesce + 2));
                    } else if (!state.Def.DefaultValue.empty()) {
                        result += state.Def.DefaultValue;
                    } else {
                        result.append(tmpl, openPos, closePos - openPos + 1);
                    }
                    cursor = closePos + 1;
                }

                if (state.HasEvaluated && result == state.LastEvaluatedText) continue;
                state.LastEvaluatedText = result;
                state.HasEvaluated = true;
                if (ApplyBoundProperty(*target, state.Def.PropertyName, result)) {
                    layoutInvalidated = true;
                }
                continue;
            }

            const UIDataValue* ctxVal = context.Get(state.Def.SourceKey);
            UIDataValue effectiveVal;
            if (ctxVal) {
                effectiveVal = *ctxVal;
            } else if (!state.Def.DefaultValue.empty()) {
                effectiveVal = ParseFallbackUIDataValue(state.Def.PropertyName, state.Def.DefaultValue);
            } else if (state.Def.Type == UIBindingType::Ternary) {
                effectiveVal = false;
            } else {
                continue;
            }

            if (state.HasEvaluated && effectiveVal == state.LastValue) continue;
            state.LastValue = effectiveVal;
            state.HasEvaluated = true;

            if (state.Def.Type == UIBindingType::Direct) {
                if (ApplyBoundProperty(*target, state.Def.PropertyName, effectiveVal)) {
                    layoutInvalidated = true;
                }
            } else if (state.Def.Type == UIBindingType::Ternary) {
                const bool cond = EvalConditionTruthiness(effectiveVal);
                const std::string& branch = cond ? state.Def.TrueValue : state.Def.FalseValue;
                UIDataValue converted = ParseFallbackUIDataValue(state.Def.PropertyName, branch);
                if (ApplyBoundProperty(*target, state.Def.PropertyName, converted)) {
                    layoutInvalidated = true;
                }
            }
        }

        if (layoutInvalidated) {
            MarkLayoutDirty();
        }
        SanitizeCaptureAndFocus();
    }

    void UIInstance::SanitizeCaptureAndFocus() {
        for (auto& node : m_Nodes) {
            if (!node.VisibleInHierarchy || !node.Visible || !node.EnabledInHierarchy || !node.Enabled) {
                node.IsHovered = false;
                node.IsPressed = false;
            }
            if (!node.Visible || !node.Enabled || !node.VisibleInHierarchy || !node.EnabledInHierarchy) {
                node.IsFocused = false;
            }
        }
        if (m_CapturedNodeUID != kInvalidNodeUID) {
            UINodeInstance* cap = FindNode(m_CapturedNodeUID);
            if (!cap || !cap->VisibleInHierarchy || !cap->Visible || !cap->EnabledInHierarchy || !cap->Enabled) {
                if (cap) cap->IsPressed = false;
                m_CapturedNodeUID = kInvalidNodeUID;
            }
        }
        if (m_FocusedNodeUID != kInvalidNodeUID) {
            UINodeInstance* foc = FindNode(m_FocusedNodeUID);
            if (!foc || !foc->VisibleInHierarchy || !foc->Visible || !foc->EnabledInHierarchy || !foc->Enabled) {
                if (foc) foc->IsFocused = false;
                m_FocusedNodeUID = kInvalidNodeUID;
            }
        }
    }

    void UIInstance::SetFocusedNodeUID(UINodeUID uid) {
        if (m_FocusedNodeUID == uid) return;
        if (auto* prev = FindNode(m_FocusedNodeUID)) {
            prev->IsFocused = false;
        }
        m_FocusedNodeUID = kInvalidNodeUID;
        if (auto* next = FindNode(uid)) {
            if (next->Type == UINodeType::Button &&
                next->VisibleInHierarchy && next->Visible &&
                next->EnabledInHierarchy && next->Enabled) {
                next->IsFocused = true;
                m_FocusedNodeUID = next->UID;
            }
        }
    }

    UINodeUID UIInstance::HitTestTopmostNode(const glm::vec2& logicalPos) const {
        for (auto it = m_DisplayOrder.rbegin(); it != m_DisplayOrder.rend(); ++it) {
            const size_t idx = *it;
            if (idx >= m_Nodes.size()) continue;
            const UINodeInstance& node = m_Nodes[idx];
            if (node.UID == m_RootUID) continue;
            if (!node.VisibleInHierarchy || !node.Visible) continue;
            if (!node.RaycastTarget) continue;

            if (node.HasClipRect) {
                if (node.EffectiveClipRect.Width <= 0.0f || node.EffectiveClipRect.Height <= 0.0f ||
                    !node.EffectiveClipRect.Contains(logicalPos)) {
                    continue;
                }
            }
            if (UILayoutEngine::ContainsPointOBB(node.ComputedRect, node.Transform, logicalPos)) {
                return node.UID;
            }
        }
        return kInvalidNodeUID;
    }

    bool UIInstance::ProcessWheel(const glm::vec2& logicalPos, float wheelDeltaY) {
        if (std::abs(wheelDeltaY) <= 1e-4f) return false;
        if (m_LayoutDirty && m_LastMapping.IsValid) {
            UpdateLayout(m_LastMapping, true);
        }
        SanitizeCaptureAndFocus();

        UINodeInstance* targetScroller = nullptr;
        const UINodeUID topHitUID = HitTestTopmostNode(logicalPos);
        if (topHitUID != kInvalidNodeUID) {
            // Walk ancestor chain from topmost hit node so an enclosing ScrollView scrolls,
            // while an unrelated foreground RaycastTarget overlay blocks wheel scroll underneath it.
            UINodeUID cursor = topHitUID;
            while (cursor != kInvalidNodeUID) {
                UINodeInstance* curNode = FindNode(cursor);
                if (!curNode) break;
                if (curNode->Type == UINodeType::ScrollView &&
                    curNode->VisibleInHierarchy && curNode->Visible &&
                    curNode->EnabledInHierarchy && curNode->Enabled &&
                    (curNode->VerticalScroll || curNode->HorizontalScroll)) {
                    targetScroller = curNode;
                    break;
                }
                cursor = curNode->ParentUID;
            }
            if (!targetScroller) {
                // Topmost blocking RaycastTarget is NOT inside a ScrollView
                return false;
            }
        } else {
            // Fallback for non-raycast children inside a ScrollView
            for (auto it = m_DisplayOrder.rbegin(); it != m_DisplayOrder.rend(); ++it) {
                const size_t idx = *it;
                if (idx >= m_Nodes.size()) continue;
                UINodeInstance& node = m_Nodes[idx];
                if (node.Type != UINodeType::ScrollView) continue;
                if (!node.VisibleInHierarchy || !node.Visible || !node.EnabledInHierarchy || !node.Enabled) continue;
                if (node.HasClipRect && !node.EffectiveClipRect.Contains(logicalPos)) continue;
                if (UILayoutEngine::ContainsPointOBB(node.ComputedRect, node.Transform, logicalPos)) {
                    targetScroller = &node;
                    break;
                }
            }
        }

        if (!targetScroller) return false;

        const UIRect inner = UILayoutEngine::InsetRect(targetScroller->ComputedRect, targetScroller->Padding);
        bool scrolled = false;
        if (targetScroller->VerticalScroll) {
            const float maxY = std::max(0.0f, targetScroller->ScrollContentSize.y - inner.Height);
            const float nextY = std::clamp(targetScroller->ScrollOffset.y - wheelDeltaY * targetScroller->ScrollSensitivity, 0.0f, maxY);
            if (std::abs(nextY - targetScroller->ScrollOffset.y) > 1e-4f) {
                targetScroller->ScrollOffset.y = nextY;
                scrolled = true;
            }
        } else if (targetScroller->HorizontalScroll) {
            const float maxX = std::max(0.0f, targetScroller->ScrollContentSize.x - inner.Width);
            const float nextX = std::clamp(targetScroller->ScrollOffset.x - wheelDeltaY * targetScroller->ScrollSensitivity, 0.0f, maxX);
            if (std::abs(nextX - targetScroller->ScrollOffset.x) > 1e-4f) {
                targetScroller->ScrollOffset.x = nextX;
                scrolled = true;
            }
        }
        if (scrolled) {
            MarkLayoutDirty();
            if (m_LastMapping.IsValid) UpdateLayout(m_LastMapping, true);
        }
        return true;
    }

    bool UIInstance::ProcessPointer(const UIPointerInput& input, std::vector<QueuedUIAction>* outActions) {
        if (m_LayoutDirty && m_LastMapping.IsValid) {
            UpdateLayout(m_LastMapping, true);
        }
        SanitizeCaptureAndFocus();

        for (auto& node : m_Nodes) {
            node.IsHovered = false;
        }

        const UINodeUID hitUID = HitTestTopmostNode(input.LogicalPos);
        UINodeInstance* hitNode = FindNode(hitUID);
        const bool hitEnabledButton = hitNode && hitNode->Type == UINodeType::Button &&
                                      hitNode->EnabledInHierarchy && hitNode->Enabled;

        if (hitEnabledButton && (m_CapturedNodeUID == kInvalidNodeUID || m_CapturedNodeUID == hitUID)) {
            hitNode->IsHovered = true;
        }

        if (input.MouseJustPressed) {
            if (hitEnabledButton) {
                if (auto* prevCap = FindNode(m_CapturedNodeUID)) prevCap->IsPressed = false;
                m_CapturedNodeUID = hitUID;
                hitNode->IsPressed = true;
                SetFocusedNodeUID(hitUID);
            }
        } else if (input.MouseDown) {
            if (m_CapturedNodeUID != kInvalidNodeUID) {
                if (auto* cap = FindNode(m_CapturedNodeUID)) {
                    cap->IsPressed = (hitUID == m_CapturedNodeUID) &&
                                     cap->VisibleInHierarchy && cap->Visible &&
                                     cap->EnabledInHierarchy && cap->Enabled;
                }
            }
        }

        if (input.MouseJustReleased && m_CapturedNodeUID != kInvalidNodeUID) {
            if (auto* cap = FindNode(m_CapturedNodeUID)) {
                const bool releasedInside = (hitUID == m_CapturedNodeUID) &&
                                            cap->VisibleInHierarchy && cap->Visible &&
                                            cap->EnabledInHierarchy && cap->Enabled;
                if (releasedInside && outActions && !cap->OnClickAction.empty()) {
                    outActions->push_back(QueuedUIAction{ cap->UID, cap->OnClickAction });
                }
                cap->IsPressed = false;
            }
            m_CapturedNodeUID = kInvalidNodeUID;
        }

        bool wheelConsumed = false;
        if (std::abs(input.WheelDeltaY) > 1e-4f) {
            wheelConsumed = ProcessWheel(input.LogicalPos, input.WheelDeltaY);
        }

        return (hitUID != kInvalidNodeUID) || (m_CapturedNodeUID != kInvalidNodeUID) || wheelConsumed;
    }

    bool UIInstance::ProcessInput(const glm::vec2& mousePos, bool mouseDown, bool mouseClicked, const UIDataContext& context) {
        if (m_LayoutDirty && m_LastMapping.IsValid) {
            UpdateLayout(m_LastMapping, true);
        }
        SanitizeCaptureAndFocus();

        for (auto& node : m_Nodes) {
            node.IsHovered = false;
            node.IsPressed = false;
        }

        const UINodeUID hitUID = HitTestTopmostNode(mousePos);
        if (hitUID == kInvalidNodeUID) return false;

        UINodeInstance* hitNode = FindNode(hitUID);
        if (hitNode && hitNode->Type == UINodeType::Button &&
            hitNode->EnabledInHierarchy && hitNode->Enabled) {
            hitNode->IsHovered = true;
            hitNode->IsPressed = mouseDown;
            if (mouseClicked) {
                SetFocusedNodeUID(hitUID);
                if (!hitNode->OnClickAction.empty()) {
                    context.TriggerAction(hitNode->OnClickAction);
                }
            }
            return true;
        }
        return false;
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
        if (direction == "Up" || direction == "up") targetID = currentFocus->NavUp;
        else if (direction == "Down" || direction == "down") targetID = currentFocus->NavDown;
        else if (direction == "Left" || direction == "left") targetID = currentFocus->NavLeft;
        else if (direction == "Right" || direction == "right") targetID = currentFocus->NavRight;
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

    bool UIInstance::ActivateFocusedButton(std::vector<QueuedUIAction>* outActions) {
        SanitizeCaptureAndFocus();
        UINodeInstance* target = FindNode(m_FocusedNodeUID);
        if (!target) {
            for (auto& node : m_Nodes) {
                if (node.Type == UINodeType::Button &&
                    node.VisibleInHierarchy && node.Visible &&
                    node.EnabledInHierarchy && node.Enabled &&
                    node.IsFocused) {
                    target = &node;
                    m_FocusedNodeUID = node.UID;
                    break;
                }
            }
        }
        if (!target || target->Type != UINodeType::Button ||
            !target->VisibleInHierarchy || !target->Visible ||
            !target->EnabledInHierarchy || !target->Enabled) {
            return false;
        }
        if (outActions && !target->OnClickAction.empty()) {
            outActions->push_back(QueuedUIAction{ target->UID, target->OnClickAction });
        }
        return true;
    }

    bool UIInstance::ActivateFocusedButton(const UIDataContext& context) {
        std::vector<QueuedUIAction> actions;
        if (!ActivateFocusedButton(&actions)) return false;
        if (!actions.empty()) {
            return context.TriggerAction(actions[0].ActionName);
        }
        return true;
    }

} // namespace Kite
