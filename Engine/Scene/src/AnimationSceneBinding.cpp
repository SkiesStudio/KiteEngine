#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/Components.hpp>
#include <Axle/SkeletalMeshImporter.hpp>
#include <algorithm>
#include <cstdio>
#include <ostream>
#include <type_traits>

namespace Axle {
namespace {
std::string TrimLine(const std::string& str) {
    const size_t first = str.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const size_t last = str.find_last_not_of(" \t\r\n");
    return str.substr(first, last - first + 1);
}

bool ParseVec3Bracketed(const std::string& valueStr, glm::vec3& out) {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    if (std::sscanf(valueStr.c_str(), "[ %f , %f , %f ]", &x, &y, &z) == 3) {
        out = glm::vec3(x, y, z);
        return true;
    }
    return false;
}

bool ParseQuatBracketed(const std::string& valueStr, glm::quat& out) {
    float w = 1.0f, x = 0.0f, y = 0.0f, z = 0.0f;
    if (std::sscanf(valueStr.c_str(), "[ %f , %f , %f , %f ]", &w, &x, &y, &z) == 4) {
        out = glm::quat(w, x, y, z);
        return true;
    }
    return false;
}

bool ParseFloatSafe(const std::string& valueStr, float& out) {
    try {
        out = std::stof(valueStr);
        return true;
    } catch (...) {
        return false;
    }
}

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

void WriteBoneSocketComponentLines(std::ostream& out, const BoneSocketComponent& socket) {
    out << "    BoneSocketComponent:\n";
    out << "      Enabled: " << (socket.Enabled ? "true" : "false") << "\n";
    if (!socket.SocketId.empty()) {
        out << "      SocketId: " << socket.SocketId << "\n";
    }
    out << "      SocketName: " << socket.SocketName << "\n";
    out << "      TargetEntityUUID: " << static_cast<uint64_t>(socket.TargetEntityUUID) << "\n";
    if (!socket.BoneName.empty()) {
        out << "      BoneName: " << socket.BoneName << "\n";
    }
    out << "      LocalPosition: [ " << socket.LocalPosition.x << " , " << socket.LocalPosition.y << " , " << socket.LocalPosition.z << " ]\n";
    out << "      LocalRotation: [ " << socket.LocalRotation.w << " , " << socket.LocalRotation.x << " , " << socket.LocalRotation.y << " , " << socket.LocalRotation.z << " ]\n";
    out << "      LocalScale: [ " << socket.LocalScale.x << " , " << socket.LocalScale.y << " , " << socket.LocalScale.z << " ]\n";
    out << "      AttachmentOffsetPosition: [ " << socket.AttachmentOffsetPosition.x << " , " << socket.AttachmentOffsetPosition.y << " , " << socket.AttachmentOffsetPosition.z << " ]\n";
    out << "      AttachmentOffsetRotation: [ " << socket.AttachmentOffsetRotation.w << " , " << socket.AttachmentOffsetRotation.x << " , " << socket.AttachmentOffsetRotation.y << " , " << socket.AttachmentOffsetRotation.z << " ]\n";
    out << "      AttachmentOffsetScale: [ " << socket.AttachmentOffsetScale.x << " , " << socket.AttachmentOffsetScale.y << " , " << socket.AttachmentOffsetScale.z << " ]\n";
    out << "      InheritScale: " << (socket.InheritScale ? "true" : "false") << "\n";
}

bool ReadBoneSocketComponentLine(const std::string& trimmed, BoneSocketComponent& socket) {
    if (trimmed.rfind("Enabled:", 0) == 0) {
        socket.Enabled = (TrimLine(trimmed.substr(8)) == "true");
        return true;
    }
    if (trimmed.rfind("SocketId:", 0) == 0) {
        socket.SocketId = TrimLine(trimmed.substr(9));
        return true;
    }
    if (trimmed.rfind("SocketName:", 0) == 0) {
        socket.SocketName = TrimLine(trimmed.substr(11));
        return true;
    }
    if (trimmed.rfind("TargetEntityUUID:", 0) == 0) {
        try { socket.TargetEntityUUID = std::stoull(TrimLine(trimmed.substr(17))); } catch (...) {}
        return true;
    }
    if (trimmed.rfind("BoneName:", 0) == 0) {
        socket.BoneName = TrimLine(trimmed.substr(9));
        return true;
    }
    if (trimmed.rfind("LocalPosition:", 0) == 0) {
        return ParseVec3Bracketed(TrimLine(trimmed.substr(14)), socket.LocalPosition);
    }
    if (trimmed.rfind("LocalRotation:", 0) == 0) {
        return ParseQuatBracketed(TrimLine(trimmed.substr(14)), socket.LocalRotation);
    }
    if (trimmed.rfind("LocalScale:", 0) == 0) {
        return ParseVec3Bracketed(TrimLine(trimmed.substr(11)), socket.LocalScale);
    }
    if (trimmed.rfind("AttachmentOffsetPosition:", 0) == 0) {
        return ParseVec3Bracketed(TrimLine(trimmed.substr(25)), socket.AttachmentOffsetPosition);
    }
    if (trimmed.rfind("AttachmentOffsetRotation:", 0) == 0) {
        return ParseQuatBracketed(TrimLine(trimmed.substr(25)), socket.AttachmentOffsetRotation);
    }
    if (trimmed.rfind("AttachmentOffsetScale:", 0) == 0) {
        return ParseVec3Bracketed(TrimLine(trimmed.substr(22)), socket.AttachmentOffsetScale);
    }
    if (trimmed.rfind("InheritScale:", 0) == 0) {
        socket.InheritScale = (TrimLine(trimmed.substr(13)) == "true");
        return true;
    }
    return false;
}

void WriteFootIKComponentLines(std::ostream& out, const FootIKComponent& footIK) {
    out << "    FootIKComponent:\n";
    out << "      Enabled: " << (footIK.Enabled ? "true" : "false") << "\n";
    out << "      ConfigEnabled: " << (footIK.Config.Enabled ? "true" : "false") << "\n";
    out << "      PelvisBoneName: " << footIK.Config.PelvisBoneName << "\n";
    out << "      MaxPelvisStepDown: " << footIK.Config.MaxPelvisStepDown << "\n";
    out << "      MaxPelvisStepUp: " << footIK.Config.MaxPelvisStepUp << "\n";
    out << "      PelvisSmoothSpeed: " << footIK.Config.PelvisSmoothSpeed << "\n";
    out << "      FootSmoothSpeed: " << footIK.Config.FootSmoothSpeed << "\n";
    out << "      MaxReachRatio: " << footIK.Config.MaxReachRatio << "\n";
    out << "      FootCount: " << footIK.Config.Feet.size() << "\n";
    for (size_t i = 0; i < footIK.Config.Feet.size(); ++i) {
        const auto& foot = footIK.Config.Feet[i];
        const std::string prefix = "      Foot_" + std::to_string(i) + "_";
        if (!foot.Id.empty()) out << prefix << "Id: " << foot.Id << "\n";
        if (!foot.Label.empty()) out << prefix << "Label: " << foot.Label << "\n";
        out << prefix << "HipBoneName: " << foot.HipBoneName << "\n";
        out << prefix << "KneeBoneName: " << foot.KneeBoneName << "\n";
        out << prefix << "AnkleBoneName: " << foot.AnkleBoneName << "\n";
        out << prefix << "PoleOffsetLocal: [ " << foot.PoleOffsetLocal.x << " , " << foot.PoleOffsetLocal.y << " , " << foot.PoleOffsetLocal.z << " ]\n";
        out << prefix << "FootSoleHeight: " << foot.FootSoleHeight << "\n";
        out << prefix << "TraceStartAboveAnkle: " << foot.TraceStartAboveAnkle << "\n";
        out << prefix << "TraceMaxDistance: " << foot.TraceMaxDistance << "\n";
        out << prefix << "SphereRadius: " << foot.SphereRadius << "\n";
        out << prefix << "MaxSlopeRadians: " << foot.MaxSlopeRadians << "\n";
        out << prefix << "Weight: " << foot.Weight << "\n";
    }
}

bool ReadFootIKComponentLine(const std::string& trimmed, FootIKComponent& footIK) {
    if (trimmed.rfind("Enabled:", 0) == 0) {
        footIK.Enabled = (TrimLine(trimmed.substr(8)) == "true");
        return true;
    }
    if (trimmed.rfind("ConfigEnabled:", 0) == 0) {
        footIK.Config.Enabled = (TrimLine(trimmed.substr(14)) == "true");
        return true;
    }
    if (trimmed.rfind("PelvisBoneName:", 0) == 0) {
        footIK.Config.PelvisBoneName = TrimLine(trimmed.substr(15));
        return true;
    }
    if (trimmed.rfind("MaxPelvisStepDown:", 0) == 0) {
        return ParseFloatSafe(TrimLine(trimmed.substr(18)), footIK.Config.MaxPelvisStepDown);
    }
    if (trimmed.rfind("MaxPelvisStepUp:", 0) == 0) {
        return ParseFloatSafe(TrimLine(trimmed.substr(16)), footIK.Config.MaxPelvisStepUp);
    }
    if (trimmed.rfind("PelvisSmoothSpeed:", 0) == 0) {
        return ParseFloatSafe(TrimLine(trimmed.substr(18)), footIK.Config.PelvisSmoothSpeed);
    }
    if (trimmed.rfind("FootSmoothSpeed:", 0) == 0) {
        return ParseFloatSafe(TrimLine(trimmed.substr(16)), footIK.Config.FootSmoothSpeed);
    }
    if (trimmed.rfind("MaxReachRatio:", 0) == 0) {
        return ParseFloatSafe(TrimLine(trimmed.substr(14)), footIK.Config.MaxReachRatio);
    }
    if (trimmed.rfind("FootCount:", 0) == 0) {
        try {
            const size_t count = std::stoul(TrimLine(trimmed.substr(10)));
            if (count <= 16) footIK.Config.Feet.resize(count);
        } catch (...) {
            return false;
        }
        return true;
    }
    if (trimmed.rfind("Foot_", 0) == 0) {
        const size_t firstUnder = 5;
        const size_t secondUnder = trimmed.find('_', firstUnder);
        if (secondUnder == std::string::npos) return false;
        size_t idx = 0;
        try {
            idx = std::stoul(trimmed.substr(firstUnder, secondUnder - firstUnder));
        } catch (...) {
            return false;
        }
        if (idx >= 16) return false;
        if (idx >= footIK.Config.Feet.size()) footIK.Config.Feet.resize(idx + 1);
        auto& foot = footIK.Config.Feet[idx];
        const std::string field = trimmed.substr(secondUnder + 1);
        if (field.rfind("Id:", 0) == 0) { foot.Id = TrimLine(field.substr(3)); return true; }
        if (field.rfind("Label:", 0) == 0) { foot.Label = TrimLine(field.substr(6)); return true; }
        if (field.rfind("HipBoneName:", 0) == 0) { foot.HipBoneName = TrimLine(field.substr(12)); return true; }
        if (field.rfind("KneeBoneName:", 0) == 0) { foot.KneeBoneName = TrimLine(field.substr(13)); return true; }
        if (field.rfind("AnkleBoneName:", 0) == 0) { foot.AnkleBoneName = TrimLine(field.substr(14)); return true; }
        if (field.rfind("PoleOffsetLocal:", 0) == 0) { return ParseVec3Bracketed(TrimLine(field.substr(16)), foot.PoleOffsetLocal); }
        if (field.rfind("FootSoleHeight:", 0) == 0) { return ParseFloatSafe(TrimLine(field.substr(15)), foot.FootSoleHeight); }
        if (field.rfind("TraceStartAboveAnkle:", 0) == 0) { return ParseFloatSafe(TrimLine(field.substr(21)), foot.TraceStartAboveAnkle); }
        if (field.rfind("TraceMaxDistance:", 0) == 0) { return ParseFloatSafe(TrimLine(field.substr(17)), foot.TraceMaxDistance); }
        if (field.rfind("SphereRadius:", 0) == 0) { return ParseFloatSafe(TrimLine(field.substr(13)), foot.SphereRadius); }
        if (field.rfind("MaxSlopeRadians:", 0) == 0) { return ParseFloatSafe(TrimLine(field.substr(16)), foot.MaxSlopeRadians); }
        if (field.rfind("Weight:", 0) == 0) { return ParseFloatSafe(TrimLine(field.substr(7)), foot.Weight); }
        return false;
    }
    return false;
}
}
