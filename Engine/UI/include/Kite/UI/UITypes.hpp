#pragma once
#include <glm/glm.hpp>
#include <Kite/CanvasRenderer.hpp>
#include <cstdint>
#include <string>
#include <string_view>

namespace Kite {

    using UINodeUID = uint64_t;
    inline constexpr UINodeUID kInvalidNodeUID = 0;

    enum class UIAnchor : uint8_t {
        TopLeft = 0,
        TopCenter,
        TopRight,
        CenterLeft,
        Center,
        CenterRight,
        BottomLeft,
        BottomCenter,
        BottomRight,
        TopStretch,
        BottomStretch,
        StretchAll
    };

    enum class UIPrimitiveType : uint32_t {
        SDF_Rect      = 0,
        Sprite        = 1,
        MSDF_Text     = 2,
        SDF_RadialArc = 3,
        BitmapText    = 4
    };

    enum class UIBindingType : uint8_t {
        Direct = 0,        // "{Vehicle.SpeedKmh}"
        Interpolated,      // "FPS: {Engine.FPS}"
        Ternary            // "{Vehicle.IsRedline ? #FF1E42FF : #00F5D4FF}"
    };

    enum class UICanvasScaleMode : uint8_t {
        ScaleWithScreenSize = 0,
        ConstantPixelSize   = 1,
        LetterboxFit        = 2
    };

    enum class UITextAlign : uint8_t {
        Left = 0,
        Center = 1,
        Right = 2
    };

    struct UIRect {
        float X = 0.0f;
        float Y = 0.0f;
        float Width = 0.0f;
        float Height = 0.0f;

        bool operator==(const UIRect&) const = default;

        constexpr bool Contains(const glm::vec2& pt) const {
            return pt.x >= X && pt.x <= (X + Width) &&
                   pt.y >= Y && pt.y <= (Y + Height);
        }

        constexpr UIRect Intersect(const UIRect& other) const {
            float x0 = (X > other.X) ? X : other.X;
            float y0 = (Y > other.Y) ? Y : other.Y;
            float x1 = ((X + Width) < (other.X + other.Width)) ? (X + Width) : (other.X + other.Width);
            float y1 = ((Y + Height) < (other.Y + other.Height)) ? (Y + Height) : (other.Y + other.Height);
            if (x1 <= x0 || y1 <= y0) return { 0.0f, 0.0f, 0.0f, 0.0f };
            return { x0, y0, x1 - x0, y1 - y0 };
        }
    };

    constexpr glm::vec4 UIColorFromRGBA8(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
        return { r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f };
    }

    struct UIStyle {
        glm::vec4 BackgroundColor = UIColorFromRGBA8(18, 23, 33, 217);
        glm::vec4 BorderColor = UIColorFromRGBA8(56, 189, 248, 255);
        float CornerRadius = 0.0f;
        float BorderWidth  = 0.0f;

        bool operator==(const UIStyle&) const = default;
    };

    using UIVertex = CanvasVertex;

    const char* UIAnchorToString(UIAnchor anchor);
    UIAnchor StringToUIAnchor(std::string_view str);
    bool TryParseUIAnchor(std::string_view str, UIAnchor& outAnchor);

    const char* UIPrimitiveTypeToString(UIPrimitiveType type);
    UIPrimitiveType StringToUIPrimitiveType(std::string_view str);

    const char* UICanvasScaleModeToString(UICanvasScaleMode mode);
    bool TryParseUICanvasScaleMode(std::string_view str, UICanvasScaleMode& outMode);

    const char* UITextAlignToString(UITextAlign align);
    bool TryParseUITextAlign(std::string_view str, UITextAlign& outAlign);

} // namespace Kite
