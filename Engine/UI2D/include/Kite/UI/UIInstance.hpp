#pragma once
#include <Kite/Export.hpp>
#include <Kite/UI/UITypes.hpp>
#include <Kite/UI/UICanvasMapping.hpp>
#include <Kite/UI/RectTransform.hpp>
#include <Kite/UI/UIDocumentDef.hpp>
#include <Kite/UI/UIDataContext.hpp>
#include <Kite/UI/UIFont.hpp>
#include <Kite/UI/Canvas2D.hpp>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite {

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
        bool FontOptional = false;
        std::shared_ptr<UIFont> ResolvedFont;

        std::string TexturePath;
        uint32_t BindlessTextureIndex = 0;
        glm::vec4 TintColor{ 1.0f };
        bool ImageOptional = false;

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
        bool HasClipRect = false;
        glm::vec2 WorldCorners[4]{};
        bool VisibleInHierarchy = true;
        bool EnabledInHierarchy = true;
        uint32_t DisplayOrder = 0;
        bool IsHovered = false;
        bool IsPressed = false;
        bool IsFocused = false;
        glm::vec2 ScrollOffset{ 0.0f, 0.0f };
        glm::vec2 ScrollContentSize{ 0.0f, 0.0f };
    };

    struct UIPointerInput {
        glm::vec2 LogicalPos{ 0.0f, 0.0f };
        bool MouseDown = false;
        bool MouseJustPressed = false;
        bool MouseJustReleased = false;
        float WheelDeltaY = 0.0f;
    };

    struct QueuedUIAction {
        UINodeUID SourceNodeUID = kInvalidNodeUID;
        std::string ActionName;
    };

    /// @brief Per-scene / per-preview isolated UI runtime state referencing an immutable UIDocumentDef.
    class UIInstance {
    public:
        KITE_API UIInstance();
        KITE_API explicit UIInstance(std::shared_ptr<const UIDocumentDef> definition);

        KITE_API void SetDefinition(std::shared_ptr<const UIDocumentDef> definition);
        const std::shared_ptr<const UIDocumentDef>& GetDefinition() const noexcept { return m_Definition; }

        KITE_API std::shared_ptr<UIInstance> Clone() const;

        KITE_API UINodeInstance* FindNode(UINodeUID uid);
        KITE_API const UINodeInstance* FindNode(UINodeUID uid) const;
        KITE_API UINodeInstance* FindNodeByID(std::string_view id);
        KITE_API const UINodeInstance* FindNodeByID(std::string_view id) const;

        UINodeUID GetRootUID() const noexcept { return m_RootUID; }
        size_t GetNodeCount() const noexcept { return m_Nodes.size(); }
        float GetComputedDPIScale() const noexcept { return m_LastMapping.IsValid ? m_LastMapping.LogicalToPhysicalScale : 1.0f; }
        const UICanvasMapping& GetLastMapping() const noexcept { return m_LastMapping; }
        const std::vector<size_t>& GetDisplayOrder() const noexcept { return m_DisplayOrder; }
        const std::shared_ptr<UIFont>& GetDefaultFont() const noexcept { return m_DefaultFont; }
        void SetDefaultFont(std::shared_ptr<UIFont> font) { m_DefaultFont = std::move(font); }

        UINodeUID GetCapturedNodeUID() const noexcept { return m_CapturedNodeUID; }
        UINodeUID GetFocusedNodeUID() const noexcept { return m_FocusedNodeUID; }
        KITE_API void SetFocusedNodeUID(UINodeUID uid);

        const std::vector<UIValidationDiagnostic>& GetResourceDiagnostics() const noexcept { return m_ResourceDiagnostics; }
        bool HasMissingRequiredResources() const noexcept { return m_MissingRequiredResource; }

        void MarkLayoutDirty() noexcept { m_LayoutDirty = true; }
        bool IsLayoutDirty() const noexcept { return m_LayoutDirty; }

        KITE_API void UpdateLayout(const glm::vec2& viewportSize, bool force = false);
        KITE_API void UpdateLayout(const UICanvasMapping& mapping, bool force = false);
        KITE_API void EvaluateBindings(const UIDataContext& context);
        KITE_API bool ProcessPointer(const UIPointerInput& input, std::vector<QueuedUIAction>* outActions = nullptr);
        KITE_API bool ProcessWheel(const glm::vec2& logicalPos, float wheelDeltaY);
        KITE_API bool ProcessInput(const glm::vec2& mousePos, bool mouseDown, bool mouseClicked, const UIDataContext& context);
        KITE_API bool NavigateFocus(std::string_view direction);
        KITE_API bool ActivateFocusedButton(std::vector<QueuedUIAction>* outActions);
        KITE_API bool ActivateFocusedButton(const UIDataContext& context);
        KITE_API void Render(Canvas2D& canvas);
        KITE_API void ClearInteractionState();

    private:
        struct BindingRuntimeState {
            UIBindingDef Def{};
            UIDataValue LastValue{};
            bool HasEvaluated = false;
            std::string LastEvaluatedText;
        };

        KITE_API void RebuildFromDefinition();
        KITE_API void SanitizeCaptureAndFocus();
        KITE_API UINodeUID HitTestTopmostNode(const glm::vec2& logicalPos) const;

        std::shared_ptr<const UIDocumentDef> m_Definition;
        UINodeUID m_RootUID = kInvalidNodeUID;
        std::vector<UINodeInstance> m_Nodes;
        std::unordered_map<UINodeUID, size_t> m_UIDToIndex;
        std::unordered_map<std::string, size_t> m_IDToIndex;
        std::vector<size_t> m_DisplayOrder;
        std::vector<BindingRuntimeState> m_BindingStates;
        std::shared_ptr<UIFont> m_DefaultFont;

        UICanvasMapping m_LastMapping{};
        bool m_LayoutDirty = true;
        UINodeUID m_CapturedNodeUID = kInvalidNodeUID;
        UINodeUID m_FocusedNodeUID = kInvalidNodeUID;
        std::vector<UIValidationDiagnostic> m_ResourceDiagnostics;
        bool m_MissingRequiredResource = false;
    };

} // namespace Kite
