#include <Kite/UI/UINode.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace Kite {

    bool UINode::TryParseHexColor(std::string_view hexStr, glm::vec4& outColor) {
        if (hexStr.empty()) return false;
        if (hexStr[0] == '#') hexStr.remove_prefix(1);
        if (hexStr.length() != 3 && hexStr.length() != 6 && hexStr.length() != 8) return false;

        uint32_t val = 0;
        for (char c : hexStr) {
            if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
            val <<= 4;
            if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(c - 'a' + 10);
            else val |= static_cast<uint32_t>(c - 'A' + 10);
        }

        if (hexStr.length() == 6) {
            outColor = {
                ((val >> 16) & 0xFF) / 255.0f,
                ((val >> 8) & 0xFF) / 255.0f,
                (val & 0xFF) / 255.0f,
                1.0f
            };
            return true;
        }
        if (hexStr.length() == 8) {
            outColor = {
                ((val >> 24) & 0xFF) / 255.0f,
                ((val >> 16) & 0xFF) / 255.0f,
                ((val >> 8) & 0xFF) / 255.0f,
                (val & 0xFF) / 255.0f
            };
            return true;
        }
        outColor = {
            ((val >> 8) & 0xF) / 15.0f,
            ((val >> 4) & 0xF) / 15.0f,
            (val & 0xF) / 15.0f,
            1.0f
        };
        return true;
    }

    glm::vec4 UINode::ParseHexColor(std::string_view hexStr) {
        glm::vec4 color(1.0f);
        TryParseHexColor(hexStr, color);
        return color;
    }

    std::string UINode::ToHexColor(const glm::vec4& color) {
        uint8_t r = static_cast<uint8_t>(std::clamp(color.r, 0.0f, 1.0f) * 255.0f + 0.5f);
        uint8_t g = static_cast<uint8_t>(std::clamp(color.g, 0.0f, 1.0f) * 255.0f + 0.5f);
        uint8_t b = static_cast<uint8_t>(std::clamp(color.b, 0.0f, 1.0f) * 255.0f + 0.5f);
        uint8_t a = static_cast<uint8_t>(std::clamp(color.a, 0.0f, 1.0f) * 255.0f + 0.5f);
        char buf[12];
        if (a == 255) {
            snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
        } else {
            snprintf(buf, sizeof(buf), "#%02X%02X%02X%02X", r, g, b, a);
        }
        return std::string(buf);
    }

    UIAnchor UINode::ParseAnchor(std::string_view anchorStr) {
        return StringToUIAnchor(anchorStr);
    }

    bool UINode::SetProperty(std::string_view propName, std::string_view strVal) {
        if (propName == "id" || propName == "name") {
            ID = std::string(strVal);
            return true;
        }
        return false;
    }

    bool UINode::SetPropertyFloat(std::string_view propName, float val) {
        if (propName == "rotation") { Transform.Rotation = val; return true; }
        if (propName == "zIndex") { ZIndex = static_cast<int32_t>(val); return true; }
        if (propName == "margin") { Margin = glm::vec4(val); return true; }
        if (propName == "padding") { Padding = glm::vec4(val); return true; }
        return false;
    }

    bool UINode::SetPropertyBool(std::string_view propName, bool val) {
        if (propName == "visible") { Visible = val; return true; }
        if (propName == "enabled") { Enabled = val; return true; }
        if (propName == "raycastTarget") { RaycastTarget = val; return true; }
        if (propName == "clipChildren") { ClipChildren = val; return true; }
        if (propName == "optional") { Optional = val; return true; }
        return false;
    }

    bool UINode::SetPropertyVec2(std::string_view propName, const glm::vec2& val) {
        if (propName == "minSize") { MinSize = val; return true; }
        if (propName == "maxSize") { MaxSize = val; return true; }
        if (propName == "anchorMin") { Transform.AnchorMin = val; return true; }
        if (propName == "anchorMax") { Transform.AnchorMax = val; return true; }
        if (propName == "pivot") { Transform.Pivot = val; return true; }
        if (propName == "anchoredPosition" || propName == "anchoredPos") { Transform.AnchoredPosition = val; return true; }
        if (propName == "sizeDelta") { Transform.SizeDelta = val; return true; }
        if (propName == "scale") { Transform.Scale = val; return true; }
        return false;
    }

    bool UINode::SetPropertyVec4(std::string_view propName, const glm::vec4& val) {
        if (propName == "margin") { Margin = val; return true; }
        if (propName == "padding") { Padding = val; return true; }
        return false;
    }

    // --- UICanvasNode ---
    bool UICanvasNode::SetProperty(std::string_view propName, std::string_view strVal) {
        if (propName == "scaleMode") return TryParseUICanvasScaleMode(strVal, ScaleMode);
        return UINode::SetProperty(propName, strVal);
    }

    bool UICanvasNode::SetPropertyVec2(std::string_view propName, const glm::vec2& val) {
        if (propName == "referenceResolution") { ReferenceResolution = val; return true; }
        return UINode::SetPropertyVec2(propName, val);
    }

    bool UICanvasNode::SetPropertyFloat(std::string_view propName, float val) {
        if (propName == "referenceWidth") { ReferenceResolution.x = val; return true; }
        if (propName == "referenceHeight") { ReferenceResolution.y = val; return true; }
        if (propName == "matchWidthOrHeight") { MatchWidthOrHeight = val; return true; }
        return UINode::SetPropertyFloat(propName, val);
    }

    // --- UIRectangleNode ---
    bool UIRectangleNode::SetProperty(std::string_view propName, std::string_view strVal) {
        if (propName == "backgroundColor" || propName == "color") {
            Style.BackgroundColor = ParseHexColor(strVal);
            return true;
        }
        if (propName == "borderColor") {
            Style.BorderColor = ParseHexColor(strVal);
            return true;
        }
        return UINode::SetProperty(propName, strVal);
    }

    bool UIRectangleNode::SetPropertyFloat(std::string_view propName, float val) {
        if (propName == "cornerRadius" || propName == "radius") {
            Style.CornerRadius = val;
            return true;
        }
        if (propName == "borderWidth" || propName == "border") {
            Style.BorderWidth = val;
            return true;
        }
        return UINode::SetPropertyFloat(propName, val);
    }

    bool UIRectangleNode::SetPropertyVec4(std::string_view propName, const glm::vec4& val) {
        if (propName == "backgroundColor" || propName == "color") {
            Style.BackgroundColor = val;
            return true;
        }
        if (propName == "borderColor") {
            Style.BorderColor = val;
            return true;
        }
        return UINode::SetPropertyVec4(propName, val);
    }

    void UIRectangleNode::OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) {
        (void)defaultFont;
        if (!Visible) return;
        canvas.DrawRect(ComputedRect, Style);
    }

    // --- UITextNode ---
    bool UITextNode::SetProperty(std::string_view propName, std::string_view strVal) {
        if (propName == "text") { Text = std::string(strVal); return true; }
        if (propName == "font" || propName == "fontPath") { FontPath = std::string(strVal); return true; }
        if (propName == "textAlign") { return TryParseUITextAlign(strVal, TextAlign); }
        if (propName == "color") { Color = ParseHexColor(strVal); return true; }
        return UINode::SetProperty(propName, strVal);
    }

    bool UITextNode::SetPropertyFloat(std::string_view propName, float val) {
        if (propName == "fontSize") { FontSize = val; return true; }
        return UINode::SetPropertyFloat(propName, val);
    }

    bool UITextNode::SetPropertyBool(std::string_view propName, bool val) {
        if (propName == "autoSize") { AutoSize = val; return true; }
        if (propName == "fontOptional") { Optional = val; return true; }
        return UINode::SetPropertyBool(propName, val);
    }

    bool UITextNode::SetPropertyVec4(std::string_view propName, const glm::vec4& val) {
        if (propName == "color") { Color = val; return true; }
        return UINode::SetPropertyVec4(propName, val);
    }

    void UITextNode::OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) {
        if (!Visible || Text.empty()) return;
        std::shared_ptr<UIFont> effectiveFont = !FontPath.empty()
            ? UIFontCache::ResolveFont(FontPath, Optional)
            : nullptr;
        if (!effectiveFont) effectiveFont = defaultFont;
        if (!effectiveFont) return;
        canvas.DrawTextString(Text, effectiveFont, ComputedRect, FontSize, Color);
    }

    // --- UIImageNode ---
    bool UIImageNode::SetProperty(std::string_view propName, std::string_view strVal) {
        if (propName == "texture" || propName == "source" || propName == "texturePath") { TexturePath = std::string(strVal); return true; }
        if (propName == "tint" || propName == "tintColor" || propName == "color") { TintColor = ParseHexColor(strVal); return true; }
        return UINode::SetProperty(propName, strVal);
    }

    bool UIImageNode::SetPropertyVec4(std::string_view propName, const glm::vec4& val) {
        if (propName == "tint" || propName == "tintColor" || propName == "color") { TintColor = val; return true; }
        return UINode::SetPropertyVec4(propName, val);
    }

    void UIImageNode::OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) {
        (void)defaultFont;
        if (!Visible) return;
        if (!TexturePath.empty()) canvas.DrawImage(ComputedRect, TexturePath, TintColor);
        else canvas.DrawSprite(ComputedRect, BindlessTextureIndex, TintColor);
    }

    // --- UIProgressBarNode ---
    bool UIProgressBarNode::SetProperty(std::string_view propName, std::string_view strVal) {
        if (propName == "fillColor" || propName == "color") { FillColor = ParseHexColor(strVal); return true; }
        if (propName == "backgroundColor") { BackgroundColor = ParseHexColor(strVal); return true; }
        return UINode::SetProperty(propName, strVal);
    }

    bool UIProgressBarNode::SetPropertyFloat(std::string_view propName, float val) {
        if (propName == "value") { Value = std::clamp(val, 0.0f, 1.0f); return true; }
        if (propName == "cornerRadius") { CornerRadius = val; return true; }
        return UINode::SetPropertyFloat(propName, val);
    }

    bool UIProgressBarNode::SetPropertyVec4(std::string_view propName, const glm::vec4& val) {
        if (propName == "fillColor" || propName == "color") { FillColor = val; return true; }
        if (propName == "backgroundColor") { BackgroundColor = val; return true; }
        return UINode::SetPropertyVec4(propName, val);
    }

    void UIProgressBarNode::OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) {
        (void)defaultFont;
        if (!Visible) return;

        canvas.DrawRect(ComputedRect, UIStyle{
            .BackgroundColor = BackgroundColor,
            .BorderColor = glm::vec4(0.0f),
            .CornerRadius = CornerRadius,
            .BorderWidth = 0.0f
        });

        float fillW = ComputedRect.Width * std::clamp(Value, 0.0f, 1.0f);
        if (fillW > 0.0f) {
            UIRect fillRect{ ComputedRect.X, ComputedRect.Y, fillW, ComputedRect.Height };
            canvas.DrawRect(fillRect, UIStyle{
                .BackgroundColor = FillColor,
                .BorderColor = glm::vec4(0.0f),
                .CornerRadius = CornerRadius,
                .BorderWidth = 0.0f
            });
        }
    }

    // --- UIRadialGaugeNode ---
    bool UIRadialGaugeNode::SetProperty(std::string_view propName, std::string_view strVal) {
        if (propName == "color" || propName == "fillColor") { Color = ParseHexColor(strVal); return true; }
        if (propName == "trackColor") { TrackColor = ParseHexColor(strVal); return true; }
        if (propName == "thresholdColor") { ThresholdColor = ParseHexColor(strVal); return true; }
        return UINode::SetProperty(propName, strVal);
    }

    bool UIRadialGaugeNode::SetPropertyFloat(std::string_view propName, float val) {
        if (propName == "value") { Value = std::clamp(val, 0.0f, 1.0f); return true; }
        if (propName == "startAngle") { StartAngle = val; return true; }
        if (propName == "endAngle") { EndAngle = val; return true; }
        if (propName == "thickness") { Thickness = val; return true; }
        if (propName == "tickCount") { TickCount = std::max(1, static_cast<int32_t>(std::round(val))); return true; }
        if (propName == "thresholdValue") { ThresholdValue = std::clamp(val, 0.0f, 1.0f); return true; }
        return UINode::SetPropertyFloat(propName, val);
    }

    bool UIRadialGaugeNode::SetPropertyBool(std::string_view propName, bool val) {
        if (propName == "showTicks") { ShowTicks = val; return true; }
        return UINode::SetPropertyBool(propName, val);
    }

    bool UIRadialGaugeNode::SetPropertyVec4(std::string_view propName, const glm::vec4& val) {
        if (propName == "color" || propName == "fillColor") { Color = val; return true; }
        if (propName == "trackColor") { TrackColor = val; return true; }
        if (propName == "thresholdColor") { ThresholdColor = val; return true; }
        return UINode::SetPropertyVec4(propName, val);
    }

    void UIRadialGaugeNode::OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) {
        (void)defaultFont;
        if (!Visible) return;
        const float clampedVal = std::clamp(Value, 0.0f, 1.0f);
        const glm::vec4 activeColor = (ThresholdValue < 1.0f && clampedVal >= ThresholdValue) ? ThresholdColor : Color;
        canvas.DrawRadialArc(ComputedRect, StartAngle, EndAngle, clampedVal, Thickness, activeColor, TrackColor);

        if (ShowTicks && TickCount > 0) {
            const float cx = ComputedRect.X + ComputedRect.Width * 0.5f;
            const float cy = ComputedRect.Y + ComputedRect.Height * 0.5f;
            const float outerR = std::min(ComputedRect.Width, ComputedRect.Height) * 0.5f;
            const float tickRadius = std::max(2.0f, outerR - Thickness * 0.5f);
            const float startRad = glm::radians(StartAngle);
            const float endRad = glm::radians(EndAngle);
            const float twoPi = 6.28318530718f;
            float totalSpan = std::fmod(std::fmod(endRad - startRad, twoPi) + twoPi, twoPi);
            if (totalSpan <= 0.0001f) totalSpan = twoPi;

            for (int32_t i = 0; i <= TickCount; ++i) {
                const float frac = static_cast<float>(i) / static_cast<float>(TickCount);
                const float angle = startRad + totalSpan * frac;
                const bool isMajor = (i % 2 == 0);
                const float tickSize = isMajor ? 4.0f : 2.5f;
                const float px = cx + std::cos(angle) * tickRadius - tickSize * 0.5f;
                const float py = cy + std::sin(angle) * tickRadius - tickSize * 0.5f;
                const glm::vec4 tickCol = (ThresholdValue < 1.0f && frac >= ThresholdValue)
                    ? ThresholdColor
                    : (isMajor ? glm::vec4(0.89f, 0.91f, 0.94f, 0.70f) : glm::vec4(0.58f, 0.64f, 0.72f, 0.45f));
                canvas.DrawRect(UIRect{ px, py, tickSize, tickSize }, UIStyle{
                    .BackgroundColor = tickCol,
                    .BorderColor = glm::vec4(0.0f),
                    .CornerRadius = tickSize * 0.5f,
                    .BorderWidth = 0.0f
                });
            }
        }
    }

    // --- UIBoxContainerNode (Row / Column) ---
    bool UIBoxContainerNode::SetPropertyFloat(std::string_view propName, float val) {
        if (propName == "spacing") { Spacing = val; return true; }
        return UINode::SetPropertyFloat(propName, val);
    }

    // --- UIScrollViewNode ---
    bool UIScrollViewNode::SetPropertyBool(std::string_view propName, bool val) {
        if (propName == "horizontalScroll") { HorizontalScroll = val; return true; }
        if (propName == "verticalScroll") { VerticalScroll = val; return true; }
        if (propName == "showScrollbar") { ShowScrollbar = val; return true; }
        return UIRectangleNode::SetPropertyBool(propName, val);
    }

    bool UIScrollViewNode::SetPropertyFloat(std::string_view propName, float val) {
        if (propName == "scrollSensitivity") { ScrollSensitivity = val; return true; }
        return UIRectangleNode::SetPropertyFloat(propName, val);
    }

    void UIScrollViewNode::OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) {
        (void)defaultFont;
        if (!Visible) return;
        if (Style.BackgroundColor.a > 0.0f || Style.BorderWidth > 0.0f) {
            canvas.DrawRect(ComputedRect, Style);
        }
    }

    // --- UIButtonNode ---
    bool UIButtonNode::SetProperty(std::string_view propName, std::string_view strVal) {
        if (propName == "onClick" || propName == "onClickAction" || propName == "action") {
            OnClickAction = std::string(strVal); return true;
        }
        if (propName == "navUp") { NavUp = std::string(strVal); return true; }
        if (propName == "navDown") { NavDown = std::string(strVal); return true; }
        if (propName == "navLeft") { NavLeft = std::string(strVal); return true; }
        if (propName == "navRight") { NavRight = std::string(strVal); return true; }
        if (propName == "normalColor" || propName == "color" || propName == "backgroundColor") {
            NormalColor = ParseHexColor(strVal);
            Style.BackgroundColor = NormalColor;
            return true;
        }
        if (propName == "hoverColor") { HoverColor = ParseHexColor(strVal); return true; }
        if (propName == "pressedColor") { PressedColor = ParseHexColor(strVal); return true; }
        if (propName == "disabledColor") { DisabledColor = ParseHexColor(strVal); return true; }
        return UIRectangleNode::SetProperty(propName, strVal);
    }

    bool UIButtonNode::SetPropertyVec4(std::string_view propName, const glm::vec4& val) {
        if (propName == "normalColor" || propName == "color" || propName == "backgroundColor") {
            NormalColor = val;
            Style.BackgroundColor = val;
            return true;
        }
        if (propName == "hoverColor") { HoverColor = val; return true; }
        if (propName == "pressedColor") { PressedColor = val; return true; }
        if (propName == "disabledColor") { DisabledColor = val; return true; }
        return UIRectangleNode::SetPropertyVec4(propName, val);
    }

    void UIButtonNode::OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) {
        (void)defaultFont;
        if (!Visible) return;

        UIStyle currentStyle = Style;
        if (!Enabled) {
            currentStyle.BackgroundColor = DisabledColor;
        } else if (IsPressed) {
            currentStyle.BackgroundColor = PressedColor;
        } else if (IsHovered || IsFocused) {
            currentStyle.BackgroundColor = HoverColor;
        } else {
            currentStyle.BackgroundColor = NormalColor;
        }

        canvas.DrawRect(ComputedRect, currentStyle);
    }

} // namespace Kite
