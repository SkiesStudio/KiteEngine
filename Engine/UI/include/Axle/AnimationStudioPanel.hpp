#pragma once

#include <Axle/AnimationClip.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/AnimationEditorDocument.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationRetargeter.hpp>
#include <Axle/Animator.hpp>
#include <Axle/AnimatorEditorDocument.hpp>
#include <Axle/CompiledControllerProgram.hpp>
#include <Axle/CurveEditorWidget.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Framebuffer.hpp>
#include <Axle/GuiTextureLease.hpp>
#include <Axle/NodeCanvasWidget.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/RHIViewportDescriptor.hpp>
#include <Axle/RenderService.hpp>
#include <Axle/RetargetEditorDocument.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneRenderSettings.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/Skeleton.hpp>
#include <imgui.h>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Axle {

    enum class AnimationStudioMode : uint8_t {
        Rig = 0,
        Clip = 1,
        Controller = 2,
        Retarget = 3
    };

    enum class ClipTrackKind : uint8_t {
        Position = 0,
        Rotation = 1,
        Scale = 2,
        FloatCurve = 3,
        Event = 4,
        SyncMarker = 5
    };

    enum class ClipEditorSubView : uint8_t {
        Split = 0,
        DopeSheet = 1,
        FloatCurves = 2
    };

    struct ClipKeyRef {
        ClipTrackKind TrackKind = ClipTrackKind::Position;
        std::string TrackName;
        size_t KeyIndex = 0;

        bool operator==(const ClipKeyRef& other) const = default;
    };

    struct ClipKeyClipboard {
        ClipTrackKind Kind = ClipTrackKind::Position;
        float AnchorTime = 0.0f;
        std::vector<Keyframe<glm::vec3>> Vec3Keys;
        std::vector<Keyframe<glm::quat>> QuatKeys;
        std::vector<Keyframe<float>> FloatKeys;
        std::vector<AnimationEventDefinition> Events;
        std::vector<SyncMarkerDefinition> SyncMarkers;

        bool HasData() const noexcept {
            return !Vec3Keys.empty() || !QuatKeys.empty() || !FloatKeys.empty() || !Events.empty() || !SyncMarkers.empty();
        }
    };

    struct BonePickResult {
        bool Hit = false;
        int BoneIndex = -1;
        std::string BoneName;
        float ScreenDistancePx = 0.0f;
    };

    class AnimationStudioPanel {
    public:
        AnimationStudioPanel();
        ~AnimationStudioPanel();

        AnimationStudioPanel(const AnimationStudioPanel&) = delete;
        AnimationStudioPanel& operator=(const AnimationStudioPanel&) = delete;

        void InitRHI(ImGuiLayer* imguiLayer);
        void SetSceneContext(Scene* scene, const SceneSerializerContext* serializerContext = nullptr);
        void SetSceneRenderSettings(const SceneRenderSettings& settings);
        void SetMatchSceneRenderPolicy(bool enabled) { m_MatchSceneRenderPolicy = enabled; }
        bool GetMatchSceneRenderPolicy() const noexcept { return m_MatchSceneRenderPolicy; }

        void Shutdown();
        void TickBackground();
        void OnImGuiRender(bool* p_open = nullptr);
        void RenderWorkspaceView(const ImVec2& pos, const ImVec2& size, std::string_view windowID = {});

        void SetOpen(bool open) { m_IsOpen = open; }
        bool IsOpen() const noexcept { return m_IsOpen; }

        // Mode & Shared Rig Context
        AnimationStudioMode GetMode() const noexcept { return m_Mode; }
        void SetMode(AnimationStudioMode mode);
        static const char* ModeLabel(AnimationStudioMode mode) noexcept;

        void NewClipDocument(const std::string& name = "NewClip");
        void NewControllerDocument(const std::string& name = "NewController");
        void NewRetargetDocument(const std::string& name = "NewRetargetProfile");
        bool OpenAsset(const std::filesystem::path& path, std::string* outError = nullptr);
        void ResetToUntitled();

        bool MatchesRigContext(const std::filesystem::path& skeletonPath, const std::string& rigSignature) const;
        bool HasOpenAssetPath(const std::filesystem::path& path) const;
        static std::optional<AnimationStudioMode> ModeForAssetKind(AssetKind kind) noexcept;

        const std::filesystem::path& GetSkeletonPath() const noexcept { return m_SkeletonPath; }
        const std::string& GetRigSignature() const noexcept { return m_RigSignature; }
        const std::shared_ptr<const Skeleton>& GetSkeleton() const noexcept { return m_Skeleton; }
        const SkeletonDefinition& GetSkeletonDefinition() const noexcept { return m_SkeletonDef; }
        const SkeletalMeshDefinition& GetPreviewMeshDefinition() const noexcept { return m_PreviewMeshDef; }
        const std::filesystem::path& GetPreviewMeshPath() const noexcept { return m_PreviewMeshPath; }
        void SetPreviewMeshPath(const std::filesystem::path& meshPath);
        std::string GetWorkspaceTitle() const;
        std::optional<std::filesystem::path> GetActiveDocumentPath() const;

        // Multi-document management for EditorLayer::m_DocumentGuard
        AnimationEditorDocument& ClipDocument() noexcept { return m_ClipDoc; }
        const AnimationEditorDocument& ClipDocument() const noexcept { return m_ClipDoc; }
        AnimatorEditorDocument& ControllerDocument() noexcept { return m_ControllerDoc; }
        const AnimatorEditorDocument& ControllerDocument() const noexcept { return m_ControllerDoc; }
        RetargetEditorDocument& RetargetDocument() noexcept { return m_RetargetDoc; }
        const RetargetEditorDocument& RetargetDocument() const noexcept { return m_RetargetDoc; }

        bool IsClipDirty() const noexcept { return m_ClipDoc.IsDirty(); }
        bool IsControllerDirty() const noexcept { return m_ControllerDoc.IsDirty(); }
        bool IsRetargetDirty() const noexcept { return m_RetargetDoc.IsDirty(); }
        bool IsDirty() const noexcept { return IsClipDirty() || IsControllerDirty() || IsRetargetDirty(); }

        bool SaveActiveDocument(std::string* outError = nullptr);
        bool SaveAllDocuments(std::string* outError = nullptr);
        bool SaveClipDocument(std::string* outError = nullptr);
        bool SaveClipDocumentAs(const std::filesystem::path& path, std::string* outError = nullptr);
        bool DiscardClipChanges(std::string* outError = nullptr);
        bool SaveControllerDocument(std::string* outError = nullptr);
        bool SaveControllerDocumentAs(const std::filesystem::path& path, std::string* outError = nullptr);
        bool DiscardControllerChanges(std::string* outError = nullptr);
        bool SaveRetargetDocument(std::string* outError = nullptr);
        bool SaveRetargetDocumentAs(const std::filesystem::path& path, std::string* outError = nullptr);
        bool DiscardRetargetChanges(std::string* outError = nullptr);
        bool DiscardAllChanges(std::string* outError = nullptr);
        void RelocateCleanDocuments(const std::filesystem::path& oldAssets, const std::filesystem::path& newAssets);

        // Preview Transport & Viewport Controls (isolated private Scene)
        void SetPlaying(bool playing) { m_Playing = playing; }
        bool IsPlaying() const noexcept { return m_Playing; }
        void SetLooping(bool looping) { m_Looping = looping; }
        bool IsLooping() const noexcept { return m_Looping; }
        void SetPlaybackSpeed(float speed);
        float GetPlaybackSpeed() const noexcept { return m_PlaybackSpeed; }
        void SetPreviewTimeSeconds(float timeSeconds);
        float GetPreviewTimeSeconds() const noexcept { return m_PreviewTimeSeconds; }
        void StepFrame(int deltaFrames);
        void ResetPreviewPose();
        void ResetPreviewCamera();
        void FocusPreviewBounds();

        void SetShowBones(bool show) { m_ShowBones = show; }
        bool GetShowBones() const noexcept { return m_ShowBones; }
        void SetShowInfluenceAABBs(bool show) { m_ShowInfluenceAABBs = show; }
        bool GetShowInfluenceAABBs() const noexcept { return m_ShowInfluenceAABBs; }
        void SetSelectedBoneName(const std::string& boneName) { m_SelectedBoneName = boneName; }
        const std::string& GetSelectedBoneName() const noexcept { return m_SelectedBoneName; }
        const std::string& GetRevealedBoneTrack() const noexcept { return m_RevealedBoneTrack; }
        bool IsCameraNavigating() const noexcept { return m_CameraNavigating; }

        // Rig Mode Socket Preview & Viewport Bone Picking (M19-B1.2)
        void SetPreviewSocketTest(bool enabled,
                                  const std::string& boneName,
                                  const glm::vec3& localPos = { 0.0f, 0.1f, 0.0f },
                                  const glm::vec3& localRotEulerDeg = { 0.0f, 0.0f, 0.0f },
                                  const glm::vec3& localScale = { 0.12f, 0.12f, 0.12f });
        bool IsPreviewSocketTestEnabled() const noexcept { return m_TestSocketEnabled; }
        bool GetPreviewSocketWorldTransform(glm::mat4& outTransform) const;

        bool ProjectBoneToNormalized(const std::string& boneName, glm::vec2& outNormXY) const;
        BonePickResult PickPreviewBoneAtNormalized(float normX, float normY, float pickRadiusPx = 14.0f) const;
        bool PickAndSelectPreviewBoneAtNormalized(float normX, float normY, float pickRadiusPx = 14.0f);

        // Clip Mode Dope Sheet, Float Curve Editor, Clipboard & Single-Command Drag Transactions (M19-B1.2)
        void SetTimelineSnapEnabled(bool enabled) { m_TimelineSnap = enabled; }
        bool IsTimelineSnapEnabled() const noexcept { return m_TimelineSnap; }
        float SnapTimeIfEnabled(float t) const;
        int GetDopeSheetRowCount() const;

        const std::vector<ClipKeyRef>& GetSelectedKeys() const noexcept { return m_SelectedKeys; }
        void ClearKeySelection() { m_SelectedKeys.clear(); }
        void SelectKey(const ClipKeyRef& ref, bool additive = false);
        void SelectKeyRange(ClipTrackKind kind, const std::string& trackName, float tMin, float tMax, bool additive = false);
        void SelectKeysInBox(float tMin, float tMax, int rowMin, int rowMax, bool additive = false);

        bool InsertPositionKey(const std::string& boneName, float time, const glm::vec3& value, std::string* outError = nullptr);
        bool InsertRotationKey(const std::string& boneName, float time, const glm::quat& value, std::string* outError = nullptr);
        bool InsertScaleKey(const std::string& boneName, float time, const glm::vec3& value, std::string* outError = nullptr);
        bool AddFloatCurve(const std::string& name, AnimationInterpolation interp = AnimationInterpolation::Linear, std::string* outError = nullptr);
        bool InsertFloatCurveKey(const std::string& curveName, float time, float value, std::string* outError = nullptr);
        bool EditFloatCurveKey(const std::string& curveName, size_t keyIndex, float time, float value, float inTangent = 0.0f, float outTangent = 0.0f, std::string* outError = nullptr);
        bool InsertEvent(const AnimationEventDefinition& ev, std::string* outError = nullptr);
        bool InsertSyncMarker(const SyncMarkerDefinition& marker, std::string* outError = nullptr);
        bool EditSelectedVec3Key(const glm::vec3& value, std::string* outError = nullptr);
        bool EditSelectedQuatKey(const glm::quat& value, std::string* outError = nullptr);
        bool EditSelectedFloatCurveKey(float value, float inTangent = 0.0f, float outTangent = 0.0f, std::string* outError = nullptr);
        bool SetTrackInterpolation(const std::string& boneName, ClipTrackKind kind, AnimationInterpolation interp, std::string* outError = nullptr);
        bool SetFloatCurveInterpolation(const std::string& curveName, AnimationInterpolation interp, std::string* outError = nullptr);
        bool DeleteSelectedKeys(std::string* outError = nullptr);

        bool CopySelectedKeys(std::string* outError = nullptr);
        const ClipKeyClipboard& GetClipboard() const noexcept { return m_Clipboard; }
        bool PasteKeys(ClipTrackKind targetKind, const std::string& targetTrackName, float pasteTime, std::string* outError = nullptr);

        bool BeginKeyDrag(std::string* outError = nullptr);
        bool UpdateKeyDrag(float deltaTimeSeconds, bool forceFreeMove = false, std::string* outError = nullptr);
        bool EndKeyDrag(const std::string& label = "Move Keyframes", std::string* outError = nullptr);
        void CancelKeyDrag();

        bool BeginCurveKeyDrag(const std::string& curveName, size_t keyIndex, std::string* outError = nullptr);
        bool UpdateCurveKeyDrag(float newTime, float newValue, bool forceFreeMove = false, std::string* outError = nullptr);
        bool EndCurveKeyDrag(const std::string& label = "Edit Float Curve Key", std::string* outError = nullptr);
        void CancelCurveKeyDrag();

        bool ReloadClipDocument(bool discardDirty = false, std::string* outError = nullptr);

        void SetPreviewSize(uint32_t width, uint32_t height);
        bool RenderPreviewToTarget();
        bool RenderSourcePreviewToTarget();
        void ReleaseSourcePreviewResources();

        RHI::RHITexture* GetPreviewColorTexture() const;
        RHIViewportDescriptor* GetPreviewRHIViewport() const noexcept { return m_PreviewRHIViewport.get(); }
        const std::shared_ptr<Framebuffer>& GetPreviewGLFramebuffer() const noexcept { return m_PreviewFramebuffer; }
        Scene* GetPreviewScene() const noexcept { return m_PreviewScene.get(); }
        Scene* GetSourcePreviewScene() const noexcept { return m_SourcePreviewScene.get(); }
        const RenderResult& GetLastPreviewRenderResult() const noexcept { return m_LastPreviewResult; }
        const std::string& GetPreviewDiagnostic() const noexcept { return m_PreviewDiagnostic; }
        const std::string& GetStatusMessage() const noexcept { return m_StatusBanner; }

        // Test & Diagnostic Telemetry
        uint64_t GetPreviewRenderCount() const noexcept { return m_PreviewRenderCount; }
        uint64_t GetBackgroundTickCount() const noexcept { return m_BackgroundTickCount; }
        bool IsSourcePreviewAllocated() const noexcept;
        std::vector<glm::mat4> GetPreviewSkinningMatrices() const;
        bool GetPreviewPose(AnimationPose& outPose) const;
        const std::vector<std::string>& GetControllerCompileErrors() const noexcept { return m_ControllerErrors; }

        void SetOnPublishedCallback(std::function<void(const std::filesystem::path&)> cb) { m_OnPublished = std::move(cb); }
        void SetOnOpenClipCallback(std::function<void(const std::filesystem::path&)> cb) { m_OnOpenClip = std::move(cb); }

    private:
        void RenderWorkspaceContents();
        void RenderToolbar();
        void RenderSharedPreviewPane(float width, float height);
        void RenderTransportBar();
        void RenderRigMode(float height);
        void RenderClipMode(float height);
        void RenderClipDopeSheet(float width, float height);
        void RenderClipFloatCurveEditor(float height);
        void RenderClipSelectedKeyInspector();
        void RenderControllerMode(float height);
        void RenderRetargetMode(float height);

        void LoadRigFromReference(const std::string& skeletonRef, const std::string& ownerPath);
        void DiscoverCompatiblePreviewMeshes();
        void RebuildPreviewScene();
        void ShutdownPreviewScene();
        void SyncPreviewLighting(Scene& targetScene);
        void SyncPreviewSocketProp();
        void AdvancePreviewPose(float dt);
        void UpdateClipPreviewPose(float timeSeconds);
        void RecompileControllerForPreview();
        void RepairClipKeySelection();
        void EnsurePrimaryPreviewTargets(uint32_t width, uint32_t height);
        void EnsureSourcePreviewTargets(uint32_t width, uint32_t height);
        PerspectiveCamera BuildPreviewCamera(float aspect, const glm::vec3& center, float radius) const;
        void ComputePreviewDebugLines(std::vector<RenderDebugLine>& outLines) const;
        std::vector<glm::mat4> GetCurrentPreviewGlobalMatrices() const;
        void NotifyPublished(const std::filesystem::path& path);
        static bool PathsReferToSameFile(const std::filesystem::path& a, const std::filesystem::path& b);

    private:
        bool m_IsOpen = false;
        AnimationStudioMode m_Mode = AnimationStudioMode::Rig;

        // Shared Rig Context
        std::filesystem::path m_SkeletonPath;
        SkeletonDefinition m_SkeletonDef;
        SkeletalMeshDefinition m_PreviewMeshDef;
        std::shared_ptr<const Skeleton> m_Skeleton;
        std::string m_RigSignature;
        std::filesystem::path m_PreviewMeshPath;
        std::vector<std::filesystem::path> m_CompatibleMeshPaths;
        std::string m_SelectedBoneName;
        std::string m_HoveredBoneName;
        std::string m_RevealedBoneTrack;
        bool m_ScrollToSelectedTrack = false;
        char m_RigSearchBuf[128]{};

        // Transactional Documents (M19-B1.1 / B1.2 / B2.1 / B2.2)
        AnimationEditorDocument m_ClipDoc;
        AnimatorEditorDocument m_ControllerDoc;
        RetargetEditorDocument m_RetargetDoc;
        std::shared_ptr<const AnimationClip> m_CompiledPreviewClip;
        std::shared_ptr<const CompiledControllerProgram> m_ClipPreviewProgram;
        std::shared_ptr<Animator> m_ClipPreviewAnimator;
        std::shared_ptr<const Skeleton> m_ClipPreviewSkeleton;
        bool m_ClipPreviewLooping = true;
        uint64_t m_ClipPreviewRev = 0;
        bool m_ClipPreviewWasInTransaction = false;

        // Clip Mode Dope Sheet, Curve Editor & Drag Session State
        ClipEditorSubView m_ClipSubView = ClipEditorSubView::Split;
        bool m_TimelineSnap = true;
        float m_TimelineZoom = 1.0f;
        std::vector<ClipKeyRef> m_SelectedKeys;
        ClipKeyClipboard m_Clipboard;
        std::string m_ActiveCurveName;
        int m_SelectedCurveKeyIndex = -1;
        char m_NewCurveNameBuf[128]{ "IKWeight" };
        char m_NewEventNameBuf[128]{ "Footstep" };
        char m_NewMarkerNameBuf[128]{ "LeftFoot" };

        bool m_ClipDragActive = false;
        AnimationClipDefinition m_ClipDragAnchorDef;
        std::vector<ClipKeyRef> m_ClipDragAnchorSelection;
        bool m_ClipDragHadChange = false;
        bool m_ClipDragHasError = false;
        std::string m_ClipDragError;

        bool m_CurveDragActive = false;
        std::string m_CurveDragName;
        size_t m_CurveDragKeyIndex = 0;
        bool m_CurveDragHadChange = false;
        bool m_CurveDragHasError = false;
        std::string m_CurveDragError;

        bool m_DopeBoxSelecting = false;
        ImVec2 m_DopeBoxAnchorScreen{ 0.0f, 0.0f };
        bool m_DopeKeyDragging = false;
        float m_DopeKeyDragStartMouseX = 0.0f;
        float m_DopeKeyDragLastDelta = 0.0f;

        std::shared_ptr<const CompiledControllerProgram> m_LastValidProgram;
        std::shared_ptr<Animator> m_PreviewControllerAnimator;
        std::vector<std::string> m_ControllerErrors;
        uint64_t m_ControllerCompiledRev = 0;

        // Secondary Source Rig Context (only active in Retarget mode)
        std::filesystem::path m_SourceSkeletonPath;
        std::filesystem::path m_SourceMeshPath;
        std::filesystem::path m_SourceClipPath;
        SkeletonDefinition m_SourceSkeletonDef;
        std::shared_ptr<const Skeleton> m_SourceSkeleton;
        AnimationClipDefinition m_SourceClipDef;
        std::shared_ptr<const AnimationClip> m_SourceClipRuntime;
        float m_SourcePreviewTimeSeconds = 0.0f;

        // Primary Isolated 3D Preview Scene & Render Targets
        Scene* m_HostScene = nullptr;
        const SceneSerializerContext* m_SerializerContext = nullptr;
        ImGuiLayer* m_ImGuiLayer = nullptr;
        GuiDeferredReleaser m_DeferredRelease;
        SceneRenderSettings m_HostRenderSettings{};
        bool m_HasHostRenderSettings = false;
        bool m_MatchSceneRenderPolicy = true;

        std::shared_ptr<Scene> m_PreviewScene;
        Entity m_PreviewActor;
        Entity m_PreviewKeyLight;
        Entity m_PreviewFillLight;
        Entity m_PreviewPedestal;
        Entity m_PreviewSocketProp;
        std::unique_ptr<RHIViewportDescriptor> m_PreviewRHIViewport;
        std::shared_ptr<RHI::RHIViewTargets> m_HeadlessPreviewTargets;
        std::shared_ptr<Framebuffer> m_PreviewFramebuffer;
        uint32_t m_PreviewWidth = 480;
        uint32_t m_PreviewHeight = 360;
        RenderResult m_LastPreviewResult{};
        std::string m_PreviewDiagnostic;

        // Secondary Isolated Source Preview (Retarget mode only; hibernated outside)
        std::shared_ptr<Scene> m_SourcePreviewScene;
        Entity m_SourcePreviewActor;
        std::unique_ptr<RHIViewportDescriptor> m_SourcePreviewRHIViewport;
        std::shared_ptr<RHI::RHIViewTargets> m_SourceHeadlessPreviewTargets;
        std::shared_ptr<Framebuffer> m_SourcePreviewFramebuffer;
        uint32_t m_SourcePreviewWidth = 320;
        uint32_t m_SourcePreviewHeight = 280;

        // Transport & Viewport Controls
        bool m_Playing = false;
        bool m_Looping = true;
        float m_PlaybackSpeed = 1.0f;
        float m_PreviewTimeSeconds = 0.0f;
        bool m_PreviewSceneDirty = true;
        bool m_PreviewCameraReset = true;
        bool m_ShowBones = true;
        bool m_ShowInfluenceAABBs = false;
        bool m_ShowPedestal = true;
        bool m_Wireframe = false;

        float m_CameraYaw = 35.0f;
        float m_CameraPitch = 18.0f;
        float m_CameraZoom = 1.0f;
        glm::vec3 m_CameraPanOffset{ 0.0f };
        glm::vec3 m_PreviewFocusCenter{ 0.0f, 0.9f, 0.0f };
        float m_PreviewFocusRadius = 1.6f;

        // Socket Preview Test Controls
        bool m_TestSocketEnabled = false;
        std::string m_TestSocketBoneName;
        glm::vec3 m_TestSocketOffset{ 0.0f, 0.1f, 0.0f };
        glm::vec3 m_TestSocketRotEuler{ 0.0f, 0.0f, 0.0f };
        glm::vec3 m_TestSocketScale{ 0.12f, 0.12f, 0.12f };
        bool m_CameraNavigating = false;
        bool m_ViewportClickDown = false;
        bool m_ViewportClickMoved = false;
        ImVec2 m_ViewportClickStartPos{ 0.0f, 0.0f };

        // Status / UI State
        std::string m_StatusBanner;
        bool m_StatusIsError = false;
        uint64_t m_PreviewRenderCount = 0;
        uint64_t m_BackgroundTickCount = 0;
        bool m_RequestOpenSaveAs = false;
        char m_SaveAsPathBuf[512]{};

        std::function<void(const std::filesystem::path&)> m_OnPublished;
        std::function<void(const std::filesystem::path&)> m_OnOpenClip;
    };

}
