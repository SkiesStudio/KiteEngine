#pragma once
#include <Axle/Types.hpp>
#include <Axle/UI/Canvas2D.hpp>
#include <Axle/UI/UIDocument.hpp>
#include <Axle/UI/UIDataContext.hpp>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Axle {

    class ImGuiLayer;
    class RHIViewportDescriptor;
    class Framebuffer;

    class UICanvasDesignerPanel {
    public:
        UICanvasDesignerPanel();
        ~UICanvasDesignerPanel();

        void SetImGuiLayer(ImGuiLayer* layer);
        void ShutdownPreview();

        void OpenDocument(const std::filesystem::path& path);
        bool SaveDocument(const std::filesystem::path& path = {});
        bool ReloadDocument();
        bool IsDirty() const { return m_TextBuffer != m_TextEditBuffer; }
        void DiscardChanges();
        bool SetSourceForTesting(const std::string& source);

        void OnImGuiRender(bool* p_open = nullptr);

        bool IsOpen() const { return m_IsOpen; }
        void SetOpen(bool open) { m_IsOpen = open; }

        const std::filesystem::path& GetCurrentPath() const { return m_FilePath; }
        void RelocateCleanDocument(const std::filesystem::path& path) { if (!IsDirty()) m_FilePath = path; }

        const std::vector<std::string>& GetDetectedBindingKeys() const { return m_DetectedKeys; }
        const UIDataContext& GetPreviewDataContext() const { return m_MockContext; }

    private:
        void RefreshDetectedBindings();
        void SyncMockContext();
        void RecompileFromBuffer();
        void RenderPreviewTexture(uint32_t width, uint32_t height, void* drawListVoid, float minX, float minY, float maxX, float maxY);

    private:
        bool m_IsOpen = false;
        std::filesystem::path m_FilePath;
        std::shared_ptr<UIDocument> m_Document;
        std::string m_TextBuffer;
        char m_TextEditBuffer[65536] = { 0 };
        std::string m_StatusMessage = "Ready";
        bool m_HasParseError = false;
        std::string m_ErrorMessage;

        // Auto-detected live binding preview context (zero hardcoded game fields)
        UIDataContext m_MockContext;
        std::vector<std::string> m_DetectedKeys;
        std::unordered_map<std::string, UIDataValue> m_DynamicMockValues;

        // GPU Canvas2D Preview Targets
        Canvas2D m_Canvas;
        ImGuiLayer* m_ImGuiLayer = nullptr;
        std::unique_ptr<RHIViewportDescriptor> m_RHIPreview;
        std::shared_ptr<Framebuffer> m_GLPreviewFBO;

        // Resolution Preview Preset
        int m_ResolutionPreset = 0; // 0: 1080p, 1: 4K, 2: 720p, 3: Fit Window
    };

} // namespace Axle
