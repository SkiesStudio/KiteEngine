#pragma once
#include <Axle/Types.hpp>
#include <Axle/UI/Canvas2D.hpp>
#include <Axle/UI/UICanvasMapping.hpp>
#include <Axle/UI/UICanvasSession.hpp>
#include <Axle/UI/UIDataContext.hpp>
#include <Axle/UI/UIDocumentDef.hpp>
#include <Axle/UI/UIInstance.hpp>
#include <Axle/RectTransformGizmo.hpp>
#include <imgui.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Axle {

    class ImGuiLayer;
    class RHIViewportDescriptor;
    class Framebuffer;

    class UICanvasDesignerPanel {
    public:
        using SavedCallback = std::function<void(const std::filesystem::path&, const std::shared_ptr<const UIDocumentDef>&)>;

        UICanvasDesignerPanel();
        ~UICanvasDesignerPanel();

        void SetImGuiLayer(ImGuiLayer* layer);
        void ShutdownPreview();
        void SetOnSavedCallback(SavedCallback cb) { m_OnSavedCallback = std::move(cb); }

        void NewDocument(std::string rootId = "Canvas", glm::vec2 refResolution = { 1920.0f, 1080.0f });
        void OpenDocument(const std::filesystem::path& path);
        bool SaveDocument(const std::filesystem::path& path = {});
        bool SaveDocumentAs(const std::filesystem::path& path);
        bool ReloadDocument();
        bool IsDirty() const;
        void DiscardChanges();
        bool SetSourceForTesting(const std::string& source);

        void OnImGuiRender(bool* p_open = nullptr);
        void RenderWorkspaceView(const ImVec2& pos, const ImVec2& size, std::string_view windowID = {});

        bool IsOpen() const noexcept { return m_IsOpen; }
        void SetOpen(bool open) noexcept { m_IsOpen = open; }
        const std::string& GetStatusMessage() const noexcept { return m_StatusMessage; }

        const std::filesystem::path& GetCurrentPath() const noexcept { return m_FilePath; }
        void RelocateCleanDocument(const std::filesystem::path& path);

        UICanvasSession& GetSession() noexcept { return m_Session; }
        const UICanvasSession& GetSession() const noexcept { return m_Session; }
        const UIDocumentDef& Document() const noexcept { return m_Session.Document(); }
        const std::shared_ptr<const UIDocumentDef>& DocumentPtr() const noexcept { return m_Session.DocumentPtr(); }
        const std::shared_ptr<UIInstance>& GetPreviewInstance() const noexcept { return m_PreviewInstance; }

        RectTransformGizmo& GetGizmo() noexcept { return m_Gizmo; }
        const RectTransformGizmo& GetGizmo() const noexcept { return m_Gizmo; }

        UINodeUID CreateNode(UINodeType type, UINodeUID parentUID, std::string id = {});
        bool DeleteSelectedNodes();
        std::vector<UINodeUID> DuplicateSelectedNodes();
        bool ReparentNode(UINodeUID nodeUID, UINodeUID newParentUID, std::optional<size_t> insertIndex = std::nullopt);
        bool ReorderNode(UINodeUID nodeUID, size_t newIndex);
        void SelectNode(UINodeUID uid);
        UINodeUID PrimarySelectedUID() const noexcept { return m_Session.PrimarySelectedUID(); }

        bool Undo();
        bool Redo();

        const std::vector<std::string>& GetDetectedBindingKeys() const noexcept { return m_DetectedKeys; }
        const UIDataContext& GetPreviewDataContext() const noexcept { return m_MockContext; }
        const std::vector<UIValidationDiagnostic>& GetDiagnostics() const noexcept { return m_Diagnostics; }
        const std::vector<std::string>& GetActionLog() const noexcept { return m_ActionLog; }
        void ClearActionLog() { m_ActionLog.clear(); }
        void TriggerPreviewActionForTesting(std::string_view actionName);

        void SetResolutionPreset(int preset);
        int GetResolutionPreset() const noexcept { return m_ResolutionPreset; }
        void SetDPIScalePreset(float dpiScale);
        float GetDPIScalePreset() const noexcept { return m_PreviewDPIScale; }
        void SetInteractivePreviewMode(bool interactive) noexcept { m_InteractiveMode = interactive; }
        bool IsInteractivePreviewMode() const noexcept { return m_InteractiveMode; }
        const UICanvasMapping& GetLastPreviewMapping() const noexcept { return m_LastPreviewMapping; }
        RHI::RHITexture* GetRHIPreviewTexture() const;

        static std::vector<std::string> DiscoverAssetFiles(std::span<const std::string_view> extensions);
        static bool InputTextMultilineString(const char* label, std::string& text, float width = -1.0f, float height = -1.0f);

    private:
        void OnSessionChanged(bool syncSourceBuffer = true);
        void SyncSourceFromSession();
        void RefreshDetectedBindings();
        void SyncMockContext();
        void RecompileFromSourceBuffer();
        UICanvasMapping BuildPreviewMapping(float availW, float availH, float winX, float winY) const;
        void RenderPreviewTexture(const UICanvasMapping& mapping, void* drawListVoid,
                                  float minX, float minY, float maxX, float maxY);

        void RenderWorkspaceContents();
        void DrawToolbar();
        void DrawHierarchyAndPalette();
        void DrawHierarchyNode(UINodeUID nodeUID);
        void DrawCenterWorkspace();
        void DrawPreviewCanvas();
        void DrawSourceEditor();
        void DrawRightInspector();
        void DrawInspectorBindings(const UINodeDef& node);
        void DrawMockDataAndActionLog();

        bool m_IsOpen = false;
        std::filesystem::path m_FilePath;
        UICanvasSession m_Session;
        std::shared_ptr<UIInstance> m_PreviewInstance;
        RectTransformGizmo m_Gizmo;
        SavedCallback m_OnSavedCallback;

        std::string m_SourceBuffer;
        bool m_SourceHasUnappliedEdits = false;
        std::string m_StatusMessage = "Ready";
        bool m_HasParseError = false;
        std::vector<UIValidationDiagnostic> m_Diagnostics;

        // Auto-detected live binding preview context + isolated action log
        UIDataContext m_MockContext;
        std::vector<std::string> m_DetectedKeys;
        std::unordered_map<std::string, UIDataValue> m_DynamicMockValues;
        std::vector<std::string> m_ActionLog;
        std::unordered_map<std::string, std::string> m_ActionBindSources;

        // GPU Canvas2D Preview Targets
        Canvas2D m_Canvas;
        ImGuiLayer* m_ImGuiLayer = nullptr;
        std::unique_ptr<RHIViewportDescriptor> m_RHIPreview;
        std::shared_ptr<Framebuffer> m_GLPreviewFBO;

        // Viewport simulation presets and interaction modes
        int m_ResolutionPreset = 0; // 0: Ref 16:9, 1: 4K UHD, 2: 720p HD, 3: 21:9 Ultrawide, 4: Portrait 720x1280, 5: Fit
        float m_PreviewDPIScale = 1.0f;
        bool m_InteractiveMode = false;
        bool m_ShowGrid = true;
        int m_ActiveCenterTab = 0; // 0: Canvas Preview, 1: Source Editor
        UICanvasMapping m_LastPreviewMapping{};

        // Modal / inline Save As buffer
        bool m_OpenSaveAsPopup = false;
        std::string m_SaveAsPathInput = "assets/ui/NewCanvas.axleasset";
        char m_HierarchyFilter[128] = { 0 };
        char m_BindPropInput[64] = "text";
        char m_BindKeyInput[128] = "{Player.Score}";
        bool m_PrevMouseDown = false;
    };

} // namespace Axle
