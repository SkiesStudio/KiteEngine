#include <Kite/AnimationRetargeter.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationPose.hpp>
#include <Kite/FileSystem.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace Kite {
namespace {

    bool IsFiniteFloat(float v) {
        return std::isfinite(v);
    }

    bool IsFiniteVec3(const glm::vec3& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    bool IsFiniteQuat(const glm::quat& q) {
        return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
    }

    bool IsBoneAncestor(const Skeleton& skel, int potentialAncestor, int boneIdx) {
        if (potentialAncestor < 0 || boneIdx < 0) return false;
        int curr = skel.GetBones()[static_cast<size_t>(boneIdx)].ParentID;
        int guard = static_cast<int>(skel.GetBoneCount()) + 1;
        while (curr >= 0 && curr < static_cast<int>(skel.GetBoneCount()) && guard-- > 0) {
            if (curr == potentialAncestor) return true;
            curr = skel.GetBones()[static_cast<size_t>(curr)].ParentID;
        }
        return false;
    }

    bool BuildRefLocalPose(const Skeleton& skel,
                           const std::vector<RetargetReferencePoseEntry>& overrides,
                           const char* label,
                           std::vector<BoneTransform>& outLocal,
                           std::vector<std::string>& outErrors) {
        const size_t count = skel.GetBoneCount();
        outLocal.resize(count);
        for (size_t i = 0; i < count; ++i) {
            BoneTransform bind;
            skel.GetBones()[i].GetBindTransform(bind);
            bind.Rotation = glm::dot(bind.Rotation, bind.Rotation) > 1e-8f
                ? glm::normalize(bind.Rotation)
                : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            outLocal[i] = bind;
        }
        for (const auto& entry : overrides) {
            const int idx = skel.FindBoneIndex(entry.BoneName);
            if (idx < 0) {
                outErrors.push_back(std::string(label) + " references unknown bone '" + entry.BoneName + "'");
                return false;
            }
            BoneTransform tr = entry.LocalTransform;
            if (!IsFiniteVec3(tr.Translation) || !IsFiniteQuat(tr.Rotation) ||
                glm::dot(tr.Rotation, tr.Rotation) < 1e-8f ||
                !IsFiniteVec3(tr.Scale) || tr.Scale.x <= 1e-5f || tr.Scale.y <= 1e-5f || tr.Scale.z <= 1e-5f) {
                outErrors.push_back(std::string(label) + " contains invalid TRS for bone '" + entry.BoneName + "'");
                return false;
            }
            tr.Rotation = glm::normalize(tr.Rotation);
            outLocal[static_cast<size_t>(idx)] = tr;
        }
        return true;
    }

    void ComputeGlobalRotationsAndMatrices(const Skeleton& skel,
                                           const std::vector<size_t>& evalOrder,
                                           const std::vector<BoneTransform>& local,
                                           std::vector<glm::quat>& outGlobalRot,
                                           std::vector<glm::mat4>& outGlobalMats) {
        const size_t count = skel.GetBoneCount();
        outGlobalRot.assign(count, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        outGlobalMats.assign(count, glm::mat4(1.0f));
        const auto& bones = skel.GetBones();
        for (const size_t idx : evalOrder) {
            const int p = bones[idx].ParentID;
            const glm::quat parentRot = (p >= 0 && static_cast<size_t>(p) < count)
                ? outGlobalRot[static_cast<size_t>(p)]
                : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            const glm::mat4 parentMat = (p >= 0 && static_cast<size_t>(p) < count)
                ? outGlobalMats[static_cast<size_t>(p)]
                : glm::mat4(1.0f);
            outGlobalRot[idx] = glm::normalize(parentRot * glm::normalize(local[idx].Rotation));
            outGlobalMats[idx] = parentMat * local[idx].ToMatrix();
        }
    }

    int ResolveRootBoneIndex(const Skeleton& skel, const std::string& preferredName) {
        if (!preferredName.empty()) {
            const int idx = skel.FindBoneIndex(preferredName);
            if (idx >= 0) return idx;
        }
        if (skel.GetRootBoneIndex() >= 0) return skel.GetRootBoneIndex();
        return skel.GetBoneCount() > 0 ? 0 : -1;
    }

    float EstimateReferenceHeight(const Skeleton& skel,
                                  int rootIdx,
                                  const std::vector<glm::mat4>& globalMats,
                                  const std::vector<int>& candidateChildIndices) {
        if (rootIdx < 0 || static_cast<size_t>(rootIdx) >= globalMats.size()) return 0.0f;
        const float rootY = std::abs(globalMats[static_cast<size_t>(rootIdx)][3].y);
        if (rootY > 1e-4f) return rootY;

        const glm::vec3 rootPos = glm::vec3(globalMats[static_cast<size_t>(rootIdx)][3]);
        const auto& bones = skel.GetBones();

        // Prefer reference pelvis/hip height (direct mapped child of ground root) over distal limb reach.
        float bestDirectChildHeight = 0.0f;
        for (const int idx : candidateChildIndices) {
            if (idx >= 0 && idx != rootIdx && static_cast<size_t>(idx) < globalMats.size() &&
                bones[static_cast<size_t>(idx)].ParentID == rootIdx) {
                const float dy = std::abs(globalMats[static_cast<size_t>(idx)][3].y - rootPos.y);
                bestDirectChildHeight = std::max(bestDirectChildHeight, dy);
            }
        }
        if (bestDirectChildHeight > 1e-4f) return bestDirectChildHeight;

        float bestChildSpan = 0.0f;
        for (const int idx : candidateChildIndices) {
            if (idx >= 0 && idx != rootIdx && static_cast<size_t>(idx) < globalMats.size()) {
                const float dy = std::abs(globalMats[static_cast<size_t>(idx)][3].y - rootPos.y);
                const float dist = glm::length(glm::vec3(globalMats[static_cast<size_t>(idx)][3]) - rootPos);
                bestChildSpan = std::max(bestChildSpan, std::max(dy, dist));
            }
        }
        return bestChildSpan;
    }

    // Strip world +Y yaw heading while preserving pitch & roll tilt for InPlace root retargeting
    glm::quat RemoveYawFromGlobalDelta(const glm::quat& delta) {
        const glm::vec3 fwd = delta * glm::vec3(0.0f, 0.0f, 1.0f);
        glm::vec2 horiz(fwd.x, fwd.z);
        const float lenSq = glm::dot(horiz, horiz);
        if (lenSq < 1e-6f) return delta;
        horiz /= std::sqrt(lenSq);
        const float yaw = std::atan2(horiz.x, horiz.y);
        const glm::quat invYaw = glm::angleAxis(-yaw, glm::vec3(0.0f, 1.0f, 0.0f));
        return glm::normalize(invYaw * delta);
    }

    bool TryRemapEventJoint(const std::string& srcBone,
                            const std::unordered_map<std::string, std::string>& srcToTgt,
                            std::string& outTgtBone) {
        const auto it = srcToTgt.find(srcBone);
        if (it == srcToTgt.end()) return false;
        outTgtBone = it->second;
        return true;
    }

} // namespace

    RetargetValidationResult AnimationRetargeter::ValidateProfileForRigs(const AnimationRetargetProfileDefinition& profile,
                                                                         const SkeletonDefinition& sourceRig,
                                                                         const SkeletonDefinition& targetRig) {
        RetargetValidationResult result;
        if (!profile.Validate(&result.Errors)) return result;
        if (!sourceRig.Validate(&result.Errors) || !targetRig.Validate(&result.Errors)) return result;

        if (!profile.SourceRigSignature.empty()) {
            const std::string expectedSig = !sourceRig.CompatibilitySignature.empty()
                ? sourceRig.CompatibilitySignature
                : SkeletonDefinition::ComputeSignature(sourceRig.Bones);
            if (profile.SourceRigSignature != expectedSig) {
                result.Errors.push_back("SourceRigSignature mismatch against source skeleton");
            }
        }
        if (!profile.TargetRigSignature.empty()) {
            const std::string expectedSig = !targetRig.CompatibilitySignature.empty()
                ? targetRig.CompatibilitySignature
                : SkeletonDefinition::ComputeSignature(targetRig.Bones);
            if (profile.TargetRigSignature != expectedSig) {
                result.Errors.push_back("TargetRigSignature mismatch against target skeleton");
            }
        }

        std::string skelDiag;
        const auto srcSkel = BuildAnimationSkeleton(sourceRig, &skelDiag);
        if (!srcSkel) result.Errors.push_back("Invalid source skeleton: " + skelDiag);
        const auto tgtSkel = BuildAnimationSkeleton(targetRig, &skelDiag);
        if (!tgtSkel) result.Errors.push_back("Invalid target skeleton: " + skelDiag);
        if (!srcSkel || !tgtSkel || !result.Errors.empty()) return result;

        struct MappedIndices { int Src = -1; int Tgt = -1; };
        std::vector<MappedIndices> resolved;
        resolved.reserve(profile.JointMappings.size());

        for (size_t i = 0; i < profile.JointMappings.size(); ++i) {
            const auto& m = profile.JointMappings[i];
            const int sIdx = srcSkel->FindBoneIndex(m.SourceBoneName);
            const int tIdx = tgtSkel->FindBoneIndex(m.TargetBoneName);
            if (sIdx < 0) {
                if (m.Required) {
                    result.Errors.push_back("Missing required source joint '" + m.SourceBoneName + "'");
                } else {
                    result.Warnings.push_back("Optional unmapped source joint '" + m.SourceBoneName + "' skipped");
                }
                continue;
            }
            if (tIdx < 0) {
                if (m.Required) {
                    result.Errors.push_back("Missing required target joint '" + m.TargetBoneName + "'");
                } else {
                    result.Warnings.push_back("Optional unmapped target joint '" + m.TargetBoneName + "' skipped");
                }
                continue;
            }
            resolved.push_back({ sIdx, tIdx });
        }

        // Verify topology consistency: mapped ancestor ordering must never invert between source & target rigs
        for (size_t a = 0; a < resolved.size(); ++a) {
            for (size_t b = 0; b < resolved.size(); ++b) {
                if (a == b) continue;
                const bool srcAnc = IsBoneAncestor(*srcSkel, resolved[a].Src, resolved[b].Src);
                const bool tgtAncReversed = IsBoneAncestor(*tgtSkel, resolved[b].Tgt, resolved[a].Tgt);
                if (srcAnc && tgtAncReversed) {
                    result.Errors.push_back("Inverted chain topology between '" +
                        srcSkel->GetBones()[static_cast<size_t>(resolved[a].Src)].Name + "' -> '" +
                        srcSkel->GetBones()[static_cast<size_t>(resolved[b].Src)].Name + "' on target rig");
                }
            }
        }

        if (!profile.SourceRootBoneName.empty() && srcSkel->FindBoneIndex(profile.SourceRootBoneName) < 0) {
            result.Errors.push_back("SourceRootBoneName '" + profile.SourceRootBoneName + "' not found in source rig");
        }
        if (!profile.TargetRootBoneName.empty() && tgtSkel->FindBoneIndex(profile.TargetRootBoneName) < 0) {
            result.Errors.push_back("TargetRootBoneName '" + profile.TargetRootBoneName + "' not found in target rig");
        }

        if (profile.UseExplicitReferencePoses) {
            std::vector<BoneTransform> dummy;
            BuildRefLocalPose(*srcSkel, profile.SourceReferencePose, "SourceReferencePose", dummy, result.Errors);
            BuildRefLocalPose(*tgtSkel, profile.TargetReferencePose, "TargetReferencePose", dummy, result.Errors);
        }

        result.Valid = result.Errors.empty();
        return result;
    }

    RetargetBakeResult AnimationRetargeter::BakeClip(const AnimationClipDefinition& sourceClip,
                                                      const SkeletonDefinition& sourceRig,
                                                      const SkeletonDefinition& targetRig,
                                                      const AnimationRetargetProfileDefinition& profile,
                                                      const RetargetBakeOptions& options) {
        RetargetBakeResult result;
        if (!sourceClip.Validate(&result.Errors)) return result;

        const RetargetValidationResult validation = ValidateProfileForRigs(profile, sourceRig, targetRig);
        result.Errors.insert(result.Errors.end(), validation.Errors.begin(), validation.Errors.end());
        result.Diagnostics.insert(result.Diagnostics.end(), validation.Warnings.begin(), validation.Warnings.end());
        if (!validation.Valid) return result;

        const std::string srcRigSig = !sourceRig.CompatibilitySignature.empty()
            ? sourceRig.CompatibilitySignature
            : SkeletonDefinition::ComputeSignature(sourceRig.Bones);
        const std::string tgtRigSig = !targetRig.CompatibilitySignature.empty()
            ? targetRig.CompatibilitySignature
            : SkeletonDefinition::ComputeSignature(targetRig.Bones);
        if (!sourceClip.CompatibilitySignature.empty() && sourceClip.CompatibilitySignature != srcRigSig) {
            result.Errors.push_back("Source clip CompatibilitySignature does not match source rig");
            return result;
        }

        std::string skelDiag;
        const auto srcSkel = BuildAnimationSkeleton(sourceRig, &skelDiag);
        const auto tgtSkel = BuildAnimationSkeleton(targetRig, &skelDiag);
        std::vector<size_t> srcEvalOrder, tgtEvalOrder;
        if (!srcSkel || !tgtSkel ||
            !srcSkel->BuildEvaluationOrder(srcEvalOrder) ||
            !tgtSkel->BuildEvaluationOrder(tgtEvalOrder)) {
            result.Errors.push_back("Failed building skeleton evaluation order for retarget bake");
            return result;
        }

        const size_t srcCount = srcSkel->GetBoneCount();
        const size_t tgtCount = tgtSkel->GetBoneCount();

        std::vector<BoneTransform> srcRefLocal, tgtRefLocal;
        const std::vector<RetargetReferencePoseEntry> emptyOverrides;
        if (!BuildRefLocalPose(*srcSkel, profile.UseExplicitReferencePoses ? profile.SourceReferencePose : emptyOverrides, "SourceReferencePose", srcRefLocal, result.Errors) ||
            !BuildRefLocalPose(*tgtSkel, profile.UseExplicitReferencePoses ? profile.TargetReferencePose : emptyOverrides, "TargetReferencePose", tgtRefLocal, result.Errors)) {
            return result;
        }

        std::vector<glm::quat> srcRefGlobalRot, tgtRefGlobalRot;
        std::vector<glm::mat4> srcRefGlobalMats, tgtRefGlobalMats;
        ComputeGlobalRotationsAndMatrices(*srcSkel, srcEvalOrder, srcRefLocal, srcRefGlobalRot, srcRefGlobalMats);
        ComputeGlobalRotationsAndMatrices(*tgtSkel, tgtEvalOrder, tgtRefLocal, tgtRefGlobalRot, tgtRefGlobalMats);

        const int srcRootIdx = ResolveRootBoneIndex(*srcSkel, profile.SourceRootBoneName);
        const int tgtRootIdx = ResolveRootBoneIndex(*tgtSkel, profile.TargetRootBoneName);

        // Build target -> source mapping lookup & source -> target name table
        std::vector<int> tgtToSrc(tgtCount, -1);
        std::vector<bool> tgtIsRootMapped(tgtCount, false);
        std::unordered_map<std::string, std::string> srcToTgtName;
        std::vector<int> srcMappedIndices, tgtMappedIndices;

        for (const auto& m : profile.JointMappings) {
            const int sIdx = srcSkel->FindBoneIndex(m.SourceBoneName);
            const int tIdx = tgtSkel->FindBoneIndex(m.TargetBoneName);
            if (sIdx < 0 || tIdx < 0) continue;
            tgtToSrc[static_cast<size_t>(tIdx)] = sIdx;
            srcToTgtName[m.SourceBoneName] = m.TargetBoneName;
            srcMappedIndices.push_back(sIdx);
            tgtMappedIndices.push_back(tIdx);
            if (m.ChainRole == RetargetChainRole::Root ||
                (!profile.TargetRootBoneName.empty() && m.TargetBoneName == profile.TargetRootBoneName) ||
                tIdx == tgtRootIdx) {
                tgtIsRootMapped[static_cast<size_t>(tIdx)] = true;
            }
        }

        // Compute proportional translation scale when configured
        float rootTransScale = profile.RootTranslationScale;
        if ((profile.RootTranslationPolicy == RetargetRootTranslationPolicy::TransferProportional ||
             profile.RootTranslationPolicy == RetargetRootTranslationPolicy::InPlace) &&
            srcRootIdx >= 0 && tgtRootIdx >= 0) {
            const float srcH = EstimateReferenceHeight(*srcSkel, srcRootIdx, srcRefGlobalMats, srcMappedIndices);
            const float tgtH = EstimateReferenceHeight(*tgtSkel, tgtRootIdx, tgtRefGlobalMats, tgtMappedIndices);
            if (srcH > 1e-4f && tgtH > 1e-4f) {
                rootTransScale *= (tgtH / srcH);
            }
        }

        // Build playable runtime source clip with exact source channels/interpolation
        AnimationClip runtimeSrcClip(sourceClip.Name, sourceClip.Duration, sourceClip.FrameRate);
        for (const auto& ch : sourceClip.Channels) {
            runtimeSrcClip.AddChannel(ch);
        }

        // Determine per-bone interpolation & exact sample timeline
        std::vector<AnimationInterpolation> tgtRotInterp(tgtCount, AnimationInterpolation::Linear);
        std::vector<AnimationInterpolation> tgtPosInterp(tgtCount, AnimationInterpolation::Linear);
        for (size_t tIdx = 0; tIdx < tgtCount; ++tIdx) {
            const int sIdx = tgtToSrc[tIdx];
            if (sIdx < 0) continue;
            const auto* srcCh = runtimeSrcClip.FindChannel(srcSkel->GetBones()[static_cast<size_t>(sIdx)].Name);
            if (!srcCh) continue;
            if (srcCh->RotationsInterpolation == AnimationInterpolation::Step ||
                srcCh->RotationsInterpolation == AnimationInterpolation::StepNext) {
                tgtRotInterp[tIdx] = srcCh->RotationsInterpolation;
            }
            if (srcCh->PositionsInterpolation == AnimationInterpolation::Step ||
                srcCh->PositionsInterpolation == AnimationInterpolation::StepNext) {
                tgtPosInterp[tIdx] = srcCh->PositionsInterpolation;
            }
        }

        std::vector<float> sampleTimes;
        const float duration = sourceClip.Duration;
        sampleTimes.push_back(0.0f);
        if (duration > 0.0f) {
            const uint32_t stepCount = std::max(1u, static_cast<uint32_t>(std::ceil(duration * static_cast<float>(profile.SampleRate))));
            for (uint32_t s = 1; s < stepCount; ++s) {
                const float t = (static_cast<float>(s) / static_cast<float>(stepCount)) * duration;
                sampleTimes.push_back(std::clamp(t, 0.0f, duration));
            }
            sampleTimes.push_back(duration);
        }
        for (const auto& ch : sourceClip.Channels) {
            if (srcToTgtName.find(ch.BoneName) == srcToTgtName.end()) continue;
            auto appendKeyTimes = [&](const auto& keys) {
                for (const auto& k : keys) {
                    if (k.TimeStamp >= 0.0f && k.TimeStamp <= duration + 1e-5f) {
                        sampleTimes.push_back(std::clamp(k.TimeStamp, 0.0f, duration));
                    }
                }
            };
            appendKeyTimes(ch.Positions);
            appendKeyTimes(ch.Rotations);
            appendKeyTimes(ch.Scales);
        }
        std::sort(sampleTimes.begin(), sampleTimes.end());
        sampleTimes.erase(std::unique(sampleTimes.begin(), sampleTimes.end(), [](float a, float b) {
            return std::abs(a - b) <= 1e-5f;
        }), sampleTimes.end());
        if (sampleTimes.empty()) sampleTimes.push_back(0.0f);

        const glm::quat qB = glm::normalize(profile.SourceToTargetBasisRotation);
        const glm::quat qBInv = glm::inverse(qB);

        // Prepare baked target channels for every mapped target joint
        std::vector<AnimationChannel> outChannels(tgtCount);
        for (size_t tIdx = 0; tIdx < tgtCount; ++tIdx) {
            if (tgtToSrc[tIdx] < 0) continue;
            outChannels[tIdx].BoneName = tgtSkel->GetBones()[tIdx].Name;
            outChannels[tIdx].BoneIndex = static_cast<int>(tIdx);
            outChannels[tIdx].PositionsInterpolation = tgtPosInterp[tIdx];
            outChannels[tIdx].RotationsInterpolation = tgtRotInterp[tIdx];
            outChannels[tIdx].ScalesInterpolation = AnimationInterpolation::Linear;
            outChannels[tIdx].Rotations.reserve(sampleTimes.size());
            if (tgtIsRootMapped[tIdx]) {
                outChannels[tIdx].Positions.reserve(sampleTimes.size());
            }
        }

        std::unordered_set<std::string> warnedNonRootTransBones;
        std::vector<glm::quat> srcGlobalRot(srcCount, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        std::vector<glm::quat> tgtGlobalRot(tgtCount, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        std::vector<BoneTransform> srcSampledLocal(srcCount);
        std::vector<bool> hasPrevRot(tgtCount, false);
        std::vector<glm::quat> prevRot(tgtCount, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));

        for (const float t : sampleTimes) {
            // Evaluate source local TRS with explicit reference-pose fallback for unkeyed components
            for (const size_t sIdx : srcEvalOrder) {
                BoneTransform local = srcRefLocal[sIdx];
                if (const auto* ch = runtimeSrcClip.FindChannel(srcSkel->GetBones()[sIdx].Name)) {
                    local = ch->EvaluateBoneTransform(t, srcRefLocal[sIdx]);
                }
                if (!IsFiniteVec3(local.Translation) || !IsFiniteQuat(local.Rotation) ||
                    glm::dot(local.Rotation, local.Rotation) < 1e-8f || !IsFiniteVec3(local.Scale)) {
                    result.Errors.push_back("Non-finite source sample on bone '" + srcSkel->GetBones()[sIdx].Name + "'");
                    return result;
                }
                local.Rotation = glm::normalize(local.Rotation);
                srcSampledLocal[sIdx] = local;

                const int sParent = srcSkel->GetBones()[sIdx].ParentID;
                const glm::quat parentRot = (sParent >= 0 && static_cast<size_t>(sParent) < srcCount)
                    ? srcGlobalRot[static_cast<size_t>(sParent)]
                    : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                srcGlobalRot[sIdx] = glm::normalize(parentRot * local.Rotation);
            }

            // Enforce strict scale rules and non-root translation policy on all mapped joints
            for (const int sIdx : srcMappedIndices) {
                const auto& local = srcSampledLocal[static_cast<size_t>(sIdx)];
                const float minS = std::min({ local.Scale.x, local.Scale.y, local.Scale.z });
                const float maxS = std::max({ local.Scale.x, local.Scale.y, local.Scale.z });
                const std::string& boneName = srcSkel->GetBones()[static_cast<size_t>(sIdx)].Name;

                if (minS <= 1e-4f) {
                    result.Errors.push_back("Zero or negative animated scale rejected on mapped joint '" + boneName + "' at t=" + std::to_string(t));
                    return result;
                }
                if ((maxS - minS) > 1e-3f) {
                    // Reject animated non-uniform scale (allows fixed bind non-uniform scale only when strictly constant at ref)
                    if (glm::length(local.Scale - srcRefLocal[static_cast<size_t>(sIdx)].Scale) > 1e-4f) {
                        result.Errors.push_back("Animated non-uniform scale rejected on mapped joint '" + boneName + "' at t=" + std::to_string(t));
                        return result;
                    }
                }
                if (sIdx != srcRootIdx) {
                    const float posDelta = glm::length(local.Translation - srcRefLocal[static_cast<size_t>(sIdx)].Translation);
                    if (posDelta > 1e-3f) {
                        if (profile.TransformStrictness == RetargetTransformStrictness::StrictRotationOnly) {
                            result.Errors.push_back("Animated non-root local translation rejected under StrictRotationOnly on joint '" +
                                                    boneName + "' at t=" + std::to_string(t));
                            return result;
                        }
                        if (warnedNonRootTransBones.insert(boneName).second) {
                            result.Diagnostics.push_back("Omitted animated non-root local translation on '" + boneName + "' to preserve target bone lengths");
                        }
                    }
                }
            }

            // Evaluate target joints in parent-before-child topological order
            for (const size_t tIdx : tgtEvalOrder) {
                const int tParent = tgtSkel->GetBones()[tIdx].ParentID;
                const glm::quat gtParent = (tParent >= 0 && static_cast<size_t>(tParent) < tgtCount)
                    ? tgtGlobalRot[static_cast<size_t>(tParent)]
                    : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

                const int sIdx = tgtToSrc[tIdx];
                if (sIdx < 0) {
                    // Unmapped joint keeps its reference/bind local orientation & offsets
                    tgtGlobalRot[tIdx] = glm::normalize(gtParent * tgtRefLocal[tIdx].Rotation);
                    continue;
                }

                // Exact basis-transfer equation:
                // D = Rs(t) * inverse(RsRef)
                // Rt(t) = B * D * inverse(B) * RtRef
                const glm::quat D = glm::normalize(srcGlobalRot[static_cast<size_t>(sIdx)] * glm::inverse(srcRefGlobalRot[static_cast<size_t>(sIdx)]));
                glm::quat transferredDelta = glm::normalize(qB * D * qBInv);
                if (tgtIsRootMapped[tIdx] && profile.RootTranslationPolicy == RetargetRootTranslationPolicy::InPlace) {
                    transferredDelta = RemoveYawFromGlobalDelta(transferredDelta);
                }
                const glm::quat rtTarget = glm::normalize(transferredDelta * tgtRefGlobalRot[tIdx]);
                glm::quat localRot = glm::normalize(glm::inverse(gtParent) * rtTarget);
                tgtGlobalRot[tIdx] = glm::normalize(gtParent * localRot);

                if (hasPrevRot[tIdx] && glm::dot(prevRot[tIdx], localRot) < 0.0f) {
                    localRot = -localRot;
                }
                prevRot[tIdx] = localRot;
                hasPrevRot[tIdx] = true;

                Keyframe<glm::quat> rk;
                rk.TimeStamp = t;
                rk.Value = localRot;
                outChannels[tIdx].Rotations.push_back(rk);

                if (tgtIsRootMapped[tIdx]) {
                    glm::vec3 localPos = tgtRefLocal[tIdx].Translation;
                    const glm::vec3 srcDeltaObj = qB * (srcSampledLocal[static_cast<size_t>(sIdx)].Translation -
                                                        srcRefLocal[static_cast<size_t>(sIdx)].Translation);
                    if (profile.RootTranslationPolicy == RetargetRootTranslationPolicy::InPlace) {
                        const glm::vec3 vertDeltaObj(0.0f, srcDeltaObj.y * rootTransScale, 0.0f);
                        localPos += glm::inverse(gtParent) * vertDeltaObj;
                    } else {
                        const glm::vec3 scaledDeltaObj = srcDeltaObj * rootTransScale;
                        localPos += glm::inverse(gtParent) * scaledDeltaObj;
                    }
                    Keyframe<glm::vec3> pk;
                    pk.TimeStamp = t;
                    pk.Value = localPos;
                    outChannels[tIdx].Positions.push_back(pk);
                }
            }
        }

        // Assemble baked target clip definition
        AnimationClipDefinition baked;
        baked.SchemaVersion = 1;
        baked.Id = (options.ExistingTargetClip && !options.ExistingTargetClip->Id.empty())
            ? options.ExistingTargetClip->Id
            : GenerateAnimationId();
        if (!options.OutputClipName.empty()) {
            baked.Name = options.OutputClipName;
        } else if (options.ExistingTargetClip && !options.ExistingTargetClip->Name.empty()) {
            baked.Name = options.ExistingTargetClip->Name;
        } else {
            baked.Name = sourceClip.Name + "_Retargeted";
        }
        baked.SkeletonRef = !options.TargetSkeletonRef.empty()
            ? options.TargetSkeletonRef
            : profile.TargetSkeletonRef;
        baked.CompatibilitySignature = tgtRigSig;
        baked.Duration = sourceClip.Duration;
        baked.FrameRate = static_cast<float>(profile.SampleRate);

        for (size_t tIdx = 0; tIdx < tgtCount; ++tIdx) {
            if (tgtToSrc[tIdx] >= 0) {
                baked.Channels.push_back(std::move(outChannels[tIdx]));
            }
        }

        // Preserve sync markers, float curves, & gameplay events (remapping declared joint references or failing if unmapped)
        baked.SyncMarkers = sourceClip.SyncMarkers;
        baked.Curves = sourceClip.Curves;
        baked.Events.reserve(sourceClip.Events.size());
        for (const auto& ev : sourceClip.Events) {
            AnimationEventDefinition outEv = ev;
            if (!ev.JointRef.empty()) {
                if (!TryRemapEventJoint(ev.JointRef, srcToTgtName, outEv.JointRef)) {
                    result.Errors.push_back("Event '" + ev.Name + "' references unmapped source joint '" + ev.JointRef + "'");
                    return result;
                }
            }
            if (ev.StringParam.rfind("bone:", 0) == 0 || ev.StringParam.rfind("joint:", 0) == 0) {
                const size_t colon = ev.StringParam.find(':');
                const std::string srcBone = ev.StringParam.substr(colon + 1);
                std::string mappedBone;
                if (!TryRemapEventJoint(srcBone, srcToTgtName, mappedBone)) {
                    result.Errors.push_back("Event '" + ev.Name + "' StringParam references unmapped source joint '" + srcBone + "'");
                    return result;
                }
                outEv.StringParam = ev.StringParam.substr(0, colon + 1) + mappedBone;
            }
            baked.Events.push_back(std::move(outEv));
        }

        // Preserve & adapt RootMotionConfig
        if (profile.RootTranslationPolicy == RetargetRootTranslationPolicy::InPlace) {
            baked.RootMotion = RootMotionConfig{};
        } else {
            baked.RootMotion = sourceClip.RootMotion;
            if (!baked.RootMotion.LocomotionBone.empty()) {
                const auto it = srcToTgtName.find(baked.RootMotion.LocomotionBone);
                if (it != srcToTgtName.end()) {
                    baked.RootMotion.LocomotionBone = it->second;
                } else {
                    baked.RootMotion.LocomotionBone.clear();
                    if (baked.RootMotion.Mode == RootMotionMode::LocomotionBone) {
                        baked.RootMotion.Mode = RootMotionMode::RootBone;
                    }
                }
            }
        }

        // Attach authoring provenance (non-required at Runtime!)
        AnimationRetargetProvenance prov;
        prov.SourceClipRef = options.SourceClipRef;
        prov.SourceClipId = sourceClip.Id;
        prov.SourceSkeletonRef = !options.SourceSkeletonRef.empty()
            ? options.SourceSkeletonRef
            : profile.SourceSkeletonRef;
        prov.SourceRigSignature = srcRigSig;
        prov.RetargetProfileRef = options.RetargetProfileRef;
        prov.RetargetProfileId = profile.Id;
        prov.BakeSampleRate = profile.SampleRate;
        prov.Revision = (options.ExistingTargetClip && options.ExistingTargetClip->RetargetProvenance.has_value())
            ? (options.ExistingTargetClip->RetargetProvenance->Revision + 1u)
            : 1u;
        prov.BakedSignature = tgtRigSig;
        baked.RetargetProvenance = std::move(prov);

        if (!baked.Validate(&result.Errors)) {
            return result;
        }

        // Verify runtime clip loads cleanly on target skeleton
        AnimationClip verifyClip(baked.Name, baked.Duration, baked.FrameRate);
        for (const auto& ch : baked.Channels) verifyClip.AddChannel(ch);
        verifyClip.SetEvents(baked.Events);
        verifyClip.SetSyncMarkers(baked.SyncMarkers);
        verifyClip.SetRootMotion(baked.RootMotion);
        std::vector<std::string> clipErrors;
        if (!verifyClip.Validate(tgtSkel.get(), &clipErrors)) {
            result.Errors.insert(result.Errors.end(), clipErrors.begin(), clipErrors.end());
            return result;
        }

        result.TargetClip = std::move(baked);
        result.Success = true;
        return result;
    }

    RetargetBakeResult AnimationRetargeter::BakeAndPublishToFile(const std::string& outputClipPath,
                                                                   const AnimationClipDefinition& sourceClip,
                                                                   const SkeletonDefinition& sourceRig,
                                                                   const SkeletonDefinition& targetRig,
                                                                   const AnimationRetargetProfileDefinition& profile,
                                                                   const RetargetBakeOptions& options) {
        RetargetBakeResult result;
        if (outputClipPath.empty()) {
            result.Errors.push_back("Output clip path cannot be empty");
            return result;
        }

        AnimationClipDefinition existingClip;
        bool hasExisting = false;
        RetargetBakeOptions effectiveOpts = options;
        if (!effectiveOpts.ExistingTargetClip && FileSystem::Exists(outputClipPath)) {
            std::string loadErr;
            if (AnimationAssetCodec::LoadAnimationClip(outputClipPath, existingClip, &loadErr)) {
                hasExisting = true;
                effectiveOpts.ExistingTargetClip = &existingClip;
            }
        }

        result = BakeClip(sourceClip, sourceRig, targetRig, profile, effectiveOpts);
        if (!result.Success) {
            return result;
        }

        std::string saveErr;
        if (!AnimationAssetCodec::SaveAnimationClip(outputClipPath, result.TargetClip, &saveErr)) {
            result.Success = false;
            result.Errors.push_back("Failed saving baked target clip to '" + outputClipPath + "': " + saveErr);
            if (hasExisting) {
                result.Diagnostics.push_back("Existing target clip at '" + outputClipPath + "' remained untouched after save failure");
            }
            return result;
        }

        // Atomic read-back verification against target rig
        AnimationClipDefinition readback;
        std::string rbErr;
        if (!AnimationAssetCodec::LoadAnimationClip(outputClipPath, readback, &rbErr)) {
            result.Success = false;
            result.Errors.push_back("Baked clip readback validation failed: " + rbErr);
            return result;
        }

        result.TargetClip = std::move(readback);
        return result;
    }

}
