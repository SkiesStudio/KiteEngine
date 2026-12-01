#pragma once

#include <Kite/Types.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/ParticleModules.hpp>
#include <Kite/ParticleRenderer.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXCompileQueue.hpp>
#include <Kite/VFXEditorDocument.hpp>
#include <Kite/VFXHlslGenerator.hpp>
#include <Kite/VFXProgramIR.hpp>
#include <Kite/VFXScalability.hpp>
#include <Kite/MaterialInspectorControls.hpp>
#include <Kite/NodeCanvasWidget.hpp>
#include <Kite/Framebuffer.hpp>
#include <Kite/RHIViewportDescriptor.hpp>
#include <Kite/Entity.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Components.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/VFXTransportController.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <imgui.h>
#include <glm/glm.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Kite {

    struct VFXPreviewClock {
        uint64_t Tick = 0;
        double Accumulator = 0.0;
        double StepSeconds = 1.0 / 60.0;
        float PlaybackSpeed = 1.0f;
    };

    enum class VFXStudioMode : uint8_t {
        Stack = 0,
        Graph = 1,
        Diagnostics = 2
    };

    class Scene;

    class VFXStudioPanel {
    public:
        VFXStudioPanel();
        ~VFXStudioPanel();

        VFXStudioPanel(const VFXStudioPanel&) = delete;
        VFXStudioPanel& operator=(const VFXStudioPanel&) = delete;

        void OnUpdate(Timestep ts);
        void TickBackground();
        void OnImGuiRender(bool* p_open = nullptr);
        void RenderWorkspaceView(const ImVec2& pos, const ImVec2& size, const std::string& windowID = {});

        void SetSceneContext(Scene* scene) {
            if (m_SelectedEntity.GetScene() != scene)
                m_SelectedEntity = {};
            if (m_Scene != scene) {
                m_Scene = scene;
                m_PhysicsScene = nullptr;
            }
        }
        void SetSceneRenderSettings(const SceneRenderSettings& settings) {
            m_SceneRenderSettings = settings;
            m_HasSceneRenderSettings = true;
        }
        void SetSelectedEntity(Entity entity);
        void OpenEntityEffect(Entity entity);
        void SetPhysicsScene(PhysicsScene* scene) {
            m_PhysicsScene = scene;
        }
        Entity GetSelectedEntity() const { return m_SelectedEntity; }
        void SetEmitterConfig(const ParticleEmitterConfig& config);

        void Shutdown();
        void ShutdownRHI();
        void InitRHI(class ImGuiLayer* imguiLayer);
        RHIViewportDescriptor* GetRHIViewport() const { return m_RHIViewport.get(); }
        std::shared_ptr<Framebuffer> GetGLFramebuffer() const { return m_Framebuffer; }
        bool HasRHIViewport() const { return m_RHIViewport != nullptr && m_RHIViewport->IsValid(); }

        bool IsOpen() const { return m_IsOpen; }
        void SetOpen(bool open) { m_IsOpen = open; }
        bool IsDirty() const { return m_Document.IsDirty(); }

        VFXStudioMode GetMode() const { return m_StudioMode; }
        void SetMode(VFXStudioMode mode) { m_StudioMode = mode; }

        bool IsTelemetryOverlayEnabled() const { return m_ShowTelemetryOverlay; }
        void SetTelemetryOverlayEnabled(bool enabled) { m_ShowTelemetryOverlay = enabled; }

        std::optional<std::filesystem::path> GetCurrentPath() const;
        std::string GetWorkspaceTitle() const;
        void SetOnPublishedCallback(std::function<void(const std::filesystem::path&)> callback) {
            m_OnPublishedCallback = std::move(callback);
        }

        void TriggerBurst(uint32_t count);
        void ResetPreview();
        void PlayPreview();
        void PausePreview();
        void StopPreview();
        void Step(float stepTime = -1.0f);
        void SeekTo(float targetTime);

        float GetPlaybackSpeed() const { return m_Clock.PlaybackSpeed; }
        void SetPlaybackSpeed(float speed) {
            m_Clock.PlaybackSpeed = speed;
            m_Transport.SetPlaybackSpeed(speed);
        }
        float GetPlaybackScrubberTime() const { return m_PlaybackScrubberTime; }
        void SetPlaybackScrubberTime(float time) { SeekTo(time); }
        bool IsSeekPending() const { return m_Transport.IsSeekPending(); }
        VFXPlaybackState GetPlaybackState() const { return m_Transport.GetState(); }
        uint64_t GetBackgroundTickCount() const { return m_BackgroundTickCount; }

        ParticleEmitterConfig& GetConfig() { return m_Config; }
        const ParticleEmitterConfig& GetConfig() const { return m_Config; }
        ParticleSystem* GetPreviewSystem() const { return m_EmitterStacks.empty() ? nullptr : m_EmitterStacks[0].System.get(); }
        VFXRuntimeTelemetry GetPreviewTelemetry() const;
        const std::vector<VFXDiagnostic>& GetDiagnostics() const { return m_Diagnostics; }

        // Hybrid Async Graph Mode & Compile Queue API
        bool FlushPendingCompiles();
        const std::vector<VFXGraphDiagnostic>& GetGraphDiagnostics() const { return m_GraphDiagnostics; }
        uint64_t GetGraphShaderCompileCount() const { return m_CompileQueue.ShaderCompileCount(); }
        uint64_t GetGraphShaderCacheHitCount() const { return m_CompileQueue.ShaderCacheHitCount(); }
        bool IsGraphCompiling() const { return m_CompileQueue.HasPendingWork(); }
        bool FocusGraphNodeById(const std::string& nodeId);
        NodeCanvasWidget& GetGraphCanvas() { return m_GraphCanvas; }
        bool EnsureActiveEmitterGraph();
        std::string AddGraphNodeToActiveEmitter(VFXGraphNode node);
        bool ConnectGraphPinsOnActiveEmitter(const std::string& fromNode, const std::string& fromPin,
                                             const std::string& toNode, const std::string& toPin);
        bool MoveGraphNodesOnActiveEmitter(const std::vector<std::pair<std::string, glm::vec2>>& moves,
                                           bool beginEndTransaction = true);
        bool DropBlackboardParamAtGraphPos(const std::string& paramId, glm::vec2 graphPos);

        // Document Model API
        VFXEditorDocument& GetDocument() { return m_Document; }
        const VFXEditorDocument& GetDocument() const { return m_Document; }
        void NewDocument(const std::string& name = "NewEffect");
        bool OpenDocument(const std::string& filePath);
        bool SaveDocument(std::string* outError = nullptr);
        bool SaveDocumentAs(const std::string& filePath, std::string* outError = nullptr);
        bool SaveDocumentAs(const std::filesystem::path& filePath, std::string* outError = nullptr);
        void RelocateCleanDocument(const std::filesystem::path& path);
        void DiscardDocument();
        bool DiscardChanges(std::string* outError = nullptr);
        bool DuplicateEmitterStack(size_t index);
        bool ReorderEmitterStack(size_t from, size_t to);
        bool SetSubEmitterTarget(size_t linkIndex, const std::string& targetId);
        bool ApplyToSelectedEntity();
        Entity CreateSceneInstance(const glm::vec3& position = glm::vec3(0));
        bool GetPreviewBounds(glm::vec3& minimum, glm::vec3& maximum) const;
        void FramePreview();
        bool Undo();
        bool Redo();
        void SyncStacksFromDocument();
        void SyncDocumentFromStacks();

        // Emitter Stack API
        size_t GetEmitterStackCount() const { return m_EmitterStacks.size(); }
        size_t GetSelectedStackIndex() const { return m_SelectedStackIndex; }
        VFXRuntimeEmitterStack* GetCurrentEmitterStack();
        void AddEmitterStack(const std::string& name, const ParticleEmitterConfig& config = ParticleEmitterConfig::CreateNeutral());
        void RemoveEmitterStack(size_t index);
        void SelectEmitterStack(size_t index);

    private:
        bool DrawResourcePicker(const char* label, std::string& path, bool mesh);
        MaterialInspectorControls m_TexturePicker;
        char m_ResourceSearch[128]{};
        std::vector<std::filesystem::path> m_ResourceFiles;
        void RenderPreview(float width, float height);
        void DrawGrid(const glm::mat4& viewProj, float radius = 5.0f);

        // Studio mode & workspace panels
        void DrawStudioModeBar();
        void DrawWorkspaceBody(float width, float height);
        void DrawEmitterStackColumn(float width, float height);
        void DrawTransportBar();
        void DrawDocumentDialogs();
        void DrawPreviewViewport(float width, float height);
        void DrawViewportTelemetryOverlay(ImDrawList* draw, const ImVec2& origin, const ImVec2& avail) const;
        void DrawGraphMode(float width, float height);
        void DrawDiagnosticsMode(float width, float height);
        void ScheduleGraphCompileIfSemanticChanged();
        void PollGraphCompileResults();
        void RecomputeLocalGraphDiagnostics();
        PerspectiveCamera CreatePreviewCamera(float width, float height) const;
        void FinishEmitterEdit();
        void DrawShurikenInspector(float width, float height);

        // Searchable module inspector
        bool BeginModule(ParticleModule module);
        void EndModule();
        char m_ModuleSearch[128]{};
        bool m_EnabledModulesOnly = false;
        bool m_HasModuleClipboard = false;
        ParticleModule m_CopiedModule = ParticleModule::Main;
        ParticleEmitterConfig m_ModuleClipboard;
        void DrawMainModule();
        void DrawEmissionAndBurstsModule();
        void DrawShapeControls();
        void DrawCurvesControls();
        void DrawTextureFlipbookControls();
        void DrawDynamicsAndForceFields();
        void DrawSubEmittersModule();
        void DrawShadingAndBillboarding();
        void DrawSceneActions();

        void SyncCurrentStackConfig();
        std::string CollectDiagnosticsSummary() const;

    private:
        VFXEditorDocument m_Document;
        ParticleEmitterConfig m_Config;
        std::vector<VFXRuntimeEmitterStack> m_EmitterStacks;
        size_t m_SelectedStackIndex = 0;

        std::unique_ptr<ParticleRenderer> m_ParticleRenderer;
        std::shared_ptr<Scene> m_PreviewScene;
        Entity m_PreviewEntity;
        std::vector<Entity> m_PreviewGrid;
        std::shared_ptr<Framebuffer> m_Framebuffer;
        std::unique_ptr<RHIViewportDescriptor> m_RHIViewport;
        class ImGuiLayer* m_ImGuiLayer = nullptr;
        GuiDeferredReleaser m_DeferredRelease;
        SceneRenderSettings m_SceneRenderSettings;
        bool m_HasSceneRenderSettings = false;

        VFXStudioMode m_StudioMode = VFXStudioMode::Stack;
        bool m_ShowTelemetryOverlay = true;
        bool m_IsOpen = true;
        bool m_IsPlaying = true;
        bool m_IsLooping = true;
        bool m_ShowGroundGrid = true;
        bool m_ShowBounds = false;
        int m_PreviewBurstCount = 1;
        glm::vec4 m_PreviewBackground{0.07f, 0.08f, 0.10f, 1};
        glm::vec3 m_SpawnPosition{0};
        float m_PlaybackScrubberTime = 0.0f;
        VFXPreviewClock m_Clock;
        uint64_t m_BackgroundTickCount = 0;
        std::chrono::steady_clock::time_point m_LastBackgroundTickTime{};
        bool m_HasBackgroundTickTime = false;
        std::vector<VFXDiagnostic> m_Diagnostics;
        NodeCanvasWidget m_GraphCanvas;
        VFXCompileQueue m_CompileQueue;
        VFXGenerationStore m_GenerationStore;
        uint64_t m_CompileSessionID = 0ull;
        uint64_t m_LastCompiledSemanticHash = 0ull;
        std::vector<VFXGraphDiagnostic> m_GraphDiagnostics;
        std::string m_SelectedGraphNodeId;
        bool m_GraphNeedsFrameAll = true;
        char m_NewParamNameBuf[64]{};
        int m_NewParamTypeIndex = 2;
        int m_PendingAction = 0, m_FileAction = 0;
        bool m_RequestFileDialog = false;
        char m_EffectSearch[128]{};
        std::vector<std::filesystem::path> m_EffectFiles;
        bool m_DiscardApproved = false;
        std::string m_PendingPath;
        char m_FilePath[512]{};
        bool m_IsSeeking = false;
        uint64_t m_TargetSeekTick = 0;
        VFXTransportController m_Transport;
        std::function<void(const std::filesystem::path&)> m_OnPublishedCallback;

        VFXTransportHooks MakeTransportHooks();
        void SyncTransportOutputs();
        void StepFixedInternal(float stepTime, bool suppressExternalCallbacks);

        // Viewport resolution & Orbit Camera
        u32 m_ViewportWidth = 640;
        u32 m_ViewportHeight = 480;
        float m_CameraDistance = 5.0f;
        float m_CameraPitch = 20.0f;
        float m_CameraYaw = 45.0f;
        glm::vec3 m_CameraTarget = glm::vec3(0.0f, 1.0f, 0.0f);
        bool m_ViewportHovered = false;
        bool m_ViewportFocused = false;
        int m_PreviewDragButton = -1;

        // Scene linkage
        Scene* m_Scene = nullptr;
        PhysicsScene* m_PhysicsScene = nullptr;
        Entity m_SelectedEntity{};
        bool m_AssetDocumentMode = false;

        // Simple line drawing shader for reference ground grid
        u32 m_GridVAO = 0;
        u32 m_GridVBO = 0;
        std::unique_ptr<class Shader> m_GridShader;
        void InitGridShader();
    };

}
