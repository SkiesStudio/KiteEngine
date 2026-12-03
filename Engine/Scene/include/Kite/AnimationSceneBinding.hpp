#pragma once
#include <Kite/Export.hpp>
#include <Kite/AnimationResources.hpp>
#include <iosfwd>
#include <string>
#include <vector>
#include <Kite/AnimationComponents.hpp>

namespace Kite {
    struct SkeletalMeshComponent;
    struct AnimatorComponent;
    struct BoneSocketComponent;
    struct FootIKComponent;
    KITE_API bool ResolveAnimationBinding(SkeletalMeshComponent* mesh, AnimatorComponent* animator,
                                 const std::string& ownerPath = "");
    KITE_API bool MakeUniqueAnimatorController(SkeletalMeshComponent* mesh, AnimatorComponent& animator,
                                      const std::string& ownerPath = "",
                                      std::string* outNewAssetRef = nullptr,
                                      std::string* diagnostic = nullptr);
    void EnumerateEntityAnimationDependencies(const SkeletalMeshComponent* mesh,
                                              const AnimatorComponent* animator,
                                              std::vector<AnimationDependencyEdge>& outEdges);
    bool WriteAnimationComponentBindingLines(std::ostream& out,
                                             const SkeletalMeshComponent* mesh,
                                             const AnimatorComponent* animator,
                                             std::string* diagnostic = nullptr);

    void WriteBoneSocketComponentLines(std::ostream& out, const BoneSocketComponent& socket);
    bool ReadBoneSocketComponentLine(const std::string& trimmed, BoneSocketComponent& socket);

    void WriteFootIKComponentLines(std::ostream& out, const FootIKComponent& footIK);
    bool ReadFootIKComponentLine(const std::string& trimmed, FootIKComponent& footIK);
}
