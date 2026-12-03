#pragma once
#include <Kite/Export.hpp>
#include <Kite/UI/UITypes.hpp>
#include <Kite/UI/RectTransform.hpp>
#include <Kite/UI/Canvas2D.hpp>
#include <Kite/UI/UIFont.hpp>
#include <string>
#include <string_view>
#include <vector>
#include <memory>

namespace Kite {

    class UINode {
    public:
        UINode() {
            Transform.AnchorMin = { 0.0f, 0.0f };
            Transform.AnchorMax = { 0.0f, 0.0f };
            Transform.Pivot = { 0.0f, 0.0f };
            Transform.AnchoredPosition = { 0.0f, 0.0f };
            Transform.SizeDelta = { 100.0f, 100.0f };
        }
        virtual ~UINode() = default;
        virtual std::string_view GetTypeName() const = 0;

        UINodeUID   UID = kInvalidNodeUID;
        std::string ID;
        UINode* Parent = nullptr;
        std::vector<UINode*> Children;

        glm::vec4 Margin{ 0.0f };  // x: Left, y: Top, z: Right, w: Bottom
        glm::vec4 Padding{ 0.0f }; // x: Left, y: Top, z: Right, w: Bottom
        glm::vec2 MinSize{ 0.0f, 0.0f };
        glm::vec2 MaxSize{ 0.0f, 0.0f };
        int32_t   ZIndex   = 0;
        bool      Visible  = true;
        bool      Enabled  = true;
        bool      RaycastTarget = true;
        bool      ClipChildren  = false;
        bool      Optional = false;

        RectTransform Transform{};

        glm::vec2 DesiredSize{ 0.0f };
        UIRect    ComputedRect{};
        UIRect    EffectiveClipRect{};
        bool      HasClipRect = false;
        glm::vec2 WorldCorners[4]{};
        bool      VisibleInHierarchy = true;
        bool      EnabledInHierarchy = true;
        uint32_t  DisplayOrder = 0;

        virtual void OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) = 0;

        KITE_API virtual bool SetProperty(std::string_view propName, std::string_view strVal);
        KITE_API virtual bool SetPropertyFloat(std::string_view propName, float val);
        KITE_API virtual bool SetPropertyBool(std::string_view propName, bool val);
        KITE_API virtual bool SetPropertyVec2(std::string_view propName, const glm::vec2& val);
        KITE_API virtual bool SetPropertyVec4(std::string_view propName, const glm::vec4& val);

        KITE_API static bool TryParseHexColor(std::string_view hexStr, glm::vec4& outColor);
        KITE_API static glm::vec4 ParseHexColor(std::string_view hexStr);
        KITE_API static std::string ToHexColor(const glm::vec4& color);
        KITE_API static UIAnchor ParseAnchor(std::string_view anchorStr);
    };

    class UICanvasNode : public UINode {
    public:
        UICanvasNode() {
            RaycastTarget = false;
            Transform.AnchorMin = { 0.0f, 0.0f };
            Transform.AnchorMax = { 1.0f, 1.0f };
            Transform.Pivot = { 0.5f, 0.5f };
            Transform.SizeDelta = { 0.0f, 0.0f };
            Transform.AnchoredPosition = { 0.0f, 0.0f };
        }
        std::string_view GetTypeName() const override { return "Canvas"; }
        glm::vec2 ReferenceResolution{ 1920.0f, 1080.0f };
        UICanvasScaleMode ScaleMode = UICanvasScaleMode::ScaleWithScreenSize;
        float MatchWidthOrHeight = 0.5f;
        KITE_API bool SetProperty(std::string_view propName, std::string_view strVal) override;
        KITE_API bool SetPropertyVec2(std::string_view propName, const glm::vec2& val) override;
        KITE_API bool SetPropertyFloat(std::string_view propName, float val) override;
        void OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) override {}
    };

    class UIRectangleNode : public UINode {
    public:
        std::string_view GetTypeName() const override { return "Rectangle"; }
        UIStyle Style{};
        KITE_API bool SetProperty(std::string_view propName, std::string_view strVal) override;
        KITE_API bool SetPropertyFloat(std::string_view propName, float val) override;
        KITE_API bool SetPropertyVec4(std::string_view propName, const glm::vec4& val) override;
        KITE_API void OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) override;
    };

    class UITextNode : public UINode {
    public:
        UITextNode() {
            Transform.SizeDelta = { 0.0f, 0.0f };
            RaycastTarget = false;
        }
        std::string_view GetTypeName() const override { return "Text"; }
        std::string Text = "";
        std::string FontPath = "";
        float FontSize = 24.0f;
        glm::vec4 Color{ 1.0f };
        bool AutoSize = true;
        UITextAlign TextAlign = UITextAlign::Left;

        KITE_API bool SetProperty(std::string_view propName, std::string_view strVal) override;
        KITE_API bool SetPropertyFloat(std::string_view propName, float val) override;
        KITE_API bool SetPropertyBool(std::string_view propName, bool val) override;
        KITE_API bool SetPropertyVec4(std::string_view propName, const glm::vec4& val) override;
        KITE_API void OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) override;
    };

    class UIImageNode : public UINode {
    public:
        std::string_view GetTypeName() const override { return "Image"; }
        std::string TexturePath;
        uint32_t BindlessTextureIndex = 0;
        glm::vec4 TintColor{ 1.0f };
        KITE_API bool SetProperty(std::string_view propName, std::string_view strVal) override;
        KITE_API bool SetPropertyVec4(std::string_view propName, const glm::vec4& val) override;
        KITE_API void OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) override;
    };

    class UIProgressBarNode : public UINode {
    public:
        UIProgressBarNode() { RaycastTarget = false; }
        std::string_view GetTypeName() const override { return "ProgressBar"; }
        float Value = 0.5f;
        glm::vec4 FillColor = UIColorFromRGBA8(15, 184, 128, 255);
        glm::vec4 BackgroundColor = UIColorFromRGBA8(31, 41, 59, 230);
        float CornerRadius = 4.0f;

        KITE_API bool SetProperty(std::string_view propName, std::string_view strVal) override;
        KITE_API bool SetPropertyFloat(std::string_view propName, float val) override;
        KITE_API bool SetPropertyVec4(std::string_view propName, const glm::vec4& val) override;
        KITE_API void OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) override;
    };

    class UIRadialGaugeNode : public UINode {
    public:
        UIRadialGaugeNode() { RaycastTarget = false; }
        std::string_view GetTypeName() const override { return "RadialGauge"; }
        float Value      = 0.0f;
        float StartAngle = -225.0f;
        float EndAngle   = 45.0f;
        float Thickness  = 18.0f;
        glm::vec4 Color = UIColorFromRGBA8(0, 245, 212, 255);
        glm::vec4 TrackColor = UIColorFromRGBA8(31, 41, 59, 153);
        bool ShowTicks = false;
        int32_t TickCount = 16;
        float ThresholdValue = 1.0f;
        glm::vec4 ThresholdColor = UIColorFromRGBA8(240, 69, 69, 255);

        KITE_API bool SetProperty(std::string_view propName, std::string_view strVal) override;
        KITE_API bool SetPropertyFloat(std::string_view propName, float val) override;
        KITE_API bool SetPropertyBool(std::string_view propName, bool val) override;
        KITE_API bool SetPropertyVec4(std::string_view propName, const glm::vec4& val) override;
        KITE_API void OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) override;
    };

    class UIBoxContainerNode : public UINode {
    public:
        explicit UIBoxContainerNode(bool vertical = true) : IsVertical(vertical) {
            Transform.SizeDelta = glm::vec2(0.0f);
            RaycastTarget = false;
        }
        std::string_view GetTypeName() const override { return IsVertical ? "Column" : "Row"; }
        bool IsVertical = true;
        float Spacing = 4.0f;

        KITE_API bool SetPropertyFloat(std::string_view propName, float val) override;
        void OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) override {}
    };

    class UIScrollViewNode : public UIRectangleNode {
    public:
        UIScrollViewNode() {
            Transform.SizeDelta = { 320.0f, 240.0f };
            ClipChildren = true;
            RaycastTarget = true;
            Style.BackgroundColor = { 0.0f, 0.0f, 0.0f, 0.0f };
        }
        std::string_view GetTypeName() const override { return "ScrollView"; }
        bool HorizontalScroll = false;
        bool VerticalScroll = true;
        bool ShowScrollbar = true;
        float ScrollSensitivity = 24.0f;
        glm::vec2 ScrollOffset{ 0.0f, 0.0f };
        glm::vec2 ScrollContentSize{ 0.0f, 0.0f };

        KITE_API bool SetPropertyBool(std::string_view propName, bool val) override;
        KITE_API bool SetPropertyFloat(std::string_view propName, float val) override;
        KITE_API void OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) override;
    };

    class UIButtonNode : public UIRectangleNode {
    public:
        std::string_view GetTypeName() const override { return "Button"; }
        glm::vec4 NormalColor = UIColorFromRGBA8(31, 41, 59, 242);
        glm::vec4 HoverColor = UIColorFromRGBA8(51, 64, 84, 255);
        glm::vec4 PressedColor = UIColorFromRGBA8(3, 133, 199, 255);
        glm::vec4 DisabledColor = UIColorFromRGBA8(26, 31, 41, 166);
        std::string OnClickAction;
        std::string NavUp, NavDown, NavLeft, NavRight;
        bool IsHovered = false;
        bool IsPressed = false;
        bool IsFocused = false;

        KITE_API bool SetProperty(std::string_view propName, std::string_view strVal) override;
        KITE_API bool SetPropertyVec4(std::string_view propName, const glm::vec4& val) override;
        KITE_API void OnDraw(Canvas2D& canvas, const std::shared_ptr<UIFont>& defaultFont) override;
    };

} // namespace Kite
