#include <Axle/NodeCanvasWidget.hpp>
#include <Axle/MaterialGraphSession.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL " << __LINE__ << ": " #expr "\n"; return false; } } while (0)

namespace {

    using namespace Axle;

    struct ImGuiTestContext {
        ImGuiContext* Previous = nullptr;
        ImGuiContext* Context = nullptr;
        ImGuiTestContext() {
            Previous = ImGui::GetCurrentContext();
            Context = ImGui::CreateContext();
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            io.DisplaySize = ImVec2(1600.0f, 1000.0f);
            io.ConfigWindowsMoveFromTitleBarOnly = false;
            io.ConfigInputTrickleEventQueue = false;
            unsigned char* pixels = nullptr;
            int width = 0, height = 0;
            io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
            io.Fonts->SetTexID((ImTextureID)1);
        }
        ~ImGuiTestContext() {
            ImGui::DestroyContext(Context);
            ImGui::SetCurrentContext(Previous);
        }
    };

    NodeCanvasModel BuildCanvasModel(const MaterialGraphSession& session, const NodeCanvasWidget& canvas) {
        NodeCanvasModel model;
        const auto& doc = session.Document();
        const auto& sel = canvas.SelectedNodeIDs();

        for (const auto& node : doc.Nodes) {
            NodeCanvasNode view;
            view.ID = node.ID;
            view.Title = node.Type;
            view.Position = node.EditorPosition;
            view.Selected = std::find(sel.begin(), sel.end(), node.ID) != sel.end();
            view.HeaderColor = (node.Type == "PBRMasterOutput")
                ? IM_COL32(96, 56, 48, 255)
                : IM_COL32(48, 78, 114, 255);

            for (const auto& pin : node.Inputs) {
                const bool connected = std::any_of(doc.Connections.begin(), doc.Connections.end(),
                    [&](const auto& c) { return c.To.NodeID == node.ID && c.To.Pin == pin.Name; });
                view.Inputs.push_back({
                    pin.Name,
                    pin.Type == MaterialValueType::Float ? "Float" :
                    pin.Type == MaterialValueType::Float2 ? "Float2" :
                    pin.Type == MaterialValueType::Float3 ? "Float3" : "Float4",
                    NodeCanvasWidget::ColorForValueTypeTag(
                        pin.Type == MaterialValueType::Float ? "Float" :
                        pin.Type == MaterialValueType::Float2 ? "Float2" :
                        pin.Type == MaterialValueType::Float3 ? "Float3" : "Float4"),
                    connected,
                    {}
                });
            }
            for (const auto& pin : node.Outputs) {
                const bool connected = std::any_of(doc.Connections.begin(), doc.Connections.end(),
                    [&](const auto& c) { return c.From.NodeID == node.ID && c.From.Pin == pin.Name; });
                const char* tag = pin.Type == MaterialValueType::Float ? "Float" :
                                  pin.Type == MaterialValueType::Float2 ? "Float2" :
                                  pin.Type == MaterialValueType::Float3 ? "Float3" : "Float4";
                view.Outputs.push_back({pin.Name, tag, NodeCanvasWidget::ColorForValueTypeTag(tag), connected, {}});
            }
            model.Nodes.push_back(std::move(view));
        }

        for (const auto& conn : doc.Connections) {
            model.Wires.push_back({conn.From.NodeID, conn.From.Pin, conn.To.NodeID, conn.To.Pin,
                                   IM_COL32(215, 222, 232, 255), false});
        }
        return model;
    }

    bool TestPanZoomAndWindowCapture() {
        ImGuiTestContext ctx;
        auto& io = ImGui::GetIO();

        MaterialGraphSession session;
        const uint64_t node2 = session.AddNode("Constant", {120.0f, 100.0f});
        const uint64_t node3 = session.AddNode("Add", {360.0f, 120.0f});
        CHECK(node2 != 0 && node3 != 0);

        NodeCanvasWidget canvas;
        const auto runFrame = [&] {
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(80.0f, 80.0f), ImGuiCond_Once);
            ImGui::SetNextWindowSize(ImVec2(1200.0f, 760.0f), ImGuiCond_Once);
            if (ImGui::Begin("Material Studio Host")) {
                const auto model = BuildCanvasModel(session, canvas);
                canvas.Draw("TestCanvas", model);
            }
            ImGui::End();
            ImGui::Render();
        };

        runFrame();
        runFrame();
        ImGuiWindow* hostWindow = ImGui::FindWindowByName("Material Studio Host");
        CHECK(hostWindow != nullptr);
        const ImVec2 initialHostPos = hostWindow->Pos;

        // Cursor-centered zoom: graph point under cursor must stay stationary across wheel events.
        const auto r2 = canvas.GetNodeScreenRect(node2);
        CHECK(r2.has_value());
        const ImVec2 cursor{r2->x + 50.0f, r2->y + 16.0f};
        const ImVec2 graphBeforeZoom = canvas.ScreenToGraph(cursor);

        io.AddMousePosEvent(cursor.x, cursor.y);
        runFrame();
        io.AddMouseWheelEvent(0.0f, 2.0f);
        runFrame();
        CHECK(canvas.View().Zoom > 1.0f);
        const ImVec2 screenAfterZoom = canvas.GraphToScreen(graphBeforeZoom);
        CHECK(std::abs(screenAfterZoom.x - cursor.x) < 1e-2f &&
              std::abs(screenAfterZoom.y - cursor.y) < 1e-2f);

        // Zoom clamped safely at MinZoom and MaxZoom.
        io.AddMouseWheelEvent(0.0f, -50.0f);
        runFrame();
        CHECK(canvas.View().Zoom == canvas.View().MinZoom);
        io.AddMouseWheelEvent(0.0f, 50.0f);
        runFrame();
        CHECK(canvas.View().Zoom == canvas.View().MaxZoom);
        io.AddMouseWheelEvent(0.0f, -8.0f);
        runFrame();

        // Middle-mouse panning directly over node2 must pan canvas and NEVER drag hostWindow.
        const auto panBefore = canvas.View().Pan;
        const auto r2BeforePan = canvas.GetNodeScreenRect(node2);
        CHECK(r2BeforePan.has_value());
        const ImVec2 overNode{(r2BeforePan->x + r2BeforePan->z) * 0.5f, (r2BeforePan->y + r2BeforePan->w) * 0.5f};

        io.AddMousePosEvent(overNode.x, overNode.y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Middle, true);
        runFrame();
        io.AddMousePosEvent(overNode.x + 65.0f, overNode.y - 35.0f);
        runFrame();
        CHECK(canvas.IsPanning());
        CHECK(std::abs((canvas.View().Pan.x - panBefore.x) - 65.0f) < 1e-2f);
        CHECK(std::abs((canvas.View().Pan.y - panBefore.y) + 35.0f) < 1e-2f);
        CHECK(hostWindow->Pos.x == initialHostPos.x && hostWindow->Pos.y == initialHostPos.y);
        CHECK(ctx.Context->MovingWindow == nullptr);
        io.AddMouseButtonEvent(ImGuiMouseButton_Middle, false);
        runFrame();
        CHECK(!canvas.IsPanning());

        // Pin color palette produces distinct colors for Float..Float4.
        CHECK(NodeCanvasWidget::ColorForValueTypeTag("Float") != NodeCanvasWidget::ColorForValueTypeTag("Float3"));
        CHECK(NodeCanvasWidget::ColorForValueTypeTag("Float2") != NodeCanvasWidget::ColorForValueTypeTag("Float4"));
        CHECK(ctx.Context->ErrorCountCurrentFrame == 0);
        return true;
    }

    bool TestSelectionMarqueeDragUndoAndFocus() {
        ImGuiTestContext ctx;
        auto& io = ImGui::GetIO();

        MaterialGraphSession session;
        const uint64_t nA = session.AddNode("Constant", {260.0f, 120.0f});
        const uint64_t nB = session.AddNode("Add", {500.0f, 120.0f});
        CHECK(nA != 0 && nB != 0);

        int beginCount = 0;
        int commitCount = 0;
        int cancelCount = 0;

        NodeCanvasWidget canvas;
        NodeCanvasCallbacks callbacks;
        callbacks.OnBeginMove = [&] {
            ++beginCount;
            session.BeginDrag("Move Selection");
        };
        callbacks.OnMoveNodes = [&](const std::vector<std::pair<uint64_t, std::array<float, 2>>>& updates) {
            session.SetNodePositions(updates);
        };
        callbacks.OnEndMove = [&](bool cancelled) {
            if (cancelled) {
                ++cancelCount;
                session.CancelTransaction();
            } else {
                ++commitCount;
                session.CommitDrag();
            }
        };
        callbacks.OnSelectionChanged = [&](const std::vector<uint64_t>& ids) {
            session.SetSelection(ids);
        };

        const auto runFrame = [&] {
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(40.0f, 40.0f), ImGuiCond_Once);
            ImGui::SetNextWindowSize(ImVec2(1400.0f, 840.0f), ImGuiCond_Once);
            if (ImGui::Begin("Material Studio Drag")) {
                const auto model = BuildCanvasModel(session, canvas);
                canvas.Draw("DragCanvas", model, callbacks);
            }
            ImGui::End();
            ImGui::Render();
        };

        runFrame();
        runFrame();
        ImGuiWindow* hostWindow = ImGui::FindWindowByName("Material Studio Drag");
        const ImVec2 hostOrigin = hostWindow->Pos;

        // 1. Clicking node nA without dragging selects nA and commits ZERO move transactions.
        const auto rectA = canvas.GetNodeScreenRect(nA);
        const auto rectB = canvas.GetNodeScreenRect(nB);
        CHECK(rectA && rectB);
        const ImVec2 centerA{(rectA->x + rectA->z) * 0.5f, (rectA->y + rectA->w) * 0.5f};

        io.AddMousePosEvent(centerA.x, centerA.y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        runFrame();
        CHECK(canvas.SelectedNodeIDs() == std::vector<uint64_t>{nA});
        CHECK(beginCount == 0 && commitCount == 0);

        // 2. Box / marquee selection over empty space covering nA and nB selects both.
        const ImVec2 boxStart{std::min(rectA->x, rectB->x) - 24.0f, std::min(rectA->y, rectB->y) - 24.0f};
        const ImVec2 boxEnd{std::max(rectA->z, rectB->z) + 24.0f, std::max(rectA->w, rectB->w) + 24.0f};
        io.AddMousePosEvent(boxStart.x, boxStart.y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        runFrame();
        io.AddMousePosEvent(boxEnd.x, boxEnd.y);
        runFrame();
        CHECK(canvas.IsBoxSelecting());
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        runFrame();
        CHECK(!canvas.IsBoxSelecting());
        CHECK(canvas.SelectedNodeIDs().size() == 2);
        CHECK(std::find(canvas.SelectedNodeIDs().begin(), canvas.SelectedNodeIDs().end(), nA) != canvas.SelectedNodeIDs().end());
        CHECK(std::find(canvas.SelectedNodeIDs().begin(), canvas.SelectedNodeIDs().end(), nB) != canvas.SelectedNodeIDs().end());

        // 3. Drag multi-selection across multiple frames -> moves BOTH nodes as ONE undo step.
        const auto undoCountBefore = session.History().UndoCount();
        MaterialGraphIR irBefore;
        CHECK(session.Validate(irBefore));

        io.AddMousePosEvent(centerA.x, centerA.y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        runFrame();
        io.AddMousePosEvent(centerA.x + 30.0f, centerA.y + 15.0f);
        runFrame();
        CHECK(canvas.IsDraggingNodes());
        io.AddMousePosEvent(centerA.x + 80.0f, centerA.y + 40.0f);
        runFrame();
        CHECK(hostWindow->Pos.x == hostOrigin.x && hostWindow->Pos.y == hostOrigin.y);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        runFrame();

        CHECK(!canvas.IsDraggingNodes());
        CHECK(beginCount == 1 && commitCount == 1 && cancelCount == 0);
        CHECK(session.History().UndoCount() == undoCountBefore + 1);
        CHECK(std::abs(session.FindNode(nA)->EditorPosition[0] - 340.0f) < 1e-2f);
        CHECK(std::abs(session.FindNode(nA)->EditorPosition[1] - 160.0f) < 1e-2f);
        CHECK(std::abs(session.FindNode(nB)->EditorPosition[0] - 580.0f) < 1e-2f);
        CHECK(std::abs(session.FindNode(nB)->EditorPosition[1] - 160.0f) < 1e-2f);

        MaterialGraphIR irAfter;
        CHECK(session.Validate(irAfter) && irAfter.SemanticKey == irBefore.SemanticKey);

        // Single Undo reverts BOTH nodes back to pre-drag positions.
        CHECK(session.Undo());
        CHECK(std::abs(session.FindNode(nA)->EditorPosition[0] - 260.0f) < 1e-2f);
        CHECK(std::abs(session.FindNode(nB)->EditorPosition[0] - 500.0f) < 1e-2f);

        // 3b. Esc cancels active node drag without committing an undo step.
        const auto undoBeforeCancel = session.History().UndoCount();
        io.AddMousePosEvent(centerA.x, centerA.y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        runFrame();
        io.AddMousePosEvent(centerA.x + 50.0f, centerA.y + 30.0f);
        runFrame();
        CHECK(canvas.IsDraggingNodes());
        io.AddKeyEvent(ImGuiKey_Escape, true);
        runFrame();
        io.AddKeyEvent(ImGuiKey_Escape, false);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        runFrame();
        CHECK(!canvas.IsDraggingNodes());
        CHECK(cancelCount == 1);
        CHECK(session.History().UndoCount() == undoBeforeCancel);
        CHECK(std::abs(session.FindNode(nA)->EditorPosition[0] - 260.0f) < 1e-2f);

        // 4. FocusNode centers node nB cleanly inside canvas viewport.
        canvas.FocusNode(nB, 1.5f);
        runFrame();
        CHECK(std::abs(canvas.View().Zoom - 1.5f) < 1e-4f);
        const auto focusedRect = canvas.GetNodeScreenRect(nB);
        CHECK(focusedRect.has_value());
        const ImVec2 canvasCenter{(canvas.ScreenRect().Min.x + canvas.ScreenRect().Max.x) * 0.5f,
                                  (canvas.ScreenRect().Min.y + canvas.ScreenRect().Max.y) * 0.5f};
        const ImVec2 focusedCenter{(focusedRect->x + focusedRect->z) * 0.5f,
                                   (focusedRect->y + focusedRect->w) * 0.5f};
        CHECK(std::abs(focusedCenter.x - canvasCenter.x) < 1.0f);
        CHECK(std::abs(focusedCenter.y - canvasCenter.y) < 1.0f);
        CHECK(ctx.Context->ErrorCountCurrentFrame == 0);
        return true;
    }

}

int main() {
    const std::pair<const char*, bool(*)()> cases[] = {
        {"canvas pan, cursor zoom and host window isolation", TestPanZoomAndWindowCapture},
        {"canvas selection, marquee box, drag coalescing and focus", TestSelectionMarqueeDragUndoAndFocus}
    };
    unsigned failures = 0;
    for (const auto& [name, fn] : cases) {
        if (fn()) {
            std::cout << "PASS " << name << "\n";
        } else {
            ++failures;
            std::cerr << "FAIL " << name << "\n";
        }
    }
    std::cout << (2 - failures) << "/2 passed\n";
    return failures == 0 ? 0 : 1;
}
