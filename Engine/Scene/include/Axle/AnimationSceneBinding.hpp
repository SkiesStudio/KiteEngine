#pragma once
#include <Axle/AnimationResources.hpp>
#include <iosfwd>
#include <string>
#include <vector>

namespace Axle {
    struct SkeletalMeshComponent;
    struct AnimatorComponent;
    // Fallbacks are hex encoded and only emitted when EmbedInlineFallback is explicitly opted in.
    bool CaptureAnimationBinding(const SkeletalMeshComponent* mesh, const AnimatorComponent* animator,
                                 std::string& meshFallback, std::string& controllerFallback,
                                 std::string* diagnostic = nullptr);
    bool ResolveAnimationBinding(SkeletalMeshComponent* mesh, AnimatorComponent* animator,
                                 const std::string& ownerPath = "");
    void EnumerateEntityAnimationDependencies(const SkeletalMeshComponent* mesh,
                                              const AnimatorComponent* animator,
                                              std::vector<AnimationDependencyEdge>& outEdges);
    bool WriteAnimationComponentBindingLines(std::ostream& out,
                                             const SkeletalMeshComponent* mesh,
                                             const AnimatorComponent* animator,
                                             std::string* diagnostic = nullptr);
}
