#pragma once

#include <Kite/AssetPreviewPanel.hpp>
#include <Kite/MaterialGraphCompileQueue.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MaterialPreviewEnvironment.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RHIViewportDescriptor.hpp>
#include <Kite/Scene.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Kite {

    class ImGuiLayer;

    class MaterialInstanceEditorPanel {
    public:
        struct UndoCommand {
            std::string Label;
            MaterialInstanceDocument Before;
            MaterialInstanceDocument After;
        };

        MaterialInstanceEditorPanel() = default;
        ~MaterialInstanceEditorPanel();

        void InitRHI(ImGuiLayer* imguiLayer);
        void Shutdown();

        bool OpenFile(const std::filesystem::path& path);
        void SetDocument(const MaterialInstanceDocument& doc,
                         std::optional<std::filesystem::path> filePath = std::nullopt,
                         const MaterialInstanceLookupFn& lookupFn = nullptr);
        void Clear();

        bool Save(std::string* outError = nullptr);

        // Pure-CPU editable operations with Undo/Redo support
        bool SetScalarOverride(const std::string& paramName, const MaterialValue& value, std::string label = "Edit Scalar Override");
        bool ClearScalarOverride(const std::string& paramName);
        bool SetTextureOverride(const std::string& slotName, const std::string& texturePath);
        bool ClearTextureOverride(const std::string& slotName);
        bool SetStaticSwitchOverride(const std::string& switchName, bool value);
        bool ClearStaticSwitchOverride(const std::string& switchName);
        bool ResetAllToParent();

        // Ordered instance layer stack APIs with stable LayerID & Undo/Redo support
        uint64_t AddLayer(const std::string& layerAssetPath,
                          const std::string& blendAssetPath = {},
                          const std::string& label = {});
        bool RemoveLayer(uint64_t layerID);
        bool MoveLayer(size_t fromIndex, size_t toIndex);
        uint64_t DuplicateLayer(uint64_t layerID);
        bool SetLayerEnabled(uint64_t layerID, bool enabled);
        bool SetLayerLabel(uint64_t layerID, const std::string& label);
        bool SetLayerAsset(uint64_t layerID, const std::string& layerAssetPath);
        bool SetLayerBlendAsset(uint64_t layerID, const std::string& blendAssetPath);
        bool SetLayerMaskTexture(uint64_t layerID,
                                 const std::string& maskTexturePath,
                                 const std::string& channel = "R");
        bool SetLayerScalarOverride(uint64_t layerID,
                                    const std::string& paramName,
                                    const MaterialValue& value,
                                    std::string label = "Edit Layer Parameter");
        bool ClearLayerScalarOverride(uint64_t layerID, const std::string& paramName);
        bool SetLayerTextureOverride(uint64_t layerID,
                                     const std::string& slotName,
                                     const std::string& texturePath);
        bool ClearLayerTextureOverride(uint64_t layerID, const std::string& slotName);
        bool SetBlendScalarOverride(uint64_t layerID,
                                    const std::string& paramName,
                                    const MaterialValue& value,
                                    std::string label = "Edit Blend Parameter");
        bool ClearBlendScalarOverride(uint64_t layerID, const std::string& paramName);
        bool ResetLayerOverrides(uint64_t layerID);

        const std::vector<std::string>& PinnedDependencies() const noexcept { return m_PinnedDependencies; }

        bool CanUndo() const noexcept { return !m_UndoStack.empty(); }
        bool CanRedo() const noexcept { return !m_RedoStack.empty(); }
        bool Undo();
        bool Redo();

        bool IsDirty() const noexcept { return m_Document != m_SavedDocument; }
        bool IsLoaded() const noexcept { return m_Loaded; }
        bool IsOpen() const noexcept { return m_Open; }
        void SetOpen(bool open) noexcept { m_Open = open; }

        const MaterialInstanceDocument& Document() const noexcept { return m_Document; }
        const ResolvedMaterialInstance& Resolved() const noexcept { return m_Resolved; }
        bool IsResolvedValid() const noexcept { return m_ResolvedValid; }
        const std::string& Diagnostic() const noexcept { return m_Diagnostic; }
        const std::optional<std::filesystem::path>& CurrentPath() const noexcept { return m_FilePath; }

        // Embedded 3D Look-Dev Preview controls (reusing MaterialPreviewEnvironment)
        bool RenderPreviewToTarget();
        void SetPreviewMeshType(PreviewMeshType type);
        PreviewMeshType GetPreviewMeshType() const noexcept { return m_PreviewMeshType; }
        MaterialPreviewLookDevConfig& LookDevConfig() noexcept { return m_LookDevConfig; }
        const MaterialPreviewLookDevConfig& LookDevConfig() const noexcept { return m_LookDevConfig; }
        RHI::RHITexture* GetPreviewColorTexture() const;
        const RenderResult& GetLastPreviewRenderResult() const noexcept { return m_LastPreviewResult; }
        const MaterialPreviewTelemetrySummary& GetLastPreviewTelemetry() const noexcept { return m_LastTelemetry; }
        const std::string& GetPreviewDiagnostic() const noexcept { return m_PreviewDiagnostic; }

        void SetOnOpenMasterCallback(std::function<void(const std::filesystem::path&)> callback) {
            m_OnOpenMasterCallback = std::move(callback);
        }
        void SetOnOpenParentCallback(std::function<void(const std::filesystem::path&)> callback) {
            m_OnOpenParentCallback = std::move(callback);
        }
        void SetOnSavedCallback(std::function<void(const std::filesystem::path&)> callback) {
            m_OnSavedCallback = std::move(callback);
        }

        void OnImGuiRender(bool* pOpen = nullptr);

    private:
        void RefreshResolved();
        void PushUndoAndApply(std::string label, const MaterialInstanceDocument& nextDoc);
        uint64_t AllocateNextLayerID(const std::vector<MaterialLayerStackEntry>& stack) const;
        void EnsureEditableLayerStack(MaterialInstanceDocument& doc) const;
        void ReleasePinnedDependencies();
        void EnsurePreviewResources(uint32_t width, uint32_t height);
        void EnsurePreviewGeneration();
        void RebuildPreviewScene();
        void SyncPreviewMaterialComponent();
        void SyncPreviewEnvironment();
        void RenderPreviewPane(float paneWidth);

        bool m_Open = false;
        bool m_Loaded = false;
        bool m_ResolvedValid = false;
        std::optional<std::filesystem::path> m_FilePath;
        MaterialInstanceLookupFn m_LookupFn;
        MaterialInstanceDocument m_Document;
        MaterialInstanceDocument m_SavedDocument;
        ResolvedMaterialInstance m_Resolved;
        std::string m_Diagnostic;
        std::vector<std::string> m_PinnedDependencies;
        std::vector<UndoCommand> m_UndoStack;
        std::vector<UndoCommand> m_RedoStack;
        std::function<void(const std::filesystem::path&)> m_OnOpenMasterCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenParentCallback;
        std::function<void(const std::filesystem::path&)> m_OnSavedCallback;

        // Embedded 3D Look-Dev Preview state
        ImGuiLayer* m_ImGuiLayer = nullptr;
        std::unique_ptr<RHIViewportDescriptor> m_PreviewRHIViewport;
        std::shared_ptr<RHI::RHIViewTargets> m_HeadlessPreviewTargets;
        std::shared_ptr<Scene> m_PreviewScene;
        Entity m_PreviewEntity;
        Entity m_PreviewLight;
        Entity m_PreviewRimLight;
        Entity m_PreviewSky;
        PreviewMeshType m_PreviewMeshType = PreviewMeshType::Sphere;
        MaterialPreviewLookDevConfig m_LookDevConfig{};
        bool m_ShowPreviewPane = true;
        bool m_PreviewSceneDirty = true;
        bool m_PreviewRenderDirty = true;
        bool m_HasValidPreviewFrame = false;
        uint64_t m_LastPreviewDeviceEpoch = 0;
        bool m_PreviewTurntable = false;
        bool m_PreviewHistoryReset = true;
        uint32_t m_PreviewWidth = 280u;
        uint32_t m_PreviewHeight = 280u;
        float m_PreviewObjectYaw = 30.0f;
        float m_PreviewObjectPitch = -15.0f;
        float m_PreviewZoom = 1.0f;
        std::shared_ptr<const MaterialGraphReadyGeneration> m_PreviewGeneration;
        std::string m_PreviewGenerationKey;
        uint64_t m_PreviewGenerationEpoch = 0ull;
        RHI::RHIType m_PreviewGenerationBackend = RHI::RHIType::None;
        RHI::RHICompletionToken m_LastPreviewToken{};
        RenderResult m_LastPreviewResult{};
        MaterialPreviewTelemetrySummary m_LastTelemetry{};
        std::string m_PreviewDiagnostic;
    };

} // namespace Kite
