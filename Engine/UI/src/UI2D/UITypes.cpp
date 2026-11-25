#include <Axle/UI/UITypes.hpp>
#include <algorithm>

namespace Axle {

    const char* UIAnchorToString(UIAnchor anchor) {
        switch (anchor) {
            case UIAnchor::TopLeft:       return "TopLeft";
            case UIAnchor::TopCenter:     return "TopCenter";
            case UIAnchor::TopRight:      return "TopRight";
            case UIAnchor::CenterLeft:    return "CenterLeft";
            case UIAnchor::Center:        return "Center";
            case UIAnchor::CenterRight:   return "CenterRight";
            case UIAnchor::BottomLeft:    return "BottomLeft";
            case UIAnchor::BottomCenter:  return "BottomCenter";
            case UIAnchor::BottomRight:   return "BottomRight";
            case UIAnchor::TopStretch:    return "TopStretch";
            case UIAnchor::BottomStretch: return "BottomStretch";
            case UIAnchor::StretchAll:    return "StretchAll";
            default:                      return "Unknown";
        }
    }

    bool TryParseUIAnchor(std::string_view str, UIAnchor& outAnchor) {
        if (str == "TopLeft" || str == "top_left") { outAnchor = UIAnchor::TopLeft; return true; }
        if (str == "TopCenter" || str == "top_center" || str == "top") { outAnchor = UIAnchor::TopCenter; return true; }
        if (str == "TopRight" || str == "top_right") { outAnchor = UIAnchor::TopRight; return true; }
        if (str == "CenterLeft" || str == "center_left" || str == "left") { outAnchor = UIAnchor::CenterLeft; return true; }
        if (str == "Center" || str == "center") { outAnchor = UIAnchor::Center; return true; }
        if (str == "CenterRight" || str == "center_right" || str == "right") { outAnchor = UIAnchor::CenterRight; return true; }
        if (str == "BottomLeft" || str == "bottom_left") { outAnchor = UIAnchor::BottomLeft; return true; }
        if (str == "BottomCenter" || str == "bottom_center" || str == "bottom") { outAnchor = UIAnchor::BottomCenter; return true; }
        if (str == "BottomRight" || str == "bottom_right") { outAnchor = UIAnchor::BottomRight; return true; }
        if (str == "TopStretch" || str == "top_stretch") { outAnchor = UIAnchor::TopStretch; return true; }
        if (str == "BottomStretch" || str == "bottom_stretch") { outAnchor = UIAnchor::BottomStretch; return true; }
        if (str == "StretchAll" || str == "stretch_all" || str == "fill" || str == "stretch") { outAnchor = UIAnchor::StretchAll; return true; }
        return false;
    }

    UIAnchor StringToUIAnchor(std::string_view str) {
        UIAnchor parsed = UIAnchor::TopLeft;
        TryParseUIAnchor(str, parsed);
        return parsed;
    }

    const char* UIPrimitiveTypeToString(UIPrimitiveType type) {
        switch (type) {
            case UIPrimitiveType::SDF_Rect:      return "SDF_Rect";
            case UIPrimitiveType::Sprite:        return "Sprite";
            case UIPrimitiveType::BitmapText:    return "BitmapText";
            case UIPrimitiveType::MSDF_Text:     return "MSDF_Text";
            case UIPrimitiveType::SDF_RadialArc: return "SDF_RadialArc";
            default:                             return "Unknown";
        }
    }

    UIPrimitiveType StringToUIPrimitiveType(std::string_view str) {
        if (str == "SDF_Rect" || str == "Rect" || str == "Rectangle" || str == "Panel") return UIPrimitiveType::SDF_Rect;
        if (str == "Sprite" || str == "Image") return UIPrimitiveType::Sprite;
        if (str == "BitmapText") return UIPrimitiveType::BitmapText;
        if (str == "MSDF_Text" || str == "Text" || str == "Label") return UIPrimitiveType::MSDF_Text;
        if (str == "SDF_RadialArc" || str == "RadialArc" || str == "Gauge") return UIPrimitiveType::SDF_RadialArc;
        return UIPrimitiveType::SDF_Rect;
    }

    const char* UICanvasScaleModeToString(UICanvasScaleMode mode) {
        switch (mode) {
            case UICanvasScaleMode::ScaleWithScreenSize: return "ScaleWithScreenSize";
            case UICanvasScaleMode::ConstantPixelSize:   return "ConstantPixelSize";
            case UICanvasScaleMode::LetterboxFit:        return "LetterboxFit";
            default:                                     return "ScaleWithScreenSize";
        }
    }

    bool TryParseUICanvasScaleMode(std::string_view str, UICanvasScaleMode& outMode) {
        if (str == "ScaleWithScreenSize" || str == "scale_with_screen_size") {
            outMode = UICanvasScaleMode::ScaleWithScreenSize;
            return true;
        }
        if (str == "ConstantPixelSize" || str == "constant_pixel_size") {
            outMode = UICanvasScaleMode::ConstantPixelSize;
            return true;
        }
        if (str == "LetterboxFit" || str == "letterbox_fit") {
            outMode = UICanvasScaleMode::LetterboxFit;
            return true;
        }
        return false;
    }

    const char* UITextAlignToString(UITextAlign align) {
        switch (align) {
            case UITextAlign::Left:   return "Left";
            case UITextAlign::Center: return "Center";
            case UITextAlign::Right:  return "Right";
            default:                  return "Left";
        }
    }

    bool TryParseUITextAlign(std::string_view str, UITextAlign& outAlign) {
        if (str == "Left" || str == "left") { outAlign = UITextAlign::Left; return true; }
        if (str == "Center" || str == "center") { outAlign = UITextAlign::Center; return true; }
        if (str == "Right" || str == "right") { outAlign = UITextAlign::Right; return true; }
        return false;
    }

} // namespace Axle
