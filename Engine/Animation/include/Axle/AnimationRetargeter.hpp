#pragma once

#include <Axle/AnimationClip.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/Skeleton.hpp>
#include <string>
#include <vector>

namespace Axle {

    struct RetargetValidationResult {
        bool Valid = false;
        std::vector<std::string> Errors;
        std::vector<std::string> Warnings;
    };

    struct RetargetBakeOptions {
        std::string OutputClipName;
        std::string SourceClipRef;
        std::string SourceSkeletonRef;
        std::string TargetSkeletonRef;
        std::string RetargetProfileRef;
        const AnimationClipDefinition* ExistingTargetClip = nullptr;
    };

    struct RetargetBakeResult {
        bool Success = false;
        AnimationClipDefinition TargetClip;
        std::vector<std::string> Errors;
        std::vector<std::string> Diagnostics;
    };

    class AnimationRetargeter {
    public:
        static RetargetValidationResult ValidateProfileForRigs(const AnimationRetargetProfileDefinition& profile,
                                                               const SkeletonDefinition& sourceRig,
                                                               const SkeletonDefinition& targetRig);

        static RetargetBakeResult BakeClip(const AnimationClipDefinition& sourceClip,
                                           const SkeletonDefinition& sourceRig,
                                           const SkeletonDefinition& targetRig,
                                           const AnimationRetargetProfileDefinition& profile,
                                           const RetargetBakeOptions& options = {});

        static RetargetBakeResult BakeAndPublishToFile(const std::string& outputClipPath,
                                                       const AnimationClipDefinition& sourceClip,
                                                       const SkeletonDefinition& sourceRig,
                                                       const SkeletonDefinition& targetRig,
                                                       const AnimationRetargetProfileDefinition& profile,
                                                       const RetargetBakeOptions& options = {});
    };

}
