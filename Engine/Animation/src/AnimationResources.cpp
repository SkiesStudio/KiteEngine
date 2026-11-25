#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/SkeletalMeshImporter.hpp>
#include <algorithm>
#include <cctype>

namespace Axle {
namespace {
bool IsExternalAssetRef(const std::string& ref) {
    return !ref.empty() && !ref.starts_with("inline:") && !ref.starts_with("procedural://");
}
}

void EnumerateSkeletalMeshDependencies(const SkeletalMeshDefinition& def, std::vector<AnimationDependencyEdge>& outEdges) {
    outEdges.clear();
    if (IsExternalAssetRef(def.SkeletonRef)) {
        outEdges.push_back({ "skeletonRef", def.SkeletonRef, AnimationDependencyKind::Skeleton, true });
    }
    if (IsExternalAssetRef(def.GeometryRef)) {
        outEdges.push_back({ "geometryRef", def.GeometryRef, AnimationDependencyKind::SkeletalGeometry, true });
    }
    for (size_t i = 0; i < def.MaterialSlots.size(); ++i) {
        const auto& slot = def.MaterialSlots[i];
        if (IsExternalAssetRef(slot.DefaultMaterialRef)) {
            outEdges.push_back({
                "materialSlots[" + slot.Id + "].defaultMaterialRef",
                slot.DefaultMaterialRef,
                AnimationDependencyKind::Material,
                true
            });
        }
    }
    if (IsExternalAssetRef(def.SourceImportPath)) {
        outEdges.push_back({ "sourceImportPath", def.SourceImportPath, AnimationDependencyKind::SourceImport, false });
    }
}

void EnumerateAnimationClipDependencies(const AnimationClipDefinition& def, std::vector<AnimationDependencyEdge>& outEdges) {
    outEdges.clear();
    if (IsExternalAssetRef(def.SkeletonRef)) {
        outEdges.push_back({ "skeletonRef", def.SkeletonRef, AnimationDependencyKind::Skeleton, true });
    }
    if (def.RetargetProvenance.has_value()) {
        const auto& prov = *def.RetargetProvenance;
        if (IsExternalAssetRef(prov.RetargetProfileRef)) {
            outEdges.push_back({ "retargetProvenance.retargetProfileRef", prov.RetargetProfileRef, AnimationDependencyKind::RetargetProfile, false });
        }
        if (IsExternalAssetRef(prov.SourceClipRef)) {
            outEdges.push_back({ "retargetProvenance.sourceClipRef", prov.SourceClipRef, AnimationDependencyKind::AnimationClip, false });
        }
        if (IsExternalAssetRef(prov.SourceSkeletonRef)) {
            outEdges.push_back({ "retargetProvenance.sourceSkeletonRef", prov.SourceSkeletonRef, AnimationDependencyKind::Skeleton, false });
        }
    }
}

void EnumerateRetargetProfileDependencies(const AnimationRetargetProfileDefinition& def, std::vector<AnimationDependencyEdge>& outEdges) {
    outEdges.clear();
    if (IsExternalAssetRef(def.SourceSkeletonRef)) {
        outEdges.push_back({ "sourceSkeletonRef", def.SourceSkeletonRef, AnimationDependencyKind::Skeleton, false });
    }
    if (IsExternalAssetRef(def.TargetSkeletonRef)) {
        outEdges.push_back({ "targetSkeletonRef", def.TargetSkeletonRef, AnimationDependencyKind::Skeleton, false });
    }
}

void EnumerateAnimatorControllerDependencies(const AnimatorControllerDefinition& def, std::vector<AnimationDependencyEdge>& outEdges) {
    outEdges.clear();
    if (IsExternalAssetRef(def.SkeletonRef)) {
        outEdges.push_back({ "skeletonRef", def.SkeletonRef, AnimationDependencyKind::Skeleton, true });
    }
    for (size_t i = 0; i < def.States.size(); ++i) {
        const auto& state = def.States[i];
        if (state.NodeType == AnimationNodeType::Clip) {
            if (IsExternalAssetRef(state.MotionAssetRef)) {
                outEdges.push_back({ "states[" + state.Id + "].motionAssetRef", state.MotionAssetRef, AnimationDependencyKind::AnimationClip, true });
            }
        } else {
            for (size_t p = 0; p < state.BlendPoints.size(); ++p) {
                if (IsExternalAssetRef(state.BlendPoints[p].ClipRef)) {
                    outEdges.push_back({
                        "states[" + state.Id + "].blendPoints[" + std::to_string(p) + "].clipRef",
                        state.BlendPoints[p].ClipRef,
                        AnimationDependencyKind::AnimationClip,
                        true
                    });
                }
            }
        }
    }
    for (const auto& layer : def.Layers) {
        if (IsExternalAssetRef(layer.ClipRef)) {
            outEdges.push_back({ "layers[" + layer.Id + "].clipRef", layer.ClipRef, AnimationDependencyKind::AnimationClip, true });
        }
        if (IsExternalAssetRef(layer.ReferencePoseClipRef)) {
            outEdges.push_back({ "layers[" + layer.Id + "].referencePoseClipRef", layer.ReferencePoseClipRef, AnimationDependencyKind::AnimationClip, true });
        }
    }
    for (const auto& action : def.Actions) {
        if (IsExternalAssetRef(action.ClipRef)) {
            outEdges.push_back({ "actions[" + action.Id + "].clipRef", action.ClipRef, AnimationDependencyKind::AnimationClip, true });
        }
    }
}

std::string ResolveAnimationReference(const std::string& reference, const std::string& owner) {
    if (reference.empty() || reference.starts_with("inline:") || reference.starts_with("procedural:")) return reference;
    const std::filesystem::path path(reference);
    // Child dependencies are relative to their owning asset, then to the project asset root.
    if (path.is_relative() && !owner.empty()) {
        const auto relative = (std::filesystem::path(owner).parent_path() / path).lexically_normal();
        if (FileSystem::Exists(relative)) return relative.generic_string();
    }
    if (FileSystem::Exists(path)) return path.generic_string();
    return FileSystem::ResolveAssetPath(path).generic_string();
}
std::shared_ptr<Skeleton> BuildAnimationSkeleton(const SkeletonDefinition& definition, std::string* diagnostic) {
    std::vector<std::string> errors;
    if (!definition.Validate(&errors) || definition.Bones.size() > 128) {
        if (diagnostic) *diagnostic = errors.empty() ? "Rig exceeds the 128-joint limit" : errors.front();
        return nullptr;
    }
    auto rig = std::make_shared<Skeleton>(definition.Name);
    for (const auto& bone : definition.Bones) rig->AddBone(bone);
    if (!rig->RebuildDerivedData(&errors)) { if (diagnostic) *diagnostic = errors.front(); return nullptr; }
    return rig;
}
std::string EncodeAnimationRigSnapshot(const SkeletalMeshData& geometry, std::string* diagnostic) {
    if (!geometry.SkeletonRef) { if (diagnostic) *diagnostic = "Geometry snapshot requires a rig"; return {}; }
    SkeletonDefinition skeleton; skeleton.Id = "snapshot-rig"; skeleton.Name = geometry.SkeletonRef->GetName();
    skeleton.Bones = geometry.SkeletonRef->GetBones(); skeleton.CompatibilitySignature = SkeletonDefinition::ComputeSignature(skeleton.Bones);
    AssetDocument rig; std::vector<uint8_t> bytes;
    if (!AnimationAssetCodec::EncodeSkeleton(skeleton, rig) || !AnimationAssetCodec::EncodeGeometry(geometry, skeleton.CompatibilitySignature, bytes, diagnostic)) return {};
    AssetDocument document; document.Kind = AssetKind::SkeletalMesh; document.Root = std::make_shared<AssetBlock>();
    document.Root->Type = "SkeletalRigSnapshot"; document.Root->Children.push_back(rig.Root);
    document.Root->SetString("geometry", AnimationAssetCodec::HexEncode(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size())));
    return AssetDSL::SerializeDocument(document);
}
std::shared_ptr<SkeletalMesh> DecodeAnimationRigSnapshot(const std::string& text, std::string* diagnostic) {
    AssetDocument document;
    if (!AssetDSL::ParseSource(text, document, diagnostic) || !document.Root || document.Root->Type != "SkeletalRigSnapshot" || document.Root->Children.size() != 1) return nullptr;
    AssetDocument nested; nested.Kind = AssetKind::Skeleton; nested.Root = document.Root->Children[0];
    SkeletonDefinition definition;
    if (!AnimationAssetCodec::DecodeSkeleton(nested, definition, diagnostic)) return nullptr;
    auto rig = BuildAnimationSkeleton(definition, diagnostic); if (!rig) return nullptr;
    const auto binary = AnimationAssetCodec::HexDecode(document.Root->GetString("geometry"));
    const auto bytes = std::span(reinterpret_cast<const uint8_t*>(binary.data()), binary.size());
    SkeletalMeshData geometry;
    if (!AnimationAssetCodec::DecodeGeometry(bytes, geometry, nullptr, diagnostic, SkeletonDefinition::ComputeSignature(definition.Bones))) return nullptr;
    geometry.SkeletonRef = rig;
    return SkeletalMesh::Create(std::move(geometry), diagnostic);
}
std::shared_ptr<SkeletalMesh> LoadAnimationMesh(const std::string& reference, const std::string& fallback,
                                              const std::string& owner, std::string* diagnostic) {
    const auto path = ResolveAnimationReference(reference, owner);
    if (reference == "procedural://biped") {
        SkeletalMeshData geometry; std::shared_ptr<Skeleton> rig; std::vector<std::shared_ptr<AnimationClip>> clips;
        if (SkeletalMeshImporter::CreateProceduralBiped(geometry, rig, clips)) return SkeletalMesh::Create(std::move(geometry), diagnostic);
    } else if (!path.empty() && FileSystem::Exists(path)) {
        std::string ext = std::filesystem::path(path).extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (ext == ".axleasset" || ext == ".skelmesh" || ext == ".skeletalmesh") {
            SkeletalMeshDefinition definition;
            if (!AnimationAssetCodec::LoadSkeletalMesh(path, definition, diagnostic)) return nullptr;
            SkeletonDefinition skeleton;
            if (!AnimationAssetCodec::LoadSkeleton(ResolveAnimationReference(definition.SkeletonRef, path), skeleton, diagnostic)) return nullptr;
            auto rig = BuildAnimationSkeleton(skeleton, diagnostic); if (!rig) return nullptr;
            SkeletalMeshData geometry;
            const auto bytes = FileSystem::ReadBinaryFile(ResolveAnimationReference(definition.GeometryRef, path));
            if (!AnimationAssetCodec::DecodeGeometry(bytes, geometry, nullptr, diagnostic, SkeletonDefinition::ComputeSignature(skeleton.Bones))) return nullptr;
            geometry.SkeletonRef = rig;
            if (!definition.MaterialSlots.empty()) geometry.MaterialSlots = definition.MaterialSlots;
            return SkeletalMesh::Create(std::move(geometry), diagnostic);
        }
        SkeletalMeshData geometry; std::shared_ptr<Skeleton> rig; std::vector<std::shared_ptr<AnimationClip>> clips;
        if (!SkeletalMeshImporter::Load(path, geometry, rig, clips, diagnostic)) return nullptr;
        return SkeletalMesh::Create(std::move(geometry), diagnostic);
    }
    if (!fallback.empty()) return DecodeAnimationRigSnapshot(fallback, diagnostic);
    if (diagnostic) *diagnostic = "Missing skeletal mesh: " + reference;
    return nullptr;
}
std::shared_ptr<Animator> LoadAnimationAnimator(const std::string& reference, const std::string& fallback,
                                              bool unique, std::shared_ptr<const Skeleton> rig,
                                              const std::string& owner, std::string* diagnostic) {
    AnimatorControllerDefinition definition;
    auto definitionOwner = owner;
    const auto path = ResolveAnimationReference(reference, owner);
    if (!unique && !reference.empty() && FileSystem::Exists(path)) {
        if (!AnimationAssetCodec::LoadAnimatorController(path, definition, diagnostic)) return nullptr;
        definitionOwner = path;
    } else if (!fallback.empty()) {
        if (!AnimationAssetCodec::DecodeControllerFromText(fallback, definition, diagnostic)) return nullptr;
    } else { if (diagnostic) *diagnostic = "No controller definition or inline fallback"; return nullptr; }
    auto machine = AnimationAssetCodec::CompileStateMachineFromDefinition(definition, rig, definitionOwner, diagnostic);
    if (!machine) return nullptr;
    if (!rig) rig = machine->GetResourceRig();
    if (!rig) return nullptr;
    auto animator = std::make_shared<Animator>(rig); animator->SetStateMachine(machine); animator->Update(0); return animator;
}
}
