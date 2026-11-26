#include <Axle/AnimationStudioPanel.hpp>
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/Components.hpp>
#include <Axle/EditorIcons.hpp>
#include <Axle/EditorTheme.hpp>
#include <Axle/EditorWidgets.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/ImGuiLayer.hpp>
#include <Axle/Path.hpp>
#include <Axle/PlatformUtils.hpp>
#include <Axle/RenderBackendPolicy.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/SceneExtraction.hpp>
#include <Axle/SceneRenderBridge.hpp>
#include <Axle/Window.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Axle {
namespace {

    bool ConfigureHeadlessPreviewTargets(
        std::shared_ptr<RHI::RHIViewTargets>& targets,
        uint32_t width,
        uint32_t height,
        const SceneRenderSettings& settings,
        const RenderVolumetricFog* authoredFog,
        const RenderDDGIProbeGrid* authoredDDGI) {
        const auto resolved = RenderBackendPolicy::FromDevice(RHI::RHIDevice::Get().GetCapabilities())
            .ResolveSettings(settings);
        const RenderVolumetricFog* activeFog = (resolved.EnableVolumetricFog && authoredFog && authoredFog->Enabled)
            ? authoredFog : nullptr;
        const auto effective = ViewTargetContract::ResolveEffectiveSettings(resolved, false, true, activeFog);
        ViewTargetContract::ViewTargetPolicyInput targetInput;
        targetInput.Width = width;
        targetInput.Height = height;
        targetInput.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        targetInput.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
        targetInput.EnableDepth = true;
        targetInput.OwnPrimary = true;
        targetInput.IsSubCapture = false;
        targetInput.WantsSubsurface = false;
        targetInput.VolumetricFog = activeFog;
        targetInput.DDGIProbeGrid = (effective.EnableDDGI && authoredDDGI && authoredDDGI->Enabled)
            ? authoredDDGI : nullptr;
        const RHI::RHIViewTargetDesc targetDesc = ViewTargetContract::BuildViewTargetDesc(effective, targetInput);
        if (!targets || !targets->IsValid() || targets->GetDesc() != targetDesc) {
            auto candidate = std::make_shared<RHI::RHIViewTargets>();
            if (!candidate->Configure(targetDesc)) {
                return false;
            }
            targets = std::move(candidate);
        }
        return true;
    }

    SceneRenderSettings BuildStudioPreviewSettings(const SceneRenderSettings& hostSettings,
                                                   bool hasHostSettings,
                                                   bool matchHost,
                                                   bool wireframe) {
        SceneRenderSettings s;
        if (matchHost && hasHostSettings) {
            s = hostSettings;
        }
        s.Wireframe = wireframe;
        s.EnableShadows = false;
        s.EnableSkybox = false;
        s.EnableSSR = false;
        s.EnablePlanarReflections = false;
        s.EnableGTAO = false;
        s.EnableContactShadows = false;
        s.EnableBloom = false;
        s.EnableVolumetricFog = false;
        s.EnableDDGI = false;
        s.EnableTAA = false;
        s.EnableSubsurfaceScattering = false;
        s.MSAASamples = 1;
        s.ClearColor = glm::vec4(0.08f, 0.10f, 0.13f, 1.0f);
        return s;
    }

    std::filesystem::path ResolveRefToAbsolute(const std::string& ref, const std::string& ownerPath) {
        if (ref.empty()) return {};
        const std::string resolved = ResolveAnimationReference(ref, ownerPath);
        if (!resolved.empty()) return PathFromUtf8(resolved);
        return FileSystem::ResolveAssetPath(PathFromUtf8(ref));
    }

    std::shared_ptr<AnimationClip> BuildRuntimeClipFromDef(const AnimationClipDefinition& def,
                                                           const std::shared_ptr<const Skeleton>& skeleton) {
        auto clip = std::make_shared<AnimationClip>(
            def.Name.empty() ? "PreviewClip" : def.Name,
            std::max(0.001f, def.Duration),
            def.FrameRate > 0.0f ? def.FrameRate : 30.0f);
        for (const auto& ch : def.Channels) {
            clip->AddChannel(ch);
        }
        clip->SetEvents(def.Events);
        clip->SetSyncMarkers(def.SyncMarkers);
        clip->SetRootMotion(def.RootMotion);
        clip->SetCurves(def.Curves);
        std::vector<std::string> errs;
        clip->RebuildDerivedData(skeleton.get(), &errs);
        return clip;
    }

    void AppendWireAABB(std::vector<RenderDebugLine>& outLines,
                        const glm::mat4& xform,
                        const glm::vec3& bMin,
                        const glm::vec3& bMax,
                        const glm::vec4& color) {
        const glm::vec3 c[8] = {
            glm::vec3(bMin.x, bMin.y, bMin.z),
            glm::vec3(bMax.x, bMin.y, bMin.z),
            glm::vec3(bMax.x, bMax.y, bMin.z),
            glm::vec3(bMin.x, bMax.y, bMin.z),
            glm::vec3(bMin.x, bMin.y, bMax.z),
            glm::vec3(bMax.x, bMin.y, bMax.z),
            glm::vec3(bMax.x, bMax.y, bMax.z),
            glm::vec3(bMin.x, bMax.y, bMax.z)
        };
        glm::vec3 w[8];
        for (int i = 0; i < 8; ++i) {
            w[i] = glm::vec3(xform * glm::vec4(c[i], 1.0f));
        }
        static constexpr int kEdges[12][2] = {
            {0,1},{1,2},{2,3},{3,0},
            {4,5},{5,6},{6,7},{7,4},
            {0,4},{1,5},{2,6},{3,7}
        };
        for (const auto& e : kEdges) {
            outLines.push_back({ nullptr, w[e[0]], w[e[1]], color });
        }
    }

} // namespace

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
        if (Window::HasActiveContext() && !RHI::RHIDevice::Get().IsNativeReady() && !m_PreviewFramebuffer) {
            FramebufferSpecification spec;
            spec.Width = std::max(1u, m_PreviewWidth);
            spec.Height = std::max(1u, m_PreviewHeight);
            m_PreviewFramebuffer = Framebuffer::Create(spec);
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
        if (m_SourcePreviewFramebuffer) {
            auto release = [fbo = std::move(m_SourcePreviewFramebuffer)] {};
            if (m_DeferredRelease) m_DeferredRelease(std::move(release));
            else release();
        }
    }

    bool AnimationStudioPanel::IsSourcePreviewAllocated() const noexcept {
        return m_SourcePreviewScene != nullptr ||
               m_SourcePreviewRHIViewport != nullptr ||
               m_SourceHeadlessPreviewTargets != nullptr ||
               m_SourcePreviewFramebuffer != nullptr;
    }

    void AnimationStudioPanel::ShutdownPreviewScene() {
        ReleaseSourcePreviewResources();
        m_PreviewActor = {};
        m_PreviewKeyLight = {};
        m_PreviewFillLight = {};
        m_PreviewPedestal = {};
        if (m_PreviewScene) {
            m_PreviewScene->Clear();
            m_PreviewScene.reset();
        }
        m_PreviewControllerAnimator.reset();
        m_LastValidProgram.reset();
        m_CompiledPreviewClip.reset();
    }

    void AnimationStudioPanel::Shutdown() {
        ShutdownPreviewScene();
        if (m_PreviewRHIViewport) {
            m_PreviewRHIViewport->Shutdown();
            m_PreviewRHIViewport.reset();
        }
        m_HeadlessPreviewTargets.reset();
        if (m_PreviewFramebuffer) {
            auto release = [fbo = std::move(m_PreviewFramebuffer)] {};
            if (m_DeferredRelease) m_DeferredRelease(std::move(release));
            else release();
        }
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
            m_Mode = AnimationStudioMode::Retarget;
        }
    }

    void AnimationStudioPanel::ResetToUntitled() {
        m_SkeletonPath.clear();
        m_SkeletonDef = {};
        m_Skeleton.reset();
        m_RigSignature.clear();
        m_PreviewMeshPath.clear();
        m_CompatibleMeshPaths.clear();
        m_SelectedBoneName.clear();
        m_ClipDoc.NewClip("NewClip");
        m_ControllerDoc.NewController("NewController");
        m_RetargetDoc.NewProfile("NewRetargetProfile");
        m_CompiledPreviewClip.reset();
        m_LastValidProgram.reset();
        m_PreviewControllerAnimator.reset();
        m_ControllerErrors.clear();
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

        const bool changedRig = !PathsReferToSameFile(m_SkeletonPath, resolvedSkelPath);
        m_SkeletonPath = resolvedSkelPath;
        m_SkeletonDef = std::move(def);
        m_Skeleton = std::move(skel);
        m_RigSignature = m_SkeletonDef.CompatibilitySignature;
        if (changedRig) {
            m_PreviewMeshPath.clear();
            m_SelectedBoneName.clear();
        }
        DiscoverCompatiblePreviewMeshes();
        if (m_PreviewMeshPath.empty() && !m_CompatibleMeshPaths.empty()) {
            m_PreviewMeshPath = m_CompatibleMeshPaths.front();
        }
        m_PreviewSceneDirty = true;
        m_PreviewCameraReset = true;
    }

    void AnimationStudioPanel::DiscoverCompatiblePreviewMeshes() {
        m_CompatibleMeshPaths.clear();
        const std::filesystem::path assetRoot = FileSystem::GetAssetDirectory();
        std::vector<std::filesystem::path> scanRoots;
        if (!assetRoot.empty()) scanRoots.push_back(assetRoot);
        if (!m_SkeletonPath.empty()) {
            const auto skelDir = m_SkeletonPath.parent_path();
            if (!skelDir.empty() && skelDir != assetRoot) scanRoots.push_back(skelDir);
        }

        std::error_code ec;
        for (const auto& root : scanRoots) {
            if (!std::filesystem::exists(root, ec)) continue;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, ec)) {
                if (ec || !entry.is_regular_file(ec)) continue;
                if (entry.path().extension() != ".axleasset") continue;
                if (AssetDSL::PeekAssetKindFromFile(PathToUtf8(entry.path())) != AssetKind::SkeletalMesh) continue;

                SkeletalMeshDefinition meshDef;
                if (!AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(entry.path()), meshDef)) continue;
                const auto meshSkelPath = ResolveRefToAbsolute(meshDef.SkeletonRef, PathToUtf8(entry.path()));
                if (!m_SkeletonPath.empty() && PathsReferToSameFile(meshSkelPath, m_SkeletonPath)) {
                    const bool dup = std::any_of(m_CompatibleMeshPaths.begin(), m_CompatibleMeshPaths.end(), [&](const auto& existing) {
                        return PathsReferToSameFile(existing, entry.path());
                    });
                    if (!dup) m_CompatibleMeshPaths.push_back(entry.path());
                }
            }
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
                if (!m_CompatibleMeshPaths.empty()) {
                    m_PreviewMeshPath = m_CompatibleMeshPaths.front();
                } else {
                    m_PreviewMeshPath.clear();
                }
                SetMode(AnimationStudioMode::Rig);
                m_PreviewSceneDirty = true;
                m_PreviewCameraReset = true;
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
                const bool alreadyListed = std::any_of(m_CompatibleMeshPaths.begin(), m_CompatibleMeshPaths.end(), [&](const auto& p) {
                    return PathsReferToSameFile(p, resolved);
                });
                if (!alreadyListed) m_CompatibleMeshPaths.push_back(resolved);
                SetMode(AnimationStudioMode::Rig);
                m_PreviewSceneDirty = true;
                m_PreviewCameraReset = true;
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
                LoadRigFromReference(m_ClipDoc.GetDefinition().SkeletonRef, resolvedStr);
                m_ClipPreviewRev = 0;
                m_PreviewTimeSeconds = 0.0f;
                SetMode(AnimationStudioMode::Clip);
                m_PreviewSceneDirty = true;
                RebuildPreviewScene();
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
                LoadRigFromReference(m_ControllerDoc.GetDefinition().SkeletonRef, resolvedStr);
                m_ControllerCompiledRev = 0;
                SetMode(AnimationStudioMode::Controller);
                m_PreviewSceneDirty = true;
                RebuildPreviewScene();
                RecompileControllerForPreview();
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
                const auto& def = m_RetargetDoc.GetDefinition();
                LoadRigFromReference(def.TargetSkeletonRef, resolvedStr);
                if (!def.SourceSkeletonRef.empty()) {
                    m_SourceSkeletonPath = ResolveRefToAbsolute(def.SourceSkeletonRef, resolvedStr);
                    if (!m_SourceSkeletonPath.empty()) {
                        if (AnimationAssetCodec::LoadSkeleton(PathToUtf8(m_SourceSkeletonPath), m_SourceSkeletonDef)) {
                            m_SourceSkeleton = BuildAnimationSkeleton(m_SourceSkeletonDef);
                        }
                    }
                }
                SetMode(AnimationStudioMode::Retarget);
                m_PreviewSceneDirty = true;
                m_StatusBanner = "Opened Retarget Profile: " + m_RetargetDoc.GetDefinition().Name;
                return true;
            }
            default:
                return false;
        }
    }

    void AnimationStudioPanel::SetPreviewMeshPath(const std::filesystem::path& meshPath) {
        m_PreviewMeshPath = meshPath;
        m_PreviewSceneDirty = true;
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
        if (m_ClipDoc.GetFilePath().empty()) {
            std::string skelRef;
            if (!m_SkeletonPath.empty() && !FileSystem::MakeAssetReference(m_SkeletonPath, skelRef)) {
                skelRef = PathToUtf8(m_SkeletonPath);
            }
            m_ClipDoc = AnimationEditorDocument{};
            m_ClipDoc.NewClip("NewClip");
            if (!skelRef.empty()) m_ClipDoc.SetClipProperties("NewClip", 1.0f, 30.0f, skelRef, m_RigSignature);
            m_ClipPreviewRev = 0;
            return true;
        }
        if (m_ClipDoc.Reload(outError) == LifecycleResult::PendingConfirmation) {
            return m_ClipDoc.ConfirmDiscardAndProceed(outError) == LifecycleResult::Executed;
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
            return m_ControllerDoc.ConfirmDiscardAndProceed(outError) == LifecycleResult::Executed;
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

    void AnimationStudioPanel::SetPlaybackSpeed(float speed) {
        m_PlaybackSpeed = std::clamp(speed, 0.0f, 8.0f);
    }

    void AnimationStudioPanel::SetPreviewTimeSeconds(float timeSeconds) {
        const float duration = std::max(0.001f, m_ClipDoc.GetDefinition().Duration);
        if (m_Looping) {
            float wrapped = std::fmod(timeSeconds, duration);
            if (wrapped < 0.0f) wrapped += duration;
            m_PreviewTimeSeconds = wrapped;
        } else {
            m_PreviewTimeSeconds = std::clamp(timeSeconds, 0.0f, duration);
        }
        if (m_Mode == AnimationStudioMode::Clip) {
            UpdateClipPreviewPose(m_PreviewTimeSeconds);
        }
    }

    void AnimationStudioPanel::StepFrame(int deltaFrames) {
        const float fps = m_ClipDoc.GetDefinition().FrameRate > 0.0f ? m_ClipDoc.GetDefinition().FrameRate : 30.0f;
        const float dt = static_cast<float>(deltaFrames) / fps;
        if (m_Mode == AnimationStudioMode::Controller) {
            m_Playing = false;
            AdvancePreviewPose(std::max(0.0f, dt));
        } else {
            m_Playing = false;
            SetPreviewTimeSeconds(m_PreviewTimeSeconds + dt);
        }
    }

    void AnimationStudioPanel::ResetPreviewPose() {
        m_PreviewTimeSeconds = 0.0f;
        m_Playing = false;
        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                ac.AnimatorInstance->Reset();
                ac.AnimatorInstance->Update(0.0f);
            }
            ac.HasPresentationHistory = false;
        }
        if (m_Mode == AnimationStudioMode::Clip) {
            UpdateClipPreviewPose(0.0f);
        }
    }

    void AnimationStudioPanel::ResetPreviewCamera() {
        m_CameraYaw = 35.0f;
        m_CameraPitch = 18.0f;
        m_CameraZoom = 1.0f;
        m_CameraPanOffset = glm::vec3(0.0f);
        m_PreviewCameraReset = true;
    }

    void AnimationStudioPanel::FocusPreviewBounds() {
        if (m_PreviewActor && m_PreviewActor.HasComponent<SkeletalMeshComponent>()) {
            const auto& skm = m_PreviewActor.GetComponent<SkeletalMeshComponent>();
            if (skm.Mesh) {
                const glm::vec3 bMin = skm.Mesh->GetBoundsMin();
                const glm::vec3 bMax = skm.Mesh->GetBoundsMax();
                m_PreviewFocusCenter = 0.5f * (bMin + bMax);
                m_PreviewFocusRadius = std::max(0.5f, glm::length(bMax - bMin) * 0.5f);
                m_CameraPanOffset = glm::vec3(0.0f);
                m_CameraZoom = 1.0f;
                return;
            }
        }
        m_PreviewFocusCenter = glm::vec3(0.0f, 0.9f, 0.0f);
        m_PreviewFocusRadius = 1.6f;
        m_CameraPanOffset = glm::vec3(0.0f);
        m_CameraZoom = 1.0f;
    }

    void AnimationStudioPanel::SetPreviewSize(uint32_t width, uint32_t height) {
        m_PreviewWidth = std::max(32u, width);
        m_PreviewHeight = std::max(32u, height);
    }

    void AnimationStudioPanel::SyncPreviewLighting(Scene& targetScene) {
        Entity fill = targetScene.CreateEntity("StudioFillLight");
        auto& dlc2 = fill.AddComponent<DirectionalLightComponent>();
        dlc2.Azimuth = 225.0f;
        dlc2.Elevation = 30.0f;
        dlc2.Color = glm::vec3(0.85f, 0.90f, 1.0f);
        dlc2.Intensity = 0.5f;
        dlc2.AmbientIntensity = 0.05f;
        dlc2.CastShadows = false;

        Entity key = targetScene.CreateEntity("StudioKeyLight");
        auto& dlc1 = key.AddComponent<DirectionalLightComponent>();
        dlc1.Azimuth = 45.0f;
        dlc1.Elevation = 50.0f;
        dlc1.Color = glm::vec3(1.0f);
        dlc1.Intensity = 1.4f;
        dlc1.AmbientIntensity = 0.35f;
        dlc1.CastShadows = false;

        m_PreviewFillLight = fill;
        m_PreviewKeyLight = key;
    }

    void AnimationStudioPanel::RebuildPreviewScene() {
        m_PreviewActor = {};
        m_PreviewKeyLight = {};
        m_PreviewFillLight = {};
        m_PreviewPedestal = {};

        m_PreviewScene = std::make_shared<Scene>();
        SyncPreviewLighting(*m_PreviewScene);

        if (m_ShowPedestal) {
            m_PreviewPedestal = m_PreviewScene->CreateEntity("StudioPedestal");
            auto& tc = m_PreviewPedestal.GetComponent<TransformComponent>();
            tc.Translation = glm::vec3(0.0f, -0.01f, 0.0f);
            tc.Scale = glm::vec3(5.0f, 1.0f, 5.0f);
            auto& mc = m_PreviewPedestal.AddComponent<MeshInstance3D>();
            mc.AssetPath = "builtin://plane";
            mc.PatternMode = 1;
            mc.TileScale = 4.0f;
            mc.Color1 = glm::vec4(0.14f, 0.16f, 0.20f, 1.0f);
            mc.Color2 = glm::vec4(0.09f, 0.11f, 0.14f, 1.0f);
        }

        m_PreviewActor = m_PreviewScene->CreateEntity("StudioCharacter");
        auto& skm = m_PreviewActor.AddComponent<SkeletalMeshComponent>();
        if (!m_PreviewMeshPath.empty()) {
            std::string ref;
            if (!FileSystem::MakeAssetReference(m_PreviewMeshPath, ref)) {
                ref = PathToUtf8(m_PreviewMeshPath);
            }
            skm.AssetPath = ref;
        }
        if (!m_SkeletonPath.empty()) {
            std::string skelRef;
            if (!FileSystem::MakeAssetReference(m_SkeletonPath, skelRef)) {
                skelRef = PathToUtf8(m_SkeletonPath);
            }
            skm.SkeletonPath = skelRef;
        }

        auto& ac = m_PreviewActor.AddComponent<AnimatorComponent>();
        ac.Playing = false;
        ac.ApplyRootMotion = false;          // Studio transport never drives root motion into Edit/Play scenes.
        ac.AllowSceneEventDispatch = false;  // Studio transport never dispatches SceneEventBus gameplay events.

        ResolveAnimationBinding(&skm, &ac, !m_PreviewMeshPath.empty() ? PathToUtf8(m_PreviewMeshPath) : PathToUtf8(m_SkeletonPath));

        m_PreviewScene->UpdateWorldTransforms();
        if (m_PreviewCameraReset) {
            FocusPreviewBounds();
            m_PreviewCameraReset = false;
        }
        m_PreviewSceneDirty = false;
    }

    void AnimationStudioPanel::UpdateClipPreviewPose(float timeSeconds) {
        if (!m_Skeleton || !m_PreviewScene || !m_PreviewActor) return;
        const auto& def = m_ClipDoc.GetDefinition();
        if (!m_CompiledPreviewClip || m_ClipPreviewRev != m_ClipDoc.GetCurrentRevision()) {
            m_CompiledPreviewClip = BuildRuntimeClipFromDef(def, m_Skeleton);
            m_ClipPreviewRev = m_ClipDoc.GetCurrentRevision();
        }

        std::string skelRef;
        if (!m_SkeletonPath.empty() && !FileSystem::MakeAssetReference(m_SkeletonPath, skelRef)) {
            skelRef = PathToUtf8(m_SkeletonPath);
        }
        AnimatorControllerDefinition singleCtrl;
        singleCtrl.SchemaVersion = 1;
        singleCtrl.Id = "studio_clip_preview_ctrl";
        singleCtrl.Name = "StudioClipPreview";
        singleCtrl.SkeletonRef = skelRef;
        singleCtrl.CompatibilitySignature = m_SkeletonDef.CompatibilitySignature;

        StateDefinition st;
        st.Id = "studio_clip_state";
        st.Name = "PreviewClip";
        st.NodeType = AnimationNodeType::Clip;
        st.MotionAssetRef = "__studio_preview_clip__";
        st.SpeedMultiplier = 1.0f;
        st.Loop = m_Looping;
        singleCtrl.EntryStateId = st.Id;
        singleCtrl.States.push_back(st);

        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips;
        clips["__studio_preview_clip__"] = m_CompiledPreviewClip;
        std::string diag;
        auto program = CompiledControllerProgram::Compile(singleCtrl, m_Skeleton, clips, &diag);
        if (!program) return;

        auto sm = std::make_shared<AnimationStateMachine>("StudioClipSM");
        sm->BindCompiledProgram(program);
        auto anim = std::make_shared<Animator>(m_Skeleton);
        anim->SetStateMachine(sm);
        anim->Reset();
        anim->Update(std::max(0.0f, timeSeconds));

        auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
        ac.AllowSceneEventDispatch = false;
        ac.ApplyRootMotion = false;
        ac.HasPresentationHistory = false;
        ac.AnimatorInstance = std::move(anim);
    }

    void AnimationStudioPanel::RecompileControllerForPreview() {
        m_ControllerErrors.clear();
        const auto& def = m_ControllerDoc.GetDefinition();
        m_ControllerCompiledRev = m_ControllerDoc.GetCurrentRevision();

        std::vector<std::string> errs;
        if (!def.Validate(&errs)) {
            m_ControllerErrors = std::move(errs);
            return; // Keep last valid program active in preview.
        }
        std::string compileDiag;
        const std::string ownerPath = !m_ControllerDoc.GetFilePath().empty()
            ? m_ControllerDoc.GetFilePath()
            : PathToUtf8(m_SkeletonPath);
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(def, m_Skeleton, ownerPath, &compileDiag);
        if (!sm || !sm->GetCompiledProgram()) {
            m_ControllerErrors.push_back(compileDiag.empty() ? "Controller compilation failed" : compileDiag);
            return; // Retain last valid CompiledControllerProgram.
        }

        m_LastValidProgram = sm->GetCompiledProgram();
        m_PreviewControllerAnimator = std::make_shared<Animator>(m_Skeleton);
        m_PreviewControllerAnimator->SetStateMachine(sm);
        m_PreviewControllerAnimator->Reset();
        m_PreviewControllerAnimator->Update(0.0f);

        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            ac.AllowSceneEventDispatch = false;
            ac.ApplyRootMotion = false;
            ac.HasPresentationHistory = false;
            ac.AnimatorInstance = m_PreviewControllerAnimator;
        }
    }

    void AnimationStudioPanel::AdvancePreviewPose(float dt) {
        if (!m_PreviewScene || !m_PreviewActor) return;
        auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
        ac.AllowSceneEventDispatch = false;
        ac.ApplyRootMotion = false;

        if (m_Mode == AnimationStudioMode::Clip) {
            if (m_Playing && dt > 0.0f) {
                SetPreviewTimeSeconds(m_PreviewTimeSeconds + dt * m_PlaybackSpeed);
            } else {
                UpdateClipPreviewPose(m_PreviewTimeSeconds);
            }
        } else if (m_Mode == AnimationStudioMode::Controller) {
            if (m_ControllerCompiledRev != m_ControllerDoc.GetCurrentRevision()) {
                RecompileControllerForPreview();
            }
            if (m_PreviewControllerAnimator) {
                ac.AnimatorInstance = m_PreviewControllerAnimator;
                if (m_Playing && dt > 0.0f) {
                    m_PreviewControllerAnimator->Update(dt * m_PlaybackSpeed);
                }
            }
        } else if (m_Mode == AnimationStudioMode::Rig) {
            if (ac.AnimatorInstance) {
                ac.AnimatorInstance->Reset();
                ac.AnimatorInstance->Update(0.0f);
            }
        }
    }

    void AnimationStudioPanel::EnsurePrimaryPreviewTargets(uint32_t width, uint32_t height) {
        m_PreviewWidth = std::max(32u, width);
        m_PreviewHeight = std::max(32u, height);
        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (m_ImGuiLayer) {
                if (!m_PreviewRHIViewport) {
                    InitRHI(m_ImGuiLayer);
                } else if (m_PreviewRHIViewport->GetWidth() != m_PreviewWidth ||
                           m_PreviewRHIViewport->GetHeight() != m_PreviewHeight) {
                    m_PreviewRHIViewport->Resize(m_PreviewWidth, m_PreviewHeight);
                }
            } else {
                const auto settings = BuildStudioPreviewSettings(m_HostRenderSettings, m_HasHostRenderSettings, m_MatchSceneRenderPolicy, m_Wireframe);
                const auto authoredFog = m_PreviewScene ? ExtractVolumetricFog(*m_PreviewScene) : std::nullopt;
                const auto authoredDDGI = m_PreviewScene ? ExtractDDGIProbeGrid(*m_PreviewScene) : std::nullopt;
                ConfigureHeadlessPreviewTargets(
                    m_HeadlessPreviewTargets, m_PreviewWidth, m_PreviewHeight, settings,
                    authoredFog ? &*authoredFog : nullptr, authoredDDGI ? &*authoredDDGI : nullptr);
            }
        } else if (Window::HasActiveContext()) {
            if (!m_PreviewFramebuffer ||
                m_PreviewFramebuffer->GetSpecification().Width != m_PreviewWidth ||
                m_PreviewFramebuffer->GetSpecification().Height != m_PreviewHeight) {
                FramebufferSpecification spec;
                spec.Width = m_PreviewWidth;
                spec.Height = m_PreviewHeight;
                m_PreviewFramebuffer = Framebuffer::Create(spec);
            }
        }
    }

    void AnimationStudioPanel::EnsureSourcePreviewTargets(uint32_t width, uint32_t height) {
        m_SourcePreviewWidth = std::max(32u, width);
        m_SourcePreviewHeight = std::max(32u, height);
        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (m_ImGuiLayer) {
                if (!m_SourcePreviewRHIViewport) {
                    m_SourcePreviewRHIViewport = std::make_unique<RHIViewportDescriptor>();
                    RHIViewportDesc desc;
                    desc.Width = m_SourcePreviewWidth;
                    desc.Height = m_SourcePreviewHeight;
                    desc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
                    desc.EnableDepth = true;
                    desc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
                    desc.DebugName = "AnimationStudioSourcePreview";
                    m_SourcePreviewRHIViewport->Init(m_ImGuiLayer, desc);
                } else if (m_SourcePreviewRHIViewport->GetWidth() != m_SourcePreviewWidth ||
                           m_SourcePreviewRHIViewport->GetHeight() != m_SourcePreviewHeight) {
                    m_SourcePreviewRHIViewport->Resize(m_SourcePreviewWidth, m_SourcePreviewHeight);
                }
            } else {
                const auto settings = BuildStudioPreviewSettings(m_HostRenderSettings, m_HasHostRenderSettings, m_MatchSceneRenderPolicy, m_Wireframe);
                ConfigureHeadlessPreviewTargets(
                    m_SourceHeadlessPreviewTargets, m_SourcePreviewWidth, m_SourcePreviewHeight, settings, nullptr, nullptr);
            }
        } else if (Window::HasActiveContext()) {
            if (!m_SourcePreviewFramebuffer ||
                m_SourcePreviewFramebuffer->GetSpecification().Width != m_SourcePreviewWidth ||
                m_SourcePreviewFramebuffer->GetSpecification().Height != m_SourcePreviewHeight) {
                FramebufferSpecification spec;
                spec.Width = m_SourcePreviewWidth;
                spec.Height = m_SourcePreviewHeight;
                m_SourcePreviewFramebuffer = Framebuffer::Create(spec);
            }
        }
    }

    PerspectiveCamera AnimationStudioPanel::BuildPreviewCamera(float aspect,
                                                                   const glm::vec3& center,
                                                                   float radius) const {
        const float distance = std::max(0.6f, radius * 2.5f) * m_CameraZoom;
        const float radYaw = glm::radians(m_CameraYaw);
        const float radPitch = glm::radians(m_CameraPitch);
        const glm::vec3 target = center + m_CameraPanOffset;
        glm::vec3 eye;
        eye.x = target.x + distance * std::cos(radPitch) * std::sin(radYaw);
        eye.y = target.y + distance * std::sin(radPitch);
        eye.z = target.z + distance * std::cos(radPitch) * std::cos(radYaw);

        PerspectiveCamera cam(45.0f, std::max(0.05f, aspect), 0.05f, 200.0f);
        cam.SetViewMatrix(glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f)), eye);
        return cam;
    }

    void AnimationStudioPanel::ComputePreviewDebugLines(std::vector<RenderDebugLine>& outLines) const {
        if (!m_PreviewScene || !m_PreviewActor) return;
        std::shared_ptr<const Skeleton> skel = m_Skeleton;
        std::vector<glm::mat4> globals;
        if (m_PreviewActor.HasComponent<AnimatorComponent>()) {
            const auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                if (!skel) skel = ac.AnimatorInstance->GetSkeleton();
                globals = ac.AnimatorInstance->GetGlobalMatrices();
            }
        }
        if (!skel) return;
        if (globals.size() != skel->GetBoneCount()) {
            skel->ComputeBindPoseGlobalTransforms(globals);
        }

        const glm::mat4 worldMat = m_PreviewScene->GetWorldTransform(m_PreviewActor);
        if (m_ShowBones) {
            const auto& bones = skel->GetBones();
            for (size_t i = 0; i < bones.size() && i < globals.size(); ++i) {
                const int parentIdx = bones[i].ParentID;
                if (parentIdx < 0 || parentIdx >= static_cast<int>(globals.size())) continue;
                const glm::vec3 p0 = glm::vec3(worldMat * globals[parentIdx][3]);
                const glm::vec3 p1 = glm::vec3(worldMat * globals[i][3]);
                const bool selected = (!m_SelectedBoneName.empty() && bones[i].Name == m_SelectedBoneName);
                const glm::vec4 col = selected ? glm::vec4(1.0f, 0.85f, 0.20f, 1.0f) : glm::vec4(0.25f, 0.85f, 0.95f, 1.0f);
                outLines.push_back({ nullptr, p0, p1, col });
            }
        }
        if (m_ShowInfluenceAABBs && m_PreviewActor.HasComponent<SkeletalMeshComponent>()) {
            const auto& skm = m_PreviewActor.GetComponent<SkeletalMeshComponent>();
            if (skm.Mesh) {
                const auto bounds = skm.Mesh->GetJointBounds();
                const auto& bones = skel->GetBones();
                for (size_t i = 0; i < bounds.size() && i < globals.size() && i < bones.size(); ++i) {
                    if (!bounds[i].Valid) continue;
                    const bool selected = (!m_SelectedBoneName.empty() && bones[i].Name == m_SelectedBoneName);
                    if (!selected && !m_ShowInfluenceAABBs) continue;
                    const glm::vec4 col = selected ? glm::vec4(1.0f, 0.55f, 0.15f, 1.0f) : glm::vec4(0.45f, 0.70f, 0.35f, 0.7f);
                    AppendWireAABB(outLines, worldMat * globals[i], bounds[i].Min, bounds[i].Max, col);
                }
            }
        }
    }

    bool AnimationStudioPanel::RenderPreviewToTarget() {
        if (m_PreviewSceneDirty || !m_PreviewScene) {
            RebuildPreviewScene();
        }
        if (!m_PreviewScene) {
            m_PreviewDiagnostic = "Preview scene unavailable";
            return false;
        }

        const float dt = ImGui::GetCurrentContext() ? std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f) : 0.0f;
        AdvancePreviewPose(m_Playing ? dt : 0.0f);

        const float aspect = (m_PreviewHeight > 0)
            ? (static_cast<float>(m_PreviewWidth) / static_cast<float>(m_PreviewHeight))
            : 1.0f;
        const PerspectiveCamera camera = BuildPreviewCamera(aspect, m_PreviewFocusCenter, m_PreviewFocusRadius);
        const SceneRenderSettings settings = BuildStudioPreviewSettings(
            m_HostRenderSettings, m_HasHostRenderSettings, m_MatchSceneRenderPolicy, m_Wireframe);

        EnsurePrimaryPreviewTargets(m_PreviewWidth, m_PreviewHeight);

        ViewRequest request;
        request.Kind = RenderViewKind::AssetPreview;
        request.Width = m_PreviewWidth;
        request.Height = m_PreviewHeight;
        request.Camera = camera;
        request.CameraCut = true;
        request.DeltaTime = dt > 0.0f ? dt : (1.0f / 60.0f);
        request.Settings = settings;
        request.Name = "AnimationStudioPreview";
        ComputePreviewDebugLines(request.ExtraDebugLines);

        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid()) {
                if (!m_PreviewRHIViewport->SetRenderOptions(settings, nullptr, nullptr, false)) {
                    m_PreviewDiagnostic = "Animation preview viewport target configuration failed";
                    return false;
                }
                request.ColorTarget = m_PreviewRHIViewport->GetColorTexture();
                request.DepthTarget = m_PreviewRHIViewport->GetDepthTexture();
                request.ViewTargets = m_PreviewRHIViewport->GetTargets();
            } else if (m_HeadlessPreviewTargets && m_HeadlessPreviewTargets->IsValid()) {
                request.ColorTarget = m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Color);
                request.DepthTarget = m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Depth);
                request.ViewTargets = m_HeadlessPreviewTargets;
            } else {
                m_PreviewDiagnostic = "Animation preview RHI target unavailable";
                return false;
            }
        } else if (m_PreviewFramebuffer) {
            request.GLTargetFBO = m_PreviewFramebuffer;
        } else {
            m_PreviewDiagnostic = "No GPU rendering context available";
            return false;
        }

        m_LastPreviewResult = RenderService::Get().RenderView(*m_PreviewScene, request);
        m_PreviewDiagnostic = m_LastPreviewResult.ErrorMessage;
        if (m_LastPreviewResult.Success) {
            ++m_PreviewRenderCount;
        }
        return m_LastPreviewResult.Success;
    }

    bool AnimationStudioPanel::RenderSourcePreviewToTarget() {
        if (m_Mode != AnimationStudioMode::Retarget) {
            return false;
        }
        if (!m_SourcePreviewScene) {
            m_SourcePreviewScene = std::make_shared<Scene>();
            SyncPreviewLighting(*m_SourcePreviewScene);
            m_SourcePreviewActor = m_SourcePreviewScene->CreateEntity("SourceRetargetCharacter");
            if (!m_SourceMeshPath.empty()) {
                auto& skm = m_SourcePreviewActor.AddComponent<SkeletalMeshComponent>();
                skm.AssetPath = PathToUtf8(m_SourceMeshPath);
                ResolveAnimationBinding(&skm, nullptr, PathToUtf8(m_SourceMeshPath));
            }
            m_SourcePreviewScene->UpdateWorldTransforms();
        }

        EnsureSourcePreviewTargets(m_SourcePreviewWidth, m_SourcePreviewHeight);
        const float aspect = static_cast<float>(m_SourcePreviewWidth) / static_cast<float>(std::max(1u, m_SourcePreviewHeight));
        const SceneRenderSettings settings = BuildStudioPreviewSettings(
            m_HostRenderSettings, m_HasHostRenderSettings, m_MatchSceneRenderPolicy, m_Wireframe);

        ViewRequest request;
        request.Kind = RenderViewKind::AssetPreview;
        request.Width = m_SourcePreviewWidth;
        request.Height = m_SourcePreviewHeight;
        request.Camera = BuildPreviewCamera(aspect, glm::vec3(0.0f, 0.9f, 0.0f), 1.6f);
        request.CameraCut = true;
        request.Settings = settings;
        request.Name = "AnimationStudioSourcePreview";

        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (m_SourcePreviewRHIViewport && m_SourcePreviewRHIViewport->IsValid()) {
                if (!m_SourcePreviewRHIViewport->SetRenderOptions(settings, nullptr, nullptr, false)) return false;
                request.ColorTarget = m_SourcePreviewRHIViewport->GetColorTexture();
                request.DepthTarget = m_SourcePreviewRHIViewport->GetDepthTexture();
                request.ViewTargets = m_SourcePreviewRHIViewport->GetTargets();
            } else if (m_SourceHeadlessPreviewTargets && m_SourceHeadlessPreviewTargets->IsValid()) {
                request.ColorTarget = m_SourceHeadlessPreviewTargets->Get(RHI::RHIViewTarget::Color);
                request.DepthTarget = m_SourceHeadlessPreviewTargets->Get(RHI::RHIViewTarget::Depth);
                request.ViewTargets = m_SourceHeadlessPreviewTargets;
            } else {
                return false;
            }
        } else if (m_SourcePreviewFramebuffer) {
            request.GLTargetFBO = m_SourcePreviewFramebuffer;
        } else {
            return false;
        }

        const RenderResult res = RenderService::Get().RenderView(*m_SourcePreviewScene, request);
        return res.Success;
    }

    RHI::RHITexture* AnimationStudioPanel::GetPreviewColorTexture() const {
        if (m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid()) {
            return m_PreviewRHIViewport->GetColorTexture();
        }
        if (m_HeadlessPreviewTargets && m_HeadlessPreviewTargets->IsValid()) {
            return m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Color);
        }
        return nullptr;
    }

    std::vector<glm::mat4> AnimationStudioPanel::GetPreviewSkinningMatrices() const {
        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            const auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                return ac.AnimatorInstance->GetSkinningMatrices();
            }
        }
        return {};
    }

    bool AnimationStudioPanel::GetPreviewPose(AnimationPose& outPose) const {
        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            const auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                outPose = ac.AnimatorInstance->GetCurrentPose();
                return true;
            }
        }
        return false;
    }

    void AnimationStudioPanel::RenderToolbar() {
        ImGui::BeginGroup();

        // Shared Rig Context Pill
        std::string rigLabel = m_Skeleton ? (m_SkeletonDef.Name + " (" + std::to_string(m_Skeleton->GetBoneCount()) + " joints)") : "No Rig Loaded";
        EditorWidgets::CategoryBadge(rigLabel.c_str(), EditorTheme::CatAnimation, false);
        ImGui::SameLine();

        // Active Document Undo / Redo / Save / Save All
        bool canUndo = false;
        bool canRedo = false;
        bool activeDirty = false;
        if (m_Mode == AnimationStudioMode::Clip) {
            canUndo = m_ClipDoc.CanUndo();
            canRedo = m_ClipDoc.CanRedo();
            activeDirty = m_ClipDoc.IsDirty();
        } else if (m_Mode == AnimationStudioMode::Controller) {
            canUndo = m_ControllerDoc.CanUndo();
            canRedo = m_ControllerDoc.CanRedo();
            activeDirty = m_ControllerDoc.IsDirty();
        } else if (m_Mode == AnimationStudioMode::Retarget) {
            canUndo = m_RetargetDoc.CanUndo();
            canRedo = m_RetargetDoc.CanRedo();
            activeDirty = m_RetargetDoc.IsDirty();
        }

        ImGui::BeginDisabled(!canUndo);
        if (ImGui::Button(AXLE_ICON_UNDO "##AnimUndo")) {
            if (m_Mode == AnimationStudioMode::Clip) m_ClipDoc.Undo();
            else if (m_Mode == AnimationStudioMode::Controller) m_ControllerDoc.Undo();
            else if (m_Mode == AnimationStudioMode::Retarget) m_RetargetDoc.Undo();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();

        ImGui::BeginDisabled(!canRedo);
        if (ImGui::Button(AXLE_ICON_REDO "##AnimRedo")) {
            if (m_Mode == AnimationStudioMode::Clip) m_ClipDoc.Redo();
            else if (m_Mode == AnimationStudioMode::Controller) m_ControllerDoc.Redo();
            else if (m_Mode == AnimationStudioMode::Retarget) m_RetargetDoc.Redo();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();

        if (ImGui::Button(activeDirty ? AXLE_ICON_SAVE " Save*" : AXLE_ICON_SAVE " Save")) {
            const auto pathOpt = GetActiveDocumentPath();
            if (pathOpt.has_value() && !pathOpt->empty()) {
                SaveActiveDocument();
            } else {
                const std::filesystem::path root = FileSystem::GetAssetDirectory();
                const std::string picked = FileDialogs::SaveFile("Animation Asset (*.axleasset)\0*.axleasset\0", PathToUtf8(root).c_str(), "axleasset");
                if (!picked.empty()) {
                    if (m_Mode == AnimationStudioMode::Clip) SaveClipDocumentAs(PathFromUtf8(picked));
                    else if (m_Mode == AnimationStudioMode::Controller) SaveControllerDocumentAs(PathFromUtf8(picked));
                    else if (m_Mode == AnimationStudioMode::Retarget) SaveRetargetDocumentAs(PathFromUtf8(picked));
                }
            }
        }
        ImGui::SameLine();

        if (ImGui::Button("Save As...")) {
            const std::filesystem::path root = FileSystem::GetAssetDirectory();
            const std::string picked = FileDialogs::SaveFile("Animation Asset (*.axleasset)\0*.axleasset\0", PathToUtf8(root).c_str(), "axleasset");
            if (!picked.empty()) {
                if (m_Mode == AnimationStudioMode::Clip) SaveClipDocumentAs(PathFromUtf8(picked));
                else if (m_Mode == AnimationStudioMode::Controller) SaveControllerDocumentAs(PathFromUtf8(picked));
                else if (m_Mode == AnimationStudioMode::Retarget) SaveRetargetDocumentAs(PathFromUtf8(picked));
            }
        }
        if (IsDirty()) {
            ImGui::SameLine();
            if (ImGui::Button(AXLE_ICON_SAVE_ALL " Save All")) {
                SaveAllDocuments();
            }
        }

        // Top-right Unified Persona-Style Mode Switcher: Rig | Clip | Controller | Retarget
        struct ModeBtn { AnimationStudioMode Mode; const char* Text; bool Dirty; };
        const std::array<ModeBtn, 4> modes = {{
            { AnimationStudioMode::Rig,        "Rig",        false },
            { AnimationStudioMode::Clip,       "Clip",       m_ClipDoc.IsDirty() },
            { AnimationStudioMode::Controller, "Controller", m_ControllerDoc.IsDirty() },
            { AnimationStudioMode::Retarget,   "Retarget",   m_RetargetDoc.IsDirty() }
        }};

        float switcherWidth = 280.0f;
        const float availW = ImGui::GetContentRegionAvail().x;
        if (availW > switcherWidth + 20.0f) {
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - switcherWidth);
        } else {
            ImGui::SameLine();
        }

        for (size_t i = 0; i < modes.size(); ++i) {
            if (i > 0) ImGui::SameLine(0.0f, 3.0f);
            const bool active = (m_Mode == modes[i].Mode);
            std::string btnLabel = modes[i].Text;
            if (modes[i].Dirty) btnLabel += "*";
            btnLabel += "##AnimMode_" + std::to_string(static_cast<int>(modes[i].Mode));
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::CatAnimation);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.08f, 0.08f, 1.0f));
            }
            if (ImGui::Button(btnLabel.c_str(), ImVec2(66.0f, 0.0f))) {
                SetMode(modes[i].Mode);
            }
            if (active) ImGui::PopStyleColor(2);
        }

        ImGui::EndGroup();

        if (!m_StatusBanner.empty()) {
            ImGui::TextColored(m_StatusIsError ? EditorTheme::StopRed : EditorTheme::PlayGreen, "%s", m_StatusBanner.c_str());
        }
    }

    void AnimationStudioPanel::RenderTransportBar() {
        ImGui::BeginGroup();
        if (ImGui::Button(m_Playing ? AXLE_ICON_PAUSE " Pause" : AXLE_ICON_PLAY " Play")) {
            m_Playing = !m_Playing;
        }
        ImGui::SameLine();
        if (ImGui::Button(AXLE_ICON_SKIP_FORWARD " ResetPose")) {
            ResetPreviewPose();
        }
        ImGui::SameLine();
        if (ImGui::Button("<Step")) {
            StepFrame(-1);
        }
        ImGui::SameLine();
        if (ImGui::Button("Step>")) {
            StepFrame(1);
        }
        ImGui::SameLine();
        ImGui::Checkbox("Loop", &m_Looping);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(70.0f);
        ImGui::SliderFloat("Speed", &m_PlaybackSpeed, 0.0f, 3.0f, "%.2fx");
        ImGui::SameLine();
        const float duration = std::max(0.001f, m_ClipDoc.GetDefinition().Duration);
        ImGui::SetNextItemWidth(140.0f);
        float t = m_PreviewTimeSeconds;
        if (ImGui::SliderFloat("##AnimTimeScrub", &t, 0.0f, duration, "%.3fs")) {
            m_Playing = false;
            SetPreviewTimeSeconds(t);
        }
        ImGui::EndGroup();
    }

    void AnimationStudioPanel::RenderSharedPreviewPane(float width, float height) {
        ImGui::BeginChild("##AnimStudioPreviewPane", ImVec2(width, height), true);
        {
            // Preview Mesh & Debug Overlays Header
            ImGui::TextDisabled("Mesh:");
            ImGui::SameLine();
            std::string curMeshLabel = m_PreviewMeshPath.empty() ? "<None>" : PathToUtf8(m_PreviewMeshPath.filename());
            ImGui::SetNextItemWidth(180.0f);
            if (ImGui::BeginCombo("##AnimPreviewMeshCombo", curMeshLabel.c_str())) {
                for (const auto& candidate : m_CompatibleMeshPaths) {
                    const bool selected = PathsReferToSameFile(candidate, m_PreviewMeshPath);
                    const std::string itemName = PathToUtf8(candidate.filename());
                    if (ImGui::Selectable(itemName.c_str(), selected)) {
                        SetPreviewMeshPath(candidate);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::Checkbox("Bones", &m_ShowBones);
            ImGui::SameLine();
            ImGui::Checkbox("AABBs", &m_ShowInfluenceAABBs);
            ImGui::SameLine();
            if (ImGui::Checkbox("Pedestal", &m_ShowPedestal)) m_PreviewSceneDirty = true;
            ImGui::SameLine();
            if (ImGui::Button("Focus")) FocusPreviewBounds();

            ImVec2 viewSize = ImGui::GetContentRegionAvail();
            viewSize.y = std::max(64.0f, viewSize.y - 34.0f);
            if (viewSize.x >= 32.0f && viewSize.y >= 32.0f) {
                SetPreviewSize(static_cast<uint32_t>(viewSize.x), static_cast<uint32_t>(viewSize.y));
                RenderPreviewToTarget();

                bool drawn = false;
                if (RHI::RHIDevice::Get().IsNativeReady() && m_PreviewRHIViewport && m_PreviewRHIViewport->GetImTextureID()) {
                    ImGui::Image((ImTextureID)m_PreviewRHIViewport->GetImTextureID(), viewSize);
                    drawn = true;
                } else if (m_PreviewFramebuffer) {
                    ImTextureID texID = (ImTextureID)(intptr_t)m_PreviewFramebuffer->GetColorAttachmentRendererID();
                    if (m_DeferredRelease) m_DeferredRelease([owner = m_PreviewFramebuffer] {});
                    ImGui::Image(texID, viewSize, ImVec2(0, 1), ImVec2(1, 0));
                    drawn = true;
                }
                if (drawn && ImGui::IsItemHovered()) {
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
                        const ImVec2 delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Right);
                        ImGui::ResetMouseDragDelta(ImGuiMouseButton_Right);
                        m_CameraYaw += delta.x * 0.45f;
                        m_CameraPitch = std::clamp(m_CameraPitch + delta.y * 0.45f, -85.0f, 85.0f);
                    }
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
                        const ImVec2 delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Middle);
                        ImGui::ResetMouseDragDelta(ImGuiMouseButton_Middle);
                        m_CameraPanOffset.y += delta.y * 0.005f;
                    }
                    const float wheel = ImGui::GetIO().MouseWheel;
                    if (std::abs(wheel) > 1e-3f) {
                        m_CameraZoom = std::clamp(m_CameraZoom * (1.0f - wheel * 0.1f), 0.2f, 5.0f);
                    }
                } else if (!drawn) {
                    ImGui::Dummy(viewSize);
                }
            }

            RenderTransportBar();
        }
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderRigMode(float height) {
        ImGui::BeginChild("##AnimRigInspector", ImVec2(0.0f, height), true);
        ImGui::TextColored(EditorTheme::CatAnimation, "Rig & Skeleton Hierarchy");
        ImGui::Separator();
        if (!m_Skeleton) {
            ImGui::TextDisabled("Open a Skeleton or SkeletalMesh .axleasset to inspect joints.");
        } else {
            ImGui::Text("Skeleton: %s", m_SkeletonDef.Name.c_str());
            ImGui::Text("Joints: %zu / %zu", m_Skeleton->GetBoneCount(), Skeleton::MaxSupportedJoints);
            ImGui::TextDisabled("Signature: %s", m_RigSignature.c_str());
            ImGui::Separator();

            const auto& bones = m_Skeleton->GetBones();
            for (size_t i = 0; i < bones.size(); ++i) {
                const bool selected = (m_SelectedBoneName == bones[i].Name);
                const std::string label = "[" + std::to_string(i) + "] " + bones[i].Name + " (parent=" + std::to_string(bones[i].ParentID) + ")";
                if (ImGui::Selectable(label.c_str(), selected)) {
                    m_SelectedBoneName = bones[i].Name;
                }
            }
        }
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderClipMode(float height) {
        ImGui::BeginChild("##AnimClipInspector", ImVec2(0.0f, height), true);
        const auto& def = m_ClipDoc.GetDefinition();
        ImGui::TextColored(EditorTheme::CatAnimation, "Clip Inspector");
        ImGui::Separator();
        ImGui::Text("Name: %s", def.Name.c_str());
        ImGui::Text("Duration: %.3f s  |  FPS: %.1f", def.Duration, def.FrameRate);
        ImGui::Text("Channels: %zu  |  Float Curves: %zu", def.Channels.size(), def.Curves.size());
        ImGui::Text("Events: %zu  |  SyncMarkers: %zu", def.Events.size(), def.SyncMarkers.size());
        if (ImGui::CollapsingHeader("Float Curves", ImGuiTreeNodeFlags_DefaultOpen)) {
            for (const auto& curve : def.Curves) {
                const float val = curve.Evaluate(m_PreviewTimeSeconds);
                ImGui::BulletText("%s = %.3f (%zu keys)", curve.Name.c_str(), val, curve.Keys.size());
            }
        }
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderControllerMode(float height) {
        ImGui::BeginChild("##AnimControllerInspector", ImVec2(0.0f, height), true);
        const auto& def = m_ControllerDoc.GetDefinition();
        ImGui::TextColored(EditorTheme::CatAnimation, "Controller Inspector");
        ImGui::Separator();
        ImGui::Text("Name: %s", def.Name.c_str());
        ImGui::Text("Parameters: %zu  |  States: %zu  |  Transitions: %zu",
                    def.Parameters.size(), def.States.size(), def.Transitions.size());
        ImGui::Text("Masks: %zu  |  Layers: %zu  |  Actions: %zu",
                    def.Masks.size(), def.Layers.size(), def.Actions.size());
        if (!m_ControllerErrors.empty()) {
            ImGui::Separator();
            for (const auto& err : m_ControllerErrors) {
                ImGui::TextColored(EditorTheme::StopRed, "%s", err.c_str());
            }
        } else if (m_LastValidProgram) {
            ImGui::Separator();
            ImGui::TextColored(EditorTheme::PlayGreen, "Compiled Pose Program Ready (%zu ops, %u regs)",
                               m_LastValidProgram->Ops.size(), m_LastValidProgram->RequiredPoseRegisters);
        }
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderRetargetMode(float height) {
        ImGui::BeginChild("##AnimRetargetInspector", ImVec2(0.0f, height), true);
        const auto& def = m_RetargetDoc.GetDefinition();
        ImGui::TextColored(EditorTheme::CatAnimation, "Offline Retargeting");
        ImGui::Separator();
        ImGui::Text("Profile: %s", def.Name.c_str());
        ImGui::Text("Mappings: %zu", def.JointMappings.size());
        ImGui::TextDisabled("Source Skeleton: %s", def.SourceSkeletonRef.empty() ? "<Unassigned>" : def.SourceSkeletonRef.c_str());
        ImGui::TextDisabled("Target Skeleton: %s", def.TargetSkeletonRef.empty() ? "<Unassigned>" : def.TargetSkeletonRef.c_str());
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderWorkspaceContents() {
        const ImGuiIO& io = ImGui::GetIO();
        if (!io.WantTextInput && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
            if (io.KeyCtrl && io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_S)) {
                SaveAllDocuments();
            } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S)) {
                SaveActiveDocument();
            } else if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)) {
                if (m_Mode == AnimationStudioMode::Clip) m_ClipDoc.Undo();
                else if (m_Mode == AnimationStudioMode::Controller) m_ControllerDoc.Undo();
                else if (m_Mode == AnimationStudioMode::Retarget) m_RetargetDoc.Undo();
            } else if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Y) || (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)))) {
                if (m_Mode == AnimationStudioMode::Clip) m_ClipDoc.Redo();
                else if (m_Mode == AnimationStudioMode::Controller) m_ControllerDoc.Redo();
                else if (m_Mode == AnimationStudioMode::Retarget) m_RetargetDoc.Redo();
            }
        }

        RenderToolbar();
        ImGui::Separator();

        const float availW = ImGui::GetContentRegionAvail().x;
        const float availH = std::max(120.0f, ImGui::GetContentRegionAvail().y);
        const float previewW = std::clamp(availW * 0.56f, 260.0f, std::max(260.0f, availW - 220.0f));

        RenderSharedPreviewPane(previewW, availH);
        ImGui::SameLine();

        switch (m_Mode) {
            case AnimationStudioMode::Rig:        RenderRigMode(availH); break;
            case AnimationStudioMode::Clip:       RenderClipMode(availH); break;
            case AnimationStudioMode::Controller: RenderControllerMode(availH); break;
            case AnimationStudioMode::Retarget:   RenderRetargetMode(availH); break;
        }
    }

    void AnimationStudioPanel::OnImGuiRender(bool* p_open) {
        if (p_open && !*p_open) {
            m_IsOpen = false;
            return;
        }
        m_IsOpen = true;

        std::string title = "Animation Studio - " + GetWorkspaceTitle();
        if (IsDirty()) title += "*";
        title += "###AnimationStudio";

        ImGui::SetNextWindowSize(ImVec2(1280.0f, 760.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(title.c_str(), p_open)) {
            RenderWorkspaceContents();
        }
        ImGui::End();
    }

    void AnimationStudioPanel::RenderWorkspaceView(const ImVec2& pos, const ImVec2& size, std::string_view windowID) {
        m_IsOpen = true;

        std::string title = "##AnimationStudioWorkspace";
        if (!windowID.empty()) {
            title.push_back('_');
            title.append(windowID);
        }

        ImGui::SetNextWindowPos(pos);
        ImGui::SetNextWindowSize(ImVec2(std::max(1.0f, size.x), std::max(1.0f, size.y)));
        if (const ImGuiViewport* mainVp = ImGui::GetMainViewport()) {
            ImGui::SetNextWindowViewport(mainVp->ID);
        }

        const ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoDocking |
            ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoBringToFrontOnFocus |
            ImGuiWindowFlags_NoSavedSettings;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorTheme::BgVoid);
        if (ImGui::Begin(title.c_str(), nullptr, flags)) {
            RenderWorkspaceContents();
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(3);
    }

}
