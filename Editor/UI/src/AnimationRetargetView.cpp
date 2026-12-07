#include "AnimationStudioInternal.hpp"

namespace Kite {
using namespace Kite::AnimationStudioInternal;

    bool AnimationStudioPanel::SetRetargetSourceSkeleton(const std::filesystem::path& skelPath, std::string* outError) {
        if (outError) outError->clear();
        const std::filesystem::path resolved = skelPath.is_absolute() ? skelPath : FileSystem::ResolveAssetPath(skelPath);
        if (resolved.empty() || !FileSystem::Exists(resolved)) {
            const std::string msg = "Source skeleton file not found.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        SkeletonDefinition def;
        std::string err;
        if (!AnimationAssetCodec::LoadSkeleton(PathToUtf8(resolved), def, &err) || !BuildAnimationSkeleton(def, &err)) {
            const std::string msg = err.empty() ? "Invalid source skeleton." : err;
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        LoadSourceRigFromReference(PathToUtf8(resolved), {});

        std::string ref;
        if (!FileSystem::MakeAssetReference(resolved, ref)) ref = PathToUtf8(resolved);
        const bool modified = m_RetargetDoc.Modify("Set Source Skeleton", [&](AnimationRetargetProfileDefinition& prof) {
            prof.SourceSkeletonRef = ref;
            prof.SourceRigSignature = m_SourceSkeletonDef.CompatibilitySignature;
            if (!m_SourceSkeletonDef.Bones.empty()) {
                const bool hasRoot = !prof.SourceRootBoneName.empty() && m_SourceSkeleton &&
                                     m_SourceSkeleton->FindBoneIndex(prof.SourceRootBoneName) >= 0;
                if (!hasRoot) prof.SourceRootBoneName = m_SourceSkeletonDef.Bones.front().Name;
            }
            return true;
        }, outError);
        if (!modified) return false;
        RefreshRetargetAfterUndoRedo();
        m_StatusBanner = "Set Source Skeleton: " + m_SourceSkeletonDef.Name;
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SetRetargetTargetSkeleton(const std::filesystem::path& skelPath, std::string* outError) {
        if (outError) outError->clear();
        const std::filesystem::path resolved = skelPath.is_absolute() ? skelPath : FileSystem::ResolveAssetPath(skelPath);
        if (resolved.empty() || !FileSystem::Exists(resolved)) {
            const std::string msg = "Target skeleton file not found.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        SkeletonDefinition def;
        std::string err;
        if (!AnimationAssetCodec::LoadSkeleton(PathToUtf8(resolved), def, &err) || !BuildAnimationSkeleton(def, &err)) {
            const std::string msg = err.empty() ? "Invalid target skeleton." : err;
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        LoadRigFromReference(PathToUtf8(resolved), {});

        std::string ref;
        if (!FileSystem::MakeAssetReference(resolved, ref)) ref = PathToUtf8(resolved);
        const bool modified = m_RetargetDoc.Modify("Set Target Skeleton", [&](AnimationRetargetProfileDefinition& prof) {
            prof.TargetSkeletonRef = ref;
            prof.TargetRigSignature = m_RigSignature;
            if (!m_SkeletonDef.Bones.empty()) {
                const bool hasRoot = !prof.TargetRootBoneName.empty() && m_Skeleton &&
                                     m_Skeleton->FindBoneIndex(prof.TargetRootBoneName) >= 0;
                if (!hasRoot) prof.TargetRootBoneName = m_SkeletonDef.Bones.front().Name;
            }
            return true;
        }, outError);
        if (!modified) return false;
        RefreshRetargetAfterUndoRedo();
        m_StatusBanner = "Set Target Skeleton: " + m_SkeletonDef.Name;
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SetRetargetSourceClip(const std::filesystem::path& clipPath, std::string* outError) {
        if (outError) outError->clear();
        const std::filesystem::path resolved = clipPath.is_absolute() ? clipPath : FileSystem::ResolveAssetPath(clipPath);
        if (resolved.empty() || !FileSystem::Exists(resolved)) {
            const std::string msg = "Source animation clip not found.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        AnimationClipDefinition clipDef;
        std::string err;
        if (!AnimationAssetCodec::LoadAnimationClip(PathToUtf8(resolved), clipDef, &err)) {
            if (outError) *outError = err;
            m_StatusBanner = err;
            m_StatusIsError = true;
            return false;
        }
        if (!m_SourceSkeleton && !clipDef.SkeletonRef.empty()) {
            LoadSourceRigFromReference(clipDef.SkeletonRef, PathToUtf8(resolved));
        }
        if (!m_SourceSkeleton) {
            const std::string msg = "Source skeleton must be bound before assigning a source clip.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        if (!clipDef.CompatibilitySignature.empty() &&
            !m_SourceSkeletonDef.CompatibilitySignature.empty() &&
            clipDef.CompatibilitySignature != m_SourceSkeletonDef.CompatibilitySignature) {
            const std::string msg = "Source clip CompatibilitySignature does not match bound Source Skeleton.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }

        m_SourceClipPath = resolved;
        m_SourceClipDef = std::move(clipDef);
        m_SourceClipRuntime = BuildRuntimeClipFromDef(m_SourceClipDef, m_SourceSkeleton);
        m_SourcePreviewProgram.reset();
        m_SourcePreviewAnimator.reset();
        m_SourcePreviewTimeSeconds = 0.0f;
        m_RetargetEvaluatedRev = 0;
        if (m_Mode == AnimationStudioMode::Retarget) {
            EvaluateRetargetPreview();
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        }
        m_StatusBanner = "Assigned Source Clip: " + m_SourceClipDef.Name;
        m_StatusIsError = false;
        return true;
    }

    void AnimationStudioPanel::SetRetargetSourceMeshPath(const std::filesystem::path& meshPath) {
        m_SourceMeshPath = meshPath;
        m_SourcePreviewSceneDirty = true;
        if (m_Mode == AnimationStudioMode::Retarget) {
            RebuildSourcePreviewScene();
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        }
    }

    bool AnimationStudioPanel::AddRetargetMapping(const RetargetJointMapping& mapping, std::string* outError) {
        if (!m_RetargetDoc.AddMapping(mapping, outError)) {
            if (outError && !outError->empty()) {
                m_StatusBanner = *outError;
                m_StatusIsError = true;
            }
            return false;
        }
        RefreshRetargetAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::UpdateRetargetMapping(const RetargetJointMapping& mapping, std::string* outError) {
        if (!m_RetargetDoc.UpdateMapping(mapping, outError)) {
            if (outError && !outError->empty()) {
                m_StatusBanner = *outError;
                m_StatusIsError = true;
            }
            return false;
        }
        RefreshRetargetAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::RemoveRetargetMapping(const AnimationId& mappingId, std::string* outError) {
        if (!m_RetargetDoc.RemoveMapping(mappingId, outError)) {
            if (outError && !outError->empty()) {
                m_StatusBanner = *outError;
                m_StatusIsError = true;
            }
            return false;
        }
        if (m_SelectedMappingId == mappingId) m_SelectedMappingId.clear();
        RefreshRetargetAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    size_t AnimationStudioPanel::AutoMapRetargetBones(std::string* outError) {
        if (outError) outError->clear();
        if (!m_SourceSkeleton || !m_Skeleton) {
            const std::string msg = "Both Source Skeleton and Target Skeleton must be loaded to auto-map joints.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return 0;
        }

        const auto& srcBones = m_SourceSkeleton->GetBones();
        const auto& tgtBones = m_Skeleton->GetBones();
        std::vector<RetargetJointMapping> generated;
        std::vector<bool> tgtUsed(tgtBones.size(), false);

        auto tryFindTarget = [&](const std::string& srcName, bool allowSubstring) -> int {
            const std::string sNorm = NormalizeRetargetJointName(srcName);
            const int sSide = DetectJointSide(srcName);
            for (size_t ti = 0; ti < tgtBones.size(); ++ti) {
                if (tgtUsed[ti]) continue;
                const std::string tNorm = NormalizeRetargetJointName(tgtBones[ti].Name);
                const int tSide = DetectJointSide(tgtBones[ti].Name);
                if (sSide != 0 && tSide != 0 && sSide != tSide) continue;
                if (sNorm == tNorm && !sNorm.empty()) return static_cast<int>(ti);
            }
            if (allowSubstring && !sNorm.empty()) {
                for (size_t ti = 0; ti < tgtBones.size(); ++ti) {
                    if (tgtUsed[ti]) continue;
                    const std::string tNorm = NormalizeRetargetJointName(tgtBones[ti].Name);
                    const int tSide = DetectJointSide(tgtBones[ti].Name);
                    if (sSide != tSide) continue;
                    if (tNorm.find(sNorm) != std::string::npos || sNorm.find(tNorm) != std::string::npos) {
                        return static_cast<int>(ti);
                    }
                }
            }
            return -1;
        };

        for (const auto& sb : srcBones) {
            int ti = tryFindTarget(sb.Name, false);
            if (ti < 0) ti = tryFindTarget(sb.Name, true);
            if (ti >= 0) {
                tgtUsed[static_cast<size_t>(ti)] = true;
                RetargetJointMapping m;
                m.MappingId = GenerateAnimationId();
                m.SourceBoneName = sb.Name;
                m.TargetBoneName = tgtBones[static_cast<size_t>(ti)].Name;
                m.ChainRole = InferRetargetChainRole(m.TargetBoneName);
                m.Required = true;
                generated.push_back(std::move(m));
            }
        }
        if (generated.empty()) {
            const std::string msg = "Auto-map found no matching joints between source and target rigs.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return 0;
        }

        const bool ok = m_RetargetDoc.Modify("Auto-Map Retarget Bones", [&](AnimationRetargetProfileDefinition& prof) {
            prof.JointMappings = generated;
            if (!generated.empty()) {
                for (const auto& m : prof.JointMappings) {
                    if (m.ChainRole == RetargetChainRole::Root) {
                        prof.SourceRootBoneName = m.SourceBoneName;
                        prof.TargetRootBoneName = m.TargetBoneName;
                        break;
                    }
                }
            }
            return true;
        }, outError);
        if (!ok) return 0;

        RefreshRetargetAfterUndoRedo();
        m_StatusBanner = "Auto-mapped " + std::to_string(generated.size()) + " joint pairs.";
        m_StatusIsError = false;
        return generated.size();
    }

    bool AnimationStudioPanel::UpdateRetargetSettings(const std::string& sourceRootBone,
                                                      const std::string& targetRootBone,
                                                      const glm::quat& basisRotation,
                                                      RetargetTransformStrictness strictness,
                                                      RetargetRootTranslationPolicy rootPolicy,
                                                      float rootTranslationScale,
                                                      uint32_t sampleRate,
                                                      bool useExplicitRefPoses,
                                                      std::string* outError) {
        const bool ok = m_RetargetDoc.Modify("Update Retarget Alignment", [&](AnimationRetargetProfileDefinition& prof) {
            prof.SourceRootBoneName = sourceRootBone;
            prof.TargetRootBoneName = targetRootBone;
            prof.SourceToTargetBasisRotation = basisRotation;
            prof.TransformStrictness = strictness;
            prof.RootTranslationPolicy = rootPolicy;
            prof.RootTranslationScale = rootTranslationScale;
            prof.SampleRate = std::max(1u, sampleRate);
            prof.UseExplicitReferencePoses = useExplicitRefPoses;
            return true;
        }, outError);
        if (!ok) {
            if (outError && !outError->empty()) {
                m_StatusBanner = *outError;
                m_StatusIsError = true;
            }
            return false;
        }
        RefreshRetargetAfterUndoRedo();
        m_StatusIsError = false;
        return true;
    }

    bool AnimationStudioPanel::SetRetargetReferencePoseOverride(bool isSource,
                                                                const std::string& boneName,
                                                                const BoneTransform& localTransform,
                                                                std::string* outError) {
        if (boneName.empty()) {
            if (outError) *outError = "Bone name cannot be empty.";
            return false;
        }
        const bool ok = m_RetargetDoc.Modify("Set Reference Pose Override", [&](AnimationRetargetProfileDefinition& prof) {
            auto& entries = isSource ? prof.SourceReferencePose : prof.TargetReferencePose;
            for (auto& e : entries) {
                if (e.BoneName == boneName) {
                    e.LocalTransform = localTransform;
                    prof.UseExplicitReferencePoses = true;
                    return true;
                }
            }
            entries.push_back({ boneName, localTransform });
            prof.UseExplicitReferencePoses = true;
            return true;
        }, outError);
        if (!ok) return false;
        RefreshRetargetAfterUndoRedo();
        return true;
    }

    bool AnimationStudioPanel::ClearRetargetReferencePoseOverrides(bool isSource, std::string* outError) {
        const bool ok = m_RetargetDoc.Modify("Clear Reference Pose Overrides", [&](AnimationRetargetProfileDefinition& prof) {
            auto& entries = isSource ? prof.SourceReferencePose : prof.TargetReferencePose;
            if (entries.empty()) return false;
            entries.clear();
            if (prof.SourceReferencePose.empty() && prof.TargetReferencePose.empty()) {
                prof.UseExplicitReferencePoses = false;
            }
            return true;
        }, outError);
        if (ok) RefreshRetargetAfterUndoRedo();
        return ok;
    }

    bool AnimationStudioPanel::EvaluateRetargetPreview() {
        m_RetargetEvaluatedRev = m_RetargetDoc.GetCurrentRevision();
        if (!m_SourceSkeleton || !m_Skeleton || !m_SourceClipRuntime) {
            return false;
        }
        RetargetBakeOptions opts;
        opts.OutputClipName = m_BakeOutputNameBuf[0] != '\0'
            ? std::string(m_BakeOutputNameBuf)
            : (m_SourceClipDef.Name.empty() ? "RetargetedClip" : m_SourceClipDef.Name + "_Retargeted");
        if (!m_SourceClipPath.empty()) {
            if (!FileSystem::MakeAssetReference(m_SourceClipPath, opts.SourceClipRef)) {
                opts.SourceClipRef = PathToUtf8(m_SourceClipPath);
            }
        }
        if (!m_SourceSkeletonPath.empty()) {
            if (!FileSystem::MakeAssetReference(m_SourceSkeletonPath, opts.SourceSkeletonRef)) {
                opts.SourceSkeletonRef = PathToUtf8(m_SourceSkeletonPath);
            }
        }
        if (!m_SkeletonPath.empty()) {
            if (!FileSystem::MakeAssetReference(m_SkeletonPath, opts.TargetSkeletonRef)) {
                opts.TargetSkeletonRef = PathToUtf8(m_SkeletonPath);
            }
        }
        if (!m_RetargetDoc.GetFilePath().empty()) {
            const std::filesystem::path profPath = PathFromUtf8(m_RetargetDoc.GetFilePath());
            if (!FileSystem::MakeAssetReference(profPath, opts.RetargetProfileRef)) {
                opts.RetargetProfileRef = m_RetargetDoc.GetFilePath();
            }
        }

        const bool ok = m_RetargetDoc.EvaluatePreviewBake(m_SourceClipDef, m_SourceSkeletonDef, m_SkeletonDef, opts);
        if (ok && m_RetargetDoc.GetLastReadyBakedClip()) {
            m_RetargetBakedPreviewClip.reset();
            m_RetargetTargetProgram.reset();
            m_RetargetTargetAnimator.reset();
        }
        if (m_Mode == AnimationStudioMode::Retarget) {
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        }
        return ok;
    }

    RetargetBakeResult AnimationStudioPanel::BakeRetargetTargetClip(const std::filesystem::path& outputPath,
                                                                    const std::string& outputClipName,
                                                                    std::string* outError) {
        if (outError) outError->clear();
        RetargetBakeResult failRes;
        if (!m_SourceSkeleton || !m_Skeleton || !m_SourceClipRuntime) {
            failRes.Errors.push_back("Assign Source Skeleton, Target Skeleton, and Source Clip before baking.");
            if (outError) *outError = failRes.Errors.front();
            m_StatusBanner = failRes.Errors.front();
            m_StatusIsError = true;
            return failRes;
        }
        if (outputPath.empty()) {
            failRes.Errors.push_back("Output target clip path cannot be empty.");
            if (outError) *outError = failRes.Errors.front();
            m_StatusBanner = failRes.Errors.front();
            m_StatusIsError = true;
            return failRes;
        }

        RetargetBakeOptions opts;
        opts.OutputClipName = !outputClipName.empty()
            ? outputClipName
            : (m_SourceClipDef.Name.empty() ? PathToUtf8(outputPath.stem()) : m_SourceClipDef.Name + "_Retargeted");
        if (!m_SourceClipPath.empty()) {
            if (!FileSystem::MakeAssetReference(m_SourceClipPath, opts.SourceClipRef)) {
                opts.SourceClipRef = PathToUtf8(m_SourceClipPath);
            }
        }
        if (!m_SourceSkeletonPath.empty()) {
            if (!FileSystem::MakeAssetReference(m_SourceSkeletonPath, opts.SourceSkeletonRef)) {
                opts.SourceSkeletonRef = PathToUtf8(m_SourceSkeletonPath);
            }
        }
        if (!m_SkeletonPath.empty()) {
            if (!FileSystem::MakeAssetReference(m_SkeletonPath, opts.TargetSkeletonRef)) {
                opts.TargetSkeletonRef = PathToUtf8(m_SkeletonPath);
            }
        }
        if (!m_RetargetDoc.GetFilePath().empty()) {
            const std::filesystem::path profPath = PathFromUtf8(m_RetargetDoc.GetFilePath());
            if (!FileSystem::MakeAssetReference(profPath, opts.RetargetProfileRef)) {
                opts.RetargetProfileRef = m_RetargetDoc.GetFilePath();
            }
        }

        const std::filesystem::path absOut = outputPath.is_absolute()
            ? outputPath
            : (FileSystem::GetAssetDirectory() / outputPath);
        RetargetBakeResult res = m_RetargetDoc.BakeAndPublish(
            PathToUtf8(absOut), m_SourceClipDef, m_SourceSkeletonDef, m_SkeletonDef, opts);
        if (!res.Success) {
            const std::string msg = res.Errors.empty() ? "Retarget bake failed." : res.Errors.front();
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return res;
        }

        m_LastBakedClipPath = absOut;
        std::snprintf(m_BakeOutputPathBuf, sizeof(m_BakeOutputPathBuf), "%s", PathToUtf8(absOut).c_str());
        AssetManager::GetOrCreateMetadata(absOut);
        DiscoverCompatibleClipPaths();
        m_RetargetBakedPreviewClip.reset();
        m_RetargetTargetProgram.reset();
        m_RetargetTargetAnimator.reset();
        if (m_Mode == AnimationStudioMode::Retarget) {
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        }
        NotifyPublished(absOut);
        m_StatusBanner = "Baked Target Clip: " + PathToUtf8(absOut.filename());
        m_StatusIsError = false;
        return res;
    }

    bool AnimationStudioPanel::OpenBakedRetargetClipInClipMode(std::string* outError) {
        if (m_LastBakedClipPath.empty() || !FileSystem::Exists(m_LastBakedClipPath)) {
            const std::string msg = "No baked target clip on disk yet.";
            if (outError) *outError = msg;
            m_StatusBanner = msg;
            m_StatusIsError = true;
            return false;
        }
        const bool ok = OpenAsset(m_LastBakedClipPath, outError);
        if (ok && m_OnOpenClip) {
            m_OnOpenClip(m_LastBakedClipPath);
        }
        return ok;
    }

    bool AnimationStudioPanel::ReloadRetargetDocument(bool discardDirty, std::string* outError) {
        if (m_RetargetDoc.GetFilePath().empty()) {
            m_RetargetDoc.NewProfile("NewRetargetProfile");
            RefreshRetargetAfterUndoRedo();
            return true;
        }
        const LifecycleResult res = m_RetargetDoc.Reload(outError);
        if (res == LifecycleResult::PendingConfirmation) {
            if (!discardDirty) {
                if (outError) *outError = "Retarget profile has unsaved changes.";
                return false;
            }
            if (m_RetargetDoc.ConfirmDiscardAndProceed(outError) != LifecycleResult::Executed) {
                m_RetargetDoc.CancelPendingAction();
                return false;
            }
        } else if (res != LifecycleResult::Executed) {
            return false;
        }
        RefreshRetargetAfterUndoRedo();
        return true;
    }

    void AnimationStudioPanel::RefreshRetargetAfterUndoRedo() {
        m_RetargetEvaluatedRev = 0;
        if (m_Mode == AnimationStudioMode::Retarget) {
            EvaluateRetargetPreview();
            UpdateRetargetPreviewPoses(m_PreviewTimeSeconds, m_SourcePreviewTimeSeconds);
        }
    }


    void AnimationStudioPanel::RenderSourcePreviewPane(float width, float height) {
        ImGui::BeginChild("##AnimSourcePreviewPane", ImVec2(width, height), true);
        {
            ImGui::TextColored(EditorTheme::CatAnimation, "Source Rig Preview");
            ImGui::SameLine();
            std::string curSrcMesh = m_SourceMeshPath.empty() ? "<None>" : PathToUtf8(m_SourceMeshPath.filename());
            ImGui::SetNextItemWidth(130.0f);
            if (ImGui::BeginCombo("##RetargetSrcMeshCombo", curSrcMesh.c_str())) {
                for (const auto& candidate : m_CompatibleSourceMeshPaths) {
                    const bool selected = PathsReferToSameFile(candidate, m_SourceMeshPath);
                    if (ImGui::Selectable(PathToUtf8(candidate.filename()).c_str(), selected)) {
                        SetRetargetSourceMeshPath(candidate);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::Checkbox("Sync Play", &m_RetargetSyncPlayback);
            ImGui::SameLine();
            ImGui::Checkbox("Sync Cam", &m_RetargetSyncCamera);

            ImVec2 viewSize = ImGui::GetContentRegionAvail();
            viewSize.y = std::max(64.0f, viewSize.y - 34.0f);
            if (viewSize.x >= 32.0f && viewSize.y >= 32.0f) {
                SetSourcePreviewSize(static_cast<uint32_t>(viewSize.x), static_cast<uint32_t>(viewSize.y));
                RenderSourcePreviewToTarget();

                if (RHI::RHIDevice::Get().IsNativeReady() &&
                    m_SourcePreviewRHIViewport && m_SourcePreviewRHIViewport->GetImTextureID()) {
                    ImGui::Image((ImTextureID)m_SourcePreviewRHIViewport->GetImTextureID(), viewSize);
                } else {
                    ImGui::Dummy(viewSize);
                }

                if (!m_RetargetSyncCamera && ImGui::IsItemHovered()) {
                    const ImGuiIO& io = ImGui::GetIO();
                    const bool altDrag = io.KeyAlt && ImGui::IsMouseDragging(ImGuiMouseButton_Left);
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || altDrag) {
                        const ImGuiMouseButton btn = altDrag ? ImGuiMouseButton_Left : ImGuiMouseButton_Right;
                        const ImVec2 delta = ImGui::GetMouseDragDelta(btn);
                        ImGui::ResetMouseDragDelta(btn);
                        m_SourceCameraYaw += delta.x * 0.45f;
                        m_SourceCameraPitch = std::clamp(m_SourceCameraPitch + delta.y * 0.45f, -85.0f, 85.0f);
                    }
                    const float wheel = io.MouseWheel;
                    if (std::abs(wheel) > 1e-3f) {
                        m_SourceCameraZoom = std::clamp(m_SourceCameraZoom * (1.0f - wheel * 0.1f), 0.2f, 5.0f);
                    }
                }
            }

            const float srcDur = std::max(0.001f, m_SourceClipRuntime ? m_SourceClipDef.Duration : 1.0f);
            float srcT = m_SourcePreviewTimeSeconds;
            ImGui::SetNextItemWidth(std::max(120.0f, width - 85.0f));
            if (ImGui::SliderFloat("##SrcTimeScrub", &srcT, 0.0f, srcDur, "Src %.3fs")) {
                m_Playing = false;
                SetSourcePreviewTimeSeconds(srcT);
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%.2fs", srcDur);
        }
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderRetargetSetupTab() {
        const auto& def = m_RetargetDoc.GetDefinition();
        ImGui::Text("Profile: %s", def.Name.c_str());
        ImGui::TextDisabled("Source Skel: %s", m_SourceSkeletonPath.empty() ? "<Unassigned>" : PathToUtf8(m_SourceSkeletonPath.filename()).c_str());
        ImGui::TextDisabled("Target Skel: %s", m_SkeletonPath.empty() ? "<Unassigned>" : PathToUtf8(m_SkeletonPath.filename()).c_str());

        if (ImGui::Button("Pick Source Skeleton...")) {
            const auto dir = !m_SourceSkeletonPath.empty() ? m_SourceSkeletonPath.parent_path() : FileSystem::GetAssetDirectory();
            const std::string picked = FileDialogs::OpenFile("Skeleton Asset (*.kiteasset)\0*.kiteasset\0", PathToUtf8(dir).c_str());
            if (!picked.empty()) SetRetargetSourceSkeleton(PathFromUtf8(picked));
        }
        ImGui::SameLine();
        if (ImGui::Button("Pick Target Skeleton...")) {
            const auto dir = !m_SkeletonPath.empty() ? m_SkeletonPath.parent_path() : FileSystem::GetAssetDirectory();
            const std::string picked = FileDialogs::OpenFile("Skeleton Asset (*.kiteasset)\0*.kiteasset\0", PathToUtf8(dir).c_str());
            if (!picked.empty()) SetRetargetTargetSkeleton(PathFromUtf8(picked));
        }

        ImGui::Separator();
        ImGui::TextDisabled("Source Clip:");
        ImGui::SameLine();
        const std::string clipLabel = m_SourceClipPath.empty() ? "<Select Clip>" : PathToUtf8(m_SourceClipPath.filename());
        ImGui::SetNextItemWidth(180.0f);
        if (ImGui::BeginCombo("##RetargetSrcClipCombo", clipLabel.c_str())) {
            for (const auto& candidate : m_CompatibleSourceClipPaths) {
                const bool selected = PathsReferToSameFile(candidate, m_SourceClipPath);
                if (ImGui::Selectable(PathToUtf8(candidate.filename()).c_str(), selected)) {
                    SetRetargetSourceClip(candidate);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Browse Clip...")) {
            const auto dir = !m_SourceClipPath.empty() ? m_SourceClipPath.parent_path() : FileSystem::GetAssetDirectory();
            const std::string picked = FileDialogs::OpenFile("Clip Asset (*.kiteasset)\0*.kiteasset\0", PathToUtf8(dir).c_str());
            if (!picked.empty()) SetRetargetSourceClip(PathFromUtf8(picked));
        }

        ImGui::Separator();
        ImGui::TextDisabled("Target Clip Bake & Atomic Rebake:");
        ImGui::InputText("Clip Name##RetargetBakeName", m_BakeOutputNameBuf, sizeof(m_BakeOutputNameBuf));
        ImGui::InputText("Output Path##RetargetBakeOut", m_BakeOutputPathBuf, sizeof(m_BakeOutputPathBuf));
        if (ImGui::Button("Bake / Rebake Target Clip")) {
            if (m_BakeOutputPathBuf[0] != '\0') {
                BakeRetargetTargetClip(PathFromUtf8(m_BakeOutputPathBuf), m_BakeOutputNameBuf);
            }
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(m_LastBakedClipPath.empty());
        if (ImGui::Button("Open Baked Clip")) {
            OpenBakedRetargetClipInClipMode();
        }
        ImGui::EndDisabled();
        if (!m_LastBakedClipPath.empty()) {
            ImGui::TextColored(EditorTheme::PlayGreen, "Last Baked: %s", PathToUtf8(m_LastBakedClipPath.filename()).c_str());
        }
        ImGui::Separator();
        ImGui::Checkbox("Live Runtime Retarget Preview", &m_RetargetLiveRuntimePreview);
    }

    void AnimationStudioPanel::RenderRetargetMappingsTab() {
        const auto& def = m_RetargetDoc.GetDefinition();
        if (ImGui::Button("Auto-Map Joints")) {
            AutoMapRetargetBones();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(%zu mappings)", def.JointMappings.size());

        if (m_SourceSkeleton && m_Skeleton &&
            !m_SourceSkeleton->GetBones().empty() && !m_Skeleton->GetBones().empty()) {
            const auto& srcBones = m_SourceSkeleton->GetBones();
            const auto& tgtBones = m_Skeleton->GetBones();
            m_NewMapSourceIdx = std::clamp(m_NewMapSourceIdx, 0, static_cast<int>(srcBones.size()) - 1);
            m_NewMapTargetIdx = std::clamp(m_NewMapTargetIdx, 0, static_cast<int>(tgtBones.size()) - 1);
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::BeginCombo("##NewMapSrc", srcBones[m_NewMapSourceIdx].Name.c_str())) {
                for (int i = 0; i < static_cast<int>(srcBones.size()); ++i) {
                    if (ImGui::Selectable(srcBones[i].Name.c_str(), i == m_NewMapSourceIdx)) m_NewMapSourceIdx = i;
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::BeginCombo("##NewMapTgt", tgtBones[m_NewMapTargetIdx].Name.c_str())) {
                for (int i = 0; i < static_cast<int>(tgtBones.size()); ++i) {
                    if (ImGui::Selectable(tgtBones[i].Name.c_str(), i == m_NewMapTargetIdx)) m_NewMapTargetIdx = i;
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::Checkbox("Req##NewMapReq", &m_NewMapRequired);
            ImGui::SameLine();
            if (ImGui::SmallButton("+ Map")) {
                RetargetJointMapping m;
                m.MappingId = GenerateAnimationId();
                m.SourceBoneName = srcBones[m_NewMapSourceIdx].Name;
                m.TargetBoneName = tgtBones[m_NewMapTargetIdx].Name;
                m.ChainRole = InferRetargetChainRole(m.TargetBoneName);
                m.Required = m_NewMapRequired;
                AddRetargetMapping(m);
            }
        }

        ImGui::Separator();
        ImGui::BeginChild("##RetargetMappingList", ImVec2(0.0f, 0.0f), false);
        for (const auto& m : def.JointMappings) {
            ImGui::PushID(m.MappingId.c_str());
            const bool selected = (m_SelectedMappingId == m.MappingId);
            std::string row = m.SourceBoneName + " -> " + m.TargetBoneName + " [" + RetargetChainRoleLabel(m.ChainRole) + "]";
            if (ImGui::Selectable(row.c_str(), selected, 0, ImVec2(std::max(100.0f, ImGui::GetContentRegionAvail().x - 28.0f), 0.0f))) {
                m_SelectedMappingId = m.MappingId;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) {
                RemoveRetargetMapping(m.MappingId);
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
    }

    void AnimationStudioPanel::RenderRetargetAlignmentTab() {
        const auto& def = m_RetargetDoc.GetDefinition();
        int strictIdx = static_cast<int>(def.TransformStrictness);
        const char* strictItems[] = { "StrictRotationOnly", "PreserveTargetOffsets" };
        if (ImGui::Combo("Strictness", &strictIdx, strictItems, 2)) {
            UpdateRetargetSettings(def.SourceRootBoneName, def.TargetRootBoneName, def.SourceToTargetBasisRotation,
                                   static_cast<RetargetTransformStrictness>(strictIdx),
                                   def.RootTranslationPolicy, def.RootTranslationScale,
                                   def.SampleRate, def.UseExplicitReferencePoses);
        }

        int policyIdx = static_cast<int>(def.RootTranslationPolicy);
        const char* policyItems[] = { "InPlace", "TransferScaled", "TransferProportional" };
        if (ImGui::Combo("Root Policy", &policyIdx, policyItems, 3)) {
            UpdateRetargetSettings(def.SourceRootBoneName, def.TargetRootBoneName, def.SourceToTargetBasisRotation,
                                   def.TransformStrictness, static_cast<RetargetRootTranslationPolicy>(policyIdx),
                                   def.RootTranslationScale, def.SampleRate, def.UseExplicitReferencePoses);
        }

        float scale = def.RootTranslationScale;
        if (ImGui::DragFloat("Root Scale", &scale, 0.02f, 0.01f, 10.0f)) {
            UpdateRetargetSettings(def.SourceRootBoneName, def.TargetRootBoneName, def.SourceToTargetBasisRotation,
                                   def.TransformStrictness, def.RootTranslationPolicy,
                                   std::max(0.01f, scale), def.SampleRate, def.UseExplicitReferencePoses);
        }

        int sampleRate = static_cast<int>(def.SampleRate);
        if (ImGui::DragInt("Sample Rate (Hz)", &sampleRate, 1.0f, 5, 120)) {
            UpdateRetargetSettings(def.SourceRootBoneName, def.TargetRootBoneName, def.SourceToTargetBasisRotation,
                                   def.TransformStrictness, def.RootTranslationPolicy,
                                   def.RootTranslationScale, static_cast<uint32_t>(std::max(5, sampleRate)), def.UseExplicitReferencePoses);
        }

        glm::vec3 basisEuler = glm::degrees(glm::eulerAngles(def.SourceToTargetBasisRotation));
        if (ImGui::DragFloat3("Basis Rot (deg)", &basisEuler.x, 1.0f, -180.0f, 180.0f)) {
            const glm::quat q = glm::normalize(glm::quat(glm::radians(basisEuler)));
            UpdateRetargetSettings(def.SourceRootBoneName, def.TargetRootBoneName, q,
                                   def.TransformStrictness, def.RootTranslationPolicy,
                                   def.RootTranslationScale, def.SampleRate, def.UseExplicitReferencePoses);
        }

        bool explicitRef = def.UseExplicitReferencePoses;
        if (ImGui::Checkbox("Use Explicit Reference Poses", &explicitRef)) {
            UpdateRetargetSettings(def.SourceRootBoneName, def.TargetRootBoneName, def.SourceToTargetBasisRotation,
                                   def.TransformStrictness, def.RootTranslationPolicy,
                                   def.RootTranslationScale, def.SampleRate, explicitRef);
        }
        ImGui::TextDisabled("Ref Overrides: Src=%zu, Tgt=%zu",
                            def.SourceReferencePose.size(), def.TargetReferencePose.size());
        if (ImGui::SmallButton("Clear Src Ref")) ClearRetargetReferencePoseOverrides(true);
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear Tgt Ref")) ClearRetargetReferencePoseOverrides(false);
    }

    void AnimationStudioPanel::RenderRetargetDiagnosticsTab() {
        const auto& errs = m_RetargetDoc.GetLastBakeErrors();
        const auto& diags = m_RetargetDoc.GetLastBakeDiagnostics();
        const auto* ready = m_RetargetDoc.GetLastReadyBakedClip();
        if (ready) {
            ImGui::TextColored(EditorTheme::PlayGreen, "Preview Ready: %s (%zu ch, %zu curves, %zu events)",
                               ready->Name.c_str(), ready->Channels.size(), ready->Curves.size(), ready->Events.size());
        } else {
            ImGui::TextDisabled("Preview not baked yet.");
        }
        ImGui::Separator();
        if (errs.empty()) {
            ImGui::TextColored(EditorTheme::PlayGreen, "Validation Errors: 0");
        } else {
            for (const auto& e : errs) {
                ImGui::TextColored(EditorTheme::StopRed, "[Error] %s", e.c_str());
            }
        }
        for (const auto& d : diags) {
            ImGui::TextColored(EditorTheme::WarningAmber, "[Info] %s", d.c_str());
        }
    }

    void AnimationStudioPanel::RenderRetargetMode(float height) {
        ImGui::BeginChild("##AnimRetargetInspector", ImVec2(0.0f, height), true);
        struct TabDef { RetargetAuthoringTab Tab; const char* Label; };
        const TabDef tabs[] = {
            { RetargetAuthoringTab::Setup,       "Setup" },
            { RetargetAuthoringTab::Mappings,    "Mappings" },
            { RetargetAuthoringTab::Alignment,   "Alignment" },
            { RetargetAuthoringTab::Diagnostics, "Diag" }
        };
        for (size_t i = 0; i < 4; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, 3.0f);
            const bool active = (m_RetargetTab == tabs[i].Tab);
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::CatAnimation);
            if (ImGui::SmallButton((std::string(tabs[i].Label) + "##RetargetTab").c_str())) {
                m_RetargetTab = tabs[i].Tab;
            }
            if (active) ImGui::PopStyleColor();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Reload##Retarget")) {
            ReloadRetargetDocument(false);
        }
        ImGui::Separator();

        switch (m_RetargetTab) {
            case RetargetAuthoringTab::Setup:       RenderRetargetSetupTab(); break;
            case RetargetAuthoringTab::Mappings:    RenderRetargetMappingsTab(); break;
            case RetargetAuthoringTab::Alignment:   RenderRetargetAlignmentTab(); break;
            case RetargetAuthoringTab::Diagnostics: RenderRetargetDiagnosticsTab(); break;
        }
        ImGui::EndChild();
    }


} // namespace Kite
