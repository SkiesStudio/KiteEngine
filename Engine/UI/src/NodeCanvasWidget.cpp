#include <Axle/NodeCanvasWidget.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace Axle {
namespace {

    constexpr float kHeaderHeightGraph = 28.0f;
    constexpr float kPinRowHeightGraph = 24.0f;
    constexpr float kBodyPadYGraph = 8.0f;
    constexpr float kDiagnosticStripGraph = 20.0f;
    constexpr float kPinRadiusGraph = 5.5f;
    constexpr float kRightPanDragThresholdPx = 4.0f;

    ImVec2 AddVec2(ImVec2 a, ImVec2 b) { return {a.x + b.x, a.y + b.y}; }
    ImVec2 SubVec2(ImVec2 a, ImVec2 b) { return {a.x - b.x, a.y - b.y}; }
    ImVec2 MulVec2(ImVec2 a, float s) { return {a.x * s, a.y * s}; }

    bool RectContains(ImVec2 rMin, ImVec2 rMax, ImVec2 p) {
        return p.x >= rMin.x && p.x <= rMax.x && p.y >= rMin.y && p.y <= rMax.y;
    }

    bool RectsOverlap(ImVec2 aMin, ImVec2 aMax, ImVec2 bMin, ImVec2 bMax) {
        return aMin.x <= bMax.x && aMax.x >= bMin.x && aMin.y <= bMax.y && aMax.y >= bMin.y;
    }

    float PositiveMod(float value, float period) {
        if (period <= 1e-4f) return 0.0f;
        float r = std::fmod(value, period);
        return r < 0.0f ? r + period : r;
    }

    ImU32 ScaleAlpha(ImU32 col, float alphaScale) {
        const ImU32 a = (col >> IM_COL32_A_SHIFT) & 0xFFu;
        const ImU32 scaled = static_cast<ImU32>(std::clamp(static_cast<float>(a) * alphaScale, 0.0f, 255.0f));
        return (col & ~(0xFFu << IM_COL32_A_SHIFT)) | (scaled << IM_COL32_A_SHIFT);
    }

}

    ImU32 NodeCanvasWidget::ColorForValueTypeTag(std::string_view typeTag) {
        if (typeTag == "Float" || typeTag == "float") return IM_COL32(142, 214, 128, 255);
        if (typeTag == "Float2" || typeTag == "float2") return IM_COL32(104, 206, 224, 255);
        if (typeTag == "Float3" || typeTag == "float3") return IM_COL32(236, 194, 96, 255);
        if (typeTag == "Float4" || typeTag == "float4") return IM_COL32(232, 122, 146, 255);
        return IM_COL32(198, 204, 214, 255);
    }

    void NodeCanvasWidget::SetSelection(std::vector<uint64_t> selectedIDs) {
        m_SelectedNodeIDs.clear();
        m_SelectedNodeIDs.reserve(selectedIDs.size());
        for (uint64_t id : selectedIDs) {
            if (id != 0 && std::find(m_SelectedNodeIDs.begin(), m_SelectedNodeIDs.end(), id) == m_SelectedNodeIDs.end()) {
                m_SelectedNodeIDs.push_back(id);
            }
        }
    }

    void NodeCanvasWidget::FocusNode(uint64_t nodeID, float targetZoom) {
        m_PendingFocusNodeID = nodeID;
        m_PendingFocusZoom = targetZoom;
        if (m_HasValidCanvasRect) {
            ApplyPendingFocus();
        }
    }

    void NodeCanvasWidget::FrameAll(const NodeCanvasModel& model, float paddingGraph) {
        if (model.Nodes.empty() || !m_HasValidCanvasRect) return;
        BuildLayouts(model);
        if (m_Layouts.empty()) return;

        ImVec2 minG = m_Layouts.front().GraphPos;
        ImVec2 maxG = AddVec2(m_Layouts.front().GraphPos, m_Layouts.front().GraphSize);
        for (const auto& layout : m_Layouts) {
            minG.x = std::min(minG.x, layout.GraphPos.x);
            minG.y = std::min(minG.y, layout.GraphPos.y);
            maxG.x = std::max(maxG.x, layout.GraphPos.x + layout.GraphSize.x);
            maxG.y = std::max(maxG.y, layout.GraphPos.y + layout.GraphSize.y);
        }

        const ImVec2 canvasSize = SubVec2(m_CanvasMax, m_CanvasMin);
        const float spanX = std::max(1.0f, (maxG.x - minG.x) + paddingGraph * 2.0f);
        const float spanY = std::max(1.0f, (maxG.y - minG.y) + paddingGraph * 2.0f);
        const float fitZoom = std::clamp(std::min(canvasSize.x / spanX, canvasSize.y / spanY),
                                         m_View.MinZoom, std::min(1.0f, m_View.MaxZoom));
        m_View.Zoom = fitZoom;
        const ImVec2 centerG{(minG.x + maxG.x) * 0.5f, (minG.y + maxG.y) * 0.5f};
        m_View.Pan = SubVec2(MulVec2(canvasSize, 0.5f), MulVec2(centerG, m_View.Zoom));
        m_PendingFocusNodeID.reset();
        BuildLayouts(model);
    }

    ImVec2 NodeCanvasWidget::GraphToScreen(ImVec2 graphPos) const noexcept {
        return AddVec2(m_CanvasMin, AddVec2(m_View.Pan, MulVec2(graphPos, m_View.Zoom)));
    }

    ImVec2 NodeCanvasWidget::ScreenToGraph(ImVec2 screenPos) const noexcept {
        const float invZ = 1.0f / std::max(1e-4f, m_View.Zoom);
        return MulVec2(SubVec2(SubVec2(screenPos, m_CanvasMin), m_View.Pan), invZ);
    }

    std::optional<ImVec4> NodeCanvasWidget::GetNodeScreenRect(uint64_t nodeID) const {
        if (const auto* layout = FindLayout(nodeID)) {
            return ImVec4{layout->ScreenMin.x, layout->ScreenMin.y, layout->ScreenMax.x, layout->ScreenMax.y};
        }
        return std::nullopt;
    }

    std::optional<ImVec2> NodeCanvasWidget::GetPinScreenPos(uint64_t nodeID, bool isOutput, std::string_view pinName) const {
        if (const auto* pin = FindPinLayout(nodeID, isOutput, pinName)) {
            return pin->ScreenCenter;
        }
        return std::nullopt;
    }

    bool NodeCanvasWidget::IsNodeSelected(uint64_t nodeID, const NodeCanvasNode& node) const {
        return node.Selected ||
               std::find(m_SelectedNodeIDs.begin(), m_SelectedNodeIDs.end(), nodeID) != m_SelectedNodeIDs.end();
    }

    void NodeCanvasWidget::CommitSelection(std::vector<uint64_t> nextSelection, const NodeCanvasCallbacks& callbacks) {
        SetSelection(std::move(nextSelection));
        if (callbacks.OnSelectionChanged) {
            callbacks.OnSelectionChanged(m_SelectedNodeIDs);
        }
    }

    const NodeCanvasWidget::NodeLayout* NodeCanvasWidget::FindLayout(uint64_t nodeID) const {
        for (const auto& layout : m_Layouts) {
            if (layout.ID == nodeID) return &layout;
        }
        return nullptr;
    }

    const NodeCanvasWidget::PinLayout* NodeCanvasWidget::FindPinLayout(uint64_t nodeID, bool isOutput, std::string_view pinName) const {
        const auto* node = FindLayout(nodeID);
        if (!node) return nullptr;
        const auto& pins = isOutput ? node->Outputs : node->Inputs;
        for (const auto& pin : pins) {
            if (pin.Name == pinName) return &pin;
        }
        return nullptr;
    }

    void NodeCanvasWidget::BuildLayouts(const NodeCanvasModel& model) {
        m_Layouts.clear();
        m_Layouts.reserve(model.Nodes.size());

        const float z = m_View.Zoom;
        for (const auto& node : model.Nodes) {
            NodeLayout layout;
            layout.ID = node.ID;
            layout.GraphPos = ImVec2{node.Position[0], node.Position[1]};
            layout.Selected = IsNodeSelected(node.ID, node);

            const float widthG = std::max(120.0f, node.MinWidth);
            const size_t rows = std::max<size_t>(1, std::max(node.Inputs.size(), node.Outputs.size()));
            const float diagG = node.HasError ? kDiagnosticStripGraph : 0.0f;
            const float heightG = kHeaderHeightGraph + kBodyPadYGraph * 2.0f +
                                  static_cast<float>(rows) * kPinRowHeightGraph + diagG;
            layout.GraphSize = ImVec2{widthG, heightG};
            layout.ScreenMin = GraphToScreen(layout.GraphPos);
            layout.ScreenMax = GraphToScreen(AddVec2(layout.GraphPos, layout.GraphSize));

            const float pinRadiusS = std::max(3.0f, kPinRadiusGraph * z);
            const float firstRowCenterG = node.Position[1] + kHeaderHeightGraph + kBodyPadYGraph + kPinRowHeightGraph * 0.5f;

            layout.Inputs.reserve(node.Inputs.size());
            for (size_t i = 0; i < node.Inputs.size(); ++i) {
                const auto& p = node.Inputs[i];
                const ImVec2 centerS = GraphToScreen({node.Position[0], firstRowCenterG + static_cast<float>(i) * kPinRowHeightGraph});
                layout.Inputs.push_back({p.Name, false, centerS, pinRadiusS, p.Color, p.Connected, p.TypeTag, p.InlineSummary});
            }

            layout.Outputs.reserve(node.Outputs.size());
            for (size_t i = 0; i < node.Outputs.size(); ++i) {
                const auto& p = node.Outputs[i];
                const ImVec2 centerS = GraphToScreen({node.Position[0] + widthG, firstRowCenterG + static_cast<float>(i) * kPinRowHeightGraph});
                layout.Outputs.push_back({p.Name, true, centerS, pinRadiusS, p.Color, p.Connected, p.TypeTag, p.InlineSummary});
            }

            m_Layouts.push_back(std::move(layout));
        }
    }

    void NodeCanvasWidget::ApplyPendingFocus() {
        if (!m_PendingFocusNodeID || !m_HasValidCanvasRect) return;
        const auto* layout = FindLayout(*m_PendingFocusNodeID);
        if (!layout) {
            m_PendingFocusNodeID.reset();
            return;
        }
        if (m_PendingFocusZoom > 0.0f) {
            m_View.Zoom = std::clamp(m_PendingFocusZoom, m_View.MinZoom, m_View.MaxZoom);
        }
        const ImVec2 canvasSize = SubVec2(m_CanvasMax, m_CanvasMin);
        const ImVec2 nodeCenterG = AddVec2(layout->GraphPos, MulVec2(layout->GraphSize, 0.5f));
        m_View.Pan = SubVec2(MulVec2(canvasSize, 0.5f), MulVec2(nodeCenterG, m_View.Zoom));
        m_PendingFocusNodeID.reset();
        m_PendingFocusZoom = -1.0f;
    }

    void NodeCanvasWidget::DrawGrid(ImDrawList* drawList) const {
        drawList->AddRectFilled(m_CanvasMin, m_CanvasMax, IM_COL32(22, 24, 29, 255));

        const float minorPx = std::max(4.0f, m_View.GridMinorStep * m_View.Zoom);
        const float majorPx = minorPx * std::max(2.0f, m_View.GridMajorMultiplier);
        const float minorAlpha = std::clamp((m_View.Zoom - 0.30f) / 0.45f, 0.0f, 1.0f);

        if (minorAlpha > 0.02f) {
            const ImU32 minorCol = ScaleAlpha(IM_COL32(42, 46, 55, 255), minorAlpha);
            const float startX = m_CanvasMin.x + PositiveMod(m_View.Pan.x, minorPx);
            const float startY = m_CanvasMin.y + PositiveMod(m_View.Pan.y, minorPx);
            for (float x = startX; x < m_CanvasMax.x; x += minorPx) {
                drawList->AddLine({x, m_CanvasMin.y}, {x, m_CanvasMax.y}, minorCol, 1.0f);
            }
            for (float y = startY; y < m_CanvasMax.y; y += minorPx) {
                drawList->AddLine({m_CanvasMin.x, y}, {m_CanvasMax.x, y}, minorCol, 1.0f);
            }
        }

        const ImU32 majorCol = IM_COL32(58, 63, 76, 255);
        const float majorX = m_CanvasMin.x + PositiveMod(m_View.Pan.x, majorPx);
        const float majorY = m_CanvasMin.y + PositiveMod(m_View.Pan.y, majorPx);
        for (float x = majorX; x < m_CanvasMax.x; x += majorPx) {
            drawList->AddLine({x, m_CanvasMin.y}, {x, m_CanvasMax.y}, majorCol, 1.2f);
        }
        for (float y = majorY; y < m_CanvasMax.y; y += majorPx) {
            drawList->AddLine({m_CanvasMin.x, y}, {m_CanvasMax.x, y}, majorCol, 1.2f);
        }
    }

    void NodeCanvasWidget::DrawWires(ImDrawList* drawList, const NodeCanvasModel& model) const {
        const float thickness = std::clamp(2.2f * m_View.Zoom, 1.4f, 4.5f);
        for (const auto& wire : model.Wires) {
            const auto* fromPin = FindPinLayout(wire.FromNodeID, true, wire.FromPin);
            const auto* toPin = FindPinLayout(wire.ToNodeID, false, wire.ToPin);
            if (!fromPin || !toPin) continue;

            const ImVec2 p1 = fromPin->ScreenCenter;
            const ImVec2 p4 = toPin->ScreenCenter;
            const float dx = std::max(45.0f * m_View.Zoom, std::abs(p4.x - p1.x) * 0.5f);
            const ImVec2 p2{p1.x + dx, p1.y};
            const ImVec2 p3{p4.x - dx, p4.y};

            if (wire.Selected) {
                drawList->AddBezierCubic(p1, p2, p3, p4, IM_COL32(255, 224, 128, 120), thickness + 3.0f);
            }
            drawList->AddBezierCubic(p1, p2, p3, p4, wire.Color, thickness);
        }
    }

    void NodeCanvasWidget::DrawNodes(ImDrawList* drawList, const NodeCanvasModel& model) const {
        const float z = m_View.Zoom;
        const float rounding = std::max(3.0f, 6.0f * z);
        const float fontSize = std::clamp(ImGui::GetFontSize() * z, 7.0f, 28.0f);
        const float smallFontSize = std::max(6.5f, fontSize * 0.85f);
        ImFont* font = ImGui::GetFont();

        for (size_t i = 0; i < model.Nodes.size() && i < m_Layouts.size(); ++i) {
            const auto& node = model.Nodes[i];
            const auto& layout = m_Layouts[i];

            if (!RectsOverlap(layout.ScreenMin, layout.ScreenMax, m_CanvasMin, m_CanvasMax)) {
                continue;
            }

            const float headerBottomY = layout.ScreenMin.y + kHeaderHeightGraph * z;
            const bool hovered = m_HoveredNodeID && *m_HoveredNodeID == node.ID;

            // Shadow
            drawList->AddRectFilled(AddVec2(layout.ScreenMin, {3.0f * z, 4.0f * z}),
                                    AddVec2(layout.ScreenMax, {3.0f * z, 4.0f * z}),
                                    IM_COL32(0, 0, 0, 95), rounding);

            // Body & Header
            drawList->AddRectFilled(layout.ScreenMin, layout.ScreenMax, IM_COL32(34, 37, 44, 244), rounding);
            drawList->AddRectFilled(layout.ScreenMin, {layout.ScreenMax.x, headerBottomY},
                                    node.HeaderColor, rounding, ImDrawFlags_RoundCornersTop);
            drawList->AddLine({layout.ScreenMin.x, headerBottomY}, {layout.ScreenMax.x, headerBottomY},
                              IM_COL32(18, 20, 24, 220), 1.0f);

            // Selection / Error / Default border
            ImU32 borderCol = IM_COL32(72, 78, 90, 255);
            float borderThick = std::max(1.0f, 1.2f * z);
            if (node.HasError) {
                borderCol = IM_COL32(236, 84, 84, 255);
                borderThick = std::max(1.8f, 2.2f * z);
            } else if (layout.Selected) {
                borderCol = IM_COL32(246, 178, 68, 255);
                borderThick = std::max(2.0f, 2.4f * z);
            } else if (hovered) {
                borderCol = IM_COL32(138, 152, 178, 255);
                borderThick = std::max(1.4f, 1.6f * z);
            }
            drawList->AddRect(layout.ScreenMin, layout.ScreenMax, borderCol, rounding, 0, borderThick);

            // Clipped text & pin labels inside node rectangle
            drawList->PushClipRect(layout.ScreenMin, layout.ScreenMax, true);

            const ImVec2 titlePos{layout.ScreenMin.x + 10.0f * z,
                                  layout.ScreenMin.y + std::max(2.0f, (kHeaderHeightGraph * z - fontSize) * 0.5f)};
            drawList->AddText(font, fontSize, titlePos, IM_COL32(242, 245, 250, 255), node.Title.c_str());

            for (const auto& pin : layout.Inputs) {
                const float labelX = pin.ScreenCenter.x + pin.Radius + 6.0f * z;
                const float labelY = pin.ScreenCenter.y - smallFontSize * 0.5f;
                drawList->AddText(font, smallFontSize, {labelX, labelY}, IM_COL32(215, 220, 228, 255), pin.Name.c_str());
                if (!pin.Connected && !pin.InlineSummary.empty()) {
                    const ImVec2 nameSize = font->CalcTextSizeA(smallFontSize, FLT_MAX, 0.0f, pin.Name.c_str());
                    drawList->AddText(font, smallFontSize * 0.92f,
                                      {labelX + nameSize.x + 6.0f * z, labelY},
                                      IM_COL32(142, 154, 172, 230), pin.InlineSummary.c_str());
                }
            }

            for (const auto& pin : layout.Outputs) {
                const ImVec2 nameSize = font->CalcTextSizeA(smallFontSize, FLT_MAX, 0.0f, pin.Name.c_str());
                const float labelX = pin.ScreenCenter.x - pin.Radius - 6.0f * z - nameSize.x;
                const float labelY = pin.ScreenCenter.y - smallFontSize * 0.5f;
                drawList->AddText(font, smallFontSize, {labelX, labelY}, IM_COL32(215, 220, 228, 255), pin.Name.c_str());
            }

            if (node.HasError && !node.DiagnosticText.empty()) {
                const float stripY = layout.ScreenMax.y - kDiagnosticStripGraph * z;
                drawList->AddRectFilled({layout.ScreenMin.x, stripY}, layout.ScreenMax,
                                        IM_COL32(115, 32, 36, 220), rounding, ImDrawFlags_RoundCornersBottom);
                drawList->AddText(font, smallFontSize * 0.92f,
                                  {layout.ScreenMin.x + 8.0f * z, stripY + 2.0f * z},
                                  IM_COL32(255, 220, 220, 255), node.DiagnosticText.c_str());
            }

            drawList->PopClipRect();

            // Pin sockets sit cleanly on node boundary
            for (const auto& pin : layout.Inputs) {
                drawList->AddCircleFilled(pin.ScreenCenter, pin.Radius + 1.2f, IM_COL32(20, 22, 26, 255));
                if (pin.Connected) {
                    drawList->AddCircleFilled(pin.ScreenCenter, pin.Radius, pin.Color);
                } else {
                    drawList->AddCircle(pin.ScreenCenter, pin.Radius - 0.5f, pin.Color, 0, std::max(1.4f, 1.8f * z));
                }
            }
            for (const auto& pin : layout.Outputs) {
                drawList->AddCircleFilled(pin.ScreenCenter, pin.Radius + 1.2f, IM_COL32(20, 22, 26, 255));
                if (pin.Connected) {
                    drawList->AddCircleFilled(pin.ScreenCenter, pin.Radius, pin.Color);
                } else {
                    drawList->AddCircle(pin.ScreenCenter, pin.Radius - 0.5f, pin.Color, 0, std::max(1.4f, 1.8f * z));
                }
            }
        }
    }

    void NodeCanvasWidget::Draw(const char* id, const NodeCanvasModel& model, const NodeCanvasCallbacks& callbacks) {
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const ImVec2 childSize{std::max(1.0f, avail.x), std::max(1.0f, avail.y)};

        const bool visible = ImGui::BeginChild(id, childSize, ImGuiChildFlags_None,
                                               ImGuiWindowFlags_NoScrollbar |
                                               ImGuiWindowFlags_NoScrollWithMouse |
                                               ImGuiWindowFlags_NoMove);
        if (!visible) {
            ImGui::EndChild();
            return;
        }

        m_CanvasMin = ImGui::GetCursorScreenPos();
        const ImVec2 innerAvail = ImGui::GetContentRegionAvail();
        const ImVec2 canvasSize{std::max(1.0f, innerAvail.x), std::max(1.0f, innerAvail.y)};
        m_CanvasMax = AddVec2(m_CanvasMin, canvasSize);
        m_HasValidCanvasRect = true;

        // Prune stale selected IDs so callers observe valid selection even after node deletions.
        m_SelectedNodeIDs.erase(
            std::remove_if(m_SelectedNodeIDs.begin(), m_SelectedNodeIDs.end(),
                           [&](uint64_t sid) {
                               return std::none_of(model.Nodes.begin(), model.Nodes.end(),
                                                   [&](const auto& n) { return n.ID == sid; });
                           }),
            m_SelectedNodeIDs.end());

        // Single canvas surface button owns all left/middle/right interactions inside this child window,
        // preventing mouse drags on nodes/wires/background from moving any outer parent ImGui window.
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("##NodeCanvasSurface", canvasSize,
                               ImGuiButtonFlags_MouseButtonLeft |
                               ImGuiButtonFlags_MouseButtonMiddle |
                               ImGuiButtonFlags_MouseButtonRight |
                               ImGuiButtonFlags_AllowOverlap);
        const bool canvasHovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem);
        const bool canvasActive = ImGui::IsItemActive();

        BuildLayouts(model);
        if (m_PendingFocusNodeID) {
            ApplyPendingFocus();
            BuildLayouts(model);
        }

        const ImGuiIO& io = ImGui::GetIO();
        const ImVec2 mousePos = io.MousePos;

        // Hit-test topmost visual node
        m_HoveredNodeID.reset();
        if (canvasHovered && RectContains(m_CanvasMin, m_CanvasMax, mousePos)) {
            for (auto it = m_Layouts.rbegin(); it != m_Layouts.rend(); ++it) {
                if (RectContains(it->ScreenMin, it->ScreenMax, mousePos)) {
                    m_HoveredNodeID = it->ID;
                    break;
                }
            }
        }

        // Cursor-centered wheel zoom
        if (canvasHovered && std::abs(io.MouseWheel) > 0.0f) {
            const float oldZoom = m_View.Zoom;
            const float newZoom = std::clamp(oldZoom * std::pow(1.12f, io.MouseWheel),
                                             m_View.MinZoom, m_View.MaxZoom);
            if (std::abs(newZoom - oldZoom) > 1e-6f) {
                const ImVec2 mouseLocal = SubVec2(mousePos, m_CanvasMin);
                const ImVec2 graphUnderCursor = MulVec2(SubVec2(mouseLocal, m_View.Pan), 1.0f / std::max(1e-4f, oldZoom));
                m_View.Zoom = newZoom;
                m_View.Pan = SubVec2(mouseLocal, MulVec2(graphUnderCursor, newZoom));
                BuildLayouts(model);
            }
        }

        // Pan: Middle Mouse immediately, Alt+Left immediately, or Right Mouse once dragged past threshold.
        if (canvasActive && (ImGui::IsMouseClicked(ImGuiMouseButton_Middle) ||
                             (io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left)))) {
            m_IsPanning = true;
            m_PanFromRightMouse = false;
            m_PanPressScreen = mousePos;
        } else if (canvasActive && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            m_PanFromRightMouse = true;
            m_IsPanning = false;
            m_PanPressScreen = mousePos;
        }

        if (m_PanFromRightMouse) {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
                m_PanFromRightMouse = false;
                m_IsPanning = false;
            } else if (!m_IsPanning) {
                const ImVec2 d = SubVec2(mousePos, m_PanPressScreen);
                if (d.x * d.x + d.y * d.y >= kRightPanDragThresholdPx * kRightPanDragThresholdPx) {
                    m_IsPanning = true;
                }
            }
        }

        if (m_IsPanning) {
            if (!m_PanFromRightMouse &&
                !ImGui::IsMouseDown(ImGuiMouseButton_Middle) &&
                !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                m_IsPanning = false;
            } else {
                m_View.Pan = AddVec2(m_View.Pan, io.MouseDelta);
                BuildLayouts(model);
            }
        }

        // Left button press on canvas: node selection/drag vs marquee box select.
        if (canvasActive && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt) {
            if (m_HoveredNodeID) {
                const uint64_t clickedID = *m_HoveredNodeID;
                std::vector<uint64_t> nextSel = m_SelectedNodeIDs;
                const auto existingIt = std::find(nextSel.begin(), nextSel.end(), clickedID);
                if (io.KeyCtrl) {
                    if (existingIt != nextSel.end()) {
                        nextSel.erase(existingIt);
                    } else {
                        nextSel.push_back(clickedID);
                    }
                    CommitSelection(std::move(nextSel), callbacks);
                } else if (existingIt == nextSel.end()) {
                    nextSel = {clickedID};
                    CommitSelection(std::move(nextSel), callbacks);
                }

                // Snapshot selected node start positions for drag transaction if cursor moves.
                m_PressedOnNode = true;
                m_DragMoveStarted = false;
                m_DragStartMouseScreen = mousePos;
                m_DragInitialPositions.clear();
                for (const auto& node : model.Nodes) {
                    if (std::find(m_SelectedNodeIDs.begin(), m_SelectedNodeIDs.end(), node.ID) != m_SelectedNodeIDs.end()) {
                        m_DragInitialPositions.emplace_back(node.ID, node.Position);
                    }
                }
                if (m_DragInitialPositions.empty()) {
                    for (const auto& node : model.Nodes) {
                        if (node.ID == clickedID) {
                            m_DragInitialPositions.emplace_back(node.ID, node.Position);
                            break;
                        }
                    }
                }
            } else {
                m_IsBoxSelecting = true;
                m_BoxAdditive = io.KeyCtrl;
                m_BoxStartScreen = mousePos;
                m_BoxEndScreen = mousePos;
                m_BoxBaseSelection = m_SelectedNodeIDs;
                if (!m_BoxAdditive && !m_SelectedNodeIDs.empty()) {
                    CommitSelection({}, callbacks);
                }
            }
        }

        // Active node drag
        if (m_PressedOnNode) {
            if (m_DragMoveStarted && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                if (callbacks.OnMoveNodes) {
                    callbacks.OnMoveNodes(m_DragInitialPositions);
                }
                if (callbacks.OnEndMove) {
                    callbacks.OnEndMove(true);
                }
                m_PressedOnNode = false;
                m_DragMoveStarted = false;
                m_DragInitialPositions.clear();
            } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                if (m_DragMoveStarted && callbacks.OnEndMove) {
                    callbacks.OnEndMove(false);
                }
                m_PressedOnNode = false;
                m_DragMoveStarted = false;
                m_DragInitialPositions.clear();
            } else if (!m_DragInitialPositions.empty()) {
                const ImVec2 deltaS = SubVec2(mousePos, m_DragStartMouseScreen);
                const float distSq = deltaS.x * deltaS.x + deltaS.y * deltaS.y;
                if (!m_DragMoveStarted && distSq > 1e-4f) {
                    m_DragMoveStarted = true;
                    if (callbacks.OnBeginMove) {
                        callbacks.OnBeginMove();
                    }
                }
                if (m_DragMoveStarted && callbacks.OnMoveNodes) {
                    const float invZ = 1.0f / std::max(1e-4f, m_View.Zoom);
                    const ImVec2 deltaG = MulVec2(deltaS, invZ);
                    std::vector<std::pair<uint64_t, std::array<float, 2>>> updates;
                    updates.reserve(m_DragInitialPositions.size());
                    for (const auto& [nid, initPos] : m_DragInitialPositions) {
                        updates.emplace_back(nid, std::array<float, 2>{initPos[0] + deltaG.x, initPos[1] + deltaG.y});
                    }
                    callbacks.OnMoveNodes(updates);
                    // Update cached layout rects synchronously for visual precision
                    for (const auto& [nid, pos] : updates) {
                        for (auto& layout : m_Layouts) {
                            if (layout.ID == nid) {
                                layout.GraphPos = ImVec2{pos[0], pos[1]};
                                layout.ScreenMin = GraphToScreen(layout.GraphPos);
                                layout.ScreenMax = GraphToScreen(AddVec2(layout.GraphPos, layout.GraphSize));
                                break;
                            }
                        }
                    }
                }
            }
        }

        // Active marquee box selection
        if (m_IsBoxSelecting) {
            m_BoxEndScreen = mousePos;
            const ImVec2 boxMin{std::min(m_BoxStartScreen.x, m_BoxEndScreen.x), std::min(m_BoxStartScreen.y, m_BoxEndScreen.y)};
            const ImVec2 boxMax{std::max(m_BoxStartScreen.x, m_BoxEndScreen.x), std::max(m_BoxStartScreen.y, m_BoxEndScreen.y)};

            std::vector<uint64_t> boxHits;
            for (const auto& layout : m_Layouts) {
                if (RectsOverlap(boxMin, boxMax, layout.ScreenMin, layout.ScreenMax)) {
                    boxHits.push_back(layout.ID);
                }
            }

            std::vector<uint64_t> nextSel;
            if (m_BoxAdditive) {
                nextSel = m_BoxBaseSelection;
                for (uint64_t hit : boxHits) {
                    if (std::find(nextSel.begin(), nextSel.end(), hit) == nextSel.end()) {
                        nextSel.push_back(hit);
                    }
                }
            } else {
                nextSel = std::move(boxHits);
            }

            if (nextSel != m_SelectedNodeIDs) {
                CommitSelection(std::move(nextSel), callbacks);
            }

            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                m_IsBoxSelecting = false;
                m_BoxBaseSelection.clear();
            }
        }

        // Keyboard Delete for selected nodes when canvas is hovered or focused and not typing text
        if (!io.WantTextInput && !m_SelectedNodeIDs.empty() &&
            (canvasHovered || ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) &&
            ImGui::IsKeyPressed(ImGuiKey_Delete)) {
            if (callbacks.OnDeleteSelected) {
                callbacks.OnDeleteSelected(m_SelectedNodeIDs);
            }
        }

        // Draw layered scene strictly within canvas bounds using ImDrawList channels
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->PushClipRect(m_CanvasMin, m_CanvasMax, true);
        drawList->ChannelsSplit(3);

        drawList->ChannelsSetCurrent(0);
        DrawGrid(drawList);
        DrawWires(drawList, model);

        drawList->ChannelsSetCurrent(1);
        DrawNodes(drawList, model);

        drawList->ChannelsSetCurrent(2);
        if (m_IsBoxSelecting) {
            const ImVec2 bMin{std::min(m_BoxStartScreen.x, m_BoxEndScreen.x), std::min(m_BoxStartScreen.y, m_BoxEndScreen.y)};
            const ImVec2 bMax{std::max(m_BoxStartScreen.x, m_BoxEndScreen.x), std::max(m_BoxStartScreen.y, m_BoxEndScreen.y)};
            drawList->AddRectFilled(bMin, bMax, IM_COL32(84, 152, 236, 48), 2.0f);
            drawList->AddRect(bMin, bMax, IM_COL32(118, 184, 255, 220), 2.0f, 0, 1.4f);
        }

        drawList->ChannelsMerge();
        drawList->PopClipRect();

        ImGui::EndChild();
    }

}
