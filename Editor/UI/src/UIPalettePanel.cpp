#include <Kite/UIPalettePanel.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/UI/UINode.hpp>
#include <Kite/Components.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/Log.hpp>
#include <algorithm>

namespace Kite {

    namespace {
        UINodeType WidgetTypeToNodeType(UIWidgetType type) {
            switch (type) {
                case UIWidgetType::Canvas:      return UINodeType::Canvas;
                case UIWidgetType::Panel:       return UINodeType::Panel;
                case UIWidgetType::Row:         return UINodeType::Row;
                case UIWidgetType::Column:      return UINodeType::Column;
                case UIWidgetType::ScrollView:  return UINodeType::ScrollView;
                case UIWidgetType::Text:        return UINodeType::Text;
                case UIWidgetType::Image:       return UINodeType::Image;
                case UIWidgetType::Button:      return UINodeType::Button;
                case UIWidgetType::ProgressBar: return UINodeType::ProgressBar;
                case UIWidgetType::RadialGauge: return UINodeType::RadialGauge;
                default:                        return UINodeType::Panel;
            }
        }

        bool ParseWidgetTypeByName(std::string_view typeName, UIWidgetType& outType) {
            if (typeName == "Canvas") { outType = UIWidgetType::Canvas; return true; }
            if (typeName == "Panel" || typeName == "Rectangle") { outType = UIWidgetType::Panel; return true; }
            if (typeName == "Row" || typeName == "HBox") { outType = UIWidgetType::Row; return true; }
            if (typeName == "Column" || typeName == "VBox") { outType = UIWidgetType::Column; return true; }
            if (typeName == "ScrollView") { outType = UIWidgetType::ScrollView; return true; }
            if (typeName == "Text") { outType = UIWidgetType::Text; return true; }
            if (typeName == "Image") { outType = UIWidgetType::Image; return true; }
            if (typeName == "Button") { outType = UIWidgetType::Button; return true; }
            if (typeName == "ProgressBar") { outType = UIWidgetType::ProgressBar; return true; }
            if (typeName == "RadialGauge") { outType = UIWidgetType::RadialGauge; return true; }
            return false;
        }

        void ConfigureWidgetDefaults(UIWidgetType type, UINodeDef& def) {
            def.Transform.AnchorMin = { 0.5f, 0.5f };
            def.Transform.AnchorMax = { 0.5f, 0.5f };
            def.Transform.Pivot = { 0.5f, 0.5f };
            def.Transform.AnchoredPosition = { 0.0f, 0.0f };

            switch (type) {
                case UIWidgetType::Canvas:
                    def.Transform.AnchorMin = { 0.0f, 0.0f };
                    def.Transform.AnchorMax = { 1.0f, 1.0f };
                    def.Transform.SizeDelta = { 0.0f, 0.0f };
                    break;
                case UIWidgetType::Panel:
                    def.Transform.SizeDelta = { 300.0f, 200.0f };
                    def.Style.BackgroundColor = { 0.12f, 0.16f, 0.23f, 0.88f };
                    def.Style.BorderColor = { 0.35f, 0.45f, 0.60f, 0.90f };
                    def.Style.BorderWidth = 1.5f;
                    def.Style.CornerRadius = 8.0f;
                    break;
                case UIWidgetType::Row:
                case UIWidgetType::Column:
                    def.Transform.SizeDelta = { 0.0f, 0.0f };
                    def.Spacing = 8.0f;
                    def.Padding = glm::vec4(8.0f);
                    break;
                case UIWidgetType::ScrollView:
                    def.Transform.SizeDelta = { 320.0f, 240.0f };
                    def.ClipChildren = true;
                    def.Style.BackgroundColor = { 0.08f, 0.11f, 0.16f, 0.72f };
                    def.Style.BorderColor = { 0.24f, 0.34f, 0.48f, 0.90f };
                    def.Style.BorderWidth = 1.0f;
                    def.Style.CornerRadius = 6.0f;
                    break;
                case UIWidgetType::Text:
                    def.Transform.SizeDelta = { 200.0f, 40.0f };
                    def.Text = "Label";
                    def.FontSize = 24.0f;
                    def.TextColor = { 1.0f, 1.0f, 1.0f, 1.0f };
                    def.AutoSize = false;
                    break;
                case UIWidgetType::Image:
                    def.Transform.SizeDelta = { 128.0f, 128.0f };
                    def.TintColor = { 1.0f, 1.0f, 1.0f, 1.0f };
                    break;
                case UIWidgetType::Button:
                    def.Transform.SizeDelta = { 180.0f, 48.0f };
                    def.NormalColor = { 0.15f, 0.22f, 0.32f, 0.95f };
                    def.HoverColor = { 0.22f, 0.35f, 0.52f, 1.0f };
                    def.PressedColor = { 0.08f, 0.55f, 0.85f, 1.0f };
                    def.Style.BackgroundColor = def.NormalColor;
                    def.Style.CornerRadius = 6.0f;
                    def.Style.BorderWidth = 1.0f;
                    def.Style.BorderColor = { 0.30f, 0.50f, 0.75f, 0.80f };
                    break;
                case UIWidgetType::ProgressBar:
                    def.Transform.SizeDelta = { 260.0f, 26.0f };
                    def.ProgressValue = 0.5f;
                    def.FillColor = { 0.06f, 0.72f, 0.50f, 1.0f };
                    def.BackgroundColor = { 0.12f, 0.16f, 0.23f, 0.90f };
                    def.CornerRadius = 6.0f;
                    break;
                case UIWidgetType::RadialGauge:
                    def.Transform.SizeDelta = { 180.0f, 180.0f };
                    def.GaugeValue = 0.5f;
                    def.StartAngle = -225.0f;
                    def.EndAngle = 45.0f;
                    def.Thickness = 16.0f;
                    def.GaugeColor = { 0.0f, 0.96f, 0.83f, 1.0f };
                    def.TrackColor = { 0.12f, 0.16f, 0.23f, 0.60f };
                    break;
                default:
                    break;
            }
        }
    } // namespace

    UIPalettePanel::UIPalettePanel() = default;

    void UIPalettePanel::SetContext(Scene* scene) {
        m_Scene = scene;
    }

    const std::vector<UIWidgetDescriptor>& UIPalettePanel::GetStockWidgets() {
        static const std::vector<UIWidgetDescriptor> s_Widgets = {
            { UIWidgetType::Canvas, "Canvas", KITE_ICON_LAYOUT_GRID, "Containers",
              "Root rendering surface and responsive coordinate space for UI elements", glm::vec2(1920.0f, 1080.0f), EditorTheme::AccentBlue },
            { UIWidgetType::Panel, "Panel", KITE_ICON_BOX, "Containers",
              "Card container with fill color, border outline, and corner radius", glm::vec2(300.0f, 200.0f), EditorTheme::CatPrefab },
            { UIWidgetType::Row, "Row", KITE_ICON_CODICON_TREE, "Containers",
              "Horizontal stack layout container arranging children sequentially", glm::vec2(320.0f, 64.0f), EditorTheme::CatPrefab },
            { UIWidgetType::Column, "Column", KITE_ICON_CODICON_TREE, "Containers",
              "Vertical stack layout container arranging children sequentially", glm::vec2(240.0f, 240.0f), EditorTheme::CatPrefab },
            { UIWidgetType::ScrollView, "ScrollView", KITE_ICON_LAYOUT_GRID, "Containers",
              "Clipped scrollable viewport container with clamped vertical/horizontal scrolling", glm::vec2(320.0f, 240.0f), EditorTheme::CatUI },
            { UIWidgetType::Text, "Text", KITE_ICON_TYPE, "Basic",
              "UTF-8 TrueType text element with per-node font selection", glm::vec2(200.0f, 40.0f), EditorTheme::CatAnimation },
            { UIWidgetType::Image, "Image", KITE_ICON_IMAGE, "Basic",
              "Image/sprite widget supporting packaged textures and rt:// targets", glm::vec2(128.0f, 128.0f), EditorTheme::CatUI },
            { UIWidgetType::Button, "Button", KITE_ICON_POINTER_CLICK, "Controls",
              "Interactive push button with state colors, focus navigation, and click actions", glm::vec2(180.0f, 48.0f), EditorTheme::CatMaterial },
            { UIWidgetType::ProgressBar, "ProgressBar", KITE_ICON_SLIDERS, "Gauges",
              "Progress bar with bindable normalized fill value and rounded corners", glm::vec2(260.0f, 26.0f), EditorTheme::CatScene },
            { UIWidgetType::RadialGauge, "RadialGauge", KITE_ICON_GAUGE, "Gauges",
              "Circular arc sweep meter with optional tick marks and threshold coloring", glm::vec2(180.0f, 180.0f), EditorTheme::CatMesh }
        };
        return s_Widgets;
    }

    Entity UIPalettePanel::GetOrCreateCanvasEntity(Scene* scene) {
        if (!scene) return {};
        auto view = scene->GetRegistry().view<UICanvasComponent>();
        for (auto entityID : view) {
            Entity ent{ entityID, scene };
            if (ent && ent.GetComponent<UICanvasComponent>().Document) {
                return ent;
            }
        }
        Entity canvasEntity = scene->CreateEntity("UICanvas");
        auto& uic = canvasEntity.AddComponent<UICanvasComponent>();
        uic.Document = std::make_shared<UIDocument>();
        auto* root = uic.Document->CreateNode<UICanvasNode>(nullptr);
        root->ID = "Canvas";
        uic.Definition = std::make_shared<const UIDocumentDef>(uic.Document->ToDefinition());
        uic.Instance = std::make_shared<UIInstance>(uic.Definition);
        KITE_INFO("[UI Palette] Auto-created new Entity 'UICanvas' with root UICanvasNode");
        return canvasEntity;
    }

    glm::vec2 UIPalettePanel::ScreenToCanvas(
        const glm::vec2& screenPos,
        const glm::vec2& viewportMin,
        const glm::vec2& viewportSize,
        const glm::vec2& canvasRes
    ) {
        const UICanvasMapping mapping = UICanvasMapping::Build(UICanvasMappingDesc{
            .ReferenceResolution = canvasRes,
            .ScaleMode = UICanvasScaleMode::LetterboxFit,
            .ViewportOrigin = viewportMin,
            .ViewportSize = viewportSize,
            .DPIScale = 1.0f
        });
        if (!mapping.IsValid) return { 0.0f, 0.0f };
        const glm::vec2 logical = mapping.ViewportToLogical(screenPos);
        return {
            std::clamp(logical.x, 0.0f, mapping.LogicalSize.x),
            std::clamp(logical.y, 0.0f, mapping.LogicalSize.y)
        };
    }

    UINodeUID UIPalettePanel::SpawnWidgetInSession(
        UICanvasSession& session,
        UIWidgetType type,
        UINodeUID parentUID,
        const glm::vec2& canvasPos,
        const UIRect& parentRect
    ) {
        if (type == UIWidgetType::Canvas) {
            return session.Document().RootUID;
        }

        const UINodeType nodeType = WidgetTypeToNodeType(type);
        const UINodeUID targetParent = (parentUID != kInvalidNodeUID && session.FindNode(parentUID) != nullptr)
            ? parentUID
            : session.Document().RootUID;
        if (targetParent == kInvalidNodeUID) return kInvalidNodeUID;

        auto makeUniqueID = [&](const std::string& prefix) -> std::string {
            size_t idx = session.Document().Nodes.size() + 1;
            std::string candidate = prefix + "_" + std::to_string(idx);
            while (session.FindNodeByID(candidate) != nullptr) {
                ++idx;
                candidate = prefix + "_" + std::to_string(idx);
            }
            return candidate;
        };

        const std::string prefix = (nodeType == UINodeType::Panel) ? "Panel" : std::string(UINodeTypeToString(nodeType));
        const std::string nodeID = makeUniqueID(prefix);

        session.BeginTransaction("Add " + nodeID);
        const UINodeUID createdUID = session.CreateNode(nodeType, targetParent, std::nullopt, nodeID);
        if (createdUID == kInvalidNodeUID) {
            session.CancelTransaction();
            return kInvalidNodeUID;
        }

        session.SetNodeProperty(createdUID, [&](UINodeDef& def) {
            ConfigureWidgetDefaults(type, def);
            if (canvasPos.x >= 0.0f && canvasPos.y >= 0.0f) {
                const float w = (def.Transform.SizeDelta.x > 0.0f) ? def.Transform.SizeDelta.x : 180.0f;
                const float h = (def.Transform.SizeDelta.y > 0.0f) ? def.Transform.SizeDelta.y : 64.0f;
                const UIRect targetRect{ canvasPos.x - w * 0.5f, canvasPos.y - h * 0.5f, w, h };
                def.Transform.SetRect(targetRect, parentRect);
            }
        });

        if (type == UIWidgetType::Button) {
            const std::string labelID = makeUniqueID(nodeID + "_Label");
            const UINodeUID labelUID = session.CreateNode(UINodeType::Text, createdUID, std::nullopt, labelID);
            if (labelUID != kInvalidNodeUID) {
                session.SetNodeProperty(labelUID, [](UINodeDef& lbl) {
                    lbl.Transform.AnchorMin = { 0.5f, 0.5f };
                    lbl.Transform.AnchorMax = { 0.5f, 0.5f };
                    lbl.Transform.Pivot = { 0.5f, 0.5f };
                    lbl.Transform.AnchoredPosition = { 0.0f, 0.0f };
                    lbl.Transform.SizeDelta = { 160.0f, 32.0f };
                    lbl.Text = "Button";
                    lbl.FontSize = 20.0f;
                    lbl.TextColor = { 1.0f, 1.0f, 1.0f, 1.0f };
                    lbl.AutoSize = false;
                });
            }
            session.SetSelection({ createdUID });
        }

        session.CommitTransaction();
        return createdUID;
    }

    UINodeUID UIPalettePanel::SpawnWidgetByNameInSession(
        UICanvasSession& session,
        std::string_view typeName,
        UINodeUID parentUID,
        const glm::vec2& canvasPos,
        const UIRect& parentRect
    ) {
        UIWidgetType type = UIWidgetType::Panel;
        if (!ParseWidgetTypeByName(typeName, type)) {
            KITE_WARN("[UI Palette] Unknown widget type name '{0}'", typeName);
            return kInvalidNodeUID;
        }
        return SpawnWidgetInSession(session, type, parentUID, canvasPos, parentRect);
    }

    UINode* UIPalettePanel::SpawnWidget(
        UIDocument* doc,
        UIWidgetType type,
        UINode* parent,
        const glm::vec2& canvasPos
    ) {
        if (!doc) return nullptr;

        UINode* targetParent = parent ? parent : doc->GetRootNode();
        if (!targetParent && type != UIWidgetType::Canvas) {
            targetParent = doc->CreateNode<UICanvasNode>(nullptr);
        }

        UINode* node = nullptr;
        const std::string suffix = std::to_string(doc->GetNodeCount() + 1);

        switch (type) {
            case UIWidgetType::Canvas:
                if (!doc->GetRootNode()) {
                    node = doc->CreateNode<UICanvasNode>(nullptr);
                    node->ID = "Canvas";
                } else {
                    node = doc->GetRootNode();
                }
                break;
            case UIWidgetType::Panel: {
                auto* p = doc->CreateNode<UIRectangleNode>(targetParent);
                p->ID = "Panel_" + suffix;
                p->Transform.AnchorMin = { 0.5f, 0.5f };
                p->Transform.AnchorMax = { 0.5f, 0.5f };
                p->Transform.Pivot = { 0.5f, 0.5f };
                p->Transform.SizeDelta = { 300.0f, 200.0f };
                p->Style.BackgroundColor = { 0.12f, 0.16f, 0.23f, 0.88f };
                p->Style.BorderColor = { 0.35f, 0.45f, 0.60f, 0.90f };
                p->Style.BorderWidth = 1.5f;
                p->Style.CornerRadius = 8.0f;
                node = p;
                break;
            }
            case UIWidgetType::Row:
            case UIWidgetType::Column: {
                auto* b = doc->CreateNode<UIBoxContainerNode>(targetParent, type == UIWidgetType::Column);
                b->ID = (type == UIWidgetType::Column ? "Column_" : "Row_") + suffix;
                b->Transform.AnchorMin = { 0.5f, 0.5f };
                b->Transform.AnchorMax = { 0.5f, 0.5f };
                b->Transform.Pivot = { 0.5f, 0.5f };
                b->Spacing = 8.0f;
                b->Padding = glm::vec4(8.0f);
                node = b;
                break;
            }
            case UIWidgetType::ScrollView: {
                auto* sv = doc->CreateNode<UIScrollViewNode>(targetParent);
                sv->ID = "ScrollView_" + suffix;
                sv->Transform.AnchorMin = { 0.5f, 0.5f };
                sv->Transform.AnchorMax = { 0.5f, 0.5f };
                sv->Transform.Pivot = { 0.5f, 0.5f };
                sv->Transform.SizeDelta = { 320.0f, 240.0f };
                node = sv;
                break;
            }
            case UIWidgetType::Text: {
                auto* t = doc->CreateNode<UITextNode>(targetParent);
                t->ID = "Text_" + suffix;
                t->Transform.AnchorMin = { 0.5f, 0.5f };
                t->Transform.AnchorMax = { 0.5f, 0.5f };
                t->Transform.Pivot = { 0.5f, 0.5f };
                t->Transform.SizeDelta = { 200.0f, 40.0f };
                t->Text = "Label";
                t->FontSize = 24.0f;
                t->Color = { 1.0f, 1.0f, 1.0f, 1.0f };
                t->AutoSize = false;
                node = t;
                break;
            }
            case UIWidgetType::Image: {
                auto* img = doc->CreateNode<UIImageNode>(targetParent);
                img->ID = "Image_" + suffix;
                img->Transform.AnchorMin = { 0.5f, 0.5f };
                img->Transform.AnchorMax = { 0.5f, 0.5f };
                img->Transform.Pivot = { 0.5f, 0.5f };
                img->Transform.SizeDelta = { 128.0f, 128.0f };
                img->TintColor = { 1.0f, 1.0f, 1.0f, 1.0f };
                node = img;
                break;
            }
            case UIWidgetType::Button: {
                auto* b = doc->CreateNode<UIButtonNode>(targetParent);
                b->ID = "Button_" + suffix;
                b->Transform.AnchorMin = { 0.5f, 0.5f };
                b->Transform.AnchorMax = { 0.5f, 0.5f };
                b->Transform.Pivot = { 0.5f, 0.5f };
                b->Transform.SizeDelta = { 180.0f, 48.0f };
                b->NormalColor = { 0.15f, 0.22f, 0.32f, 0.95f };
                b->HoverColor = { 0.22f, 0.35f, 0.52f, 1.0f };
                b->PressedColor = { 0.08f, 0.55f, 0.85f, 1.0f };
                b->Style.CornerRadius = 6.0f;
                b->Style.BorderWidth = 1.0f;
                b->Style.BorderColor = { 0.30f, 0.50f, 0.75f, 0.80f };

                auto* label = doc->CreateNode<UITextNode>(b);
                label->ID = b->ID + "_Label";
                label->Transform.AnchorMin = { 0.5f, 0.5f };
                label->Transform.AnchorMax = { 0.5f, 0.5f };
                label->Transform.Pivot = { 0.5f, 0.5f };
                label->Transform.AnchoredPosition = { 0.0f, 0.0f };
                label->Transform.SizeDelta = { 160.0f, 32.0f };
                label->Text = "Button";
                label->FontSize = 20.0f;
                label->Color = { 1.0f, 1.0f, 1.0f, 1.0f };
                node = b;
                break;
            }
            case UIWidgetType::ProgressBar: {
                auto* bar = doc->CreateNode<UIProgressBarNode>(targetParent);
                bar->ID = "ProgressBar_" + suffix;
                bar->Transform.AnchorMin = { 0.5f, 0.5f };
                bar->Transform.AnchorMax = { 0.5f, 0.5f };
                bar->Transform.Pivot = { 0.5f, 0.5f };
                bar->Transform.SizeDelta = { 260.0f, 26.0f };
                bar->Value = 0.5f;
                bar->FillColor = { 0.06f, 0.72f, 0.50f, 1.0f };
                bar->BackgroundColor = { 0.12f, 0.16f, 0.23f, 0.90f };
                bar->CornerRadius = 6.0f;
                node = bar;
                break;
            }
            case UIWidgetType::RadialGauge: {
                auto* gauge = doc->CreateNode<UIRadialGaugeNode>(targetParent);
                gauge->ID = "RadialGauge_" + suffix;
                gauge->Transform.AnchorMin = { 0.5f, 0.5f };
                gauge->Transform.AnchorMax = { 0.5f, 0.5f };
                gauge->Transform.Pivot = { 0.5f, 0.5f };
                gauge->Transform.SizeDelta = { 180.0f, 180.0f };
                gauge->Value = 0.5f;
                gauge->StartAngle = -225.0f;
                gauge->EndAngle = 45.0f;
                gauge->Thickness = 16.0f;
                gauge->Color = { 0.0f, 0.96f, 0.83f, 1.0f };
                gauge->TrackColor = { 0.12f, 0.16f, 0.23f, 0.60f };
                node = gauge;
                break;
            }
            default:
                break;
        }

        if (node && type != UIWidgetType::Canvas) {
            auto* rootCanvas = dynamic_cast<UICanvasNode*>(doc->GetRootNode());
            const glm::vec2 canvasRes = rootCanvas ? rootCanvas->ReferenceResolution : glm::vec2(1920.0f, 1080.0f);
            const UIRect parentRect{ 0.0f, 0.0f, canvasRes.x, canvasRes.y };
            if (canvasPos.x >= 0.0f && canvasPos.y >= 0.0f) {
                const UIRect targetRect{
                    canvasPos.x - node->Transform.SizeDelta.x * 0.5f,
                    canvasPos.y - node->Transform.SizeDelta.y * 0.5f,
                    node->Transform.SizeDelta.x,
                    node->Transform.SizeDelta.y
                };
                node->Transform.SetRect(targetRect, parentRect);
            }
            doc->UpdateLayout(canvasRes);
        }

        doc->RebuildIDMap();
        doc->SetDirty(true);
        return node;
    }

    UINode* UIPalettePanel::SpawnWidgetByName(
        UIDocument* doc,
        std::string_view typeName,
        UINode* parent,
        const glm::vec2& canvasPos
    ) {
        UIWidgetType type = UIWidgetType::Panel;
        if (!ParseWidgetTypeByName(typeName, type)) {
            KITE_WARN("[UI Palette] Unknown widget type name '{0}'", typeName);
            return nullptr;
        }
        return SpawnWidget(doc, type, parent, canvasPos);
    }

    void UIPalettePanel::OnImGuiRender(bool* pOpen) {
        if (pOpen && !*pOpen) return;

        ImGui::SetNextWindowSize(ImVec2(280.0f, 480.0f), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("UI Library", pOpen)) {
            ImGui::End();
            return;
        }

        EditorWidgets::SearchFilterInput("##WidgetFilter", m_Filter, "Search elements...");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        const auto& widgets = GetStockWidgets();
        std::string lastCategory;
        bool categoryOpen = true;

        for (const auto& widget : widgets) {
            if (!m_Filter.PassFilter(widget.Name.c_str()) && !m_Filter.PassFilter(widget.Category.c_str())) {
                continue;
            }
            if (widget.Category != lastCategory) {
                lastCategory = widget.Category;
                ImGui::PushStyleColor(ImGuiCol_Header, EditorTheme::BgHeader);
                ImGui::PushStyleColor(ImGuiCol_HeaderHovered, EditorTheme::BgHover);
                categoryOpen = ImGui::CollapsingHeader(widget.Category.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
                ImGui::PopStyleColor(2);
            }
            if (!categoryOpen) continue;

            ImGui::PushID(widget.Name.c_str());
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::BgElevated);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::AccentBlueSoft);
            ImGui::PushStyleColor(ImGuiCol_Border, EditorTheme::BorderSubtle);

            const float cardWidth = ImGui::GetContentRegionAvail().x;
            const float cardHeight = 30.0f;
            const ImVec2 cursorPos = ImGui::GetCursorScreenPos();
            ImGui::Button("##WidgetCardBtn", ImVec2(cardWidth, cardHeight));

            ImGui::PopStyleColor(4);
            ImGui::PopStyleVar(2);

            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 badgeMin(cursorPos.x + 4.0f, cursorPos.y + 4.0f);
            const ImVec2 badgeMax(cursorPos.x + 26.0f, cursorPos.y + 26.0f);
            dl->AddRectFilled(badgeMin, badgeMax, ImColor(widget.AccentColor.x, widget.AccentColor.y, widget.AccentColor.z, 0.20f), 3.0f);
            const ImVec2 iconSize = ImGui::CalcTextSize(widget.Icon.c_str());
            dl->AddText(ImVec2(badgeMin.x + (22.0f - iconSize.x) * 0.5f, badgeMin.y + (22.0f - iconSize.y) * 0.5f),
                        ImColor(widget.AccentColor.x, widget.AccentColor.y, widget.AccentColor.z, 1.0f), widget.Icon.c_str());
            dl->AddText(ImVec2(cursorPos.x + 34.0f, cursorPos.y + 6.0f), EditorTheme::ToU32(EditorTheme::TextPrimary), widget.Name.c_str());

            const ImVec2 hintSize = ImGui::CalcTextSize(widget.Category.c_str());
            const float hintX = cursorPos.x + cardWidth - hintSize.x - 8.0f;
            if (hintX > cursorPos.x + 104.0f) {
                dl->AddText(ImVec2(hintX, cursorPos.y + 7.0f), EditorTheme::ToU32(EditorTheme::TextMuted), widget.Category.c_str());
            }

            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                ImGui::SetDragDropPayload(DRAG_DROP_PAYLOAD_ID, widget.Name.c_str(), widget.Name.size() + 1);
                ImGui::PushStyleColor(ImGuiCol_Text, widget.AccentColor);
                ImGui::Text("%s %s", widget.Icon.c_str(), widget.Name.c_str());
                ImGui::PopStyleColor();
                ImGui::TextDisabled("Drop onto UI Canvas Designer");
                ImGui::EndDragDropSource();
            }

            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                ImGui::TextColored(widget.AccentColor, "%s (%s)", widget.Name.c_str(), widget.Category.c_str());
                ImGui::Separator();
                ImGui::TextUnformatted(widget.Description.c_str());
                ImGui::TextDisabled("Default Size: %.0f x %.0f px", widget.DefaultSize.x, widget.DefaultSize.y);
                ImGui::TextColored(EditorTheme::AccentPrimaryHover, "Drag onto UI Canvas Designer canvas or hierarchy");
                ImGui::EndTooltip();
            }

            ImGui::PopID();
        }

        ImGui::End();
    }

} // namespace Kite
