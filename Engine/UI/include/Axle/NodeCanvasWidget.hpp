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

namespace Axle {

    struct NodeCanvasPin {
        std::string Name;
        std::string TypeTag;
        ImU32 Color = IM_COL32(200, 205, 214, 255);
        bool Connected = false;
        std::string InlineSummary;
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
    };

    struct NodeCanvasWire {
        uint64_t FromNodeID = 0;
        std::string FromPin;
        uint64_t ToNodeID = 0;
        std::string ToPin;
        ImU32 Color = IM_COL32(200, 205, 214, 255);
        bool Selected = false;
    };

    struct NodeCanvasModel {
        std::vector<NodeCanvasNode> Nodes;
        std::vector<NodeCanvasWire> Wires;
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
    };

    // Reusable, domain-agnostic node graph canvas built strictly on public Dear ImGui APIs.
    class NodeCanvasWidget {
    public:
        static ImU32 ColorForValueTypeTag(std::string_view typeTag);

        void Draw(const char* id, const NodeCanvasModel& model, const NodeCanvasCallbacks& callbacks = {});

        NodeCanvasViewState& View() noexcept { return m_View; }
        const NodeCanvasViewState& View() const noexcept { return m_View; }

        void SetSelection(std::vector<uint64_t> selectedIDs);
        const std::vector<uint64_t>& SelectedNodeIDs() const noexcept { return m_SelectedNodeIDs; }

        void FocusNode(uint64_t nodeID, float targetZoom = -1.0f);
        void FrameAll(const NodeCanvasModel& model, float paddingGraph = 48.0f);

        ImVec2 GraphToScreen(ImVec2 graphPos) const noexcept;
        ImVec2 ScreenToGraph(ImVec2 screenPos) const noexcept;

        struct NodeCanvasRect {
            ImVec2 Min{0.0f, 0.0f};
            ImVec2 Max{0.0f, 0.0f};
        };

        // Cached screen-space geometry from the latest Draw call (useful for overlays & headless tests).
        NodeCanvasRect ScreenRect() const noexcept { return {m_CanvasMin, m_CanvasMax}; }
        std::optional<ImVec4> GetNodeScreenRect(uint64_t nodeID) const;
        std::optional<ImVec2> GetPinScreenPos(uint64_t nodeID, bool isOutput, std::string_view pinName) const;

        bool IsPanning() const noexcept { return m_IsPanning; }
        bool IsDraggingNodes() const noexcept { return m_DragMoveStarted; }
        bool IsBoxSelecting() const noexcept { return m_IsBoxSelecting; }
        std::optional<uint64_t> HoveredNodeID() const noexcept { return m_HoveredNodeID; }

    private:
        struct PinLayout {
            std::string Name;
            bool IsOutput = false;
            ImVec2 ScreenCenter{0.0f, 0.0f};
            float Radius = 5.0f;
            ImU32 Color = IM_COL32(200, 205, 214, 255);
            bool Connected = false;
            std::string TypeTag;
            std::string InlineSummary;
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

        void BuildLayouts(const NodeCanvasModel& model);
        void ApplyPendingFocus();
        bool IsNodeSelected(uint64_t nodeID, const NodeCanvasNode& node) const;
        void CommitSelection(std::vector<uint64_t> nextSelection, const NodeCanvasCallbacks& callbacks);
        void DrawGrid(ImDrawList* drawList) const;
        void DrawWires(ImDrawList* drawList, const NodeCanvasModel& model) const;
        void DrawNodes(ImDrawList* drawList, const NodeCanvasModel& model) const;

        const NodeLayout* FindLayout(uint64_t nodeID) const;
        const PinLayout* FindPinLayout(uint64_t nodeID, bool isOutput, std::string_view pinName) const;

        NodeCanvasViewState m_View;
        ImVec2 m_CanvasMin{0.0f, 0.0f};
        ImVec2 m_CanvasMax{0.0f, 0.0f};
        bool m_HasValidCanvasRect = false;

        std::vector<NodeLayout> m_Layouts;
        std::vector<uint64_t> m_SelectedNodeIDs;
        std::optional<uint64_t> m_HoveredNodeID;
        std::optional<uint64_t> m_PendingFocusNodeID;
        float m_PendingFocusZoom = -1.0f;

        // Interaction state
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
    };

}
