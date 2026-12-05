#include "AnimationStudioInternal.hpp"

namespace Kite {
using namespace Kite::AnimationStudioInternal;

    AnimationStudioPanel::AnimationStudioPanel() {
        m_ClipDoc.NewClip("NewClip");
        m_ControllerDoc.NewController("NewController");
        m_RetargetDoc.NewProfile("NewRetargetProfile");
    }

    AnimationStudioPanel::~AnimationStudioPanel() {
        Shutdown();
    }

    const char* AnimationStudioPanel::ModeLabel(AnimationStudioMode mode) noexcept {
        switch (mode) {
            case AnimationStudioMode::Rig:        return "Rig";
            case AnimationStudioMode::Clip:       return "Clip";
            case AnimationStudioMode::Controller: return "Controller";
            case AnimationStudioMode::Retarget:   return "Retarget";
        }
        return "Rig";
    }

    std::optional<AnimationStudioMode> AnimationStudioPanel::ModeForAssetKind(AssetKind kind) noexcept {
        switch (kind) {
            case AssetKind::Skeleton:
            case AssetKind::SkeletalMesh:
                return AnimationStudioMode::Rig;
            case AssetKind::AnimationClip:
                return AnimationStudioMode::Clip;
            case AssetKind::AnimatorController:
                return AnimationStudioMode::Controller;
            case AssetKind::AnimationRetargetProfile:
                return AnimationStudioMode::Retarget;
            default:
                return std::nullopt;
        }
    }

    void AnimationStudioPanel::InitRHI(ImGuiLayer* imguiLayer) {
        m_ImGuiLayer = imguiLayer;
        m_DeferredRelease = imguiLayer ? imguiLayer->GetDeferredReleaser() : GuiDeferredReleaser{};
        if (m_ImGuiLayer && RHI::RHIDevice::Get().IsNativeReady()) {
            if (!m_PreviewRHIViewport) {
                m_PreviewRHIViewport = std::make_unique<RHIViewportDescriptor>();
            }
            RHIViewportDesc desc;
            desc.Width = std::max(1u, m_PreviewWidth);
            desc.Height = std::max(1u, m_PreviewHeight);
            desc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            desc.EnableDepth = true;
            desc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
            desc.DebugName = "AnimationStudioPreviewViewport";
            m_PreviewRHIViewport->Init(m_ImGuiLayer, desc);
        }
        m_PreviewSceneDirty = true;
    }

    void AnimationStudioPanel::SetSceneContext(Scene* scene, const SceneSerializerContext* serializerContext) {
        m_HostScene = scene;
        m_SerializerContext = serializerContext;
    }

    void AnimationStudioPanel::SetSceneRenderSettings(const SceneRenderSettings& settings) {
        m_HostRenderSettings = settings;
        m_HasHostRenderSettings = true;
    }

    void AnimationStudioPanel::ReleaseSourcePreviewResources() {
        m_SourcePreviewActor = {};
        if (m_SourcePreviewScene) {
            m_SourcePreviewScene->Clear();
            m_SourcePreviewScene.reset();
        }
        if (m_SourcePreviewRHIViewport) {
            m_SourcePreviewRHIViewport->Shutdown();
            m_SourcePreviewRHIViewport.reset();
        }
        m_SourceHeadlessPreviewTargets.reset();
        m_SourcePreviewProgram.reset();
        m_SourcePreviewAnimator.reset();
        m_SourcePreviewSceneDirty = true;
    }

    bool AnimationStudioPanel::IsSourcePreviewAllocated() const noexcept {
        return m_SourcePreviewScene != nullptr ||
               m_SourcePreviewRHIViewport != nullptr ||
               m_SourceHeadlessPreviewTargets != nullptr;
    }

    void AnimationStudioPanel::ShutdownPreviewScene() {
        ReleaseSourcePreviewResources();
        m_PreviewActor = {};
        m_PreviewKeyLight = {};
        m_PreviewFillLight = {};
        m_PreviewPedestal = {};
        m_PreviewSocketProp = {};
        if (m_PreviewScene) {
            m_PreviewScene->Clear();
            m_PreviewScene.reset();
        }
        m_PreviewControllerAnimator.reset();
        m_LastValidProgram.reset();
        m_CompiledPreviewClip.reset();
        m_ClipPreviewProgram.reset();
        m_ClipPreviewAnimator.reset();
        m_ClipPreviewSkeleton.reset();
        m_RetargetBakedPreviewClip.reset();
        m_RetargetTargetProgram.reset();
        m_RetargetTargetAnimator.reset();
    }

    void AnimationStudioPanel::Shutdown() {
        ShutdownPreviewScene();
        if (m_PreviewRHIViewport) {
            m_PreviewRHIViewport->Shutdown();
            m_PreviewRHIViewport.reset();
        }
        m_HeadlessPreviewTargets.reset();
        m_ImGuiLayer = nullptr;
        m_DeferredRelease = {};
    }

    void AnimationStudioPanel::TickBackground() {
        ++m_BackgroundTickCount;
        // Never dispatch offscreen 3D GPU preview passes while inactive in another workspace tab.
        // Also release any secondary Source preview targets left from Retarget mode.
        if (IsSourcePreviewAllocated()) {
            ReleaseSourcePreviewResources();
        }
    }

    void AnimationStudioPanel::SetMode(AnimationStudioMode mode) {
        if (m_Mode == mode) return;
        const bool leavingRetarget = (m_Mode == AnimationStudioMode::Retarget && mode != AnimationStudioMode::Retarget);
        m_Mode = mode;
        if (leavingRetarget) {
            ReleaseSourcePreviewResources();
        }
        if (m_Mode == AnimationStudioMode::Controller) {
            RecompileControllerForPreview();
        } else if (m_Mode == AnimationStudioMode::Clip) {
            m_ClipPreviewRev = 0; // force re-sample clip into preview actor
            UpdateClipPreviewPose(m_PreviewTimeSeconds);
        } else if (m_Mode == AnimationStudioMode::Retarget) {
            m_SourcePreviewSceneDirty = true;
            m_RetargetEvaluatedRev = 0;
            EvaluateRetargetPreview();
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        } else if (m_Mode == AnimationStudioMode::Rig) {
            ResetPreviewPose();
        }
    }

    bool AnimationStudioPanel::PathsReferToSameFile(const std::filesystem::path& a, const std::filesystem::path& b) {
        if (a.empty() || b.empty()) return false;
        std::error_code ec;
        if (std::filesystem::equivalent(a, b, ec) && !ec) return true;
        auto ca = std::filesystem::weakly_canonical(a, ec);
        auto normA = (ec ? a.lexically_normal() : ca).generic_string();
        ec.clear();
        auto cb = std::filesystem::weakly_canonical(b, ec);
        auto normB = (ec ? b.lexically_normal() : cb).generic_string();
        return normA == normB;
    }

    bool AnimationStudioPanel::MatchesRigContext(const std::filesystem::path& skeletonPath,
                                                   const std::string& rigSignature) const {
        if (!m_SkeletonPath.empty() && !skeletonPath.empty() && PathsReferToSameFile(m_SkeletonPath, skeletonPath)) {
            return true;
        }
        if (!m_RigSignature.empty() && !rigSignature.empty() && m_RigSignature == rigSignature) {
            return true;
        }
        return false;
    }

    bool AnimationStudioPanel::HasOpenAssetPath(const std::filesystem::path& path) const {
        if (path.empty()) return false;
        if (PathsReferToSameFile(m_SkeletonPath, path)) return true;
        if (PathsReferToSameFile(m_PreviewMeshPath, path)) return true;
        if (!m_ClipDoc.GetFilePath().empty() && PathsReferToSameFile(PathFromUtf8(m_ClipDoc.GetFilePath()), path)) return true;
        if (!m_ControllerDoc.GetFilePath().empty() && PathsReferToSameFile(PathFromUtf8(m_ControllerDoc.GetFilePath()), path)) return true;
        if (!m_RetargetDoc.GetFilePath().empty() && PathsReferToSameFile(PathFromUtf8(m_RetargetDoc.GetFilePath()), path)) return true;
        return false;
    }

    void AnimationStudioPanel::NewClipDocument(const std::string& name) {
        if (m_ClipDoc.NewClip(name) == LifecycleResult::Executed) {
            if (m_Skeleton && !m_SkeletonPath.empty()) {
                std::string skelRef;
                if (!FileSystem::MakeAssetReference(m_SkeletonPath, skelRef)) {
                    skelRef = PathToUtf8(m_SkeletonPath);
                }
                m_ClipDoc.SetClipProperties(name.empty() ? "NewClip" : name, 1.0f, 30.0f, skelRef, m_RigSignature);
            }
            m_ClipPreviewRev = 0;
            m_PreviewTimeSeconds = 0.0f;
            m_Mode = AnimationStudioMode::Clip;
            m_PreviewSceneDirty = true;
        }
    }

    void AnimationStudioPanel::NewControllerDocument(const std::string& name) {
        if (m_ControllerDoc.NewController(name) == LifecycleResult::Executed) {
            if (m_Skeleton && !m_SkeletonPath.empty()) {
                std::string skelRef;
                if (!FileSystem::MakeAssetReference(m_SkeletonPath, skelRef)) {
                    skelRef = PathToUtf8(m_SkeletonPath);
                }
                m_ControllerDoc.SetControllerProperties(name.empty() ? "NewController" : name, skelRef, m_RigSignature);
            }
            m_ControllerCompiledRev = 0;
            m_Mode = AnimationStudioMode::Controller;
            m_PreviewSceneDirty = true;
        }
    }

    void AnimationStudioPanel::NewRetargetDocument(const std::string& name) {
        if (m_RetargetDoc.NewProfile(name) == LifecycleResult::Executed) {
            if (m_Skeleton && !m_SkeletonPath.empty()) {
                std::string tgtRef;
                if (!FileSystem::MakeAssetReference(m_SkeletonPath, tgtRef)) {
                    tgtRef = PathToUtf8(m_SkeletonPath);
                }
                const std::string rootName = m_SkeletonDef.Bones.empty()
                    ? std::string{}
                    : m_SkeletonDef.Bones.front().Name;
                m_RetargetDoc.Modify("Initialize Target Rig", [&](AnimationRetargetProfileDefinition& def) {
                    def.TargetSkeletonRef = tgtRef;
                    def.TargetRigSignature = m_RigSignature;
                    if (def.TargetRootBoneName.empty()) def.TargetRootBoneName = rootName;
                    return true;
                });
            }
            m_RetargetBakedPreviewClip.reset();
            m_RetargetTargetProgram.reset();
            m_RetargetTargetAnimator.reset();
            m_RetargetEvaluatedRev = 0;
            m_SourcePreviewSceneDirty = true;
            SetMode(AnimationStudioMode::Retarget);
        }
    }

    void AnimationStudioPanel::ResetToUntitled() {
        m_ClipDoc.CancelTransaction();
        m_ClipDragActive = false;
        m_CurveDragActive = false;
        m_SkeletonPath.clear();
        m_SkeletonDef = {};
        m_PreviewMeshDef = {};
        m_Skeleton.reset();
        m_RigSignature.clear();
        m_PreviewMeshPath.clear();
        m_CompatibleMeshPaths.clear();
        m_CompatibleClipPaths.clear();
        m_SelectedBoneName.clear();
        m_HoveredBoneName.clear();
        m_RevealedBoneTrack.clear();
        m_SelectedKeys.clear();
        m_ClipDoc.NewClip("NewClip");
        m_ControllerDoc.NewController("NewController");
        m_RetargetDoc.NewProfile("NewRetargetProfile");
        m_CompiledPreviewClip.reset();
        m_ClipPreviewProgram.reset();
        m_ClipPreviewAnimator.reset();
        m_ClipPreviewSkeleton.reset();
        m_LastValidProgram.reset();
        m_PreviewControllerAnimator.reset();
        m_ControllerErrors.clear();
        m_ControllerErrorNodeIds.clear();
        m_PreviewRecentEvents.clear();
        m_SelectedMaskId.clear();
        m_SelectedLayerId.clear();
        m_SelectedActionId.clear();
        m_PreviewFloatCache.clear();
        m_PreviewIntCache.clear();
        m_PreviewBoolCache.clear();
        m_SourceSkeletonPath.clear();
        m_SourceMeshPath.clear();
        m_SourceClipPath.clear();
        m_LastBakedClipPath.clear();
        m_CompatibleSourceMeshPaths.clear();
        m_CompatibleSourceClipPaths.clear();
        m_SourceSkeletonDef = {};
        m_SourceSkeleton.reset();
        m_SourceClipDef = {};
        m_SourceClipRuntime.reset();
        m_SourcePreviewProgram.reset();
        m_SourcePreviewAnimator.reset();
        m_RetargetBakedPreviewClip.reset();
        m_RetargetTargetProgram.reset();
        m_RetargetTargetAnimator.reset();
        m_RetargetEvaluatedRev = 0;
        m_SourcePreviewTimeSeconds = 0.0f;
        m_SourcePreviewSceneDirty = true;
        m_Mode = AnimationStudioMode::Rig;
        m_PreviewSceneDirty = true;
        m_PreviewCameraReset = true;
    }

    void AnimationStudioPanel::LoadRigFromReference(const std::string& skeletonRef, const std::string& ownerPath) {
        if (skeletonRef.empty()) return;
        const std::filesystem::path resolvedSkelPath = ResolveRefToAbsolute(skeletonRef, ownerPath);
        if (resolvedSkelPath.empty()) return;

        SkeletonDefinition def;
        std::string err;
        if (!AnimationAssetCodec::LoadSkeleton(PathToUtf8(resolvedSkelPath), def, &err)) {
            m_StatusBanner = err.empty() ? "Failed loading skeleton" : err;
            m_StatusIsError = true;
            return;
        }
        auto skel = BuildAnimationSkeleton(def, &err);
        if (!skel) {
            m_StatusBanner = err.empty() ? "Invalid skeleton resource" : err;
            m_StatusIsError = true;
            return;
        }

        const bool changedRig = (!m_Skeleton) || !PathsReferToSameFile(m_SkeletonPath, resolvedSkelPath);
        m_SkeletonPath = resolvedSkelPath;
        m_SkeletonDef = std::move(def);
        m_Skeleton = std::move(skel);
        m_RigSignature = m_SkeletonDef.CompatibilitySignature;
        if (changedRig) {
            m_PreviewMeshPath.clear();
            m_PreviewMeshDef = {};
            m_SelectedBoneName.clear();
            m_HoveredBoneName.clear();
            m_RevealedBoneTrack.clear();
        }
        DiscoverCompatiblePreviewMeshes();
        DiscoverCompatibleClipPaths();
        if (m_PreviewMeshPath.empty() && !m_CompatibleMeshPaths.empty()) {
            m_PreviewMeshPath = m_CompatibleMeshPaths.front();
        }
        if (!m_PreviewMeshPath.empty()) {
            SkeletalMeshDefinition meshDef;
            if (AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(m_PreviewMeshPath), meshDef)) {
                m_PreviewMeshDef = std::move(meshDef);
            }
        }
        if (changedRig || !m_PreviewScene) {
            m_PreviewSceneDirty = true;
        }
        if (changedRig) {
            m_PreviewCameraReset = true;
        }
    }

    namespace {
        void ScanCompatibleAnimationAssets(const std::filesystem::path& skelPath,
                                           const std::string& rigSig,
                                           AssetKind kind,
                                           std::vector<std::filesystem::path>& outPaths) {
            outPaths.clear();
            const std::filesystem::path assetRoot = FileSystem::GetAssetDirectory();
            std::vector<std::filesystem::path> scanRoots;
            if (!assetRoot.empty()) scanRoots.push_back(assetRoot);
            if (!skelPath.empty()) {
                const auto skelDir = skelPath.parent_path();
                if (!skelDir.empty() && skelDir != assetRoot) scanRoots.push_back(skelDir);
            }

            std::error_code ec;
            for (const auto& root : scanRoots) {
                if (!std::filesystem::exists(root, ec)) continue;
                for (const auto& entry : std::filesystem::recursive_directory_iterator(
                         root, std::filesystem::directory_options::skip_permission_denied, ec)) {
                    if (ec || !entry.is_regular_file(ec)) continue;
                    if (entry.path().extension() != ".kiteasset") continue;
                    if (AssetDSL::PeekAssetKindFromFile(PathToUtf8(entry.path())) != kind) continue;

                    std::filesystem::path refSkelPath;
                    std::string sig;
                    if (kind == AssetKind::AnimationClip) {
                        AnimationClipDefinition clipDef;
                        if (!AnimationAssetCodec::LoadAnimationClip(PathToUtf8(entry.path()), clipDef)) continue;
                        refSkelPath = ResolveRefToAbsolute(clipDef.SkeletonRef, PathToUtf8(entry.path()));
                        sig = clipDef.CompatibilitySignature;
                    } else if (kind == AssetKind::SkeletalMesh) {
                        SkeletalMeshDefinition meshDef;
                        if (!AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(entry.path()), meshDef)) continue;
                        refSkelPath = ResolveRefToAbsolute(meshDef.SkeletonRef, PathToUtf8(entry.path()));
                    } else {
                        continue;
                    }

                    const bool sigMatches = (kind == AssetKind::AnimationClip && !rigSig.empty() && !sig.empty() && sig == rigSig);
                    const bool pathMatches = (!skelPath.empty() && !refSkelPath.empty() &&
                                              std::filesystem::weakly_canonical(refSkelPath, ec) == std::filesystem::weakly_canonical(skelPath, ec));
                    if (sigMatches || pathMatches) {
                        const bool dup = std::any_of(outPaths.begin(), outPaths.end(), [&](const auto& existing) {
                            std::error_code de;
                            return std::filesystem::weakly_canonical(existing, de) == std::filesystem::weakly_canonical(entry.path(), de);
                        });
                        if (!dup) outPaths.push_back(entry.path());
                    }
                }
            }
            std::sort(outPaths.begin(), outPaths.end());
        }
    }

    void AnimationStudioPanel::DiscoverCompatibleClipPaths() {
        ScanCompatibleAnimationAssets(m_SkeletonPath, m_RigSignature, AssetKind::AnimationClip, m_CompatibleClipPaths);
    }

    void AnimationStudioPanel::DiscoverCompatiblePreviewMeshes() {
        ScanCompatibleAnimationAssets(m_SkeletonPath, m_RigSignature, AssetKind::SkeletalMesh, m_CompatibleMeshPaths);
    }

    void AnimationStudioPanel::DiscoverCompatibleSourceAssets() {
        ScanCompatibleAnimationAssets(
            m_SourceSkeletonPath, m_SourceSkeletonDef.CompatibilitySignature, AssetKind::SkeletalMesh, m_CompatibleSourceMeshPaths);
        ScanCompatibleAnimationAssets(
            m_SourceSkeletonPath, m_SourceSkeletonDef.CompatibilitySignature, AssetKind::AnimationClip, m_CompatibleSourceClipPaths);
    }

    void AnimationStudioPanel::LoadSourceRigFromReference(const std::string& skeletonRef, const std::string& ownerPath) {
        if (skeletonRef.empty()) return;
        const std::filesystem::path resolvedSkelPath = ResolveRefToAbsolute(skeletonRef, ownerPath);
        if (resolvedSkelPath.empty()) return;

        SkeletonDefinition def;
        std::string err;
        if (!AnimationAssetCodec::LoadSkeleton(PathToUtf8(resolvedSkelPath), def, &err)) {
            m_StatusBanner = err.empty() ? "Failed loading source skeleton" : err;
            m_StatusIsError = true;
            return;
        }
        auto skel = BuildAnimationSkeleton(def, &err);
        if (!skel) {
            m_StatusBanner = err.empty() ? "Invalid source skeleton resource" : err;
            m_StatusIsError = true;
            return;
        }

        const bool changedRig = (!m_SourceSkeleton) || !PathsReferToSameFile(m_SourceSkeletonPath, resolvedSkelPath);
        m_SourceSkeletonPath = resolvedSkelPath;
        m_SourceSkeletonDef = std::move(def);
        m_SourceSkeleton = std::move(skel);
        if (changedRig) {
            m_SourceMeshPath.clear();
            m_SourceClipPath.clear();
            m_SourceClipDef = {};
            m_SourceClipRuntime.reset();
            m_SourcePreviewProgram.reset();
            m_SourcePreviewAnimator.reset();
        }
        DiscoverCompatibleSourceAssets();
        if (m_SourceMeshPath.empty() && !m_CompatibleSourceMeshPaths.empty()) {
            m_SourceMeshPath = m_CompatibleSourceMeshPaths.front();
        }
        if (m_SourceClipPath.empty() && !m_CompatibleSourceClipPaths.empty()) {
            std::string clipErr;
            SetRetargetSourceClip(m_CompatibleSourceClipPaths.front(), &clipErr);
        }
        if (changedRig || !m_SourcePreviewScene) {
            m_SourcePreviewSceneDirty = true;
        }
    }

    bool AnimationStudioPanel::OpenAsset(const std::filesystem::path& path, std::string* outError) {
        if (outError) outError->clear();
        m_StatusBanner.clear();
        m_StatusIsError = false;

        const std::filesystem::path resolved = path.is_absolute() ? path : FileSystem::ResolveAssetPath(path);
        const std::string resolvedStr = PathToUtf8(resolved);
        const AssetKind kind = AssetDSL::PeekAssetKindFromFile(resolvedStr);
        const auto targetMode = ModeForAssetKind(kind);
        if (!targetMode.has_value()) {
            const std::string err = "Asset is not a recognized animation asset: " + resolvedStr;
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }

        switch (kind) {
            case AssetKind::Skeleton: {
                SkeletonDefinition def;
                std::string err;
                if (!AnimationAssetCodec::LoadSkeleton(resolvedStr, def, &err)) {
                    if (outError) *outError = err;
                    m_StatusBanner = err;
                    m_StatusIsError = true;
                    return false;
                }
                auto skel = BuildAnimationSkeleton(def, &err);
                if (!skel) {
                    if (outError) *outError = err;
                    m_StatusBanner = err;
                    m_StatusIsError = true;
                    return false;
                }
                m_SkeletonPath = resolved;
                m_SkeletonDef = std::move(def);
                m_Skeleton = std::move(skel);
                m_RigSignature = m_SkeletonDef.CompatibilitySignature;
                DiscoverCompatiblePreviewMeshes();
                DiscoverCompatibleClipPaths();
                m_PreviewMeshDef = {};
                if (!m_CompatibleMeshPaths.empty()) {
                    m_PreviewMeshPath = m_CompatibleMeshPaths.front();
                    SkeletalMeshDefinition meshDef;
                    if (AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(m_PreviewMeshPath), meshDef)) {
                        m_PreviewMeshDef = std::move(meshDef);
                    }
                } else {
                    m_PreviewMeshPath.clear();
                }
                SetMode(AnimationStudioMode::Rig);
                m_PreviewSceneDirty = true;
                m_PreviewCameraReset = true;
                RebuildPreviewScene();
                m_StatusBanner = "Opened Skeleton: " + m_SkeletonDef.Name;
                return true;
            }
            case AssetKind::SkeletalMesh: {
                SkeletalMeshDefinition meshDef;
                std::string err;
                if (!AnimationAssetCodec::LoadSkeletalMesh(resolvedStr, meshDef, &err)) {
                    if (outError) *outError = err;
                    m_StatusBanner = err;
                    m_StatusIsError = true;
                    return false;
                }
                LoadRigFromReference(meshDef.SkeletonRef, resolvedStr);
                m_PreviewMeshPath = resolved;
                m_PreviewMeshDef = meshDef;
                const bool alreadyListed = std::any_of(m_CompatibleMeshPaths.begin(), m_CompatibleMeshPaths.end(), [&](const auto& p) {
                    return PathsReferToSameFile(p, resolved);
                });
                if (!alreadyListed) m_CompatibleMeshPaths.push_back(resolved);
                SetMode(AnimationStudioMode::Rig);
                m_PreviewSceneDirty = true;
                m_PreviewCameraReset = true;
                RebuildPreviewScene();
                m_StatusBanner = "Opened Skeletal Mesh: " + meshDef.Name;
                return true;
            }
            case AssetKind::AnimationClip: {
                std::string err;
                AnimationEditorDocument candidate;
                if (candidate.OpenClip(resolvedStr, &err) != LifecycleResult::Executed) {
                    if (outError) *outError = err;
                    m_StatusBanner = err;
                    m_StatusIsError = true;
                    return false;
                }
                m_ClipDoc = std::move(candidate);
                m_SelectedKeys.clear();
                m_RevealedBoneTrack.clear();
                m_ActiveCurveName = m_ClipDoc.GetDefinition().Curves.empty() ? std::string{} : m_ClipDoc.GetDefinition().Curves.front().Name;
                m_SelectedCurveKeyIndex = -1;
                LoadRigFromReference(m_ClipDoc.GetDefinition().SkeletonRef, resolvedStr);
                m_ClipPreviewRev = 0;
                m_PreviewTimeSeconds = 0.0f;
                SetMode(AnimationStudioMode::Clip);
                if (m_PreviewSceneDirty || !m_PreviewScene) {
                    RebuildPreviewScene();
                }
                UpdateClipPreviewPose(0.0f);
                m_StatusBanner = "Opened Animation Clip: " + m_ClipDoc.GetDefinition().Name;
                return true;
            }
            case AssetKind::AnimatorController: {
                std::string err;
                AnimatorEditorDocument candidate;
                if (candidate.OpenController(resolvedStr, &err) != LifecycleResult::Executed) {
                    if (outError) *outError = err;
                    m_StatusBanner = err;
                    m_StatusIsError = true;
                    return false;
                }
                m_ControllerDoc = std::move(candidate);
                m_ControllerErrors.clear();
                m_ControllerErrorNodeIds.clear();
                m_PreviewRecentEvents.clear();
                m_PreviewFloatCache.clear();
                m_PreviewIntCache.clear();
                m_PreviewBoolCache.clear();
                m_SelectedMaskId = m_ControllerDoc.GetDefinition().Masks.empty() ? std::string{} : m_ControllerDoc.GetDefinition().Masks.front().Id;
                m_SelectedLayerId = m_ControllerDoc.GetDefinition().Layers.empty() ? std::string{} : m_ControllerDoc.GetDefinition().Layers.front().Id;
                m_SelectedActionId = m_ControllerDoc.GetDefinition().Actions.empty() ? std::string{} : m_ControllerDoc.GetDefinition().Actions.front().Id;
                LoadRigFromReference(m_ControllerDoc.GetDefinition().SkeletonRef, resolvedStr);
                m_ControllerCompiledRev = 0;
                SetMode(AnimationStudioMode::Controller);
                if (m_PreviewSceneDirty || !m_PreviewScene) {
                    RebuildPreviewScene();
                }
                RecompileControllerForPreview();
                m_ControllerCanvas.FrameAll(BuildControllerCanvasModel(), 60.0f);
                m_StatusBanner = "Opened Animator Controller: " + m_ControllerDoc.GetDefinition().Name;
                return true;
            }
            case AssetKind::AnimationRetargetProfile: {
                std::string err;
                RetargetEditorDocument candidate;
                if (candidate.OpenProfile(resolvedStr, &err) != LifecycleResult::Executed) {
                    if (outError) *outError = err;
                    m_StatusBanner = err;
                    m_StatusIsError = true;
                    return false;
                }
                m_RetargetDoc = std::move(candidate);
                m_RetargetBakedPreviewClip.reset();
                m_RetargetTargetProgram.reset();
                m_RetargetTargetAnimator.reset();
                m_RetargetEvaluatedRev = 0;
                const auto& def = m_RetargetDoc.GetDefinition();
                LoadRigFromReference(def.TargetSkeletonRef, resolvedStr);
                if (!def.SourceSkeletonRef.empty()) {
                    LoadSourceRigFromReference(def.SourceSkeletonRef, resolvedStr);
                }
                if (m_BakeOutputPathBuf[0] == '\0' && !resolved.empty()) {
                    const std::filesystem::path defaultOut = resolved.parent_path() / (def.Name + "_BakedClip.kiteasset");
                    std::snprintf(m_BakeOutputPathBuf, sizeof(m_BakeOutputPathBuf), "%s", PathToUtf8(defaultOut).c_str());
                }
                SetMode(AnimationStudioMode::Retarget);
                m_PreviewSceneDirty = true;
                m_SourcePreviewSceneDirty = true;
                EvaluateRetargetPreview();
                m_StatusBanner = "Opened Retarget Profile: " + m_RetargetDoc.GetDefinition().Name;
                return true;
            }
            default:
                return false;
        }
    }

    void AnimationStudioPanel::SetPreviewMeshPath(const std::filesystem::path& meshPath) {
        m_PreviewMeshPath = meshPath;
        m_PreviewMeshDef = {};
        if (!meshPath.empty()) {
            SkeletalMeshDefinition meshDef;
            if (AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(meshPath), meshDef)) {
                m_PreviewMeshDef = std::move(meshDef);
            }
        }
        m_PreviewCameraReset = true;
        m_PreviewSceneDirty = true;
        RebuildPreviewScene();
    }

    std::string AnimationStudioPanel::GetWorkspaceTitle() const {
        if (!m_SkeletonDef.Name.empty()) {
            return m_SkeletonDef.Name;
        }
        if (const auto p = GetActiveDocumentPath(); p.has_value() && !p->empty()) {
            return PathToUtf8(p->stem());
        }
        return "Animation Studio";
    }

    std::optional<std::filesystem::path> AnimationStudioPanel::GetActiveDocumentPath() const {
        switch (m_Mode) {
            case AnimationStudioMode::Rig:
                if (!m_PreviewMeshPath.empty()) return m_PreviewMeshPath;
                if (!m_SkeletonPath.empty()) return m_SkeletonPath;
                return std::nullopt;
            case AnimationStudioMode::Clip:
                return m_ClipDoc.GetFilePath().empty() ? std::nullopt : std::optional<std::filesystem::path>(PathFromUtf8(m_ClipDoc.GetFilePath()));
            case AnimationStudioMode::Controller:
                return m_ControllerDoc.GetFilePath().empty() ? std::nullopt : std::optional<std::filesystem::path>(PathFromUtf8(m_ControllerDoc.GetFilePath()));
            case AnimationStudioMode::Retarget:
                return m_RetargetDoc.GetFilePath().empty() ? std::nullopt : std::optional<std::filesystem::path>(PathFromUtf8(m_RetargetDoc.GetFilePath()));
        }
        return std::nullopt;
    }

    void AnimationStudioPanel::NotifyPublished(const std::filesystem::path& path) {
        if (m_OnPublished && !path.empty()) {
            m_OnPublished(path);
        }
    }

    bool AnimationStudioPanel::SaveClipDocument(std::string* outError) {
        std::string err;
        if (!m_ClipDoc.Save(&err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        NotifyPublished(PathFromUtf8(m_ClipDoc.GetFilePath()));
        m_StatusBanner = "Saved Clip: " + m_ClipDoc.GetDefinition().Name;
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SaveClipDocumentAs(const std::filesystem::path& path, std::string* outError) {
        std::string err;
        if (!m_ClipDoc.SaveAs(PathToUtf8(path), &err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        AssetManager::GetOrCreateMetadata(path);
        NotifyPublished(path);
        m_StatusBanner = "Saved Clip As: " + PathToUtf8(path.filename());
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::DiscardClipChanges(std::string* outError) {
        if (m_ClipDoc.IsInTransaction()) {
            CancelKeyDrag();
            CancelCurveKeyDrag();
        }
        if (m_ClipDoc.GetFilePath().empty()) {
            std::string skelRef;
            if (!m_SkeletonPath.empty() && !FileSystem::MakeAssetReference(m_SkeletonPath, skelRef)) {
                skelRef = PathToUtf8(m_SkeletonPath);
            }
            m_ClipDoc = AnimationEditorDocument{};
            m_ClipDoc.NewClip("NewClip");
            if (!skelRef.empty()) m_ClipDoc.SetClipProperties("NewClip", 1.0f, 30.0f, skelRef, m_RigSignature);
            m_SelectedKeys.clear();
            m_SelectedCurveKeyIndex = -1;
            m_ClipPreviewRev = 0;
            if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
            return true;
        }
        if (m_ClipDoc.Reload(outError) == LifecycleResult::PendingConfirmation) {
            const bool ok = (m_ClipDoc.ConfirmDiscardAndProceed(outError) == LifecycleResult::Executed);
            if (ok) {
                RepairClipKeySelection();
                m_SelectedCurveKeyIndex = -1;
                m_ClipPreviewRev = 0;
                if (m_Mode == AnimationStudioMode::Clip) UpdateClipPreviewPose(m_PreviewTimeSeconds);
            } else {
                m_ClipDoc.CancelPendingAction();
            }
            return ok;
        }
        return !m_ClipDoc.IsDirty();
    }

    bool AnimationStudioPanel::SaveControllerDocument(std::string* outError) {
        std::string err;
        if (!m_ControllerDoc.Save(&err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        NotifyPublished(PathFromUtf8(m_ControllerDoc.GetFilePath()));
        m_StatusBanner = "Saved Controller: " + m_ControllerDoc.GetDefinition().Name;
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SaveControllerDocumentAs(const std::filesystem::path& path, std::string* outError) {
        std::string err;
        if (!m_ControllerDoc.SaveAs(PathToUtf8(path), &err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        AssetManager::GetOrCreateMetadata(path);
        NotifyPublished(path);
        m_StatusBanner = "Saved Controller As: " + PathToUtf8(path.filename());
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::DiscardControllerChanges(std::string* outError) {
        if (m_ControllerDoc.GetFilePath().empty()) {
            std::string skelRef;
            if (!m_SkeletonPath.empty() && !FileSystem::MakeAssetReference(m_SkeletonPath, skelRef)) {
                skelRef = PathToUtf8(m_SkeletonPath);
            }
            m_ControllerDoc = AnimatorEditorDocument{};
            m_ControllerDoc.NewController("NewController");
            if (!skelRef.empty()) m_ControllerDoc.SetControllerProperties("NewController", skelRef, m_RigSignature);
            m_ControllerCompiledRev = 0;
            return true;
        }
        if (m_ControllerDoc.Reload(outError) == LifecycleResult::PendingConfirmation) {
            const bool ok = (m_ControllerDoc.ConfirmDiscardAndProceed(outError) == LifecycleResult::Executed);
            if (ok) {
                RefreshControllerAfterUndoRedo();
            } else {
                m_ControllerDoc.CancelPendingAction();
            }
            return ok;
        }
        return !m_ControllerDoc.IsDirty();
    }

    bool AnimationStudioPanel::SaveRetargetDocument(std::string* outError) {
        std::string err;
        if (!m_RetargetDoc.Save(&err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        NotifyPublished(PathFromUtf8(m_RetargetDoc.GetFilePath()));
        m_StatusBanner = "Saved Retarget Profile: " + m_RetargetDoc.GetDefinition().Name;
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SaveRetargetDocumentAs(const std::filesystem::path& path, std::string* outError) {
        std::string err;
        if (!m_RetargetDoc.SaveAs(PathToUtf8(path), &err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        AssetManager::GetOrCreateMetadata(path);
        NotifyPublished(path);
        m_StatusBanner = "Saved Retarget Profile As: " + PathToUtf8(path.filename());
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::DiscardRetargetChanges(std::string* outError) {
        if (m_RetargetDoc.GetFilePath().empty()) {
            m_RetargetDoc = RetargetEditorDocument{};
            m_RetargetDoc.NewProfile("NewRetargetProfile");
            return true;
        }
        if (m_RetargetDoc.Reload(outError) == LifecycleResult::PendingConfirmation) {
            return m_RetargetDoc.ConfirmDiscardAndProceed(outError) == LifecycleResult::Executed;
        }
        return !m_RetargetDoc.IsDirty();
    }

    bool AnimationStudioPanel::SaveActiveDocument(std::string* outError) {
        switch (m_Mode) {
            case AnimationStudioMode::Clip:       return SaveClipDocument(outError);
            case AnimationStudioMode::Controller: return SaveControllerDocument(outError);
            case AnimationStudioMode::Retarget:   return SaveRetargetDocument(outError);
            case AnimationStudioMode::Rig:
            default:
                return SaveAllDocuments(outError);
        }
    }

    bool AnimationStudioPanel::SaveAllDocuments(std::string* outError) {
        if (IsClipDirty() && !SaveClipDocument(outError)) return false;
        if (IsControllerDirty() && !SaveControllerDocument(outError)) return false;
        if (IsRetargetDirty() && !SaveRetargetDocument(outError)) return false;
        return true;
    }

    bool AnimationStudioPanel::DiscardAllChanges(std::string* outError) {
        if (IsClipDirty() && !DiscardClipChanges(outError)) return false;
        if (IsControllerDirty() && !DiscardControllerChanges(outError)) return false;
        if (IsRetargetDirty() && !DiscardRetargetChanges(outError)) return false;
        return true;
    }

    void AnimationStudioPanel::RelocateCleanDocuments(const std::filesystem::path& oldAssets,
                                                     const std::filesystem::path& newAssets) {
        if (oldAssets == newAssets) return;
        const auto rebase = [&](const std::filesystem::path& path) {
            if (path.empty()) return path;
            std::error_code ec;
            const auto rel = std::filesystem::weakly_canonical(path, ec).lexically_relative(std::filesystem::weakly_canonical(oldAssets, ec));
            return (rel.empty() || rel.is_absolute() || *rel.begin() == "..") ? path : (newAssets / rel);
        };
        m_SkeletonPath = rebase(m_SkeletonPath);
        m_PreviewMeshPath = rebase(m_PreviewMeshPath);
        for (auto& p : m_CompatibleMeshPaths) p = rebase(p);
    }


} // namespace Kite
