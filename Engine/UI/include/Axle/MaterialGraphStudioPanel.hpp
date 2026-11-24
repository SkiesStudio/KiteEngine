#pragma once

#include <Axle/MaterialGraphProgram.hpp>
#include <Axle/MaterialGraphRuntime.hpp>
#include <Axle/MaterialGraphSession.hpp>
#include <Axle/MaterialInspectorControls.hpp>
#include <Axle/NodeCanvasWidget.hpp>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Axle {

    struct MaterialGraphStudioDiagnostic {
        std::string Severity = "Error"; // Error or Warning
        std::string Code;
        std::string Message;
        uint64_t NodeID = 0;
        std::string Field;
    };

    // Standalone Unreal-style Material Graph Studio panel combining Toolbar,
    // Blackboard (Parameters), Node Palette, NodeCanvasWidget, Diagnostics, and Graph Inspector.
    class MaterialGraphStudioPanel {
    public:
        MaterialGraphStudioPanel();
        explicit MaterialGraphStudioPanel(MaterialNodeRegistry registry);

        void OnImGuiRender(bool* p_open = nullptr);

        void SetOpen(bool open) { m_IsOpen = open; }
        bool IsOpen() const noexcept { return m_IsOpen; }

        void NewDocument(const std::string& name = "NewMaterialGraph");
        bool OpenDocument(const std::filesystem::path& path, std::string* outError = nullptr);
        bool SaveDocument(std::string* outError = nullptr);
        bool SaveDocumentAs(const std::filesystem::path& path, std::string* outError = nullptr);
        bool DiscardChanges(std::string* outError = nullptr);
        void RelocateCleanDocument(const std::filesystem::path& path);

        bool IsDirty() const noexcept { return m_Session.IsDirty(); }
        const std::optional<std::filesystem::path>& GetCurrentPath() const noexcept { return m_Session.FilePath(); }

        // Validates and compiles the working graph (CPU DXIL target by default) without requiring GPU init.
        bool Apply(RHI::RHIShaderFormat format = RHI::RHIShaderFormat::DXIL);

        MaterialGraphSession& Session() noexcept { return m_Session; }
        const MaterialGraphSession& Session() const noexcept { return m_Session; }
        NodeCanvasWidget& Canvas() noexcept { return m_Canvas; }
        const NodeCanvasWidget& Canvas() const noexcept { return m_Canvas; }

        std::vector<MaterialGraphInstance>& PreviewInstances() noexcept { return m_PreviewInstances; }
        const std::vector<MaterialGraphInstance>& PreviewInstances() const noexcept { return m_PreviewInstances; }

        bool RenameParameterAtomic(std::string_view oldName, std::string_view newName, std::string* outError = nullptr);
        bool TrySetNodeProperty(uint64_t nodeID, std::string_view propertyName, MaterialNodePropertyValue value);
        void FocusDiagnostic(size_t index);
        uint64_t DropPayloadAtScreenPos(std::string_view payloadType, std::string_view payloadData, ImVec2 screenPos);

        const std::vector<MaterialGraphStudioDiagnostic>& Diagnostics() const noexcept { return m_Diagnostics; }
        const std::optional<CompiledMaterialGraphProgram>& LastCompiledProgram() const noexcept { return m_LastProgram; }

        void SetOnAppliedCallback(std::function<void(const CompiledMaterialGraphProgram&)> cb) { m_OnApplied = std::move(cb); }

    private:
        void RebuildCatalog();
        void RefreshValidationIfNeeded();
        NodeCanvasModel BuildCanvasModel() const;
        NodeCanvasCallbacks BuildCanvasCallbacks();

        void RenderToolbar();
        void RenderBlackboardAndPalette();
        void RenderCanvasAndDiagnostics();
        void RenderInspector();
        void RenderDocumentInspector();
        void RenderNodeInspector(uint64_t nodeID);

        uint64_t CreateNodeFromEntry(const NodeCanvasCreateEntry& entry,
                                     std::array<float, 2> graphPos,
                                     const std::optional<NodeCanvasPendingLink>& pendingLink);
        uint64_t HandleDropPayload(std::string_view payloadType,
                                   std::string_view payloadData,
                                   std::array<float, 2> graphPos);

        MaterialGraphSession m_Session;
        NodeCanvasWidget m_Canvas;
        MaterialInspectorControls m_TextureControls;

        bool m_IsOpen = false;
        bool m_HasValidationRun = false;
        uint64_t m_LastValidatedRevision = UINT64_MAX;
        std::vector<NodeCanvasCreateEntry> m_Catalog;
        std::vector<MaterialGraphInstance> m_PreviewInstances;
        std::vector<MaterialGraphStudioDiagnostic> m_Diagnostics;
        std::optional<CompiledMaterialGraphProgram> m_LastProgram;
        std::string m_StatusBanner;
        bool m_StatusIsError = false;

        // Blackboard add/rename UI buffers
        char m_NewParamName[128] = "ScalarParam";
        int m_NewParamTypeIdx = 0;
        std::string m_RenamingParam;
        char m_RenameParamBuf[128]{};
        char m_PaletteFilter[128]{};
        char m_SavePathBuf[512]{};
        bool m_OpenSaveAsPopup = false;

        std::function<void(const CompiledMaterialGraphProgram&)> m_OnApplied;
    };

}
