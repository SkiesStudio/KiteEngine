#pragma once

#include <imgui.h>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kite {

    struct NodeCanvasPin {
        std::string Name;
        std::string TypeTag;
        ImU32 Color = IM_COL32(200, 205, 214, 255);
        bool Connected = false;
        std::string InlineSummary;
        bool EditableDefault = false;
        int ComponentCount = 0; // 1..4 for inline scalar/vector editing when disconnected
        std::array<float, 4> DefaultValues{0.0f, 0.0f, 0.0f, 0.0f};
    };

    struct NodeCanvasNode {
        uint64_t ID = 0;
        std::string Title;
        std::string Subtitle;
        std::array<float, 2> Position{0.0f, 0.0f};
        float MinWidth = 176.0f;
        ImU32 HeaderColor = IM_COL32(52, 82, 118, 255);
        bool Selected = false;
        bool HasError = false;
        std::string DiagnosticText;
        std::vector<NodeCanvasPin> Inputs;
        std::vector<NodeCanvasPin> Outputs;
        bool IsActive = false;
        float NormalizedPhase = -1.0f;
        float LiveWeight = 0.0f;
    };

    struct NodeCanvasWire {
        uint64_t FromNodeID = 0;
        std::string FromPin;
        uint64_t ToNodeID = 0;
        std::string ToPin;
        ImU32 Color = IM_COL32(200, 205, 214, 255);
        bool Selected = false;
        uint64_t WireID = 0;
        bool Directed = false;
        float FadeHighlight = 0.0f;
        std::string Label;
    };

    struct NodeCanvasCreateEntry {
        std::string TypeID;
        std::string DisplayName;
        std::string Category;
        std::string Keywords;
        std::optional<std::string> ParameterName;
    };

    struct NodeCanvasPendingLink {
        uint64_t SourceNodeID = 0;
        std::string SourcePin;
        bool SourceIsOutput = true;
    };

    struct NodeCanvasModel {
        std::vector<NodeCanvasNode> Nodes;
        std::vector<NodeCanvasWire> Wires;
        std::vector<NodeCanvasCreateEntry> Catalog;
        bool OpenCreateMenuOnWireDrop = false;
    };

    struct NodeCanvasViewState {
        ImVec2 Pan{0.0f, 0.0f};
        float Zoom = 1.0f;
        float MinZoom = 0.25f;
        float MaxZoom = 2.5f;
        float GridMinorStep = 24.0f;
        float GridMajorMultiplier = 4.0f;
    };

    struct NodeCanvasCallbacks {
        std::function<void()> OnBeginMove;
        std::function<void(const std::vector<std::pair<uint64_t, std::array<float, 2>>>&)> OnMoveNodes;
        std::function<void(bool cancelled)> OnEndMove;
        std::function<void(const std::vector<uint64_t>&)> OnSelectionChanged;
        std::function<void(const std::vector<uint64_t>&)> OnDeleteSelected;

        // Wire authoring callbacks
        std::function<bool(uint64_t fromNodeID, std::string_view fromPin,
                           uint64_t toNodeID, std::string_view toPin,
                           std::string* outReason)> CanConnect;
        std::function<bool(uint64_t fromNodeID, std::string_view fromPin,
                           uint64_t toNodeID, std::string_view toPin,
                           std::string* outReason)> OnConnect;
        std::function<bool(uint64_t nodeID, bool isOutput, std::string_view pinName)> OnDisconnectPin;
        std::function<bool(const NodeCanvasWire& wire)> OnDisconnectWire;

        // Inline pin default editing callbacks
        std::function<void()> OnBeginPinEdit;
        std::function<void(uint64_t nodeID, std::string_view pinName,
                           std::array<float, 4> values, int componentCount)> OnEditPinDefault;
        std::function<void(bool cancelled)> OnEndPinEdit;

        // Create Node menu & palette/blackboard drag-drop callbacks
        std::function<uint64_t(const NodeCanvasCreateEntry& entry,
                               std::array<float, 2> graphPos,
                               std::optional<NodeCanvasPendingLink> pendingLink)> OnCreateNode;
        std::function<uint64_t(std::string_view payloadType,
                               std::string_view payloadData,
                               std::array<float, 2> graphPos)> OnDropPayload;

        // Directed FSM wire & node-jump callbacks
        std::function<void(size_t wireIndex, const NodeCanvasWire& wire)> OnWireSelected;
        std::function<void(size_t wireIndex, const NodeCanvasWire& wire)> OnDeleteWire;
        std::function<void(uint64_t nodeID)> OnNodeDoubleClicked;
    };

    // Reusable, domain-agnostic node graph canvas built strictly on public Dear ImGui APIs.
    class NodeCanvasWidget {
    public:
        struct NodeCanvasRect {
            ImVec2 Min{0.0f, 0.0f};
            ImVec2 Max{0.0f, 0.0f};
        };

        static ImU32 ColorForValueTypeTag(std::string_view typeTag);

        void Draw(const char* id, const NodeCanvasModel& model, const NodeCanvasCallbacks& callbacks = {});

        NodeCanvasViewState& View() noexcept { return m_View; }
        const NodeCanvasViewState& View() const noexcept { return m_View; }

        void SetSelection(std::vector<uint64_t> selectedIDs);
        const std::vector<uint64_t>& SelectedNodeIDs() const noexcept { return m_SelectedNodeIDs; }

        void FocusNode(uint64_t nodeID, float targetZoom = -1.0f);
        void FrameAll(const NodeCanvasModel& model, float paddingGraph = 48.0f);
        void OpenCreatePopupAtGraphPos(ImVec2 graphPos,
                                       std::optional<NodeCanvasPendingLink> pendingLink = std::nullopt);

        ImVec2 GraphToScreen(ImVec2 graphPos) const noexcept;
        ImVec2 ScreenToGraph(ImVec2 screenPos) const noexcept;

        NodeCanvasRect ScreenRect() const noexcept { return {m_CanvasMin, m_CanvasMax}; }
        std::optional<ImVec4> GetNodeScreenRect(uint64_t nodeID) const;
        std::optional<ImVec2> GetPinScreenPos(uint64_t nodeID, bool isOutput, std::string_view pinName) const;
        std::optional<ImVec4> GetPinInlineRect(uint64_t nodeID, std::string_view pinName) const;

        bool IsPanning() const noexcept { return m_IsPanning; }
        bool IsDraggingNodes() const noexcept { return m_DragMoveStarted; }
        bool IsBoxSelecting() const noexcept { return m_IsBoxSelecting; }
        bool IsDraggingWire() const noexcept { return m_DraggingWire.has_value(); }
        bool IsCreatePopupOpen() const noexcept { return m_CreatePopupOpen; }
        std::optional<uint64_t> HoveredNodeID() const noexcept { return m_HoveredNodeID; }
        std::optional<size_t> HoveredWireIndex() const noexcept { return m_HoveredWireIndex; }
        std::optional<size_t> SelectedWireIndex() const noexcept { return m_SelectedWireIndex; }
        void SetSelectedWireIndex(std::optional<size_t> index) { m_SelectedWireIndex = index; }
        std::optional<ImVec2> GetWireMidpointScreenPos(size_t wireIndex, const NodeCanvasModel& model) const;
        std::optional<size_t> HitTestWire(ImVec2 screenPos, const NodeCanvasModel& model, float maxDistPx = 10.0f) const;
        const std::string& LastRejectReason() const noexcept { return m_LastRejectReason; }
        void ClearRejectReason() { m_LastRejectReason.clear(); }

        // Programmatic helper for forwarding an accepted drop coordinate cleanly at graph space.
        uint64_t AcceptExternalDrop(std::string_view payloadType,
                                    std::string_view payloadData,
                                    ImVec2 screenPos,
                                    const NodeCanvasCallbacks& callbacks) const;

    private:
        struct PinLayout {
            uint64_t NodeID = 0;
            std::string Name;
            bool IsOutput = false;
            ImVec2 ScreenCenter{0.0f, 0.0f};
            float Radius = 5.0f;
            ImU32 Color = IM_COL32(200, 205, 214, 255);
            bool Connected = false;
            std::string TypeTag;
            std::string InlineSummary;
            bool EditableDefault = false;
            int ComponentCount = 0;
            std::array<float, 4> DefaultValues{0.0f, 0.0f, 0.0f, 0.0f};
            ImVec4 InlineScreenRect{0.0f, 0.0f, 0.0f, 0.0f};
            bool HasInlineRect = false;
        };

        struct NodeLayout {
            uint64_t ID = 0;
            ImVec2 GraphPos{0.0f, 0.0f};
            ImVec2 GraphSize{0.0f, 0.0f};
            ImVec2 ScreenMin{0.0f, 0.0f};
            ImVec2 ScreenMax{0.0f, 0.0f};
            bool Selected = false;
            std::vector<PinLayout> Inputs;
            std::vector<PinLayout> Outputs;
        };

        struct WireDragState {
            uint64_t SourceNodeID = 0;
            std::string SourcePin;
            bool SourceIsOutput = true;
            ImVec2 StartScreenPos{0.0f, 0.0f};
            ImU32 Color = IM_COL32(200, 205, 214, 255);
        };

        struct HoveredPinRef {
            uint64_t NodeID = 0;
            std::string Name;
            bool IsOutput = false;
            bool Connected = false;
            ImVec2 ScreenCenter{0.0f, 0.0f};
            ImU32 Color = IM_COL32(200, 205, 214, 255);
        };

        struct WireGeometry {
            ImVec2 P1{0.0f, 0.0f};
            ImVec2 P2{0.0f, 0.0f};
            ImVec2 P3{0.0f, 0.0f};
            ImVec2 P4{0.0f, 0.0f};
            ImVec2 Midpoint{0.0f, 0.0f};
            ImVec2 MidTangent{1.0f, 0.0f};
            ImVec2 Perp{0.0f, 1.0f};
        };

        void BuildLayouts(const NodeCanvasModel& model);
        void ApplyPendingFocus();
        bool IsNodeSelected(uint64_t nodeID, const NodeCanvasNode& node) const;
        void CommitSelection(std::vector<uint64_t> nextSelection, const NodeCanvasCallbacks& callbacks);
        bool EvaluateWireCompatibility(const WireDragState& drag,
                                       const PinLayout& candidate,
                                       const NodeCanvasCallbacks& callbacks,
                                       std::string* outReason = nullptr) const;
        bool ComputeWireGeometry(size_t wireIndex, const NodeCanvasModel& model, WireGeometry& outGeom) const;
        void DrawGrid(ImDrawList* drawList) const;
        void DrawWires(ImDrawList* drawList, const NodeCanvasModel& model) const;
        void DrawNodes(ImDrawList* drawList, const NodeCanvasModel& model, const NodeCanvasCallbacks& callbacks) const;
        void DrawInlinePinWidgets(const NodeCanvasCallbacks& callbacks);
        void DrawCreatePopup(const NodeCanvasModel& model, const NodeCanvasCallbacks& callbacks);

        const NodeLayout* FindLayout(uint64_t nodeID) const;
        const PinLayout* FindPinLayout(uint64_t nodeID, bool isOutput, std::string_view pinName) const;

        NodeCanvasViewState m_View;
        ImVec2 m_CanvasMin{0.0f, 0.0f};
        ImVec2 m_CanvasMax{0.0f, 0.0f};
        bool m_HasValidCanvasRect = false;

        std::vector<NodeLayout> m_Layouts;
        std::vector<uint64_t> m_SelectedNodeIDs;
        std::optional<uint64_t> m_HoveredNodeID;
        std::optional<HoveredPinRef> m_HoveredPin;
        std::optional<size_t> m_HoveredWireIndex;
        std::optional<size_t> m_SelectedWireIndex;
        std::optional<uint64_t> m_PendingFocusNodeID;
        float m_PendingFocusZoom = -1.0f;
        bool m_PendingFrameAll = false;
        float m_PendingFramePadding = 48.0f;

        bool m_IsPanning = false;
        bool m_PanFromRightMouse = false;
        ImVec2 m_PanPressScreen{0.0f, 0.0f};

        bool m_PressedOnNode = false;
        bool m_DragMoveStarted = false;
        ImVec2 m_DragStartMouseScreen{0.0f, 0.0f};
        std::vector<std::pair<uint64_t, std::array<float, 2>>> m_DragInitialPositions;

        bool m_IsBoxSelecting = false;
        bool m_BoxAdditive = false;
        ImVec2 m_BoxStartScreen{0.0f, 0.0f};
        ImVec2 m_BoxEndScreen{0.0f, 0.0f};
        std::vector<uint64_t> m_BoxBaseSelection;

        std::optional<WireDragState> m_DraggingWire;
        std::string m_LastRejectReason;

        // Inline edit active transaction state
        bool m_InlineEditActive = false;
        uint64_t m_InlineEditNodeID = 0;
        std::string m_InlineEditPin;

        // Searchable Create Node popup state
        bool m_CreatePopupPending = false;
        bool m_CreatePopupOpen = false;
        bool m_FocusCreateSearch = false;
        ImVec2 m_CreateGraphPos{0.0f, 0.0f};
        std::optional<NodeCanvasPendingLink> m_CreatePendingLink;
        char m_CreateSearchBuf[128]{};
    };

}
