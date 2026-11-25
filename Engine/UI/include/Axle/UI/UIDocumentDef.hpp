#pragma once
#include <Axle/UI/UITypes.hpp>
#include <Axle/UI/RectTransform.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Axle {

    enum class UINodeType : uint8_t {
        Canvas = 0,
        Panel,
        Text,
        Image,
        Button,
        ProgressBar,
        RadialGauge,
        Row,
        Column,
        ScrollView
    };

    enum class UIDependencyKind : uint8_t {
        Image = 0,
        Font = 1,
        CanvasTemplate = 2,
        RuntimeTarget = 3
    };

    struct UIDependency {
        UINodeUID OwnerNodeUID = kInvalidNodeUID;
        std::string PropertyName;
        UIDependencyKind Kind = UIDependencyKind::Image;
        std::string AssetRef;
        bool Required = true;

        bool operator==(const UIDependency&) const = default;
    };

    struct UIValidationDiagnostic {
        std::string Message;
        size_t Line = 0;
        size_t Column = 0;
        UINodeUID NodeUID = kInvalidNodeUID;
        bool IsWarning = false;

        std::string Format() const;
    };

    struct UIBindingDef {
        UINodeUID TargetNodeUID = kInvalidNodeUID;
        std::string PropertyName;
        UIBindingType Type = UIBindingType::Direct;
        std::string SourceKey;
        std::vector<std::string> SourceKeys;
        std::string TemplateText;
        std::string TrueValue;
        std::string FalseValue;
        std::string DefaultValue;

        bool operator==(const UIBindingDef&) const = default;
    };

    /// @brief Immutable authored UI node description with zero runtime interaction or layout state.
    struct UINodeDef {
        UINodeUID UID = kInvalidNodeUID;
        UINodeType Type = UINodeType::Panel;
        std::string ID;

        UINodeUID ParentUID = kInvalidNodeUID;
        std::vector<UINodeUID> ChildUIDs;

        // Core hierarchy / visibility / stacking / clipping
        bool Visible = true;
        bool Enabled = true;
        bool RaycastTarget = true;
        bool ClipChildren = false;
        int32_t ZIndex = 0;

        // Layout (UseRectTransform kept strictly until M18-A2 deletes legacy layout branch)
        bool UseRectTransform = false;
        UIAnchor Anchor = UIAnchor::TopLeft;
        glm::vec2 Position{ 0.0f, 0.0f };
        glm::vec2 Size{ 100.0f, 100.0f };
        glm::vec4 Margin{ 0.0f };
        glm::vec4 Padding{ 0.0f };
        glm::vec2 MinSize{ 0.0f, 0.0f };
        glm::vec2 MaxSize{ 0.0f, 0.0f };
        RectTransform Transform{};

        // Canvas properties
        glm::vec2 ReferenceResolution{ 1920.0f, 1080.0f };
        UICanvasScaleMode ScaleMode = UICanvasScaleMode::ScaleWithScreenSize;
        float MatchWidthOrHeight = 0.5f;

        // Style (Panel / Button / ScrollView)
        UIStyle Style{};

        // Text properties
        std::string Text;
        std::string FontPath;
        float FontSize = 24.0f;
        glm::vec4 TextColor{ 1.0f };
        bool AutoSize = true;
        UITextAlign TextAlign = UITextAlign::Left;
        bool FontOptional = false;

        // Image properties
        std::string TexturePath;
        glm::vec4 TintColor{ 1.0f };
        bool ImageOptional = false;

        // Button properties
        glm::vec4 NormalColor = UIColorFromRGBA8(31, 41, 59, 242);
        glm::vec4 HoverColor = UIColorFromRGBA8(51, 64, 84, 255);
        glm::vec4 PressedColor = UIColorFromRGBA8(3, 133, 199, 255);
        glm::vec4 DisabledColor = UIColorFromRGBA8(26, 31, 41, 166);
        std::string OnClickAction;
        std::string NavUp;
        std::string NavDown;
        std::string NavLeft;
        std::string NavRight;

        // ProgressBar properties
        float ProgressValue = 0.5f;
        glm::vec4 FillColor = UIColorFromRGBA8(15, 184, 128, 255);
        glm::vec4 BackgroundColor = UIColorFromRGBA8(31, 41, 59, 230);
        float CornerRadius = 4.0f;

        // RadialGauge properties
        float GaugeValue = 0.0f;
        float StartAngle = -225.0f;
        float EndAngle = 45.0f;
        float Thickness = 18.0f;
        glm::vec4 GaugeColor = UIColorFromRGBA8(0, 245, 212, 255);
        glm::vec4 TrackColor = UIColorFromRGBA8(31, 41, 59, 153);
        bool ShowTicks = false;
        int32_t TickCount = 16;
        float ThresholdValue = 1.0f;
        glm::vec4 ThresholdColor = UIColorFromRGBA8(240, 69, 69, 255);

        // Container properties (Row / Column)
        float Spacing = 4.0f;

        // ScrollView properties
        bool HorizontalScroll = false;
        bool VerticalScroll = true;
        bool ShowScrollbar = true;
        float ScrollSensitivity = 24.0f;

        static UINodeDef CreateDefault(UINodeType type, UINodeUID uid = kInvalidNodeUID);
        bool operator==(const UINodeDef&) const = default;
    };

    /// @brief Immutable authored Canvas asset definition keyed by stable uint64_t UINodeUIDs.
    struct UIDocumentDef {
        static constexpr size_t kMaxTreeDepth = 64;

        uint64_t FileIdentityUUID = 0;
        UINodeUID RootUID = kInvalidNodeUID;
        uint64_t NextNodeUID = 1;
        std::vector<UINodeDef> Nodes;
        std::vector<UIBindingDef> Bindings;

        UINodeUID AllocateNodeUID();
        const UINodeDef* FindNode(UINodeUID uid) const;
        UINodeDef* FindNodeMutable(UINodeUID uid);
        const UINodeDef* FindNodeByID(std::string_view id) const;

        bool Validate(UIValidationDiagnostic* outError = nullptr) const;
        std::vector<UIDependency> EnumerateDependencies() const;

        bool operator==(const UIDocumentDef&) const = default;
    };

    const char* UINodeTypeToString(UINodeType type);
    const char* UINodeTypeBlockName(UINodeType type);
    bool ParseUINodeType(std::string_view typeName, UINodeType& outType);

} // namespace Axle
