#include <Kite/RuntimeRetargetTable.hpp>
#include <algorithm>
#include <cmath>

namespace Kite {
namespace {

    bool IsFiniteVec3(const glm::vec3& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    bool IsFiniteQuat(const glm::quat& q) {
        return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
    }

    bool IsBoneAncestor(const Skeleton& skel, int potentialAncestor, int boneIdx) {
        if (potentialAncestor < 0 || boneIdx < 0) return false;
        const size_t count = skel.GetBoneCount();
        int curr = skel.GetBones()[static_cast<size_t>(boneIdx)].ParentID;
        int guard = static_cast<int>(count) + 1;
        while (curr >= 0 && static_cast<size_t>(curr) < count && guard-- > 0) {
            if (curr == potentialAncestor) return true;
            curr = skel.GetBones()[static_cast<size_t>(curr)].ParentID;
        }
        return false;
    }

    bool BuildRefLocalPose(const Skeleton& skel,
                           const std::vector<RetargetReferencePoseEntry>& overrides,
                           const char* label,
                           std::vector<BoneTransform>& outLocal,
                           std::string* outDiagnostic) {
        const size_t count = skel.GetBoneCount();
        outLocal.resize(count);
        for (size_t i = 0; i < count; ++i) {
            BoneTransform bind;
            if (!skel.GetBones()[i].GetBindTransform(bind)) {
                bind = BoneTransform::FromMatrix(skel.GetBones()[i].LocalTransform);
            }
            bind.Rotation = glm::dot(bind.Rotation, bind.Rotation) > 1e-8f
                ? glm::normalize(bind.Rotation)
                : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            outLocal[i] = bind;
        }
        for (const auto& entry : overrides) {
            const int idx = skel.FindBoneIndex(entry.BoneName);
            if (idx < 0) {
                if (outDiagnostic) *outDiagnostic = std::string(label) + " references unknown bone '" + entry.BoneName + "'";
                return false;
            }
            BoneTransform tr = entry.LocalTransform;
            if (!IsFiniteVec3(tr.Translation) || !IsFiniteQuat(tr.Rotation) ||
                glm::dot(tr.Rotation, tr.Rotation) < 1e-8f ||
                !IsFiniteVec3(tr.Scale) || tr.Scale.x <= 1e-5f || tr.Scale.y <= 1e-5f || tr.Scale.z <= 1e-5f) {
                if (outDiagnostic) *outDiagnostic = std::string(label) + " contains invalid TRS for bone '" + entry.BoneName + "'";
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

} // namespace

    void RuntimeRetargetScratch::EnsureCapacity(size_t srcBoneCount, size_t tgtBoneCount) {
        if (SrcGlobalRot.size() < srcBoneCount) {
            SrcGlobalRot.resize(srcBoneCount, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        }
        if (TgtGlobalRot.size() < tgtBoneCount) {
            TgtGlobalRot.resize(tgtBoneCount, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        }
        if (SrcLocalPose.GetBoneCount() != srcBoneCount) {
            SrcLocalPose.Resize(srcBoneCount);
        }
    }

    std::shared_ptr<const RuntimeRetargetTable> RuntimeRetargetTable::Compile(
        const AnimationRetargetProfileDefinition& profile,
        std::shared_ptr<const Skeleton> sourceRig,
        std::shared_ptr<const Skeleton> targetRig,
        std::string* outDiagnostic,
        std::vector<std::string>* outWarnings) {
        if (outDiagnostic) outDiagnostic->clear();
        if (outWarnings) outWarnings->clear();

        auto fail = [&](const std::string& msg) -> std::shared_ptr<const RuntimeRetargetTable> {
            if (outDiagnostic) *outDiagnostic = msg;
            return nullptr;
        };

        std::vector<std::string> errors;
        if (!profile.Validate(&errors)) {
            return fail(errors.empty() ? "Invalid AnimationRetargetProfileDefinition" : errors.front());
        }
        if (!sourceRig || !sourceRig->IsValid() || sourceRig->GetBoneCount() == 0) {
            return fail("Source skeleton is null or invalid");
        }
        if (!targetRig || !targetRig->IsValid() || targetRig->GetBoneCount() == 0) {
            return fail("Target skeleton is null or invalid");
        }

        const std::string srcSig = SkeletonDefinition::ComputeSignature(sourceRig->GetBones());
        const std::string tgtSig = SkeletonDefinition::ComputeSignature(targetRig->GetBones());
        if (!profile.SourceRigSignature.empty() && profile.SourceRigSignature != srcSig) {
            return fail("SourceRigSignature mismatch against source skeleton");
        }
        if (!profile.TargetRigSignature.empty() && profile.TargetRigSignature != tgtSig) {
            return fail("TargetRigSignature mismatch against target skeleton");
        }
        if (!profile.SourceRootBoneName.empty() && sourceRig->FindBoneIndex(profile.SourceRootBoneName) < 0) {
            return fail("SourceRootBoneName '" + profile.SourceRootBoneName + "' not found in source rig");
        }
        if (!profile.TargetRootBoneName.empty() && targetRig->FindBoneIndex(profile.TargetRootBoneName) < 0) {
            return fail("TargetRootBoneName '" + profile.TargetRootBoneName + "' not found in target rig");
        }

        auto table = std::make_shared<RuntimeRetargetTable>();
        table->m_ProfileId = profile.Id;
        table->m_SourceRigSignature = srcSig;
        table->m_TargetRigSignature = tgtSig;
        table->m_SourceRig = std::move(sourceRig);
        table->m_TargetRig = std::move(targetRig);
        table->m_RootPolicy = profile.RootTranslationPolicy;

        if (!table->m_SourceRig->BuildEvaluationOrder(table->m_SourceEvalOrder, &errors) ||
            !table->m_TargetRig->BuildEvaluationOrder(table->m_TargetEvalOrder, &errors)) {
            return fail(errors.empty() ? "Failed building skeleton evaluation order" : errors.front());
        }

        const std::vector<RetargetReferencePoseEntry> emptyOverrides;
        std::string refErr;
        if (!BuildRefLocalPose(*table->m_SourceRig,
                               profile.UseExplicitReferencePoses ? profile.SourceReferencePose : emptyOverrides,
                               "SourceReferencePose", table->m_SourceRefLocal, &refErr) ||
            !BuildRefLocalPose(*table->m_TargetRig,
                               profile.UseExplicitReferencePoses ? profile.TargetReferencePose : emptyOverrides,
                               "TargetReferencePose", table->m_TargetRefLocal, &refErr)) {
            return fail(refErr);
        }

        std::vector<glm::quat> srcRefGlobalRot, tgtRefGlobalRot;
        std::vector<glm::mat4> srcRefGlobalMats, tgtRefGlobalMats;
        ComputeGlobalRotationsAndMatrices(*table->m_SourceRig, table->m_SourceEvalOrder, table->m_SourceRefLocal, srcRefGlobalRot, srcRefGlobalMats);
        ComputeGlobalRotationsAndMatrices(*table->m_TargetRig, table->m_TargetEvalOrder, table->m_TargetRefLocal, tgtRefGlobalRot, tgtRefGlobalMats);

        const size_t srcCount = table->m_SourceRig->GetBoneCount();
        const size_t tgtCount = table->m_TargetRig->GetBoneCount();
        const int srcRootIdx = ResolveRootBoneIndex(*table->m_SourceRig, profile.SourceRootBoneName);
        const int tgtRootIdx = ResolveRootBoneIndex(*table->m_TargetRig, profile.TargetRootBoneName);

        table->m_TargetToEntry.assign(tgtCount, -1);
        std::vector<int> srcMappedIndices;
        std::vector<int> tgtMappedIndices;
        srcMappedIndices.reserve(profile.JointMappings.size());
        tgtMappedIndices.reserve(profile.JointMappings.size());

        bool hasRootRole = false;
        bool hasSpineRole = false;

        for (const auto& m : profile.JointMappings) {
            const int sIdx = table->m_SourceRig->FindBoneIndex(m.SourceBoneName);
            const int tIdx = table->m_TargetRig->FindBoneIndex(m.TargetBoneName);
            if (sIdx < 0) {
                if (m.Required) {
                    return fail("Missing required source joint '" + m.SourceBoneName + "'");
                }
                if (outWarnings) {
                    outWarnings->push_back("Optional unmapped source joint '" + m.SourceBoneName + "' skipped");
                }
                continue;
            }
            if (tIdx < 0) {
                if (m.Required) {
                    return fail("Missing required target joint '" + m.TargetBoneName + "'");
                }
                if (outWarnings) {
                    outWarnings->push_back("Optional unmapped target joint '" + m.TargetBoneName + "' skipped");
                }
                continue;
            }

            if (m.ChainRole == RetargetChainRole::Root) hasRootRole = true;
            if (m.ChainRole == RetargetChainRole::Spine) hasSpineRole = true;

            RuntimeRetargetBoneEntry entry;
            entry.TargetBoneIndex = tIdx;
            entry.SourceBoneIndex = sIdx;
            entry.InvSrcRefGlobalRot = glm::inverse(srcRefGlobalRot[static_cast<size_t>(sIdx)]);
            entry.TgtRefGlobalRot = tgtRefGlobalRot[static_cast<size_t>(tIdx)];
            entry.SrcRefLocalPos = table->m_SourceRefLocal[static_cast<size_t>(sIdx)].Translation;
            entry.TgtRefLocalPos = table->m_TargetRefLocal[static_cast<size_t>(tIdx)].Translation;
            entry.IsRootMapped = (m.ChainRole == RetargetChainRole::Root ||
                                  (!profile.TargetRootBoneName.empty() && m.TargetBoneName == profile.TargetRootBoneName) ||
                                  tIdx == tgtRootIdx);

            const int32_t entryIdx = static_cast<int32_t>(table->m_Entries.size());
            table->m_Entries.push_back(entry);
            table->m_TargetToEntry[static_cast<size_t>(tIdx)] = entryIdx;
            srcMappedIndices.push_back(sIdx);
            tgtMappedIndices.push_back(tIdx);
        }

        // Verify monotonic ancestor ordering across mapped joints.
        for (size_t a = 0; a < table->m_Entries.size(); ++a) {
            for (size_t b = 0; b < table->m_Entries.size(); ++b) {
                if (a == b) continue;
                const bool srcAnc = IsBoneAncestor(*table->m_SourceRig, table->m_Entries[a].SourceBoneIndex, table->m_Entries[b].SourceBoneIndex);
                const bool tgtAncReversed = IsBoneAncestor(*table->m_TargetRig, table->m_Entries[b].TargetBoneIndex, table->m_Entries[a].TargetBoneIndex);
                if (srcAnc && tgtAncReversed) {
                    return fail("Inverted chain topology between '" +
                                table->m_SourceRig->GetBones()[static_cast<size_t>(table->m_Entries[a].SourceBoneIndex)].Name +
                                "' -> '" +
                                table->m_SourceRig->GetBones()[static_cast<size_t>(table->m_Entries[b].SourceBoneIndex)].Name +
                                "' on target rig");
                }
            }
        }

        table->m_MissingCoreChainWarning = (!hasRootRole || !hasSpineRole);
        if (table->m_MissingCoreChainWarning && outWarnings) {
            outWarnings->push_back("RuntimeRetargetProfile is missing a mapped Root or Spine chain role");
        }

        float rootTransScale = profile.RootTranslationScale;
        if ((profile.RootTranslationPolicy == RetargetRootTranslationPolicy::TransferProportional ||
             profile.RootTranslationPolicy == RetargetRootTranslationPolicy::InPlace) &&
            srcRootIdx >= 0 && tgtRootIdx >= 0) {
            const float srcH = EstimateReferenceHeight(*table->m_SourceRig, srcRootIdx, srcRefGlobalMats, srcMappedIndices);
            const float tgtH = EstimateReferenceHeight(*table->m_TargetRig, tgtRootIdx, tgtRefGlobalMats, tgtMappedIndices);
            if (srcH > 1e-4f && tgtH > 1e-4f) {
                rootTransScale *= (tgtH / srcH);
            }
        }
        table->m_EffectiveRootTransScale = rootTransScale;

        table->m_BasisRot = (glm::dot(profile.SourceToTargetBasisRotation, profile.SourceToTargetBasisRotation) > 1e-8f)
            ? glm::normalize(profile.SourceToTargetBasisRotation)
            : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        table->m_InvBasisRot = glm::inverse(table->m_BasisRot);
        (void)srcCount;
        return table;
    }

    bool RuntimeRetargetTable::Evaluate(const AnimationPose& sourceLocalPose,
                                        AnimationPose& outTargetLocalPose,
                                        RuntimeRetargetScratch& scratch) const {
        if (!m_SourceRig || !m_TargetRig) return false;
        const size_t srcCount = m_SourceRig->GetBoneCount();
        const size_t tgtCount = m_TargetRig->GetBoneCount();
        if (sourceLocalPose.GetBoneCount() < srcCount) return false;

        scratch.EnsureCapacity(srcCount, tgtCount);
        if (outTargetLocalPose.GetBoneCount() != tgtCount) {
            outTargetLocalPose.Resize(tgtCount);
        }

        const auto& srcBones = m_SourceRig->GetBones();
        for (const size_t sIdx : m_SourceEvalOrder) {
            const int sParent = srcBones[sIdx].ParentID;
            const glm::quat parentRot = (sParent >= 0 && static_cast<size_t>(sParent) < srcCount)
                ? scratch.SrcGlobalRot[static_cast<size_t>(sParent)]
                : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            glm::quat localRot = sourceLocalPose.Transforms[sIdx].Rotation;
            if (!IsFiniteQuat(localRot) || glm::dot(localRot, localRot) < 1e-8f) {
                localRot = m_SourceRefLocal[sIdx].Rotation;
            } else {
                localRot = glm::normalize(localRot);
            }
            scratch.SrcGlobalRot[sIdx] = glm::normalize(parentRot * localRot);
        }

        const auto& tgtBones = m_TargetRig->GetBones();
        for (const size_t tIdx : m_TargetEvalOrder) {
            const int tParent = tgtBones[tIdx].ParentID;
            const glm::quat gtParent = (tParent >= 0 && static_cast<size_t>(tParent) < tgtCount)
                ? scratch.TgtGlobalRot[static_cast<size_t>(tParent)]
                : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

            const int32_t entryIdx = m_TargetToEntry[tIdx];
            if (entryIdx < 0) {
                // Unmapped auxiliary/finger bones keep their exact target bind/reference local transforms.
                outTargetLocalPose.Transforms[tIdx] = m_TargetRefLocal[tIdx];
                scratch.TgtGlobalRot[tIdx] = glm::normalize(gtParent * m_TargetRefLocal[tIdx].Rotation);
                continue;
            }

            const RuntimeRetargetBoneEntry& entry = m_Entries[static_cast<size_t>(entryIdx)];
            const size_t sIdx = static_cast<size_t>(entry.SourceBoneIndex);

            const glm::quat D = glm::normalize(scratch.SrcGlobalRot[sIdx] * entry.InvSrcRefGlobalRot);
            glm::quat transferred = glm::normalize(m_BasisRot * D * m_InvBasisRot);
            if (entry.IsRootMapped && m_RootPolicy == RetargetRootTranslationPolicy::InPlace) {
                transferred = RemoveYawFromGlobalDelta(transferred);
            }
            const glm::quat rtTarget = glm::normalize(transferred * entry.TgtRefGlobalRot);
            const glm::quat localRot = glm::normalize(glm::inverse(gtParent) * rtTarget);
            scratch.TgtGlobalRot[tIdx] = glm::normalize(gtParent * localRot);

            BoneTransform outXf = m_TargetRefLocal[tIdx];
            outXf.Rotation = localRot;
            if (entry.IsRootMapped) {
                glm::vec3 srcLocalT = sourceLocalPose.Transforms[sIdx].Translation;
                if (!IsFiniteVec3(srcLocalT)) {
                    srcLocalT = entry.SrcRefLocalPos;
                }
                const glm::vec3 srcDeltaObj = m_BasisRot * (srcLocalT - entry.SrcRefLocalPos);
                if (m_RootPolicy == RetargetRootTranslationPolicy::InPlace) {
                    const glm::vec3 vertDeltaObj(0.0f, srcDeltaObj.y * m_EffectiveRootTransScale, 0.0f);
                    outXf.Translation = entry.TgtRefLocalPos + (glm::inverse(gtParent) * vertDeltaObj);
                } else {
                    const glm::vec3 scaledDeltaObj = srcDeltaObj * m_EffectiveRootTransScale;
                    outXf.Translation = entry.TgtRefLocalPos + (glm::inverse(gtParent) * scaledDeltaObj);
                }
            }
            outTargetLocalPose.Transforms[tIdx] = outXf;
        }

        outTargetLocalPose.BindSkeleton(*m_TargetRig);
        return true;
    }

    bool RuntimeRetargetTable::EvaluateFromClip(const AnimationClip& sourceClip,
                                                float timeSeconds,
                                                bool loop,
                                                AnimationPose& outTargetLocalPose,
                                                RuntimeRetargetScratch& scratch,
                                                const std::vector<int>* preboundSourceBoneToChannel,
                                                ChannelKeyCursor* cursors) const {
        if (!m_SourceRig || !m_TargetRig) return false;
        const size_t srcCount = m_SourceRig->GetBoneCount();
        const size_t tgtCount = m_TargetRig->GetBoneCount();
        scratch.EnsureCapacity(srcCount, tgtCount);

        bool sampled = false;
        if (preboundSourceBoneToChannel && preboundSourceBoneToChannel->size() == srcCount) {
            sampled = sourceClip.SamplePosePrebound(timeSeconds, *m_SourceRig, *preboundSourceBoneToChannel,
                                                    m_SourceRefLocal, scratch.SrcLocalPose, loop, cursors);
        } else {
            sampled = sourceClip.SamplePose(timeSeconds, *m_SourceRig, scratch.SrcLocalPose, loop);
        }
        if (!sampled) return false;
        return Evaluate(scratch.SrcLocalPose, outTargetLocalPose, scratch);
    }

} // namespace Kite
