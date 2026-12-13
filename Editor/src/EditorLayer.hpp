#pragma once
#include "EditorPreferences.hpp"
#include <Kite/Layer.hpp>
#include <Kite/PerspectiveCameraController.hpp>
#include <Kite/Skybox.hpp>
#include <Kite/PerformanceOverlayWidget.hpp>
#include <Kite/ProfilerPanel.hpp>
#include <Kite/NavMeshBakerPanel.hpp>
#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/ConsolePanel.hpp>
#include <Kite/ContentBrowserPanel.hpp>
#include <Kite/AssetPreviewPanel.hpp>
#include <Kite/PrefabStudioPanel.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <Kite/VFXStudioPanel.hpp>
#include <Kite/UIPalettePanel.hpp>
#include <Kite/UICanvasDesignerPanel.hpp>
#include <Kite/HLSLStudioPanel.hpp>
#include <Kite/MaterialGraphStudioPanel.hpp>
#include <Kite/MaterialInstanceEditorPanel.hpp>
#include <Kite/AnimationStudioPanel.hpp>
#include <Kite/SkeletalMeshImporter.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Scene.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorker.hpp>
#include <Kite/ViewportDebugDrawSettings.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/Entity.hpp>
#include <Kite/ScriptCompiler.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/RHIViewportDescriptor.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/SimulationDriver.hpp>
#include <Kite/UI/Canvas2D.hpp>
#include <Kite/SceneUISystem.hpp>
#include <imgui.h>
#include <ImGuizmo.h>
#include <memory>
#include <future>
#include <atomic>
#include <mutex>
#include <optional>
#include <Kite/AssetLinter.hpp>
#include <Kite/AssetImportCommon.hpp>
#include <Kite/ProjectCooker.hpp>
#include "RuntimeBuild.hpp"
#include "PluginsPanel.hpp"
#include "PluginSession.hpp"
#include "PluginRestart.hpp"
#include "Services/PluginPanelHost.hpp"
#include "DocumentGuard.hpp"
#include <unordered_map>
#include <vector>
#include <filesystem>
#include <functional>
#include <optional>

namespace Kite {
    bool InspectEditorAssetDependencies(const std::filesystem::path& path,
                                        AssetDependencyClosure& outClosure,
                                        std::string& outError);
}

class EditorLayer : public Kite::Layer {
public:
    enum class SceneState {
        Edit = 0,
        Play = 1,
        Pause = 2
    };

    explicit EditorLayer(const std::filesystem::path& startupProject = {});
    ~EditorLayer() override = default;

    using StartupProgressCallback = std::function<void(float fraction, std::string_view stage, std::string_view detail)>;
    void SetStartupProgressCallback(StartupProgressCallback callback) { m_StartupProgressCallback = std::move(callback); }

    size_t GetSceneEntityCount() const {
        return m_Scene ? m_Scene->GetRegistry().view<Kite::TagComponent>().size() : 0;
    }
    uint64_t GetSuccessfulViewCount() const { return m_SuccessfulViewCount; }
    uint64_t GetFailedViewCount() const { return m_FailedViewCount; }
    void SyncRenderWorkerCounters();
    void OnAttach() override;
    void OnDetach() override;
    void OnUpdate(Kite::Timestep ts) override;
    void OnImGuiRender() override;
    void OnWindowResize(Kite::u32 width, Kite::u32 height) override;
    void OnFileDrop(const std::vector<std::string>& filepaths) override;

    void OnScenePlay();
    void OnScenePause();
    void OnSceneStop();
    void VerifySimulationContract();
    void VerifyPluginWorkflow();
    Kite::SimulationDriver& GetSimulationDriver() { return m_SimulationDriver; }
    const Kite::SimulationDriver& GetSimulationDriver() const { return m_SimulationDriver; }
    void CompileAndHotReloadAssets(bool forceRebakeAll = false);

    void TriggerScriptCompilationAndReload();
    void OpenInVisualStudio();
    void OpenScriptsDirectory();

    void NewProject();
    void OpenProject(const std::filesystem::path& filepath = {});
    void SaveProject();
    void SaveProjectAs();

    void NewScene();
    void OpenScene(const std::filesystem::path& filepath = {});
    bool SaveScene(const std::filesystem::path& filepath = {});
    bool SaveSceneAs();
    void UpdateWindowTitle();
    const std::filesystem::path& GetCurrentScenePath() const { return m_CurrentScenePath; }
    const std::filesystem::path& GetCurrentProjectPath() const { return m_CurrentProjectPath; }
    Kite::RHIViewportDescriptor* GetRHIViewport() const { return m_RHIViewport.get(); }

    struct RenderFXOverride {
        std::optional<int> QualityPreset;
        std::optional<bool> Shadows, Skybox, SSR, Planar, GTAO, Contact, Bloom, ToneMapping, FXAA, AutoExposure, DDGI, TAA, SSS, AsyncCompute, HDRViewport, PinRenderFXPopup;
        std::optional<int> MSAA, ToneMappingMode, ProbeMaxProbes, ProbeMaxFaces;
        std::optional<int> FogOverride; // -1 = scene default, 0 = off, 1 = on
        std::optional<int> FogQuality;
        std::optional<int> GTAOSliceCount, GTAOStepCount, ContactShadowSteps, SSRMaxSteps;
        std::optional<float> FogTemporalWeight, Exposure, PlanarScale, RenderScale;
        std::optional<int> HiZLevel;
        std::optional<int> NaniteVisualizeMode;
        std::optional<bool> FreezeNaniteLODCut;
        std::optional<int> AtmoDebugView;
        std::optional<bool> EnableWater;
        std::optional<int> WaterQuality, WaterDebugView;
        std::optional<int> TerrainQuality, TerrainDebugView;
        std::optional<bool> RayTracing, RTShadows, RTReflections, RTForceFallback;
        std::optional<int> RTQualityPreset, RTDebugView, RTShadowSamples, SSRBackend;
        std::optional<float> RayTracingMaxDistance;
    };
    void ApplyRenderFXOverride(const RenderFXOverride& state);
    void SetNaniteVisualizeMode(Kite::NaniteVisualizeMode mode) { m_NaniteVisualizeMode = mode; }
    Kite::NaniteVisualizeMode GetNaniteVisualizeMode() const { return m_NaniteVisualizeMode; }
    void SetFreezeNaniteLODCut(bool freeze) { m_FreezeNaniteLODCut = freeze; }
    bool IsFreezeNaniteLODCut() const { return m_FreezeNaniteLODCut; }
    void SetCameraPose(const glm::vec3& position, const glm::vec3& rotationDeg, bool cameraCut = true);
    void SetGameCameraEjected(bool eject);
    bool SelectEntityByName(const std::string& name);
    bool SelectAssetByPath(const std::filesystem::path& path);
    void SetPreviewMesh(Kite::PreviewMeshType type);
    void SetPreviewSun(float azimuthDeg, float elevationDeg);
    bool ApplySunAngles(float azimuthDeg,
                        float elevationDeg,
                        std::optional<float> tempK = std::nullopt,
                        std::optional<float> sourceAngleDeg = std::nullopt,
                        std::optional<float> intensity = std::nullopt);
    bool ApplySkyAtmosphereForCapture(int skyType,
                                      const glm::vec3& mieScatter,
                                      float aerialDistKm,
                                      float aerialStartKm,
                                      float aerialIntensity,
                                      std::optional<float> cloudCoverage = std::nullopt,
                                      bool lowerHemiSolid = false,
                                      const glm::vec3& lowerHemiColor = glm::vec3(0.05f, 0.08f, 0.14f));
    bool ApplyMoonAnglesForCapture(float azimuthDeg,
                                   float elevationDeg,
                                   float intensity,
                                   std::optional<float> sourceAngleDeg = std::nullopt);
    void SetPreviewEnvironmentMode(Kite::PreviewEnvironmentMode mode);
    void SetPreviewMatchScenePolicy(bool enabled);
    void RequestFocusWindow(const std::string& title) { m_PendingFocusWindow = title; }
    void RequestInspectorScroll(float fraction) { m_PendingInspectorScroll = fraction; }
    void SetTelemetryVisible(bool visible) { m_ShowTelemetry = visible; }
    void SetProfilerPanelTab(Kite::ProfilerPanelTab tab) { m_ProfilerPanel.SetActiveTab(tab); }
    void SetViewportDebugDrawSettings(const Kite::ViewportDebugDrawSettings& s) {
        m_ViewportDebugDraw = s;
        m_ShowPhysicsDebug = s.ShowPhysicsDebug;
        m_PhysicsDrawSettings = s.Physics;
    }
    void GetConsoleCounts(size_t& outInfos, size_t& outWarnings, size_t& outErrors) const { m_ConsolePanel.GetMessageCounts(outInfos, outWarnings, outErrors); }

    // Viewport 2D UI Edit Mode & Grid Snapping (Phase 34 Step 7.3)
    void Set2DViewMode(bool enabled);
    bool Is2DViewMode() const;

private:
    void HandleEditorShortcuts(Kite::Timestep ts);
    void TickPlayMode(Kite::Timestep ts);
    void UpdateSceneViewportRender(Kite::Timestep ts);
    void RenderMainMenuBar();
    void RenderSceneViewportWindow();
    void ResetSimulation();
    void RenderToolbar(float yPos);
    void RenderWorkspaceTabBar(float yPos, float height);
    void RenderViewportHeaderBar();
    void RenderFXPopup();
    void RenderRayTracingFXSection(bool& fxChanged, bool& rtPresetSelected, void (*fxTooltip)(const char*));
    void ApplyRayTracingFXOverride(const RenderFXOverride& state);
    void RenderDebugOverlayPopup();
    void RenderNaniteVisualizePopup();
    bool IsViewportFogEnabled() const;
    bool IsViewportDDGIEnabled() const;
    void RenderStatusBar();
    void UnlockCursor();
    void ClearRHIViewport();
    void SyncProjectScriptEnvironment();
    bool IsCursorLocked() const;
    std::shared_ptr<const Kite::CanvasRenderPacket> BuildSceneCanvasPacket(const glm::vec2& targetSize);
    void RenderSceneCanvasUI(const glm::vec2& targetSize, Kite::RHI::RHITexture* rhiTarget);
    void StartPilotingCamera(Kite::Entity entity);
    void StopPilotingCamera();
    bool IsPilotingCamera() const;
    bool IsPilotingEntity(Kite::Entity entity) const;
    void SyncPilotedCameraFromController();
    void AppendCameraAndRigGizmos(std::vector<Kite::RenderDebugLine>& outLines, float viewportAspect) const;
    void AppendDirectionalLightGizmos(std::vector<Kite::RenderDebugLine>& outLines) const;
    void AppendDecalGizmos(std::vector<Kite::RenderDebugLine>& outLines) const;
    void RenderSelectedCameraPiP(const Kite::SceneRenderSettings& baseSettings,
                                 const Kite::RenderVolumetricFog* authoredFog,
                                 const Kite::RenderDDGIProbeGrid* authoredDDGI,
                                 float deltaTime);
    std::optional<Kite::RenderWorkerAuxView> BuildSelectedCameraPiPAuxView(
        const Kite::SceneRenderSettings& baseSettings,
        const Kite::RenderVolumetricFog* authoredFog,
        const Kite::RenderDDGIProbeGrid* authoredDDGI,
        float deltaTime);
    void PollAsyncViewportPick();
    void RenderCameraPiPOverlay(const ImVec2& viewportMin, const ImVec2& viewportMax);
    void HandleViewportSunOrbit(const ImVec2& viewportMin, const ImVec2& viewportMax);
    bool ComputeEntitySelectionBounds(Kite::Entity entity, glm::vec3& outCenter, float& outRadius) const;

private:
    std::unique_ptr<Kite::PerspectiveCameraController> m_CameraController;
    std::unique_ptr<Kite::PhysicsScene> m_PhysicsScene;
    std::unique_ptr<Kite::PhysicsScene> m_EditorPhysicsScene;
    Kite::PhysicsDrawSettings m_PhysicsDrawSettings;
    bool m_ShowPhysicsDebug = false;
    ImVec4 m_ViewportHudLeftRect = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    ImVec4 m_ViewportHudRightRect = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    ImVec4 m_ViewportHudPilotRect = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    ImVec4 m_ViewportHudPerfRect = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    ImVec2 m_StatusBarFpsAnchor = ImVec2(0.0f, 0.0f);
    bool m_HasStatusBarFpsAnchor = false;
    float m_ViewportHudRightWidth = 270.0f;
    // Advanced Post-Processing & Lighting Features (Group 1 - M30 Tier-A High Defaults)
    bool m_EnableShadows = true;
    bool m_EnableVirtualShadowMaps = true;
    int m_VSMFilterMode = static_cast<int>(Kite::VSMFilterMode::SoftPCF);
    int m_VSMDirectionalClipmapCount = 4;
    int m_VSMPhysicalPoolBudgetMB = 64;
    int m_VSMLocalLightMaxResolution = static_cast<int>(Kite::kVSMLocalMaxVirtualDim);
    bool m_EnableClusteredLighting = true;
    bool m_EnableBindlessMaterials = true;
    bool m_EnableDecals = true;
    bool m_EnableSkybox = true;
    bool m_EnableSSR = true;
    bool m_EnablePlanarReflections = true;
    float m_PlanarReflectionResolutionScale = 0.5f;
    float m_PlanarReflectionStrength = 1.0f;
    float m_PlanarReflectionMaxRoughness = 0.45f;
    int m_ReflectionCaptureMaxProbesPerFrame = 2;
    int m_ReflectionCaptureMaxFacesPerFrame = 12;
    int m_ReflectionCaptureCacheBudgetMB = 64;
    bool m_EnableGTAO = true;
    bool m_EnableBloom = true;
    bool m_EnableContactShadows = true;
    std::optional<bool> m_ViewportFogOverride;
    bool m_EnableSceneFog = true;
    int m_QualityPreset = static_cast<int>(Kite::RenderQualityPreset::High);
    int m_GTAOSliceCount = 8;
    int m_GTAOStepCount = 7;
    int m_ContactShadowSteps = 16;
    int m_SSRMaxSteps = 64;
    float m_RenderScale = 1.0f;
    bool m_EnableAsyncCompute = true;
    int m_FogQuality = static_cast<int>(Kite::FroxelFogQuality::High);
    float m_FogTemporalWeight = 0.8f;
    bool m_EnableToneMapping = true;
    int m_ToneMappingMode = 0;
    float m_Exposure = 1.0f;
    float m_Gamma = 2.2f;
    float m_WhitePoint = 4.0f;
    bool m_AgXPunchy = false;
    bool m_UseExactSRGBOETF = true;
    float m_ColorContrast = 1.0f;
    float m_ColorSaturation = 1.0f;
    float m_VignetteIntensity = 0.0f;
    float m_WhiteBalanceTemperature = 6500.0f;
    float m_WhiteBalanceTint = 0.0f;
    glm::vec3 m_ColorLift{ 0.0f, 0.0f, 0.0f };
    glm::vec3 m_ColorGamma{ 1.0f, 1.0f, 1.0f };
    glm::vec3 m_ColorGain{ 1.0f, 1.0f, 1.0f };
    float m_ColorLUTIntensity = 0.0f;
    std::string m_ColorLUTPath;
    bool m_UsePhysicalCameraExposure = false;
    float m_CameraAperture = 4.0f;
    float m_CameraShutterSpeed = 1.0f / 125.0f;
    float m_CameraISO = 100.0f;
    float m_ExposureCompensationEV = 0.0f;
    float m_AutoExposureMinEV100 = -4.0f;
    float m_AutoExposureMaxEV100 = 16.0f;
    bool m_EnableDepthOfField = false;
    float m_DOFFocusDistance = 10.0f;
    float m_DOFFocalLengthMm = 50.0f;
    float m_DOFAperture = 2.8f;
    float m_DOFSensorHeightMm = 24.0f;
    float m_DOFMaxBlurRadiusPx = 12.0f;
    int m_DOFSampleCount = 24;
    bool m_EnableMotionBlur = false;
    float m_MotionBlurIntensity = 0.5f;
    float m_MotionBlurMaxVelocityPx = 32.0f;
    int m_MotionBlurSampleCount = 12;
    bool m_EnableAutoExposure = true;
    float m_AutoExposureMin = 0.1f;
    float m_AutoExposureMax = 10.0f;
    float m_AutoExposureSpeed = 3.0f;
    float m_AutoExposureKeyValue = 0.18f;
    bool m_EnableFXAA = false;
    std::optional<bool> m_ViewportDDGIOverride;
    bool m_EnableSceneDDGI = false;
    bool m_EnableTAA = true;
    bool m_EnableSubsurfaceScattering = true;
    int m_MSAASamples = 1;
    int m_HiZVisualizationLevel = -1;
    Kite::NaniteVisualizeMode m_NaniteVisualizeMode = Kite::NaniteVisualizeMode::None;
    bool m_FreezeNaniteLODCut = false;
    Kite::AtmoDebugViewMode m_AtmoDebugView = Kite::AtmoDebugViewMode::None;
    bool m_EnableWater = true;
    int m_WaterQuality = static_cast<int>(Kite::WaterQualityTier::High);
    Kite::WaterDebugViewMode m_WaterDebugView = Kite::WaterDebugViewMode::None;
    int m_TerrainQuality = static_cast<int>(Kite::TerrainQualityTier::High);
    Kite::TerrainDebugViewMode m_TerrainDebugView = Kite::TerrainDebugViewMode::None;
    Kite::RTDebugViewMode m_RTDebugView = Kite::RTDebugViewMode::None;
    int m_RTQualityPreset = 0;
    bool m_EnableRayTracing = false;
    bool m_EnableRTShadows = true;
    bool m_EnableRTReflections = true;
    int m_SSRBackend = 0;
    int m_RTShadowSamples = 1;
    float m_RayTracingMaxDistance = 250.0f;
    bool m_ForceRayTracingRasterFallback = false;
    bool m_PinRenderFXPopup = false;
    Kite::SceneRenderSettings m_LastRenderSettings;
    std::vector<std::string> m_LastMainViewFallbacks;
    std::string m_PendingFocusWindow;
    std::optional<float> m_PendingInspectorScroll;
    bool m_F1KeyWasPressed = false;
    bool m_F9KeyWasPressed = false;
    bool m_F11KeyWasPressed = false;
    bool m_BKeyWasPressed = false;
    float m_CompileNotificationTimer = 0.0f;
    std::string m_CompileNotificationMessage;
    float m_ScriptCompileStatusTimer = 0.0f;
    std::string m_ScriptCompileStatusText;
    ImVec4 m_ScriptCompileStatusColor = ImVec4(0.35f, 0.95f, 0.55f, 1.0f);
    Kite::OperationOwner m_CompileOwner;
    std::filesystem::path m_CurrentScenePath;
    std::filesystem::path m_CurrentProjectPath;

    // RHI Viewport Descriptor (Direct3D 12 / Vulkan)
    std::unique_ptr<Kite::RHIViewportDescriptor> m_RHIViewport;
    Kite::u32 m_ViewportWidth = 1280;
    Kite::u32 m_ViewportHeight = 720;
    Kite::u32 m_PendingViewportWidth = 0;
    Kite::u32 m_PendingViewportHeight = 0;
    bool m_ViewportFocused = false;
    bool m_ViewportHovered = false;
    uint64_t m_SuccessfulViewCount = 0;
    uint64_t m_FailedViewCount = 0;
    uint64_t m_LastSyncedWorkerSuccessViews = 0;
    uint64_t m_LastSyncedWorkerFailedViews = 0;
    bool m_CursorCaptured = false;
    glm::vec2 m_PreCaptureMousePos{ 0.0f, 0.0f };

    // Simulation Execution Control
    SceneState m_SceneState = SceneState::Edit;
    bool m_StepSingleFrame = false;
    Kite::f32 m_SimulationSpeed = 1.0f;
    Kite::SimulationDriver m_SimulationDriver;
    bool m_F5KeyWasPressed = false;
    bool m_F6KeyWasPressed = false;
    bool m_F7KeyWasPressed = false;
    bool m_OKeyWasPressed = false;
    bool m_CtrlOKeyWasPressed = false;
    bool m_EscKeyWasPressed = false;
    bool m_RKeyWasPressed = false;
    bool m_SKeyWasPressed = false;
    bool m_NKeyWasPressed = false;

    // 3D Transform Gizmo & Viewport Interaction (Phase 6)
    int m_GizmoType = ImGuizmo::OPERATION::TRANSLATE;
    bool m_GizmoModeLocal = false;
    bool m_SnapEnabled = false;
    float m_SnapTranslation = 0.5f;
    float m_SnapRotation = 45.0f;
    float m_SnapScale = 0.5f;

    // Camera Viewport Mode (Phase 20.4: Game View vs Eject Free-Fly)
    void SnapEditorCameraToGameplayView();
    bool m_UseEditorCameraInPlay = false;
    bool m_ActiveCameraIsSceneCamera = false;
    bool m_LastViewUsedOverride = true;
    bool m_PendingViewCameraCut = false;
    bool m_F2KeyWasPressed = false;
    bool m_FKeyWasPressed = false;
    entt::entity m_PilotedCameraEntity = entt::null;
    bool m_CameraPiPCollapsed = false;
    bool m_CameraPiPRenderedThisFrame = false;
    Kite::Entity m_CameraPiPEntity{};
    std::string m_CameraPiPLabel;
    float m_CameraPiPAspect = 16.0f / 9.0f;
    ImVec4 m_CameraPiPRect = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    std::unique_ptr<Kite::RHIViewportDescriptor> m_CameraPiPRHIViewport;

    // Viewport 2D UI Edit Mode & Grid Snapping (Phase 34 Step 7.3)
    bool m_UI2DSnapEnabled = false;
    bool m_UI2DSnapIsPercentage = false;
    float m_UI2DSnapPixel = 10.0f;
    float m_UI2DSnapPercent = 5.0f;
    bool m_ShowUIOverlay = true; // Live Canvas UI overlay preview in Viewport (Edit & Play modes)
    Kite::Canvas2D m_EditorCanvas;
    std::vector<Kite::PendingSceneUIAction> m_PendingPlayUIActions;
    bool m_PrevPlayMouseDown = false;
    bool m_PlayUIConsumedMouse = false;
    bool m_PendingStopFromScript = false;
    float m_ShaderHotReloadAccumSeconds = 0.0f;

    // Scene & Entities (Phase 18.2: Safe Scene State Simulation)
    std::shared_ptr<Kite::Scene> m_Scene;        // Active Scene pointer
    std::shared_ptr<Kite::Scene> m_EditorScene;  // Pristine Edit Mode Scene
    std::shared_ptr<Kite::Scene> m_RuntimeScene; // Ephemeral Simulation Scene

    // Serializer Context
    Kite::SceneSerializerContext m_SerializerContext;

    // Editor Panels
    Kite::SceneHierarchyPanel m_SceneHierarchyPanel;
    Kite::ConsolePanel m_ConsolePanel;
    Kite::ContentBrowserPanel m_ContentBrowserPanel;
    Kite::AssetPreviewPanel m_AssetPreviewPanel;
    Kite::PrefabStudioPanel m_PrefabStudioPanel;
    Kite::ProfilerPanel m_ProfilerPanel;
    Kite::NavMeshBakerPanel m_NavMeshBakerPanel;
    Kite::UIPalettePanel m_UIPalettePanel;
    Kite::RectTransformGizmo m_Viewport2DGizmo;
    Kite::HLSLStudioPanel m_HLSLStudioPanel;
    Kite::MaterialInstanceEditorPanel m_MaterialInstancePanel;

    void SyncSavedCanvasToEditorScene(const std::filesystem::path& savedPath, const std::shared_ptr<const Kite::UIDocumentDef>& def);
public:
    enum class WorkspaceTabKind : uint8_t {
        Scene = 0,
        MaterialGraph,
        CanvasStudio,
        VFX,
        Animation
    };
private:
    struct WorkspaceTab {
        uint64_t TabID = 0;
        WorkspaceTabKind Kind = WorkspaceTabKind::MaterialGraph;
        std::unique_ptr<Kite::MaterialGraphStudioPanel> MaterialPanel;
        std::unique_ptr<Kite::UICanvasDesignerPanel> CanvasPanel;
        std::unique_ptr<Kite::AnimationStudioPanel> AnimationPanel;
        std::unique_ptr<Kite::VFXStudioPanel> VFXPanel;
    };
    std::vector<WorkspaceTab> m_WorkspaceTabs;
    uint64_t m_NextWorkspaceTabID = 1;
    uint64_t m_ActiveWorkspaceTabID = 0; // 0 = Scene Level Workspace
    uint64_t m_LastActiveStudioTabID = 0;
    Kite::ImGuiLayer* m_ImGuiLayer = nullptr;
    Kite::PluginsPanel m_PluginsPanel;
    Kite::PluginPanelHost m_PluginPanelHost;
    ImGuiID m_DockRightId = 0;
    ImGuiID m_DockBottomId = 0;

    // Panel Visibility Flags
    bool m_ShowSceneHierarchy = true;
    bool m_ShowProperties = true;
    bool m_ShowConsole = true;
    bool m_ShowContentBrowser = true;
    bool m_ShowPrefabStudio = false;
    bool m_ShowHLSLStudio = false;
    bool m_ShowMaterialInstanceEditor = false;
    bool m_ShowUIPalette = true;
    bool m_ShowPluginsPanel = false;
    struct PartitionPanel;
    std::shared_ptr<PartitionPanel> m_PartitionPanel;
    bool m_ShowWorldPartition = false;
    void DrawWorldPartition();
    void ProfileWorldPartition(Kite::ProfilerTelemetryData& telemetry);

    bool m_ShowTelemetry = false;
    bool m_ShowFpsOverlay = true;
    bool m_ShowNavMeshBaker = false;
    Kite::PerformanceOverlayWidget m_FpsOverlay;
    bool m_ResetLayout = true;
    Kite::ViewportDebugDrawSettings m_ViewportDebugDraw;
    bool m_PinDebugOverlayPopup = false;

public:
    void OpenUICanvasDesigner(const std::filesystem::path& path);
    Kite::UICanvasDesignerPanel& GetCanvasDesignerPanel();
    const std::shared_ptr<Kite::Scene>& GetActiveScene() const { return m_Scene; }
    bool UndoSceneEdit();
    bool RedoSceneEdit();
    Kite::SceneTransactionHistory& GetSceneTransactionHistory() { return m_SceneHistory; }
    void OpenPluginsPanel() { m_ShowPluginsPanel = true; }
    Kite::PluginsPanel& GetPluginsPanel() { return m_PluginsPanel; }
    const Kite::PluginProjectSession* GetPluginSession() const { return m_PluginSession.get(); }
    void SetExpectedPluginSnapshot(Kite::PluginRestartSnapshot snapshot) { m_ExpectedPluginSnapshot = std::move(snapshot); }
    SceneState SceneStateForCapture() const { return m_SceneState; }
    Kite::AssetPreviewPanel& AssetPanelForCapture() { return m_AssetPreviewPanel; }
    Kite::MaterialInstanceEditorPanel& InstancePanelForCapture() { return m_MaterialInstancePanel; }
    void OpenFlatForCapture(const std::filesystem::path& path, bool instance) {
        if (instance) ConvertFlatMaterialToStandardInstance(path);
        else OpenFlatMaterialInStudioTab(path);
    }
    bool OpenMaterialGraphAssetForCapture(const std::filesystem::path& path);
    bool OpenAnimationAssetForCapture(const std::filesystem::path& path);
    bool OpenVFXAssetForCapture(const std::filesystem::path& path);
    void SetSceneWorkspaceActiveForCapture() { m_ActiveWorkspaceTabID = 0; }
    Kite::MaterialGraphStudioPanel& GetMaterialGraphStudioPanel();
    Kite::AnimationStudioPanel& GetAnimationStudioPanel();
    Kite::VFXStudioPanel& GetVFXStudioPanel();
    Kite::FramePerformanceStats GetPerfOverlayStatsForTest() const { return m_FpsOverlay.GetStatsSnapshot(); }
    void SetPerfThreadsExpandedForTest(bool expanded) { m_FpsOverlay.SetThreadsExpanded(expanded); }
    void SetFpsOverlayVisibleForTest(bool visible) { m_ShowFpsOverlay = visible; }
private:
    bool CheckDocuments(std::string action, std::string title, std::function<void()> continuation, std::string document = {});
    std::vector<Kite::GuardedDocument> CollectDocuments();
    std::string SerializeEditorScene() const;
    void RenderDocumentDecision();
    void RefreshPluginPanel(bool preserveDraft = true);
    void BuildSelectedPlugins();
    void StartExportGame();
    void LaunchProjectRestart(const std::filesystem::path& project, const std::string& backend);
    void RequestClose();
    void RelocateCleanDocuments(const std::filesystem::path& oldAssets, const std::filesystem::path& newAssets);
    void OpenPrefabDocument(const std::filesystem::path& path);
    void OpenShaderDocument(const std::filesystem::path& path);
    void OpenMaterialInstanceDocument(const std::filesystem::path& path);
    void OpenVFXDocument(const std::filesystem::path& path);
    void OpenMaterialGraphDocument(const std::filesystem::path& path);
    bool OpenMaterialGraphResolved(const std::filesystem::path& resolvedPath);
    void OpenFlatMaterialInStudioTab(const std::filesystem::path& path, const Kite::MaterialComponent* component = nullptr);
    void ConvertFlatMaterialToStandardInstance(const std::filesystem::path& path, const Kite::MaterialComponent* component = nullptr);
    void OpenAnimationDocument(const std::filesystem::path& path);

    WorkspaceTab* FindWorkspaceTab(uint64_t tabID);
    const WorkspaceTab* FindWorkspaceTab(uint64_t tabID) const;
    WorkspaceTab* FindWorkspaceTabByPath(WorkspaceTabKind kind, const std::filesystem::path& path);
    WorkspaceTab* FindCompatibleAnimationTab(const std::filesystem::path& path);
    bool IsStudioWorkspaceActive() const { return FindWorkspaceTab(m_ActiveWorkspaceTabID) != nullptr; }

    WorkspaceTab& CreateMaterialGraphTab(bool activate = true);
    WorkspaceTab& AcquireTargetMaterialGraphTab();
    WorkspaceTab& CreateCanvasStudioTab(bool activate = true);
    WorkspaceTab& AcquireTargetCanvasStudioTab();
    WorkspaceTab& CreateAnimationStudioTab(bool activate = true);
    WorkspaceTab& AcquireTargetAnimationStudioTab();
    WorkspaceTab& CreateVFXStudioTab(bool activate = true);
    WorkspaceTab& AcquireTargetVFXStudioTab();
    void OpenVFXEntity(Kite::Entity entity);
    void ActivateOrCreateWorkspaceTab(WorkspaceTabKind kind);
    void CloseWorkspaceTab(uint64_t tabID);
    void RequestCloseWorkspaceTab(uint64_t tabID);

    std::optional<std::filesystem::path> GetWorkspaceTabPath(const WorkspaceTab& tab) const;
    std::string GetWorkspaceTabTitle(const WorkspaceTab& tab) const;
    bool IsWorkspaceTabDirty(const WorkspaceTab& tab) const;
    bool SaveWorkspaceTab(WorkspaceTab& tab, std::string& err);
    bool DiscardWorkspaceTab(WorkspaceTab& tab, std::string& err);
    void RelocateCleanWorkspaceTab(WorkspaceTab& tab, const std::filesystem::path& newPath);
    void RenderActiveWorkspaceTab(WorkspaceTab& tab, const ImVec2& pos, const ImVec2& size);
    void TickBackgroundWorkspaceTab(WorkspaceTab& tab);
    void PropagateSceneContextToWorkspaceTabs();
    void PropagateRenderSettingsToWorkspaceTabs(const Kite::SceneRenderSettings& settings);
    void ShutdownWorkspaceTabs();
    bool WorkFrozen() const;
    Kite::PhysicsScene* EditorPhysics() const { return m_SceneState == SceneState::Edit ? m_PhysicsScene.get() : m_EditorPhysicsScene.get(); }
    std::unique_ptr<Kite::PluginProjectSession> m_PluginSession;
    std::optional<Kite::PluginRestartSnapshot> m_ExpectedPluginSnapshot;
    Kite::PluginRestart m_PluginRestart;
    Kite::DocumentGuard m_DocumentGuard;
    Kite::SceneTransactionHistory m_SceneHistory;
    bool m_GizmoTransactionActive = false;
    bool m_SunOrbitActive = false;
    bool m_SunOrbitTransactionActive = false;
    std::uint64_t m_SunOrbitEntityUUID = 0ull;
    glm::vec2 m_SunOrbitLastMouse{ 0.0f, 0.0f };
    bool m_ActivePluginToolCapturedViewport = false;
    std::uint64_t m_LastContextualSelectionUUID = 0ull;
    std::uint64_t m_SuppressedContextualModeEntityUUID = 0ull;
    void DrawPluginCreateEntityMenuItems();
    void SpawnPluginEntityTemplate(const Kite::RegisteredEntityTemplateInfo& tmpl);
    void SyncContextualViewportMode();
    bool m_PilotTransactionActive = false;
    bool m_ZKeyWasPressed = false;
    bool m_YKeyWasPressed = false;
    std::string m_SceneSavedData;
    bool m_Attaching = true, m_Closing = false;
    bool m_CloseAfterWork = false;

    Kite::f32 m_LastDeltaTime = 0.0f;

    // Dynamic Simulation State Cache
    struct InitialBodyState {
        glm::vec3 Position{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
    };
    std::unordered_map<Kite::u32, InitialBodyState> m_InitialDynamicStates;

    // Unified Asset Ingestion & Conversion Modal
    struct ModelImportModalData {
        std::filesystem::path SourcePath;
        std::filesystem::path TargetFolder;
        char OutputFileName[256] = "";
        bool SplitSubmeshes = true;
        int PatternMode = 1;
        float TileScale = 8.0f;
        glm::vec4 ColorPrimary{ 0.85f, 0.88f, 0.92f, 1.0f };
        glm::vec4 ColorSecondary{ 0.65f, 0.70f, 0.76f, 1.0f };
        int ImportKind = 0; // 0 = Static 3D Mesh, 1 = Skinned Character, 2 = Meshless Motion, 3 = PBR Material
        Kite::SkeletalSourceProbe Probe{};
        bool ImportClips = true;
        bool CreateStarterController = true;
        bool AttachToExistingSkeleton = false;
        std::filesystem::path TargetSkeletonPath;
        std::vector<std::filesystem::path> AvailableSkeletons;
        bool OpenInAnimationStudio = true;
        bool MaterialDownscale2K = true;
        glm::vec2 MaterialUVTiling{ 1.0f, 1.0f };
        int MaterialSurfaceIndex = 0; // 0 = Opaque, 1 = Cutout, 2 = Transparent
        std::string MaterialPreviewMode;
        std::vector<Kite::ImportedTextureSlot> MaterialPreviewSlots;
        std::string ErrorMessage;
    };

    struct PendingImportEntry {
        std::filesystem::path Path;
        int PreferredKind = -1; // -1 = Auto, 0 = Mesh, 1 = Animation/Character, 3 = Material Pack
    };

    bool m_ShowImportModal = false;
    bool m_OpenImportModalPopup = false;
    ModelImportModalData m_ImportModalData;
    std::vector<PendingImportEntry> m_PendingImportQueue;

    void QueueAssetImport(const std::filesystem::path& path, int preferredKind = -1);
    void ImportMediaAssetViaImporter(const std::filesystem::path& path, const std::filesystem::path& destFolder = {});
    void RefreshMaterialImportPreview();
    void SetupNextImportModal();
    void RenderImportModal();

    // Standalone Game Packaging & Exporting (Phase 23)
    bool m_ShowExportGameModal = false;
    char m_ExportDirectoryBuffer[260] = "Export";
    bool m_ExportBakeMeshes = true;
    bool m_ExportIncludeShaders = true;
    bool m_ExportCopyExecutables = true;
    int m_ExportProfileIndex = 0; // 0 = Development, 1 = Shipping
    std::string m_ExportStatusMessage;
    bool m_ExportStatusSuccess = false;
    std::string m_ExportLastOutputDir;
    Kite::AssetLintReport m_LastExportLintReport;

    struct ExportProgressState {
        std::mutex Mutex;
        float Progress = 0.0f;
        std::string Stage;
    };

    bool IsExportActive() const { return m_RuntimeBuildFuture.valid() || m_ExportCookFuture.valid(); }
    void RenderExportGameModal();
    void FinishExportGame(const Kite::CookSettings& settings);
    void PollExportWorkers();
    void ApplyExportCookResult(const Kite::CookResult& res);
    std::future<Kite::RuntimeBuildResult> m_RuntimeBuildFuture;
    std::shared_ptr<std::atomic_bool> m_RuntimeBuildCancel;
    std::future<Kite::CookResult> m_ExportCookFuture;
    std::shared_ptr<std::atomic_bool> m_ExportCookCancel;
    std::shared_ptr<ExportProgressState> m_ExportProgress;
    Kite::CookSettings m_PendingExportSettings;

    Kite::EditorPreferences m_EditorPreferences;

    // Project Settings & Graphics RHI Switching (Phase 33 Step 6)
    bool m_ShowProjectSettingsModal = false;
    int m_SelectedRHIBackendIndex = 0; // 0 = Direct3D 12, 1 = Vulkan 1.3
    bool m_RHIRequiresRestart = false;

    void RenderProjectSettingsModal();
    void RenderProjectPhysicsSettingsUI();
    void ResetPhysicsDefaults();
    void AppendPhysicsColliderGizmos(std::vector<Kite::RenderDebugLine>& outLines) const;
    void RestartEditorWithBackend(const std::string& backendArg);
    Kite::ProjectRenderSettings BuildEditorProjectRenderSettings() const;
    void ApplyProjectRenderSettingsToEditor();
    void SyncEditorRenderSettingsToProject();
    void ResetRenderFXDefaults();
    Kite::PhysicsSettings BuildProjectPhysicsSettings() const;
    void ApplyProjectPhysicsSettingsToEditor();

    StartupProgressCallback m_StartupProgressCallback;
};
