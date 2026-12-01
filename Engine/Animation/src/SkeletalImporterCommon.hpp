#pragma once
#include <Kite/AnimationClip.hpp>
#include <Kite/Skeleton.hpp>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace Kite::Detail {

    inline bool IsAncestorNameInSkeleton(const Skeleton& rig, int boneIndex, const std::string& candidateAncestorName) {
        int current = (boneIndex >= 0 && boneIndex < static_cast<int>(rig.GetBoneCount()))
            ? rig.GetBones()[boneIndex].ParentID
            : -1;
        while (current >= 0 && current < static_cast<int>(rig.GetBoneCount())) {
            if (rig.GetBones()[current].Name == candidateAncestorName) {
                return true;
            }
            current = rig.GetBones()[current].ParentID;
        }
        return false;
    }

    inline bool BindImportedClipsToTargetSkeleton(const std::vector<std::shared_ptr<AnimationClip>>& sourceClips,
                                                  const Skeleton& sourceRig,
                                                  const Skeleton& targetSkeleton,
                                                  std::vector<std::shared_ptr<AnimationClip>>& outClips,
                                                  std::string* diagnostic) {
        auto fail = [&](const std::string& msg) {
            if (diagnostic) *diagnostic = msg;
            return false;
        };

        if (!targetSkeleton.IsValid()) {
            return fail("Target skeleton is invalid");
        }
        if (sourceClips.empty()) {
            return fail("Source contains no animation clips");
        }

        std::vector<std::shared_ptr<AnimationClip>> boundClips;
        boundClips.reserve(sourceClips.size());

        for (const auto& srcClip : sourceClips) {
            if (!srcClip) {
                return fail("Imported clip is null");
            }
            const auto& srcChannels = srcClip->GetChannels();
            if (srcChannels.empty()) {
                return fail("Imported clip '" + srcClip->GetName() + "' contains no channels");
            }

            auto boundClip = std::make_shared<AnimationClip>(srcClip->GetName(), srcClip->GetDuration(), srcClip->GetTicksPerSecond());
            boundClip->SetEvents(srcClip->GetEvents());
            boundClip->SetSyncMarkers(srcClip->GetSyncMarkers());
            boundClip->SetRootMotion(srcClip->GetRootMotion());

            std::unordered_set<int> seenTargetIndices;
            std::vector<AnimationChannel> boundChannels;
            boundChannels.reserve(srcChannels.size());

            for (const auto& ch : srcChannels) {
                const int targetIdx = targetSkeleton.FindBoneIndex(ch.BoneName);
                if (targetIdx < 0) {
                    return fail("Clip '" + srcClip->GetName() + "' references bone '" + ch.BoneName +
                                "' not found in target skeleton '" + targetSkeleton.GetName() + "'");
                }
                if (!seenTargetIndices.insert(targetIdx).second) {
                    return fail("Ambiguous duplicate channel mapping for target bone '" + ch.BoneName + "'");
                }

                // If both source and target share a mapped ancestor of this bone, ensure parent order isn't inverted.
                const int srcIdx = sourceRig.FindBoneIndex(ch.BoneName);
                if (srcIdx >= 0) {
                    int srcParent = sourceRig.GetBones()[srcIdx].ParentID;
                    while (srcParent >= 0 && srcParent < static_cast<int>(sourceRig.GetBoneCount())) {
                        const std::string& sharedParentName = sourceRig.GetBones()[srcParent].Name;
                        if (targetSkeleton.FindBoneIndex(sharedParentName) >= 0) {
                            if (!IsAncestorNameInSkeleton(targetSkeleton, targetIdx, sharedParentName)) {
                                return fail("Hierarchy mismatch for bone '" + ch.BoneName +
                                            "': expected ancestor '" + sharedParentName +
                                            "' in target skeleton '" + targetSkeleton.GetName() + "'");
                            }
                            break;
                        }
                        srcParent = sourceRig.GetBones()[srcParent].ParentID;
                    }
                }

                AnimationChannel boundCh = ch;
                boundCh.BoneIndex = targetIdx;
                boundChannels.push_back(std::move(boundCh));
            }

            std::vector<std::string> errors;
            if (!boundClip->ReplaceChannels(std::move(boundChannels), &targetSkeleton, &errors)) {
                return fail(errors.empty() ? "Bound clip failed target skeleton validation" : errors.front());
            }
            boundClips.push_back(std::move(boundClip));
        }

        outClips = std::move(boundClips);
        return true;
    }

}
