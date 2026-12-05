#pragma once
#include <Kite/Types.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/UI/UICanvasMapping.hpp>
#include <Kite/UI/UICanvasSession.hpp>
#include <Kite/UI/UIDocument.hpp>
#include <Kite/UI/UITypes.hpp>
#include <imgui.h>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    enum class UIWidgetType : uint32_t {
        Canvas = 0,
        Panel,
        Row,
        Column,
        ScrollView,
        Text,
        Image,
        Button,
        ProgressBar,
        RadialGauge,
        Count
    };

    struct UIWidgetDescriptor {
        UIWidgetType Type;
        std::string  Name;
        std::string  Icon;
        std::string  Category;
        std::string  Description;
        glm::vec2    DefaultSize;
        ImVec4       AccentColor;
    };

    class UIPalettePanel {
    public:
        static constexpr const char* DRAG_DROP_PAYLOAD_ID = "KITE_UI_WIDGET_TYPE";

        UIPalettePanel();
        ~UIPalettePanel() = default;

        void SetContext(Scene* scene);
        void OnImGuiRender(bool* pOpen = nullptr);

        /// @brief Get static list of stock widget descriptors across all M18 primitives
        static const std::vector<UIWidgetDescriptor>& GetStockWidgets();

        /// @brief Spawn stock widget cleanly into a transaction-safe UICanvasSession
        static UINodeUID SpawnWidgetInSession(
            UICanvasSession& session,
            UIWidgetType type,
            UINodeUID parentUID = kInvalidNodeUID,
            const glm::vec2& canvasPos = { -1.0f, -1.0f },
            const UIRect& parentRect = { 0.0f, 0.0f, 1920.0f, 1080.0f }
        );

        /// @brief Spawn stock widget by name into a transaction-safe UICanvasSession
        static UINodeUID SpawnWidgetByNameInSession(
            UICanvasSession& session,
            std::string_view typeName,
            UINodeUID parentUID = kInvalidNodeUID,
            const glm::vec2& canvasPos = { -1.0f, -1.0f },
            const UIRect& parentRect = { 0.0f, 0.0f, 1920.0f, 1080.0f }
        );

        /// @brief Transitional bridge factory spawning into a UIDocument
        static UINode* SpawnWidget(UIDocument* doc, UIWidgetType type, UINode* parent = nullptr, const glm::vec2& canvasPos = { -1.0f, -1.0f });
        static UINode* SpawnWidgetByName(UIDocument* doc, std::string_view typeName, UINode* parent = nullptr, const glm::vec2& canvasPos = { -1.0f, -1.0f });

        static Entity GetOrCreateCanvasEntity(Scene* scene);

        /// @brief Convert screen coordinate in Viewport to Canvas local coordinates via UICanvasMapping
        static glm::vec2 ScreenToCanvas(const glm::vec2& screenPos, const glm::vec2& viewportMin, const glm::vec2& viewportSize, const glm::vec2& canvasRes);

    private:
        Scene* m_Scene = nullptr;
        ImGuiTextFilter m_Filter;
    };

} // namespace Kite
