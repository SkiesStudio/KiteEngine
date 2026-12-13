#pragma once

#include <Kite/AssetPreviewPanel.hpp>
#include <Kite/MaterialPreviewEnvironment.hpp>
#include <Kite/MaterialGraphCompileQueue.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/MaterialInspectorControls.hpp>
#include <Kite/NodeCanvasWidget.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RHIViewportDescriptor.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct MaterialGraphStudioDiagnostic {
        std::string Severity = "Error"; // Error or Warning
        std::string Stage;              // Validation, Lowering, Route, ShaderCompile:*, Resources, Layout, NativePipeline
        uint64_t Revision = 0;          // Studio working revision associated with this diagnostic
        std::string Code;
        std::string Message;
        uint64_t NodeID = 0;
        std::string Field;
    };

    struct MaterialPipelineLayoutStats {
        bool Available = false;
        std::string LayoutLabel;
        uint32_t ReflectedTextures = 0u;
        uint32_t ReflectedSamplers = 0u;
        uint32_t ReflectedConstantBuffers = 0u;
        uint32_t ReflectedStorageResources = 0u;
        uint32_t DescriptorSetCount = 0u;
        uint32_t RootSignatureDwords = 0u;
        uint32_t MaxRootSignatureDwords = 64u;
    };

    struct MaterialGraphShaderStats {
        bool HasCompiledProgram = false;
        std::string TargetFormatLabel = "Unavailable";
        std::string ActiveVariantLabel = "Uncompiled";
        bool BindlessEligible = false;
        std::string BindlessReason;
        bool VisBufferEligible = false;
        std::string VisBufferReason;
        bool HasVisWPO = false;
        bool HasVisCutout = false;
        bool SoloPreviewActive = false;

        uint32_t StaticSwitchCount = 0u;
        uint32_t StaticSwitchPermutations = 1u;

        // Exact compiled bytecode sizes
        size_t VertexBytecodeBytes = 0u;
        size_t FragmentBytecodeBytes = 0u;
        size_t BindlessFragmentBytecodeBytes = 0u;
        size_t VisEvalBytecodeBytes = 0u;

        // Compiler-reflected pipeline layouts & resource counts (no estimates)
        MaterialPipelineLayoutStats ActiveLayout{};
        MaterialPipelineLayoutStats ForwardLayout{};
        MaterialPipelineLayoutStats VisEvalLayout{};
        uint32_t ReflectedTextureCount = 0u;
        uint32_t ReflectedSamplerCount = 0u;
        uint32_t ActiveRootSignatureDwords = 0u;
        uint32_t MaxRootSignatureDwords = 64u;

        // Compiler bytecode inspection counters (marked unavailable if missing)
        RHI::RHIShaderBytecodeStats FragmentStats{};
        RHI::RHIShaderBytecodeStats VisEvalStats{};

        // Runtime measured timings & preview telemetry (no estimates)
        bool MeasuredTimingsAvailable = false;
        double PreviewCpuMs = 0.0;
        bool GpuPassTimingsAvailable = false;
        double PreviewGpuMs = 0.0;
        uint32_t PreviewDrawCallCount = 0u;
    };

    // Standalone Unreal-style Material Graph Studio panel combining Toolbar,
    // Blackboard (Parameters), Node Palette, NodeCanvasWidget, Diagnostics,
    // collapsible floating 3D Preview via RenderService, and Graph Inspector.
    class MaterialGraphStudioPanel {
    public:
        MaterialGraphStudioPanel();
        explicit MaterialGraphStudioPanel(MaterialNodeRegistry registry);
        ~MaterialGraphStudioPanel();

        MaterialGraphStudioPanel(const MaterialGraphStudioPanel&) = delete;
        MaterialGraphStudioPanel& operator=(const MaterialGraphStudioPanel&) = delete;

        void InitRHI(ImGuiLayer* imguiLayer);
        void SetSceneContext(Scene* scene, const SceneSerializerContext* serializerContext = nullptr);
        void SetSceneRenderSettings(const SceneRenderSettings& settings);
        void SetMatchSceneRenderPolicy(bool enabled);
        bool GetMatchSceneRenderPolicy() const noexcept { return m_MatchSceneRenderPolicy; }

        void Shutdown();
        void TickBackground();
        void OnImGuiRender(bool* p_open = nullptr);
        void RenderWorkspaceView(const ImVec2& pos, const ImVec2& size, std::string_view windowID = {});

        void SetOpen(bool open) { m_IsOpen = open; }
        bool IsOpen() const noexcept { return m_IsOpen; }

        void NewDocument(const std::string& name = "NewMaterialGraph");
        bool OpenDocument(const std::filesystem::path& path, std::string* outError = nullptr);
        bool OpenSeededDocument(MaterialGraphDocument document, const std::string& statusMessage = {});
        bool SaveDocument(std::string* outError = nullptr);
        bool SaveDocumentAs(const std::filesystem::path& path, std::string* outError = nullptr);
        bool DiscardChanges(std::string* outError = nullptr);
        void RelocateCleanDocument(const std::filesystem::path& path);

        bool IsDirty() const noexcept { return m_Session.IsDirty(); }
        const std::optional<std::filesystem::path>& GetCurrentPath() const noexcept { return m_Session.FilePath(); }

        // Validates and compiles the working graph synchronously (CPU DXIL target by default)
        // and explicitly publishes validated changes for the bound asset if open.
        bool Apply(RHI::RHIShaderFormat format = RHI::RHIShaderFormat::DXIL);

        // Asynchronous background snapshot compilation controls & telemetry.
        void SetCompileTarget(MaterialGraphTarget target);
        void UseActiveDeviceTarget();
        const MaterialGraphTarget& CompileTarget() const noexcept { return m_Target; }
        void SetCompilerBackend(MaterialGraphCompilerBackend backend);
        MaterialGraphCompilerBackend CompilerBackend() const noexcept { return m_Target.Compiler; }
        void SetAutoCompile(bool enabled) { m_AutoCompile = enabled; }
        bool AutoCompile() const noexcept { return m_AutoCompile; }
        void SetHLSLRegistry(MaterialHLSLRegistry registry);

        uint64_t RequestAsyncCompile(bool force = false);
        bool PollAsyncCompile();
        void FlushAsyncCompile();
        void StampPreviewCompletionToken(RHI::RHICompletionToken token);
        void PruneRetiredGenerations();

        bool IsCompiling() const noexcept { return m_IsCompiling; }
        uint64_t PendingCompileRevision() const noexcept { return m_PendingCompileRevision; }
        uint64_t ActivePreviewRevision() const noexcept { return m_ActivePreviewRevision; }
        std::optional<uint64_t> LastFailedRevision() const noexcept { return m_LastFailedRevision; }
        uint64_t DiscardedStaleCount() const noexcept { return m_DiscardedStaleCount + m_CompileQueue.DiscardedStaleCount(); }
        size_t PendingRetirementCount() const noexcept { return m_DeferredRetirements.size(); }
        const std::shared_ptr<const MaterialGraphReadyGeneration>& ActivePreviewGeneration() const noexcept { return m_ActivePreviewGeneration; }

        // Floating 3D Preview controls & inspection
        void SetPreviewCollapsed(bool collapsed) { m_PreviewCollapsed = collapsed; }
        bool IsPreviewCollapsed() const noexcept { return m_PreviewCollapsed; }
        void SetPreviewMeshType(PreviewMeshType type);
        PreviewMeshType GetPreviewMeshType() const noexcept { return m_PreviewMeshType; }
        bool LoadCustomPreviewMesh(const std::filesystem::path& meshPath);
        const std::filesystem::path& GetCustomPreviewMeshPath() const noexcept { return m_CustomMeshPath; }
        void SetPreviewEnvironmentMode(PreviewEnvironmentMode mode);
        PreviewEnvironmentMode GetPreviewEnvironmentMode() const noexcept { return m_PreviewEnvironmentMode; }
        void SetPreviewUseHDRISkybox(bool enabled);
        bool GetPreviewUseHDRISkybox() const noexcept { return m_PreviewUseHDRISkybox; }
        void SetPreviewHDRIPath(const std::filesystem::path& hdriPath);
        const std::filesystem::path& GetPreviewHDRIPath() const noexcept { return m_PreviewHDRIPath; }
        void SetPreviewSun(float azimuthDeg, float elevationDeg);
        void SetPreviewBackdropOverride(std::optional<bool> forceBackdrop);
        bool IsPreviewBackdropActive() const noexcept;
        void SetPreviewSize(uint32_t width, uint32_t height);
        void SetPreviewTurntable(bool active) { m_PreviewTurntable = active; }
        void SetPreviewObjectAngles(float yawDeg, float pitchDeg);
        void ResetPreviewCamera();

        bool RenderPreviewToTarget();
        PerspectiveCamera BuildPreviewCamera(float aspect) const;
        glm::mat4 GetPreviewObjectTransform() const;
        RHI::RHITexture* GetPreviewColorTexture() const;
        RHIViewportDescriptor* GetPreviewRHIViewport() const noexcept { return m_PreviewRHIViewport.get(); }
        Scene* GetPreviewScene() const noexcept { return m_PreviewScene.get(); }
        const RenderResult& GetLastPreviewRenderResult() const noexcept { return m_LastPreviewResult; }
        const EffectiveRouteReport& GetLastPreviewEffectiveRoute() const noexcept { return m_LastPreviewResult.EffectiveRoute; }
        bool EvaluateCurrentDecalEligibility(struct DecalMaterialEligibility& outEligibility, std::string* outSummary = nullptr) const;
        const SceneRenderSettings& GetEffectivePreviewRenderSettings() const noexcept { return m_LastEffectivePreviewSettings; }
        const std::string& GetPreviewRenderDiagnostic() const noexcept { return m_PreviewDiagnostic; }
        const std::string& GetPreviewEnvironmentFallbackReason() const noexcept { return m_PreviewEnvironmentFallbackReason; }

        MaterialGraphSession& Session() noexcept { return m_Session; }
        const MaterialGraphSession& Session() const noexcept { return m_Session; }
        NodeCanvasWidget& Canvas() noexcept { return m_Canvas; }
        const NodeCanvasWidget& Canvas() const noexcept { return m_Canvas; }
        const std::vector<NodeCanvasCreateEntry>& Catalog() const noexcept { return m_Catalog; }

        std::vector<MaterialGraphInstance>& PreviewInstances() noexcept { return m_PreviewInstances; }
        const std::vector<MaterialGraphInstance>& PreviewInstances() const noexcept { return m_PreviewInstances; }

        bool RenameParameterAtomic(std::string_view oldName, std::string_view newName, std::string* outError = nullptr);
        bool TrySetNodeProperty(uint64_t nodeID, std::string_view propertyName, MaterialNodePropertyValue value);
        void FocusDiagnostic(size_t index);
        uint64_t DropPayloadAtScreenPos(std::string_view payloadType, std::string_view payloadData, ImVec2 screenPos);

        const std::vector<MaterialGraphStudioDiagnostic>& Diagnostics() const noexcept { return m_Diagnostics; }
        const std::optional<CompiledMaterialGraphProgram>& LastCompiledProgram() const noexcept { return m_LastProgram; }
        const std::vector<std::string>& PinnedDependencies() const noexcept { return m_PinnedDependencies; }

        // Solo node output preview & live shader complexity stats
        bool StartPreviewingNode(uint64_t nodeID, std::string pinName = {});
        void StopPreviewingNode();
        std::optional<uint64_t> PreviewingNodeID() const noexcept { return m_PreviewingNodeID; }
        const std::string& PreviewingPinName() const noexcept { return m_PreviewingPinName; }
        static MaterialGraphDocument BuildNodePreviewDocument(const MaterialGraphDocument& source,
                                                              uint64_t nodeID,
                                                              std::string_view pinName = {});
        MaterialGraphShaderStats ComputeCurrentShaderStats() const;

        void SetOnAppliedCallback(std::function<void(const CompiledMaterialGraphProgram&)> cb) { m_OnApplied = std::move(cb); }
        void SetOnPublishedCallback(std::function<void(const std::filesystem::path&)> cb) { m_OnPublished = std::move(cb); }

    private:
        struct DeferredPreviewRetirement {
            RHI::RHICompletionToken Token;
            std::shared_ptr<const MaterialGraphReadyGeneration> Generation;
        };

        void RebuildCatalog();
        std::string EffectiveSemanticFingerprint() const;
        void RefreshValidationIfNeeded();
        MaterialGraphTarget EffectiveTarget() const;
        uint64_t CurrentDeviceEpoch() const;
        bool IsGenerationCompatible(const MaterialGraphReadyGeneration& generation,
                                    const MaterialGraphTarget& target,
                                    uint64_t deviceEpoch) const;
        void RetireActivePreviewGeneration();
        void CancelAsyncAndResetPreview(bool clearDiagnostics = true);
        void RefreshPinnedDependencies();
        void ReleasePinnedDependencies();
        void PopulateWarningsFromCompiled(const CompiledMaterialGraphProgram& program,
                                          const MaterialGraphResourceSet* resources,
                                          uint64_t revision);
        static std::string ClassifyStage(const MaterialGraphDiagnostic& diagnostic);
        NodeCanvasModel BuildCanvasModel() const;
        NodeCanvasCallbacks BuildCanvasCallbacks();

        // 3D Preview scene helpers
        void EnsurePreviewResources(uint32_t width, uint32_t height);
        void ShutdownPreviewScene();
        void RebuildPreviewScene();
        void SyncPreviewMaterialComponent();
        void SyncPreviewEnvironment();
        void ClearMatchedSceneLighting();
        SceneRenderSettings BuildEffectivePreviewSettings(bool wantsSSS) const;
        void RenderFloatingPreviewOverlay(ImVec2 canvasMin, ImVec2 canvasMax);

        void TriggerSaveOrSaveAs();
        void FinalizeDocumentLoad(const std::string& statusBanner);
        void RenderWorkspaceContents();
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
        MaterialHLSLRegistry m_HLSLRegistry = MaterialHLSLRegistry::Builtins();
        NodeCanvasWidget m_Canvas;
        MaterialInspectorControls m_TextureControls;

        bool m_IsOpen = false;
        bool m_HasValidationRun = false;
        uint64_t m_LastValidatedRevision = UINT64_MAX;
        std::optional<uint64_t> m_PinnedDiagnosticRevision;
        std::vector<NodeCanvasCreateEntry> m_Catalog;
        std::vector<MaterialGraphInstance> m_PreviewInstances;
        std::vector<MaterialGraphStudioDiagnostic> m_Diagnostics;
        std::vector<std::string> m_PinnedDependencies;
        std::optional<CompiledMaterialGraphProgram> m_LastProgram;
        std::optional<uint64_t> m_PreviewingNodeID;
        std::string m_PreviewingPinName;
        std::string m_StatusBanner;
        bool m_StatusIsError = false;
        std::string m_FocusedDiagnosticField;

        // Async compile & RHI generation management
        MaterialGraphCompileQueue m_CompileQueue;
        MaterialGraphTarget m_Target{};
        bool m_FollowDeviceTarget = true;
        bool m_AutoCompile = true;
        bool m_IsCompiling = false;
        uint64_t m_PendingJobID = 0;
        uint64_t m_PendingCompileRevision = 0;
        uint64_t m_ActivePreviewRevision = 0;
        std::optional<uint64_t> m_LastFailedRevision;
        uint64_t m_DiscardedStaleCount = 0;
        uint64_t m_LastQueuedDeviceEpoch = 0;
        std::string m_LastQueuedSemanticFingerprint;
        MaterialGraphTarget m_LastQueuedTarget{};
        std::shared_ptr<const MaterialGraphReadyGeneration> m_ActivePreviewGeneration;
        RHI::RHICompletionToken m_LastPreviewToken{};
        std::vector<DeferredPreviewRetirement> m_DeferredRetirements;

        // Private 3D Preview state
        Scene* m_Scene = nullptr;
        const SceneSerializerContext* m_SerializerContext = nullptr;
        ImGuiLayer* m_ImGuiLayer = nullptr;
        GuiDeferredReleaser m_DeferredRelease;
        std::unique_ptr<RHIViewportDescriptor> m_PreviewRHIViewport;
        std::shared_ptr<RHI::RHIViewTargets> m_HeadlessPreviewTargets;
        std::shared_ptr<Scene> m_PreviewScene;
        Entity m_PreviewEntity;
        Entity m_PreviewLight;
        Entity m_PreviewFillLight;
        Entity m_PreviewSky;
        std::vector<Entity> m_MatchedEnvEntities;
        bool m_HasMatchedSceneLights = false;
        bool m_PreviewSceneDirty = true;
        bool m_PreviewCollapsed = false;
        uint32_t m_PreviewWidth = 256;
        uint32_t m_PreviewHeight = 200;
        PreviewMapping m_PreviewMapping;
        PreviewMeshType m_PreviewMeshType = PreviewMeshType::Sphere;
        std::filesystem::path m_CustomMeshPath;
        glm::vec3 m_PreviewCenter{0.0f};
        float m_PreviewMaxDim = 1.0f;
        PreviewEnvironmentMode m_PreviewEnvironmentMode = PreviewEnvironmentMode::Studio;
        bool m_PreviewUseHDRISkybox = false;
        std::filesystem::path m_PreviewHDRIPath;
        bool m_MatchSceneRenderPolicy = false;
        bool m_HasSceneRenderSettings = false;
        SceneRenderSettings m_SceneRenderSettings{};
        SceneRenderSettings m_LastEffectivePreviewSettings{};
        std::optional<bool> m_PreviewBackdropOverride;
        bool m_BuiltPreviewBackdrop = false;
        float m_PreviewPitch = 0.0f;
        float m_PreviewYaw = 0.0f;
        float m_PreviewObjectYaw = 30.0f;
        float m_PreviewObjectPitch = -15.0f;
        float m_PreviewZoom = 1.0f;
        glm::vec3 m_PreviewPanOffset{0.0f};
        float m_PreviewSunAzimuth = 38.0f;
        float m_PreviewSunElevation = 32.0f;
        bool m_PreviewTurntable = false;
        bool m_PreviewEnableTessellation = true;
        bool m_PreviewHistoryReset = true;
        RenderResult m_LastPreviewResult{};
        std::optional<double> m_LastPreviewRenderCpuMs;
        std::string m_PreviewDiagnostic;
        std::string m_PreviewEnvironmentFallbackReason;

        // Blackboard add/rename UI buffers
        char m_NewParamName[128] = "ScalarParam";
        int m_NewParamTypeIdx = 0;
        std::string m_RenamingParam;
        char m_RenameParamBuf[128]{};
        char m_PaletteFilter[128]{};
        char m_SavePathBuf[512]{};
        bool m_OpenSaveAsPopup = false;

        std::function<void(const CompiledMaterialGraphProgram&)> m_OnApplied;
        std::function<void(const std::filesystem::path&)> m_OnPublished;
    };

}
