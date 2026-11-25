#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/Components.hpp>
#include <Axle/SkeletalMeshImporter.hpp>
#include <algorithm>
#include <ostream>
#include <type_traits>

namespace Axle {
namespace {
std::string AppendOwnerContext(const std::string& diagnostic, const std::string& owner, const std::string& target) {
    if (owner.empty() && target.empty()) return diagnostic;
    std::string suffix = " [";
    if (!owner.empty()) suffix += "owner=" + owner;
    if (!target.empty()) {
        if (!owner.empty()) suffix += ", ";
        suffix += "ref=" + target;
    }
    suffix += "]";
    return diagnostic + suffix;
}
}

void EnumerateEntityAnimationDependencies(const SkeletalMeshComponent* mesh,
                                          const AnimatorComponent* animator,
                                          std::vector<AnimationDependencyEdge>& outEdges) {
    outEdges.clear();
    if (mesh) {
        const bool meshRequired = !mesh->EmbedInlineFallback && mesh->RigFallbackData.empty();
        if (!mesh->AssetPath.empty() && !mesh->AssetPath.starts_with("procedural://") && !mesh->AssetPath.starts_with("inline:")) {
            outEdges.push_back({ "SkeletalMeshComponent.AssetPath", mesh->AssetPath, AnimationDependencyKind::SkeletalMesh, meshRequired });
        }
        if (!mesh->SkeletonPath.empty() && !mesh->SkeletonPath.starts_with("inline:")) {
            outEdges.push_back({ "SkeletalMeshComponent.SkeletonPath", mesh->SkeletonPath, AnimationDependencyKind::Skeleton, meshRequired });
        }
        std::vector<std::string> slotKeys;
        slotKeys.reserve(mesh->MaterialOverrides.size());
        for (const auto& [slotId, _] : mesh->MaterialOverrides) slotKeys.push_back(slotId);
        std::sort(slotKeys.begin(), slotKeys.end());
        for (const auto& slotId : slotKeys) {
            const auto& matRef = mesh->MaterialOverrides.at(slotId);
            if (!matRef.empty()) {
                outEdges.push_back({
                    "SkeletalMeshComponent.MaterialOverrides[" + slotId + "]",
                    matRef,
                    AnimationDependencyKind::Material,
                    true
                });
            }
        }
    }
    if (animator && !animator->ControllerPath.empty() && !animator->ControllerPath.starts_with("inline:")) {
        const bool ctrlRequired = !animator->EmbedInlineFallback && animator->InlineFallbackData.empty();
        outEdges.push_back({ "AnimatorComponent.ControllerPath", animator->ControllerPath, AnimationDependencyKind::AnimatorController, ctrlRequired });
    }
}

bool WriteAnimationComponentBindingLines(std::ostream& out,
                                         const SkeletalMeshComponent* mesh,
                                         const AnimatorComponent* animator,
                                         std::string* diagnostic) {
    std::string rigFallback, controllerFallback;
    if (!CaptureAnimationBinding(mesh, animator, rigFallback, controllerFallback, diagnostic)) {
        return false;
    }
    if (mesh) {
        if (mesh->EmbedInlineFallback && !rigFallback.empty()) {
            out << "      EmbedInlineFallback: true\n";
            out << "      RigFallbackData: " << rigFallback << "\n";
        }
        if (!mesh->MaterialOverrides.empty()) {
            std::vector<std::string> slotKeys;
            slotKeys.reserve(mesh->MaterialOverrides.size());
            for (const auto& [slotId, _] : mesh->MaterialOverrides) slotKeys.push_back(slotId);
            std::sort(slotKeys.begin(), slotKeys.end());
            for (const auto& slotId : slotKeys) {
                const auto& matRef = mesh->MaterialOverrides.at(slotId);
                if (!slotId.empty() && !matRef.empty()) {
                    out << "      MaterialOverride: " << slotId << " " << matRef << "\n";
                }
            }
        }
    }
    if (animator && animator->EmbedInlineFallback && !controllerFallback.empty()) {
        out << "      EmbedInlineFallback: true\n";
        out << "      InlineFallbackData: " << controllerFallback << "\n";
    }
    return true;
}

bool CaptureAnimationBinding(const SkeletalMeshComponent* mesh, const AnimatorComponent* animator,
                             std::string& meshFallback, std::string& controllerFallback, std::string* diagnostic) {
    meshFallback.clear(); controllerFallback.clear();
    if (mesh && mesh->EmbedInlineFallback) {
        if (mesh->Mesh) {
            auto text = EncodeAnimationRigSnapshot(mesh->Mesh->GetData(), diagnostic);
            if (text.empty()) return false;
            meshFallback = AnimationAssetCodec::HexEncode(text);
        } else if (!mesh->RigFallbackData.empty()) {
            if (!DecodeAnimationRigSnapshot(AnimationAssetCodec::HexDecode(mesh->RigFallbackData), diagnostic)) return false;
            meshFallback = mesh->RigFallbackData;
        }
    }
    if (animator) {
        if (!animator->AnimatorInstance && !animator->BindingDiagnostic.empty()) {
            if (diagnostic) *diagnostic = animator->BindingDiagnostic;
            return false;
        }
        if (animator->EmbedInlineFallback) {
            // Runtime authoring edits supersede any older serialized snapshot when opt-in inline fallback is enabled.
            if (animator->AnimatorInstance && animator->AnimatorInstance->GetStateMachine()) {
                auto definition = AnimationAssetCodec::ExtractDefinitionFromStateMachine(
                    *animator->AnimatorInstance->GetStateMachine(), animator->AnimatorInstance->GetSkeleton().get(), diagnostic);
                auto text = AnimationAssetCodec::EncodeControllerToText(definition);
                if (text.empty()) return false;
                controllerFallback = AnimationAssetCodec::HexEncode(text);
            } else if (!animator->InlineFallbackData.empty()) {
                AnimatorControllerDefinition definition;
                if (!AnimationAssetCodec::DecodeControllerFromText(AnimationAssetCodec::HexDecode(animator->InlineFallbackData), definition, diagnostic)) return false;
                controllerFallback = animator->InlineFallbackData;
            }
        }
    }
    return true;
}

bool ResolveAnimationBinding(SkeletalMeshComponent* mesh, AnimatorComponent* component, const std::string& owner) {
    std::shared_ptr<const Skeleton> rig;
    bool success = true;
    if (mesh) {
        mesh->BindingDiagnostic.clear();
        if (!mesh->Mesh && (!mesh->AssetPath.empty() || !mesh->RigFallbackData.empty())) {
            const std::string fallbackText = mesh->RigFallbackData.empty() ? std::string{} : AnimationAssetCodec::HexDecode(mesh->RigFallbackData);
            auto candidate = LoadAnimationMesh(mesh->AssetPath, fallbackText, owner, &mesh->BindingDiagnostic);
            if (candidate) {
                mesh->Mesh = std::move(candidate);
            } else {
                mesh->BindingDiagnostic = AppendOwnerContext(mesh->BindingDiagnostic, owner, mesh->AssetPath);
                success = false;
            }
        }
        if (mesh->Mesh) {
            rig = mesh->Mesh->GetSkeleton();
            if (!mesh->MaterialOverrides.empty()) {
                const auto slots = mesh->Mesh->GetMaterialSlots();
                for (const auto& [slotId, matRef] : mesh->MaterialOverrides) {
                    const bool knownSlot = std::any_of(slots.begin(), slots.end(), [&](const auto& s) { return s.Id == slotId; });
                    if (!knownSlot || matRef.empty()) {
                        mesh->BindingDiagnostic = AppendOwnerContext("Unknown or invalid material slot override '" + slotId + "'", owner, mesh->AssetPath);
                        success = false;
                        break;
                    }
                }
            }
        }
        if (!rig && !mesh->SkeletonPath.empty()) {
            SkeletonDefinition definition;
            if (AnimationAssetCodec::LoadSkeleton(ResolveAnimationReference(mesh->SkeletonPath, owner), definition, &mesh->BindingDiagnostic))
                rig = BuildAnimationSkeleton(definition, &mesh->BindingDiagnostic);
            if (!rig) {
                mesh->BindingDiagnostic = AppendOwnerContext(mesh->BindingDiagnostic, owner, mesh->SkeletonPath);
                success = false;
            }
        }
    }
    if (!component) return success;
    auto& ac = *component; ac.BindingDiagnostic.clear();
    if (!ac.AnimatorInstance) {
        // Compatibility is restricted to the explicit legacy procedural URI.
        if (ac.ControllerPath.empty() && ac.InlineFallbackData.empty() && mesh && mesh->AssetPath == "procedural://biped") {
            SkeletalMeshData data; std::shared_ptr<Skeleton> legacyRig; std::vector<std::shared_ptr<AnimationClip>> clips;
            if (SkeletalMeshImporter::CreateProceduralBiped(data, legacyRig, clips) && clips.size() >= 2) {
                auto machine = std::make_shared<AnimationStateMachine>("LocomotionStateMachine");
                for (int i = 0; i < 2; ++i) {
                    AnimationState state; state.Name = i ? "Walk" : "Idle"; state.Clip = clips[i]; machine->AddState(state);
                }
                for (int i = 0; i < 2; ++i) {
                    AnimationTransition transition; transition.FromState = i ? "Walk" : "Idle"; transition.ToState = i ? "Idle" : "Walk";
                    transition.Duration = 0.2f;
                    transition.Rules.push_back({"Speed", i ? ConditionOperator::LessOrEqual : ConditionOperator::Greater, 0.1f});
                    machine->AddTransition(transition);
                }
                ac.AnimatorInstance = std::make_shared<Animator>(rig ? rig : std::shared_ptr<const Skeleton>(legacyRig));
                ac.AnimatorInstance->SetStateMachine(machine);
            }
        } else if (!ac.ControllerPath.empty() || !ac.InlineFallbackData.empty()) {
            const std::string fallbackText = ac.InlineFallbackData.empty() ? std::string{} : AnimationAssetCodec::HexDecode(ac.InlineFallbackData);
            auto candidate = LoadAnimationAnimator(ac.ControllerPath, fallbackText, ac.IsUnique, rig, owner, &ac.BindingDiagnostic);
            if (candidate) {
                ac.AnimatorInstance = std::move(candidate);
            } else {
                ac.BindingDiagnostic = AppendOwnerContext(ac.BindingDiagnostic, owner, ac.ControllerPath);
                success = false;
            }
        }
    }
    if (ac.AnimatorInstance) {
        auto& animator = *ac.AnimatorInstance;
        animator.SetFloat("Speed", ac.Speed);
        animator.SetBool("IsGrounded", ac.IsGrounded);
        animator.SetFloat("VerticalVelocity", ac.VerticalVelocity);
        // Canonicalize old name-keyed overrides first, then let explicit IDs win.
        const auto apply = [&](const auto& values, AnimatorParameterType type, auto setter) {
            for (const auto& [key,value] : values) {
                const auto* declaration = animator.GetParameterDeclaration(key);
                if (declaration && declaration->Type != type) {
                    ac.BindingDiagnostic = "Wrong parameter override type: " + key; return false;
                }
                if constexpr (std::is_same_v<std::decay_t<decltype(value)>,float>)
                    if (!std::isfinite(value)) { ac.BindingDiagnostic = "Nonfinite parameter override: " + key; return false; }
            }
            for (int stableId = 0; stableId < 2; ++stableId) for (const auto& [key,value] : values) {
                const auto* declaration = animator.GetParameterDeclaration(key);
                if (bool(declaration && declaration->Id == key) == bool(stableId)) (ac.*setter)(key,value);
            }
            return true;
        };
        const auto floats = ac.FloatOverrides; const auto ints = ac.IntOverrides; const auto bools = ac.BoolOverrides;
        if (!apply(floats,AnimatorParameterType::Float,&AnimatorComponent::SetFloat) ||
            !apply(ints,AnimatorParameterType::Int,&AnimatorComponent::SetInt) ||
            !apply(bools,AnimatorParameterType::Bool,&AnimatorComponent::SetBool)) return false;
        animator.Update(0);
    }
    return success;
}
}
