#include <Kite/NodeCanvasWidget.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL " << __LINE__ << ": " #expr "\n"; return false; } } while (0)

namespace {

    using namespace Kite;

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
                const char* tag = pin.Type == MaterialValueType::Float ? "Float" :
                                  pin.Type == MaterialValueType::Float2 ? "Float2" :
                                  pin.Type == MaterialValueType::Float3 ? "Float3" : "Float4";
                NodeCanvasPin np;
                np.Name = pin.Name;
                np.TypeTag = tag;
                np.Color = NodeCanvasWidget::ColorForValueTypeTag(tag);
                np.Connected = connected;
                if (!connected && pin.Default && !pin.Default->Components.empty()) {
                    np.EditableDefault = true;
                    np.ComponentCount = static_cast<int>(pin.Default->Components.size());
                    for (size_t k = 0; k < std::min<size_t>(4, pin.Default->Components.size()); ++k) {
                        np.DefaultValues[k] = pin.Default->Components[k];
                    }
                }
                view.Inputs.push_back(std::move(np));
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

        model.Catalog = {
            {"Constant", "Constant", "Input", "scalar literal value", std::nullopt},
            {"Add", "Add", "Math", "plus sum", std::nullopt},
            {"Multiply", "Multiply", "Math", "times product", std::nullopt},
            {"OneMinus", "OneMinus", "Math", "invert", std::nullopt},
            {"Clamp", "Clamp", "Math", "saturate bounds", std::nullopt},
            {"BlendNormal", "BlendNormal", "Normal", "rnm tangent", std::nullopt},
            {"Fresnel", "Fresnel", "Surface", "rim grazing", std::nullopt}
        };
        return model;
    }

    MaterialValueType PinTypeForCount(int count) {
        if (count == 2) return MaterialValueType::Float2;
        if (count == 3) return MaterialValueType::Float3;
        if (count == 4) return MaterialValueType::Float4;
        return MaterialValueType::Float;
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
        const uint64_t nA = session.AddNode("Constant", {320.0f, 120.0f});
        const uint64_t nB = session.AddNode("Add", {620.0f, 120.0f});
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
        CHECK(std::abs(session.FindNode(nA)->EditorPosition[0] - 400.0f) < 1e-2f);
        CHECK(std::abs(session.FindNode(nA)->EditorPosition[1] - 160.0f) < 1e-2f);
        CHECK(std::abs(session.FindNode(nB)->EditorPosition[0] - 700.0f) < 1e-2f);
        CHECK(std::abs(session.FindNode(nB)->EditorPosition[1] - 160.0f) < 1e-2f);

        MaterialGraphIR irAfter;
        CHECK(session.Validate(irAfter) && irAfter.SemanticKey == irBefore.SemanticKey);

        // Single Undo reverts BOTH nodes back to pre-drag positions.
        CHECK(session.Undo());
        CHECK(std::abs(session.FindNode(nA)->EditorPosition[0] - 320.0f) < 1e-2f);
        CHECK(std::abs(session.FindNode(nB)->EditorPosition[0] - 620.0f) < 1e-2f);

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
        CHECK(std::abs(session.FindNode(nA)->EditorPosition[0] - 320.0f) < 1e-2f);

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

    bool TestWireAuthoringInlineDefaultsAndCreateMenu() {
        ImGuiTestContext ctx;
        auto& io = ImGui::GetIO();

        MaterialGraphSession session;
        const uint64_t uvID = session.AddNode("InputUV", {300.0f, 40.0f});
        const uint64_t constID = session.AddNode("Constant", {300.0f, 160.0f});
        const uint64_t addID = session.AddNode("Add", {620.0f, 120.0f});
        CHECK(uvID != 0 && constID != 0 && addID != 0);

        NodeCanvasWidget canvas;
        NodeCanvasCallbacks callbacks;
        callbacks.OnBeginMove = [&] { session.BeginDrag("Move Nodes"); };
        callbacks.OnMoveNodes = [&](const auto& updates) { session.SetNodePositions(updates); };
        callbacks.OnEndMove = [&](bool cancelled) {
            if (cancelled) session.CancelTransaction(); else session.CommitDrag();
        };
        callbacks.OnSelectionChanged = [&](const auto& ids) { session.SetSelection(ids); };
        callbacks.CanConnect = [&](uint64_t fromNode, std::string_view fromPin,
                                   uint64_t toNode, std::string_view toPin,
                                   std::string* outReason) {
            MaterialGraphDiagnostic err;
            const bool ok = session.CanConnect({fromNode, std::string(fromPin)},
                                               {toNode, std::string(toPin)}, &err);
            if (!ok && outReason) *outReason = err.Message;
            return ok;
        };
        callbacks.OnConnect = [&](uint64_t fromNode, std::string_view fromPin,
                                 uint64_t toNode, std::string_view toPin,
                                 std::string* outReason) {
            MaterialGraphDiagnostic err;
            const bool ok = session.ConnectPins({fromNode, std::string(fromPin)},
                                                {toNode, std::string(toPin)}, true, &err);
            if (!ok && outReason) *outReason = err.Message;
            return ok;
        };
        callbacks.OnDisconnectPin = [&](uint64_t nodeID, bool isOutput, std::string_view pinName) {
            if (isOutput) return false;
            return session.DisconnectInput({nodeID, std::string(pinName)});
        };
        callbacks.OnBeginPinEdit = [&] { session.BeginTransaction("Inline Pin Default"); };
        callbacks.OnEditPinDefault = [&](uint64_t nodeID, std::string_view pinName,
                                         std::array<float, 4> vals, int count) {
            std::vector<float> comps(vals.begin(), vals.begin() + count);
            session.SetPinDefault(nodeID, pinName, MaterialValue{PinTypeForCount(count), std::move(comps)});
        };
        callbacks.OnEndPinEdit = [&](bool cancelled) {
            if (cancelled) session.CancelTransaction(); else session.CommitTransaction();
        };
        callbacks.OnCreateNode = [&](const NodeCanvasCreateEntry& entry,
                                     std::array<float, 2> graphPos,
                                     std::optional<NodeCanvasPendingLink>) -> uint64_t {
            return session.AddNode(entry.TypeID, graphPos);
        };
        callbacks.OnDropPayload = [&](std::string_view payloadType,
                                      std::string_view payloadData,
                                      std::array<float, 2> graphPos) -> uint64_t {
            if (payloadType == "KITE_NODE_TYPE") {
                return session.AddNode(std::string(payloadData), graphPos);
            }
            return 0;
        };

        const auto runFrame = [&] {
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(40.0f, 40.0f), ImGuiCond_Once);
            ImGui::SetNextWindowSize(ImVec2(1400.0f, 840.0f), ImGuiCond_Once);
            if (ImGui::Begin("Material Studio Wiring")) {
                const auto model = BuildCanvasModel(session, canvas);
                canvas.Draw("WireCanvas", model, callbacks);
            }
            ImGui::End();
            ImGui::Render();
        };

        runFrame();
        runFrame();

        // 1. Valid wire authoring: drag Constant.value -> Add.a.
        const auto constOut = canvas.GetPinScreenPos(constID, true, "value");
        const auto addInA = canvas.GetPinScreenPos(addID, false, "a");
        CHECK(constOut && addInA);

        io.AddMousePosEvent(constOut->x, constOut->y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        runFrame();
        CHECK(canvas.IsDraggingWire());
        io.AddMousePosEvent(addInA->x, addInA->y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        runFrame();
        CHECK(!canvas.IsDraggingWire());
        CHECK(session.Document().Connections.size() == 1);
        CHECK(session.Document().Connections[0].From.NodeID == constID);
        CHECK(session.Document().Connections[0].To.NodeID == addID);
        CHECK(session.Document().Connections[0].To.Pin == "a");

        // 2. Cycle rejection: dragging Add.result back to Add.b fails cleanly leaving graph intact.
        const auto addOut = canvas.GetPinScreenPos(addID, true, "result");
        const auto addInB = canvas.GetPinScreenPos(addID, false, "b");
        CHECK(addOut && addInB);
        const auto connCountBeforeCycle = session.Document().Connections.size();

        io.AddMousePosEvent(addOut->x, addOut->y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        runFrame();
        io.AddMousePosEvent(addInB->x, addInB->y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        runFrame();
        CHECK(session.Document().Connections.size() == connCountBeforeCycle);
        CHECK(!canvas.LastRejectReason().empty());
        canvas.ClearRejectReason();

        // 3. Type mismatch rejection: connecting InputUV.uv (Float2) into PBRMasterOutput.Roughness (Float) fails cleanly.
        const auto uvOut = canvas.GetPinScreenPos(uvID, true, "uv");
        const auto roughIn = canvas.GetPinScreenPos(1, false, "Roughness");
        CHECK(uvOut && roughIn);
        io.AddMousePosEvent(uvOut->x, uvOut->y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        runFrame();
        io.AddMousePosEvent(roughIn->x, roughIn->y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        runFrame();
        CHECK(session.Document().Connections.size() == connCountBeforeCycle);
        CHECK(!canvas.LastRejectReason().empty());

        // 4. Replace wire via drag (or Alt+Click disconnect): add another Constant2 and replace Add.a!
        const uint64_t const2ID = session.AddNode("Constant", {300.0f, 300.0f});
        CHECK(const2ID != 0);
        runFrame();
        const auto const2Out = canvas.GetPinScreenPos(const2ID, true, "value");
        const auto addInA2 = canvas.GetPinScreenPos(addID, false, "a");
        CHECK(const2Out && addInA2);
        io.AddMousePosEvent(const2Out->x, const2Out->y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        runFrame();
        io.AddMousePosEvent(addInA2->x, addInA2->y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        runFrame();
        CHECK(session.Document().Connections.size() == 1);
        CHECK(session.Document().Connections[0].From.NodeID == const2ID);

        // Alt+Click Add.a disconnects cleanly.
        io.AddMousePosEvent(addInA2->x, addInA2->y);
        io.AddKeyEvent(ImGuiMod_Alt, true);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        io.AddKeyEvent(ImGuiMod_Alt, false);
        runFrame();
        CHECK(session.Document().Connections.empty());

        // 5. Inline pin default DragFloat scrubbing updates Add.b default inside node without moving host window.
        runFrame();
        const auto inlineRect = canvas.GetPinInlineRect(addID, "b");
        CHECK(inlineRect.has_value());
        const ImVec2 inlineCenter{(inlineRect->x + inlineRect->z) * 0.5f, (inlineRect->y + inlineRect->w) * 0.5f};
        const float initialB = session.FindNode(addID)->Inputs[1].Default->Components[0];

        io.AddMousePosEvent(inlineCenter.x, inlineCenter.y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        runFrame();
        io.AddMousePosEvent(inlineCenter.x + 40.0f, inlineCenter.y);
        runFrame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        runFrame();
        CHECK(session.FindNode(addID)->Inputs[1].Default->Components[0] != initialB);

        // 6. Searchable Create Node popup (Space -> filter "Multiply" -> Enter creates Multiply at cursor).
        const size_t nodeCountBeforeCreate = session.Document().Nodes.size();
        const ImVec2 emptyScreen = canvas.GraphToScreen({760.0f, 300.0f});
        io.AddMousePosEvent(emptyScreen.x, emptyScreen.y);
        runFrame();
        io.AddKeyEvent(ImGuiKey_Space, true);
        runFrame();
        io.AddKeyEvent(ImGuiKey_Space, false);
        runFrame();
        CHECK(canvas.IsCreatePopupOpen());
        io.AddInputCharactersUTF8("Multiply");
        runFrame();
        io.AddKeyEvent(ImGuiKey_Enter, true);
        runFrame();
        io.AddKeyEvent(ImGuiKey_Enter, false);
        runFrame();
        CHECK(session.Document().Nodes.size() == nodeCountBeforeCreate + 1);
        CHECK(session.Document().Nodes.back().Type == "Multiply");
        CHECK(std::abs(session.Document().Nodes.back().EditorPosition[0] - 760.0f) < 1.0f);

        // 7. External palette drop forwards exact graph-space coordinate.
        const uint64_t droppedID = canvas.AcceptExternalDrop(
            "KITE_NODE_TYPE", "Fresnel", canvas.GraphToScreen({820.0f, 420.0f}), callbacks);
        CHECK(droppedID != 0 && session.FindNode(droppedID)->Type == "Fresnel");
        CHECK(std::abs(session.FindNode(droppedID)->EditorPosition[0] - 820.0f) < 1.0f);
        CHECK(std::abs(session.FindNode(droppedID)->EditorPosition[1] - 420.0f) < 1.0f);
        CHECK(ctx.Context->ErrorCountCurrentFrame == 0);
        return true;
    }

}

int main() {
    const std::pair<const char*, bool(*)()> cases[] = {
        {"canvas pan, cursor zoom and host window isolation", TestPanZoomAndWindowCapture},
        {"canvas selection, marquee box, drag coalescing and focus", TestSelectionMarqueeDragUndoAndFocus},
        {"wire authoring, cycle/type rejection, disconnect/replace, inline defaults and create search", TestWireAuthoringInlineDefaultsAndCreateMenu}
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
    std::cout << (3 - failures) << "/3 passed\n";
    return failures == 0 ? 0 : 1;
}
