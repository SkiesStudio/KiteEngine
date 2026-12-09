#include "AnimationStudioInternal.hpp"

namespace Kite {
using namespace Kite::AnimationStudioInternal;

    void AnimationStudioPanel::SetPlaybackSpeed(float speed) {
        m_PlaybackSpeed = std::clamp(speed, 0.0f, 8.0f);
    }

    void AnimationStudioPanel::SetPreviewTimeSeconds(float timeSeconds) {
        auto wrapOrClamp = [&](float t, float duration) {
            const float d = std::max(0.001f, duration);
            if (m_Looping) {
                float wrapped = std::fmod(t, d);
                if (wrapped < 0.0f) wrapped += d;
                return wrapped;
            }
            return std::clamp(t, 0.0f, d);
        };

        if (m_Mode == AnimationStudioMode::Retarget) {
            const AnimationClipDefinition* baked = m_RetargetDoc.GetLastReadyBakedClip();
            const float tgtDur = baked ? baked->Duration : m_SourceClipDef.Duration;
            m_PreviewTimeSeconds = wrapOrClamp(timeSeconds, tgtDur);
            if (m_RetargetSyncPlayback) {
                const float srcDur = m_SourceClipRuntime ? m_SourceClipDef.Duration : tgtDur;
                m_SourcePreviewTimeSeconds = wrapOrClamp(timeSeconds, srcDur);
            }
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
            return;
        }

        const float duration = std::max(0.001f, m_ClipDoc.GetDefinition().Duration);
        m_PreviewTimeSeconds = wrapOrClamp(timeSeconds, duration);
        if (m_Mode == AnimationStudioMode::Clip) {
            UpdateClipPreviewPose(m_PreviewTimeSeconds);
        }
    }

    void AnimationStudioPanel::SetSourcePreviewTimeSeconds(float timeSeconds) {
        const float srcDur = std::max(0.001f, m_SourceClipRuntime ? m_SourceClipDef.Duration : 1.0f);
        if (m_Looping) {
            float wrapped = std::fmod(timeSeconds, srcDur);
            if (wrapped < 0.0f) wrapped += srcDur;
            m_SourcePreviewTimeSeconds = wrapped;
        } else {
            m_SourcePreviewTimeSeconds = std::clamp(timeSeconds, 0.0f, srcDur);
        }
        if (m_Mode == AnimationStudioMode::Retarget && m_RetargetSyncPlayback) {
            const AnimationClipDefinition* baked = m_RetargetDoc.GetLastReadyBakedClip();
            const float tgtDur = std::max(0.001f, baked ? baked->Duration : srcDur);
            if (m_Looping) {
                float wrapped = std::fmod(timeSeconds, tgtDur);
                if (wrapped < 0.0f) wrapped += tgtDur;
                m_PreviewTimeSeconds = wrapped;
            } else {
                m_PreviewTimeSeconds = std::clamp(timeSeconds, 0.0f, tgtDur);
            }
        }
        if (m_Mode == AnimationStudioMode::Retarget) {
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        }
    }

    void AnimationStudioPanel::StepFrame(int deltaFrames) {
        const float fps = (m_Mode == AnimationStudioMode::Retarget)
            ? (m_SourceClipDef.FrameRate > 0.0f ? m_SourceClipDef.FrameRate
               : (m_RetargetDoc.GetDefinition().SampleRate > 0 ? static_cast<float>(m_RetargetDoc.GetDefinition().SampleRate) : 30.0f))
            : (m_ClipDoc.GetDefinition().FrameRate > 0.0f ? m_ClipDoc.GetDefinition().FrameRate : 30.0f);
        const float dt = static_cast<float>(deltaFrames) / fps;
        if (m_Mode == AnimationStudioMode::Controller) {
            m_Playing = false;
            StepControllerPreview(std::max(0.0f, dt));
        } else {
            m_Playing = false;
            SetPreviewTimeSeconds(m_PreviewTimeSeconds + dt);
        }
    }

    void AnimationStudioPanel::ResetPreviewPose() {
        m_PreviewTimeSeconds = 0.0f;
        m_SourcePreviewTimeSeconds = 0.0f;
        m_Playing = false;
        m_PreviewRecentEvents.clear();
        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                ac.AnimatorInstance->Reset();
                if (m_Mode == AnimationStudioMode::Controller) {
                    for (const auto& [n, v] : m_PreviewFloatCache) ac.AnimatorInstance->SetFloat(n, v);
                    for (const auto& [n, v] : m_PreviewIntCache) ac.AnimatorInstance->SetInt(n, v);
                    for (const auto& [n, v] : m_PreviewBoolCache) ac.AnimatorInstance->SetBool(n, v);
                }
                ac.AnimatorInstance->Update(0.0f);
                if (ac.AnimatorInstance->GetStateMachine()) {
                    ac.AnimatorInstance->GetStateMachine()->ClearCommittedEvents();
                }
            }
            ac.HasPresentationHistory = false;
        }
        if (m_Mode == AnimationStudioMode::Clip) {
            UpdateClipPreviewPose(0.0f);
        } else if (m_Mode == AnimationStudioMode::Retarget) {
            UpdateRetargetPreviewPoses(0.0f, 0.0f);
        } else {
            SyncPreviewSocketProp();
        }
    }

    void AnimationStudioPanel::ResetPreviewCamera() {
        m_CameraYaw = 35.0f;
        m_CameraPitch = 18.0f;
        m_CameraZoom = 1.0f;
        m_CameraPanOffset = glm::vec3(0.0f);
        m_PreviewCameraReset = true;
    }

    namespace {
        /// Computes posed local bounds for preview framing, preferring deformed joint bounds
        /// over raw unskinned vertex bounds (whose units may be pre-skeleton scale, e.g. cm).
        bool ComputePreviewFocusBounds(const std::shared_ptr<const SkeletalMesh>& mesh,
                                       const std::shared_ptr<const Skeleton>& fallbackSkeleton,
                                       const std::vector<glm::mat4>& globals,
                                       glm::vec3& outMin,
                                       glm::vec3& outMax) {
            const std::shared_ptr<const Skeleton> skel = (mesh && mesh->GetSkeleton())
                ? mesh->GetSkeleton()
                : fallbackSkeleton;
            std::vector<glm::mat4> activeGlobals = globals;
            if (skel && activeGlobals.size() < skel->GetBoneCount()) {
                skel->ComputeBindPoseGlobalTransforms(activeGlobals);
            }
            if (mesh && skel && !mesh->GetJointBounds().empty() && !activeGlobals.empty()) {
                if (AnimationPose::ComputeDeformedBounds(*skel, mesh->GetJointBounds(), activeGlobals, outMin, outMax)) {
                    return true;
                }
            }
            if (skel && !activeGlobals.empty()) {
                bool hasJoint = false;
                glm::vec3 jMin(0.0f), jMax(0.0f);
                for (const glm::mat4& m : activeGlobals) {
                    const glm::vec3 p(m[3]);
                    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
                        continue;
                    }
                    if (!hasJoint) {
                        jMin = p;
                        jMax = p;
                        hasJoint = true;
                    } else {
                        jMin = glm::min(jMin, p);
                        jMax = glm::max(jMax, p);
                    }
                }
                if (hasJoint && glm::length(jMax - jMin) > 1e-4f) {
                    outMin = jMin;
                    outMax = jMax;
                    return true;
                }
            }
            if (mesh) {
                outMin = mesh->GetBoundsMin();
                outMax = mesh->GetBoundsMax();
                return true;
            }
            return false;
        }
    } // namespace

    void AnimationStudioPanel::FocusPreviewBounds() {
        std::shared_ptr<const SkeletalMesh> previewMesh;
        if (m_PreviewActor && m_PreviewActor.HasComponent<SkeletalMeshComponent>()) {
            previewMesh = m_PreviewActor.GetComponent<SkeletalMeshComponent>().Mesh;
        }
        glm::vec3 bMin(0.0f), bMax(0.0f);
        if (ComputePreviewFocusBounds(previewMesh, m_Skeleton, GetCurrentPreviewGlobalMatrices(), bMin, bMax)) {
            m_PreviewFocusCenter = 0.5f * (bMin + bMax);
            m_PreviewFocusRadius = std::max(0.5f, glm::length(bMax - bMin) * 0.5f);
            m_CameraPanOffset = glm::vec3(0.0f);
            m_CameraZoom = 1.0f;
            return;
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

    void AnimationStudioPanel::SetSourcePreviewSize(uint32_t width, uint32_t height) {
        m_SourcePreviewWidth = std::max(32u, width);
        m_SourcePreviewHeight = std::max(32u, height);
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

        if (&targetScene == m_PreviewScene.get()) {
            m_PreviewFillLight = fill;
            m_PreviewKeyLight = key;
        }
    }

    void AnimationStudioPanel::RebuildSourcePreviewScene() {
        m_SourcePreviewActor = {};
        m_SourcePreviewScene = std::make_shared<Scene>();
        SyncPreviewLighting(*m_SourcePreviewScene);

        if (m_ShowPedestal) {
            Entity pedestal = m_SourcePreviewScene->CreateEntity("StudioSourcePedestal");
            auto& tc = pedestal.GetComponent<TransformComponent>();
            tc.Translation = glm::vec3(0.0f, -0.01f, 0.0f);
            tc.Scale = glm::vec3(5.0f, 1.0f, 5.0f);
            auto& mc = pedestal.AddComponent<MeshInstance3D>();
            mc.AssetPath = "builtin://plane";
            mc.PatternMode = 1;
            mc.TileScale = 4.0f;
            mc.Color1 = glm::vec4(0.14f, 0.16f, 0.20f, 1.0f);
            mc.Color2 = glm::vec4(0.09f, 0.11f, 0.14f, 1.0f);
        }

        m_SourcePreviewActor = m_SourcePreviewScene->CreateEntity("SourceRetargetCharacter");
        auto& skm = m_SourcePreviewActor.AddComponent<SkeletalMeshComponent>();
        if (!m_SourceMeshPath.empty()) {
            std::string ref;
            if (!FileSystem::MakeAssetReference(m_SourceMeshPath, ref)) {
                ref = PathToUtf8(m_SourceMeshPath);
            }
            skm.AssetPath = ref;
        }
        if (!m_SourceSkeletonPath.empty()) {
            std::string skelRef;
            if (!FileSystem::MakeAssetReference(m_SourceSkeletonPath, skelRef)) {
                skelRef = PathToUtf8(m_SourceSkeletonPath);
            }
            skm.SkeletonPath = skelRef;
        }

        auto& ac = m_SourcePreviewActor.AddComponent<AnimatorComponent>();
        ac.Playing = false;
        ac.ApplyRootMotion = false;
        ac.AllowSceneEventDispatch = false;

        ResolveAnimationBinding(
            &skm, &ac,
            !m_SourceMeshPath.empty() ? PathToUtf8(m_SourceMeshPath) : PathToUtf8(m_SourceSkeletonPath));

        m_SourcePreviewScene->UpdateWorldTransforms();

        m_SourceFocusCenter = glm::vec3(0.0f, 0.9f, 0.0f);
        m_SourceFocusRadius = 1.6f;
        glm::vec3 bMin(0.0f), bMax(0.0f);
        if (ComputePreviewFocusBounds(skm.Mesh, m_SourceSkeleton, GetCurrentSourcePreviewGlobalMatrices(), bMin, bMax)) {
            m_SourceFocusCenter = 0.5f * (bMin + bMax);
            m_SourceFocusRadius = std::max(0.5f, glm::length(bMax - bMin) * 0.5f);
        }
        m_SourcePreviewSceneDirty = false;
    }

    std::vector<glm::mat4> AnimationStudioPanel::GetCurrentSourcePreviewGlobalMatrices() const {
        std::vector<glm::mat4> globals;
        std::shared_ptr<const Skeleton> skel = m_SourceSkeleton;
        if (m_SourcePreviewScene && m_SourcePreviewActor && m_SourcePreviewActor.HasComponent<AnimatorComponent>()) {
            const auto& ac = m_SourcePreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                if (!skel) skel = ac.AnimatorInstance->GetSkeleton();
                globals = ac.AnimatorInstance->GetGlobalMatrices();
            }
        }
        if (skel && globals.size() != skel->GetBoneCount()) {
            skel->ComputeBindPoseGlobalTransforms(globals);
        }
        return globals;
    }

    bool AnimationStudioPanel::GetSourcePreviewPose(AnimationPose& outPose) const {
        if (m_SourcePreviewScene && m_SourcePreviewActor && m_SourcePreviewActor.HasComponent<AnimatorComponent>()) {
            const auto& ac = m_SourcePreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                outPose = ac.AnimatorInstance->GetCurrentPose();
                return true;
            }
        }
        return false;
    }

    void AnimationStudioPanel::RebuildPreviewScene() {
        m_PreviewActor = {};
        m_PreviewKeyLight = {};
        m_PreviewFillLight = {};
        m_PreviewPedestal = {};
        m_PreviewSocketProp = {};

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
        SyncPreviewSocketProp();
        if (m_PreviewCameraReset) {
            FocusPreviewBounds();
            m_PreviewCameraReset = false;
        }
        m_PreviewSceneDirty = false;
    }

    std::vector<glm::mat4> AnimationStudioPanel::GetCurrentPreviewGlobalMatrices() const {
        std::vector<glm::mat4> globals;
        std::shared_ptr<const Skeleton> skel = m_Skeleton;
        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            const auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            if (ac.AnimatorInstance) {
                if (!skel) skel = ac.AnimatorInstance->GetSkeleton();
                globals = ac.AnimatorInstance->GetGlobalMatrices();
            }
        }
        if (skel && globals.size() != skel->GetBoneCount()) {
            skel->ComputeBindPoseGlobalTransforms(globals);
        }
        return globals;
    }

    void AnimationStudioPanel::SyncPreviewSocketProp() {
        if (!m_PreviewScene) return;
        glm::mat4 socketWorld(1.0f);
        if (!m_TestSocketEnabled || !GetPreviewSocketWorldTransform(socketWorld)) {
            if (m_PreviewSocketProp) {
                m_PreviewScene->DestroyEntity(m_PreviewSocketProp);
                m_PreviewSocketProp = {};
            }
            return;
        }

        if (!m_PreviewSocketProp) {
            m_PreviewSocketProp = m_PreviewScene->CreateEntity("StudioSocketProp");
            auto& mc = m_PreviewSocketProp.AddComponent<MeshInstance3D>();
            mc.AssetPath = "builtin://cube";
            mc.PatternMode = 0;
            mc.Color1 = glm::vec4(0.95f, 0.72f, 0.20f, 1.0f);
        }

        auto& tc = m_PreviewSocketProp.GetComponent<TransformComponent>();
        tc.Translation = glm::vec3(socketWorld[3]);
        const float sx = glm::length(glm::vec3(socketWorld[0]));
        const float sy = glm::length(glm::vec3(socketWorld[1]));
        const float sz = glm::length(glm::vec3(socketWorld[2]));
        tc.Scale = glm::vec3(sx > 1e-6f ? sx : 1e-6f, sy > 1e-6f ? sy : 1e-6f, sz > 1e-6f ? sz : 1e-6f);
        glm::mat3 rotMat(
            glm::vec3(socketWorld[0]) / tc.Scale.x,
            glm::vec3(socketWorld[1]) / tc.Scale.y,
            glm::vec3(socketWorld[2]) / tc.Scale.z);
        const glm::quat q = glm::normalize(glm::quat_cast(rotMat));
        tc.Rotation = glm::degrees(glm::eulerAngles(q));
        m_PreviewScene->UpdateWorldTransforms();
    }

    void AnimationStudioPanel::UpdateClipPreviewPose(float timeSeconds) {
        if (!m_Skeleton || !m_PreviewScene || !m_PreviewActor) return;
        const AnimationClipDefinition* candidate = m_ClipDoc.IsInTransaction()
            ? m_ClipDoc.GetTransactionCandidate()
            : nullptr;
        const AnimationClipDefinition& def = candidate ? *candidate : m_ClipDoc.GetDefinition();
        const bool inTx = (candidate != nullptr);

        const bool needRecompile = !m_CompiledPreviewClip || !m_ClipPreviewProgram || !m_ClipPreviewAnimator ||
                                   m_ClipPreviewSkeleton != m_Skeleton ||
                                   m_ClipPreviewLooping != m_Looping ||
                                   inTx || m_ClipPreviewWasInTransaction ||
                                   m_ClipPreviewRev != m_ClipDoc.GetCurrentRevision();
        if (needRecompile) {
            m_CompiledPreviewClip = BuildRuntimeClipFromDef(def, m_Skeleton);
            m_ClipPreviewRev = m_ClipDoc.GetCurrentRevision();
            m_ClipPreviewSkeleton = m_Skeleton;
            m_ClipPreviewLooping = m_Looping;
            m_ClipPreviewWasInTransaction = inTx;

            BuildSingleClipPreviewProgramAndAnimator(
                def, m_Skeleton, m_SkeletonDef, m_SkeletonPath, m_CompiledPreviewClip, m_Looping,
                m_ClipPreviewProgram, m_ClipPreviewAnimator);
            if (!m_ClipPreviewAnimator) return;
        }

        if (!m_ClipPreviewAnimator) return;
        m_ClipPreviewAnimator->Reset();
        m_ClipPreviewAnimator->Update(std::max(0.0f, timeSeconds));

        auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
        ac.AllowSceneEventDispatch = false;
        ac.ApplyRootMotion = false;
        ac.HasPresentationHistory = false;
        ac.AnimatorInstance = m_ClipPreviewAnimator;
        SyncPreviewSocketProp();
    }

    void AnimationStudioPanel::UpdateRetargetPreviewPoses(float targetTimeSeconds, float sourceTimeSeconds) {
        if (m_SourceSkeleton) {
            if (!m_SourcePreviewScene || m_SourcePreviewSceneDirty) {
                RebuildSourcePreviewScene();
            }
            if (m_SourcePreviewScene && m_SourcePreviewActor && m_SourcePreviewActor.HasComponent<AnimatorComponent>()) {
                if (m_SourceClipRuntime) {
                    if (!m_SourcePreviewAnimator || m_SourcePreviewAnimator->GetSkeleton() != m_SourceSkeleton) {
                        BuildSingleClipPreviewProgramAndAnimator(
                            m_SourceClipDef, m_SourceSkeleton, m_SourceSkeletonDef, m_SourceSkeletonPath,
                            m_SourceClipRuntime, m_Looping, m_SourcePreviewProgram, m_SourcePreviewAnimator);
                    }
                    if (m_SourcePreviewAnimator) {
                        m_SourcePreviewAnimator->Reset();
                        m_SourcePreviewAnimator->Update(std::max(0.0f, sourceTimeSeconds));
                    }
                }
                auto& srcAc = m_SourcePreviewActor.GetComponent<AnimatorComponent>();
                srcAc.AllowSceneEventDispatch = false;
                srcAc.ApplyRootMotion = false;
                srcAc.HasPresentationHistory = false;
                if (m_SourcePreviewAnimator) {
                    srcAc.AnimatorInstance = m_SourcePreviewAnimator;
                } else if (srcAc.AnimatorInstance) {
                    srcAc.AnimatorInstance->Reset();
                    srcAc.AnimatorInstance->Update(0.0f);
                }
            }
        }

        if (m_Skeleton) {
            if (!m_PreviewScene || m_PreviewSceneDirty) {
                RebuildPreviewScene();
            }
            if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
                const AnimationClipDefinition* baked = m_RetargetDoc.GetLastReadyBakedClip();
                if (m_RetargetLiveRuntimePreview) {
                    if (m_RuntimeRetargetRev != m_RetargetDoc.GetCurrentRevision() || !m_RuntimeRetargetTable ||
                        !m_RetargetTargetAnimator || m_RetargetTargetAnimator->GetSkeleton() != m_Skeleton) {
                        EvaluateLiveRuntimeRetargetPreview();
                    }
                } else if (baked && (!m_RetargetBakedPreviewClip || !m_RetargetTargetAnimator ||
                                     m_RetargetTargetAnimator->GetSkeleton() != m_Skeleton)) {
                    m_RetargetBakedPreviewClip = BuildRuntimeClipFromDef(*baked, m_Skeleton);
                    BuildSingleClipPreviewProgramAndAnimator(
                        *baked, m_Skeleton, m_SkeletonDef, m_SkeletonPath,
                        m_RetargetBakedPreviewClip, m_Looping, m_RetargetTargetProgram, m_RetargetTargetAnimator);
                }
                auto& tgtAc = m_PreviewActor.GetComponent<AnimatorComponent>();
                tgtAc.AllowSceneEventDispatch = false;
                tgtAc.ApplyRootMotion = false;
                tgtAc.HasPresentationHistory = false;
                if (m_RetargetTargetAnimator) {
                    m_RetargetTargetAnimator->Reset();
                    m_RetargetTargetAnimator->Update(std::max(0.0f, targetTimeSeconds));
                    tgtAc.AnimatorInstance = m_RetargetTargetAnimator;
                } else if (tgtAc.AnimatorInstance) {
                    tgtAc.AnimatorInstance->Reset();
                    tgtAc.AnimatorInstance->Update(0.0f);
                }
                SyncPreviewSocketProp();
            }
        }
    }

    void AnimationStudioPanel::RecompileControllerForPreview() {
        m_ControllerErrors.clear();
        m_ControllerErrorNodeIds.clear();
        const auto& def = m_ControllerDoc.GetDefinition();
        m_ControllerCompiledRev = m_ControllerDoc.GetCurrentRevision();

        if (!m_Skeleton) {
            if (!def.SkeletonRef.empty()) {
                const std::string ownerPath = !m_ControllerDoc.GetFilePath().empty()
                    ? m_ControllerDoc.GetFilePath()
                    : PathToUtf8(FileSystem::GetAssetDirectory());
                LoadRigFromReference(def.SkeletonRef, ownerPath);
            }
            if (!m_Skeleton) {
                m_ControllerErrors.push_back("No valid Skeleton bound to AnimatorController.");
                return;
            }
        }

        auto flagErrorStatesFromDiag = [&](const std::string& diagMsg) {
            bool matchedSpecific = false;
            for (const auto& st : def.States) {
                const bool hitId = (!st.Id.empty() && diagMsg.find(st.Id) != std::string::npos);
                const bool hitName = (!st.Name.empty() && diagMsg.find(st.Name) != std::string::npos);
                const bool hitClip = (!st.MotionAssetRef.empty() && diagMsg.find(st.MotionAssetRef) != std::string::npos);
                bool hitPoint = false;
                for (const auto& bp : st.BlendPoints) {
                    if (!bp.ClipRef.empty() && diagMsg.find(bp.ClipRef) != std::string::npos) {
                        hitPoint = true;
                        break;
                    }
                }
                if (hitId || hitName || hitClip || hitPoint) {
                    if (std::find(m_ControllerErrorNodeIds.begin(), m_ControllerErrorNodeIds.end(), st.Id) == m_ControllerErrorNodeIds.end()) {
                        m_ControllerErrorNodeIds.push_back(st.Id);
                    }
                    matchedSpecific = true;
                }
            }
            if (!matchedSpecific && !def.States.empty()) {
                const AnimationId& fallbackId = !def.EntryStateId.empty() ? def.EntryStateId : def.States.front().Id;
                if (std::find(m_ControllerErrorNodeIds.begin(), m_ControllerErrorNodeIds.end(), fallbackId) == m_ControllerErrorNodeIds.end()) {
                    m_ControllerErrorNodeIds.push_back(fallbackId);
                }
            }
        };

        std::vector<std::string> errs;
        if (!def.Validate(&errs)) {
            for (const auto& e : errs) {
                flagErrorStatesFromDiag(e);
            }
            m_ControllerErrors = std::move(errs);
            return; // Keep last valid program active in preview.
        }

        const uint64_t semHash = def.ComputeSemanticHash();
        if (m_LastValidProgram && m_PreviewControllerAnimator &&
            m_LastValidProgram->Rig == m_Skeleton &&
            m_LastValidProgram->SemanticRevision == semHash) {
            return; // Layout-only edit: preserve live playback, phase, and program instance!
        }

        std::string compileDiag;
        const std::string ownerPath = !m_ControllerDoc.GetFilePath().empty()
            ? m_ControllerDoc.GetFilePath()
            : PathToUtf8(m_SkeletonPath);
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(def, m_Skeleton, ownerPath, &compileDiag);
        if (!sm || !sm->GetCompiledProgram()) {
            const std::string errStr = compileDiag.empty() ? "Controller compilation failed" : compileDiag;
            flagErrorStatesFromDiag(errStr);
            m_ControllerErrors.push_back(errStr);
            return; // Retain last valid CompiledControllerProgram.
        }

        m_LastValidProgram = sm->GetCompiledProgram();
        m_PreviewControllerAnimator = std::make_shared<Animator>(m_Skeleton);
        m_PreviewControllerAnimator->SetStateMachine(sm);
        m_PreviewControllerAnimator->Reset();
        for (const auto& p : def.Parameters) {
            if (p.Type == AnimatorParameterType::Float) {
                auto it = m_PreviewFloatCache.find(p.Name);
                if (it != m_PreviewFloatCache.end()) m_PreviewControllerAnimator->SetFloat(p.Name, it->second);
            } else if (p.Type == AnimatorParameterType::Int) {
                auto it = m_PreviewIntCache.find(p.Name);
                if (it != m_PreviewIntCache.end()) m_PreviewControllerAnimator->SetInt(p.Name, it->second);
            } else if (p.Type == AnimatorParameterType::Bool) {
                auto it = m_PreviewBoolCache.find(p.Name);
                if (it != m_PreviewBoolCache.end()) m_PreviewControllerAnimator->SetBool(p.Name, it->second);
            }
        }
        m_PreviewControllerAnimator->Update(0.0f);

        if (m_PreviewScene && m_PreviewActor && m_PreviewActor.HasComponent<AnimatorComponent>()) {
            auto& ac = m_PreviewActor.GetComponent<AnimatorComponent>();
            ac.AllowSceneEventDispatch = false;
            ac.ApplyRootMotion = false;
            ac.HasPresentationHistory = false;
            ac.AnimatorInstance = m_PreviewControllerAnimator;
        }
        SyncPreviewSocketProp();
    }

    void AnimationStudioPanel::RefreshControllerAfterUndoRedo() {
        m_ControllerCompiledRev = 0;
        if (m_Mode == AnimationStudioMode::Controller) {
            RecompileControllerForPreview();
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
                    StepControllerPreview(dt * m_PlaybackSpeed);
                } else {
                    SyncPreviewSocketProp();
                }
            }
        } else if (m_Mode == AnimationStudioMode::Retarget) {
            if (m_RetargetEvaluatedRev != m_RetargetDoc.GetCurrentRevision()) {
                EvaluateRetargetPreview();
            }
            if (m_Playing && dt > 0.0f) {
                SetPreviewTimeSeconds(m_PreviewTimeSeconds + dt * m_PlaybackSpeed);
            } else {
                UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
            }
        } else if (m_Mode == AnimationStudioMode::Rig) {
            if (ac.AnimatorInstance) {
                ac.AnimatorInstance->Reset();
                ac.AnimatorInstance->Update(0.0f);
            }
            SyncPreviewSocketProp();
        }
        ApplyPreviewMorphWeightsToActor();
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
                ImGuiLayer::ExecuteOnActiveOwnerThread([&] {
                    ConfigureHeadlessPreviewTargets(
                        m_HeadlessPreviewTargets, m_PreviewWidth, m_PreviewHeight, settings,
                        authoredFog ? &*authoredFog : nullptr, authoredDDGI ? &*authoredDDGI : nullptr);
                });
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
                ImGuiLayer::ExecuteOnActiveOwnerThread([&] {
                    ConfigureHeadlessPreviewTargets(
                        m_SourceHeadlessPreviewTargets, m_SourcePreviewWidth, m_SourcePreviewHeight, settings, nullptr, nullptr);
                });
            }
        }
    }

    PerspectiveCamera AnimationStudioPanel::BuildOrbitCamera(float aspect,
                                                                 const glm::vec3& center,
                                                                 float radius,
                                                                 float yawDeg,
                                                                 float pitchDeg,
                                                                 float zoom,
                                                                 const glm::vec3& panOffset) const {
        const float distance = std::max(0.6f, radius * 2.5f) * zoom;
        const float radYaw = glm::radians(yawDeg);
        const float radPitch = glm::radians(pitchDeg);
        const glm::vec3 target = center + panOffset;
        glm::vec3 eye;
        eye.x = target.x + distance * std::cos(radPitch) * std::sin(radYaw);
        eye.y = target.y + distance * std::sin(radPitch);
        eye.z = target.z + distance * std::cos(radPitch) * std::cos(radYaw);

        const float nearClip = std::clamp(distance * 0.005f, 0.01f, 0.5f);
        const float farClip = std::max(200.0f, distance * 10.0f + radius * 4.0f);
        PerspectiveCamera cam(45.0f, std::max(0.05f, aspect), nearClip, farClip);
        cam.SetViewMatrix(glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f)), eye);
        return cam;
    }

    PerspectiveCamera AnimationStudioPanel::BuildPreviewCamera(float aspect,
                                                                   const glm::vec3& center,
                                                                   float radius) const {
        return BuildOrbitCamera(aspect, center, radius, m_CameraYaw, m_CameraPitch, m_CameraZoom, m_CameraPanOffset);
    }

    namespace {
        void AppendSkeletonDebugLines(std::vector<RenderDebugLine>& outLines,
                                      const Skeleton* skel,
                                      const Scene* scene,
                                      Entity actor,
                                      const std::vector<glm::mat4>& globals,
                                      float focusRadius,
                                      bool showBones,
                                      bool showAABBs,
                                      const std::string& selectedBone,
                                      const std::string& hoveredBone,
                                      const glm::vec4& defaultColor) {
            if (!skel) return;
            const glm::mat4 worldMat = (scene && actor) ? scene->GetWorldTransform(actor) : glm::mat4(1.0f);
            const auto& bones = skel->GetBones();

            if (showBones) {
                const float markerRadius = std::clamp(focusRadius * 0.025f, 0.015f, 0.06f);
                for (size_t i = 0; i < bones.size() && i < globals.size(); ++i) {
                    const glm::vec3 jointPos = glm::vec3(worldMat * globals[i][3]);
                    const bool selected = (!selectedBone.empty() && bones[i].Name == selectedBone);
                    const bool hovered = (!hoveredBone.empty() && bones[i].Name == hoveredBone);
                    const glm::vec4 col = selected
                        ? glm::vec4(1.0f, 0.85f, 0.20f, 1.0f)
                        : (hovered ? glm::vec4(1.0f, 0.95f, 0.65f, 1.0f) : defaultColor);
                    AppendWireCross(outLines, jointPos, selected ? markerRadius * 1.45f : markerRadius, col);
                    const int parentIdx = bones[i].ParentID;
                    if (parentIdx >= 0 && parentIdx < static_cast<int>(globals.size())) {
                        const glm::vec3 p0 = glm::vec3(worldMat * globals[parentIdx][3]);
                        if (glm::length(jointPos - p0) > 1e-5f) {
                            outLines.push_back({ nullptr, p0, jointPos, col });
                        }
                    }
                }
            }
            if (showAABBs && scene && actor && actor.HasComponent<SkeletalMeshComponent>()) {
                const auto& skm = actor.GetComponent<SkeletalMeshComponent>();
                if (skm.Mesh) {
                    const auto bounds = skm.Mesh->GetJointBounds();
                    for (size_t i = 0; i < bounds.size() && i < globals.size() && i < bones.size(); ++i) {
                        if (!bounds[i].Valid) continue;
                        const bool selected = (!selectedBone.empty() && bones[i].Name == selectedBone);
                        const glm::vec4 col = selected ? glm::vec4(1.0f, 0.55f, 0.15f, 1.0f) : glm::vec4(0.45f, 0.70f, 0.35f, 0.7f);
                        AppendWireAABB(outLines, worldMat * globals[i], bounds[i].Min, bounds[i].Max, col);
                    }
                }
            }
        }
    }

    void AnimationStudioPanel::ComputePreviewDebugLines(std::vector<RenderDebugLine>& outLines) const {
        if (!m_Skeleton) return;
        const std::vector<glm::mat4> globals = GetCurrentPreviewGlobalMatrices();
        AppendSkeletonDebugLines(
            outLines, m_Skeleton.get(), m_PreviewScene.get(), m_PreviewActor, globals,
            m_PreviewFocusRadius, m_ShowBones, m_ShowInfluenceAABBs,
            m_SelectedBoneName, m_HoveredBoneName, glm::vec4(0.25f, 0.85f, 0.95f, 1.0f));

        if (m_TestSocketEnabled) {
            glm::mat4 socketWorld(1.0f);
            if (GetPreviewSocketWorldTransform(socketWorld)) {
                AppendWireTriad(outLines, socketWorld, std::clamp(m_PreviewFocusRadius * 0.12f, 0.08f, 0.25f));
            }
        }
        AppendPreviewIKAndSpringGizmos(outLines);
    }

    void AnimationStudioPanel::ComputeSourcePreviewDebugLines(std::vector<RenderDebugLine>& outLines) const {
        if (!m_SourceSkeleton) return;
        const std::vector<glm::mat4> globals = GetCurrentSourcePreviewGlobalMatrices();
        AppendSkeletonDebugLines(
            outLines, m_SourceSkeleton.get(), m_SourcePreviewScene.get(), m_SourcePreviewActor, globals,
            m_SourceFocusRadius, m_ShowBones, m_ShowInfluenceAABBs,
            {}, {}, glm::vec4(0.95f, 0.65f, 0.25f, 1.0f));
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
        } else {
            m_PreviewDiagnostic = "No GPU rendering context available";
            return false;
        }

        RenderWorld previewWorld;
        RenderService::ExtractViewWorld(*m_PreviewScene, request, previewWorld);

        m_LastPreviewResult = {};
        auto renderFn = [&] { m_LastPreviewResult = RenderService::Get().RenderView(std::move(previewWorld), request); };
        if (m_ImGuiLayer) {
            if (!m_ImGuiLayer->ExecuteOnOwnerThread(renderFn)) {
                m_PreviewDiagnostic = "Animation preview owner-thread marshal failed";
                return false;
            }
        } else {
            ImGuiLayer::ExecuteOnActiveOwnerThread(renderFn);
        }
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
        if (m_SourcePreviewSceneDirty || !m_SourcePreviewScene) {
            RebuildSourcePreviewScene();
        }
        if (!m_SourcePreviewScene) {
            m_LastSourcePreviewResult = {};
            m_LastSourcePreviewResult.ErrorMessage = "Source preview scene unavailable";
            return false;
        }

        UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);

        EnsureSourcePreviewTargets(m_SourcePreviewWidth, m_SourcePreviewHeight);
        const float aspect = static_cast<float>(m_SourcePreviewWidth) / static_cast<float>(std::max(1u, m_SourcePreviewHeight));
        const SceneRenderSettings settings = BuildStudioPreviewSettings(
            m_HostRenderSettings, m_HasHostRenderSettings, m_MatchSceneRenderPolicy, m_Wireframe);

        ViewRequest request;
        request.Kind = RenderViewKind::AssetPreview;
        request.Width = m_SourcePreviewWidth;
        request.Height = m_SourcePreviewHeight;
        request.Camera = m_RetargetSyncCamera
            ? BuildOrbitCamera(aspect, m_SourceFocusCenter, m_SourceFocusRadius, m_CameraYaw, m_CameraPitch, m_CameraZoom, m_CameraPanOffset)
            : BuildOrbitCamera(aspect, m_SourceFocusCenter, m_SourceFocusRadius, m_SourceCameraYaw, m_SourceCameraPitch, m_SourceCameraZoom, m_SourceCameraPanOffset);
        request.CameraCut = true;
        request.DeltaTime = 1.0f / 60.0f;
        request.Settings = settings;
        request.Name = "AnimationStudioSourcePreview";
        ComputeSourcePreviewDebugLines(request.ExtraDebugLines);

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
        } else {
            return false;
        }

        RenderWorld sourcePreviewWorld;
        RenderService::ExtractViewWorld(*m_SourcePreviewScene, request, sourcePreviewWorld);

        m_LastSourcePreviewResult = {};
        auto renderSourceFn = [&] { m_LastSourcePreviewResult = RenderService::Get().RenderView(std::move(sourcePreviewWorld), request); };
        if (m_ImGuiLayer) {
            if (!m_ImGuiLayer->ExecuteOnOwnerThread(renderSourceFn)) return false;
        } else {
            ImGuiLayer::ExecuteOnActiveOwnerThread(renderSourceFn);
        }
        if (m_LastSourcePreviewResult.Success) {
            ++m_SourcePreviewRenderCount;
        }
        return m_LastSourcePreviewResult.Success;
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

    void AnimationStudioPanel::SetPreviewSocketTest(bool enabled,
                                                    const std::string& boneName,
                                                    const glm::vec3& localPos,
                                                    const glm::vec3& localRotEulerDeg,
                                                    const glm::vec3& localScale) {
        m_TestSocketEnabled = enabled;
        m_TestSocketBoneName = boneName;
        m_TestSocketOffset = localPos;
        m_TestSocketRotEuler = localRotEulerDeg;
        m_TestSocketScale = localScale;
        if (m_PreviewSceneDirty || !m_PreviewScene) {
            RebuildPreviewScene();
        } else {
            SyncPreviewSocketProp();
        }
    }

    bool AnimationStudioPanel::GetPreviewSocketWorldTransform(glm::mat4& outTransform) const {
        if (!m_Skeleton || m_TestSocketBoneName.empty()) return false;
        const int boneIdx = m_Skeleton->FindBoneIndex(m_TestSocketBoneName);
        if (boneIdx < 0) return false;
        const std::vector<glm::mat4> globals = GetCurrentPreviewGlobalMatrices();
        if (static_cast<size_t>(boneIdx) >= globals.size()) return false;
        const glm::mat4 worldMat = (m_PreviewScene && m_PreviewActor)
            ? m_PreviewScene->GetWorldTransform(m_PreviewActor)
            : glm::mat4(1.0f);
        const glm::mat4 rotMat = glm::mat4_cast(glm::quat(glm::radians(m_TestSocketRotEuler)));
        const glm::mat4 localOffset = glm::translate(glm::mat4(1.0f), m_TestSocketOffset) * rotMat * glm::scale(glm::mat4(1.0f), m_TestSocketScale);
        outTransform = worldMat * globals[boneIdx] * localOffset;
        return true;
    }

    bool AnimationStudioPanel::ProjectBoneToNormalized(const std::string& boneName, glm::vec2& outNormXY) const {
        if (!m_Skeleton || boneName.empty()) return false;
        const int boneIdx = m_Skeleton->FindBoneIndex(boneName);
        if (boneIdx < 0) return false;
        const std::vector<glm::mat4> globals = GetCurrentPreviewGlobalMatrices();
        if (static_cast<size_t>(boneIdx) >= globals.size()) return false;

        const glm::mat4 worldMat = (m_PreviewScene && m_PreviewActor)
            ? m_PreviewScene->GetWorldTransform(m_PreviewActor)
            : glm::mat4(1.0f);
        const glm::vec3 wPos = glm::vec3(worldMat * globals[boneIdx][3]);
        const float aspect = (m_PreviewHeight > 0)
            ? (static_cast<float>(m_PreviewWidth) / static_cast<float>(m_PreviewHeight))
            : 1.0f;
        const PerspectiveCamera cam = BuildPreviewCamera(aspect, m_PreviewFocusCenter, m_PreviewFocusRadius);
        const glm::vec4 clip = cam.GetViewProjectionMatrix() * glm::vec4(wPos, 1.0f);
        if (clip.w <= 1e-5f) return false;
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        outNormXY = glm::vec2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
        return true;
    }

    BonePickResult AnimationStudioPanel::PickPreviewBoneAtNormalized(float normX, float normY, float pickRadiusPx) const {
        BonePickResult best;
        if (!m_Skeleton || m_PreviewWidth == 0 || m_PreviewHeight == 0) return best;
        const std::vector<glm::mat4> globals = GetCurrentPreviewGlobalMatrices();
        const auto& bones = m_Skeleton->GetBones();
        if (globals.size() < bones.size()) return best;

        const glm::mat4 worldMat = (m_PreviewScene && m_PreviewActor)
            ? m_PreviewScene->GetWorldTransform(m_PreviewActor)
            : glm::mat4(1.0f);
        const float widthF = static_cast<float>(m_PreviewWidth);
        const float heightF = static_cast<float>(m_PreviewHeight);
        const float aspect = widthF / std::max(1.0f, heightF);
        const PerspectiveCamera cam = BuildPreviewCamera(aspect, m_PreviewFocusCenter, m_PreviewFocusRadius);
        const glm::mat4 vp = cam.GetViewProjectionMatrix();
        const glm::vec2 clickPx(normX * widthF, normY * heightF);

        struct ProjectedJoint {
            bool Visible = false;
            glm::vec2 ScreenPx{ 0.0f };
            float Depth = 1e9f;
        };
        std::vector<ProjectedJoint> proj(bones.size());
        for (size_t i = 0; i < bones.size(); ++i) {
            const glm::vec3 wPos = glm::vec3(worldMat * globals[i][3]);
            const glm::vec4 clip = vp * glm::vec4(wPos, 1.0f);
            if (clip.w <= 1e-5f) continue;
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            proj[i].Visible = true;
            proj[i].ScreenPx = glm::vec2((ndc.x * 0.5f + 0.5f) * widthF, (0.5f - ndc.y * 0.5f) * heightF);
            proj[i].Depth = ndc.z;
        }

        float bestScore = pickRadiusPx + 1e3f;
        float bestDepth = 1e9f;
        auto consider = [&](int boneIdx, float distPx, float bias, float depth) {
            if (distPx > pickRadiusPx) return;
            const float score = distPx + bias;
            const bool strictlyBetter = (score + 1e-3f < bestScore);
            const bool tieBreak = (std::abs(score - bestScore) <= 1e-3f &&
                (depth + 1e-4f < bestDepth || (std::abs(depth - bestDepth) <= 1e-4f && boneIdx > best.BoneIndex)));
            if (!best.Hit || strictlyBetter || tieBreak) {
                best.Hit = true;
                best.BoneIndex = boneIdx;
                best.BoneName = bones[boneIdx].Name;
                best.ScreenDistancePx = distPx;
                bestScore = score;
                bestDepth = depth;
            }
        };

        for (size_t i = 0; i < bones.size(); ++i) {
            if (!proj[i].Visible) continue;
            // Exact joint marker test (works for root and zero-length bones without division by zero)
            const float jointDist = glm::length(clickPx - proj[i].ScreenPx);
            consider(static_cast<int>(i), jointDist, 0.0f, proj[i].Depth);

            // Parent -> child segment test (weighted slightly behind exact joint center)
            const int parentIdx = bones[i].ParentID;
            if (parentIdx >= 0 && static_cast<size_t>(parentIdx) < bones.size() && proj[parentIdx].Visible) {
                const SegmentDist2D seg = DistancePointToSegment2D(clickPx, proj[parentIdx].ScreenPx, proj[i].ScreenPx);
                const float interpDepth = glm::mix(proj[parentIdx].Depth, proj[i].Depth, seg.T);
                const int segOwner = (seg.T < 0.25f) ? parentIdx : static_cast<int>(i);
                consider(segOwner, seg.DistancePx, 0.75f, interpDepth);
            }
        }
        return best;
    }

    bool AnimationStudioPanel::PickAndSelectPreviewBoneAtNormalized(float normX, float normY, float pickRadiusPx) {
        const BonePickResult pick = PickPreviewBoneAtNormalized(normX, normY, pickRadiusPx);
        if (!pick.Hit) return false;
        m_SelectedBoneName = pick.BoneName;
        m_RevealedBoneTrack = pick.BoneName;
        m_ScrollToSelectedTrack = true;
        if (m_Mode == AnimationStudioMode::Clip) {
            m_ClipDoc.SelectChannel(pick.BoneName, AnimationChannelType::Rotation);
        }
        return true;
    }


} // namespace Kite
