#pragma once
#include <Axle/UI/UITypes.hpp>
#include <Axle/UI/RectTransform.hpp>
#include <Axle/UI/UIDocumentDef.hpp>
#include <Axle/UI/UIDataContext.hpp>
#include <Axle/UI/UIFont.hpp>
#include <Axle/UI/Canvas2D.hpp>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Axle {

    struct UIActionRequest {
        std::string ActionName;
        UINodeUID SourceNodeUID = kInvalidNodeUID;
    };

    /// @brief Per-consumer mutable runtime node state instantiated from an immutable UINodeDef.
    struct UINodeInstance {
        UINodeUID UID = kInvalidNodeUID;
        UINodeType Type = UINodeType::Panel;
        std::string ID;
        UINodeUID ParentUID = kInvalidNodeUID;
        std::vector<UINodeUID> ChildUIDs;

        bool Visible = true;
        bool Enabled = true;
        bool RaycastTarget = true;
        bool ClipChildren = false;
        int32_t ZIndex = 0;

        bool UseRectTransform = false;
        UIAnchor Anchor = UIAnchor::TopLeft;
        glm::vec2 Position{ 0.0f, 0.0f };
        glm::vec2 Size{ 100.0f, 100.0f };
        glm::vec4 Margin{ 0.0f };
        glm::vec4 Padding{ 0.0f };
        glm::vec2 MinSize{ 0.0f, 0.0f };
        glm::vec2 MaxSize{ 0.0f, 0.0f };
        RectTransform Transform{};

        glm::vec2 ReferenceResolution{ 1920.0f, 1080.0f };
        UICanvasScaleMode ScaleMode = UICanvasScaleMode::ScaleWithScreenSize;
        float MatchWidthOrHeight = 0.5f;

        UIStyle Style{};
        std::string Text;
        std::string FontPath;
        float FontSize = 24.0f;
        glm::vec4 TextColor{ 1.0f };
        bool AutoSize = true;
        UITextAlign TextAlign = UITextAlign::Left;

        std::string TexturePath;
        uint32_t BindlessTextureIndex = 0;
        glm::vec4 TintColor{ 1.0f };

        glm::vec4 NormalColor = UIColorFromRGBA8(31, 41, 59, 242);
        glm::vec4 HoverColor = UIColorFromRGBA8(51, 64, 84, 255);
        glm::vec4 PressedColor = UIColorFromRGBA8(3, 133, 199, 255);
        glm::vec4 DisabledColor = UIColorFromRGBA8(26, 31, 41, 166);
        std::string OnClickAction;
        std::string NavUp;
        std::string NavDown;
        std::string NavLeft;
        std::string NavRight;

        float ProgressValue = 0.5f;
        glm::vec4 FillColor = UIColorFromRGBA8(15, 184, 128, 255);
        glm::vec4 BackgroundColor = UIColorFromRGBA8(31, 41, 59, 230);
        float CornerRadius = 4.0f;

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

        float Spacing = 4.0f;
        bool HorizontalScroll = false;
        bool VerticalScroll = true;
        bool ShowScrollbar = true;
        float ScrollSensitivity = 24.0f;

        // Per-instance runtime/layout/interaction state
        glm::vec2 DesiredSize{ 0.0f, 0.0f };
        UIRect ComputedRect{};
        UIRect EffectiveClipRect{};
        bool VisibleInHierarchy = true;
        bool EnabledInHierarchy = true;
        bool IsHovered = false;
        bool IsPressed = false;
        bool IsFocused = false;
        glm::vec2 ScrollOffset{ 0.0f, 0.0f };
        glm::vec2 ScrollContentSize{ 0.0f, 0.0f };
    };

    /// @brief Per-scene / per-preview isolated UI runtime state referencing an immutable UIDocumentDef.
    class UIInstance {
    public:
        UIInstance();
        explicit UIInstance(std::shared_ptr<const UIDocumentDef> definition);

        void SetDefinition(std::shared_ptr<const UIDocumentDef> definition);
        const std::shared_ptr<const UIDocumentDef>& GetDefinition() const noexcept { return m_Definition; }

        std::shared_ptr<UIInstance> Clone() const;

        UINodeInstance* FindNode(UINodeUID uid);
        const UINodeInstance* FindNode(UINodeUID uid) const;
        UINodeInstance* FindNodeByID(std::string_view id);
        const UINodeInstance* FindNodeByID(std::string_view id) const;

        UINodeUID GetRootUID() const noexcept { return m_RootUID; }
        size_t GetNodeCount() const noexcept { return m_Nodes.size(); }
        float GetComputedDPIScale() const noexcept { return m_ComputedDPIScale; }
        const std::shared_ptr<UIFont>& GetDefaultFont() const noexcept { return m_DefaultFont; }
        void SetDefaultFont(std::shared_ptr<UIFont> font) { m_DefaultFont = std::move(font); }

        void MarkLayoutDirty() noexcept { m_LayoutDirty = true; }
        bool IsLayoutDirty() const noexcept { return m_LayoutDirty; }

        void UpdateLayout(const glm::vec2& viewportSize, bool force = false);
        void EvaluateBindings(const UIDataContext& context);
        bool ProcessInput(const glm::vec2& mousePos, bool mouseDown, bool mouseClicked, const UIDataContext& context);
        bool NavigateFocus(std::string_view direction);
        bool ActivateFocusedButton(const UIDataContext& context);
        void Render(Canvas2D& canvas);
        void ClearInteractionState();

    private:
        struct BindingRuntimeState {
            UIBindingDef Def{};
            UIDataValue LastValue{};
            bool HasEvaluated = false;
        };

        void RebuildFromDefinition();
        glm::vec2 MeasureRecursive(UINodeInstance& node);
        void ArrangeRecursive(UINodeInstance& node, const UIRect& parentRect);
        void RenderRecursive(const UINodeInstance& node, Canvas2D& canvas);
        bool IsVisibleInHierarchy(const UINodeInstance& node) const;

        std::shared_ptr<const UIDocumentDef> m_Definition;
        UINodeUID m_RootUID = kInvalidNodeUID;
        std::vector<UINodeInstance> m_Nodes;
        std::unordered_map<UINodeUID, size_t> m_UIDToIndex;
        std::unordered_map<std::string, size_t> m_IDToIndex;
        std::vector<BindingRuntimeState> m_BindingStates;
        std::shared_ptr<UIFont> m_DefaultFont;

        float m_ComputedDPIScale = 1.0f;
        glm::vec2 m_LastLayoutViewportSize{ 0.0f, 0.0f };
        bool m_LayoutDirty = true;
        UINodeUID m_CapturedNodeUID = kInvalidNodeUID;
        UINodeUID m_FocusedNodeUID = kInvalidNodeUID;
    };

} // namespace Axle
