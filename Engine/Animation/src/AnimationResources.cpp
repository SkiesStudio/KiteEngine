#include <Kite/AnimationResources.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/PoseSearchDatabase.hpp>
#include <Kite/QuantizedAnimationClip.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <unordered_map>

namespace Kite {
namespace {
bool IsExternalAssetRef(const std::string& ref) {
    return !ref.empty() && !ref.starts_with("inline:") && !ref.starts_with("procedural://");
}

std::string NormalizeExtensionLower(const std::string& path) {
    std::string ext = std::filesystem::path(path).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

bool IsNativeKiteAssetPath(const std::string& path) {
    return NormalizeExtensionLower(path) == ".kiteasset";
}

uint64_t MixRevisionHash(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h;
}

uint64_t ComputeFileRevisionTag(const std::string& resolvedPath) {
    if (resolvedPath.empty()) return 0;
    const auto st = FileSystem::StatFile(resolvedPath);
    if (!st.Exists) return 0;
    uint64_t h = 14695981039346656037ULL;
    h = MixRevisionHash(h, FileSystem::GetSourceGeneration());
    h = MixRevisionHash(h, st.Size);
    h = MixRevisionHash(h, static_cast<uint64_t>(st.LastWriteTicks));
    h = MixRevisionHash(h, st.WriteRevision);
    return h == 0 ? 1 : h;
}

struct ResourceKey2 {
    std::string PathKey;
    uint64_t Revision = 0;

    bool operator==(const ResourceKey2& other) const {
        return Revision == other.Revision && PathKey == other.PathKey;
    }
};

struct ResourceKey2Hash {
    size_t operator()(const ResourceKey2& k) const {
        return std::hash<std::string>{}(k.PathKey) ^ (k.Revision * 1099511628211ULL);
    }
};

struct ResourceKey3 {
    std::string AssetKey;
    uint64_t Revision = 0;
    std::string RigSignature;

    bool operator==(const ResourceKey3& other) const {
        return Revision == other.Revision && AssetKey == other.AssetKey && RigSignature == other.RigSignature;
    }
};

struct ResourceKey3Hash {
    size_t operator()(const ResourceKey3& k) const {
        const size_t h1 = std::hash<std::string>{}(k.AssetKey);
        const size_t h2 = std::hash<uint64_t>{}(k.Revision);
        const size_t h3 = std::hash<std::string>{}(k.RigSignature);
        return h1 ^ (h2 * 1099511628211ULL) ^ (h3 * 14695981039346656037ULL);
    }
};

struct AnimationResourceStorage {
    std::mutex Mutex;
    std::unordered_map<ResourceKey2, std::weak_ptr<const Skeleton>, ResourceKey2Hash> Skeletons;
    std::unordered_map<ResourceKey3, std::weak_ptr<const AnimationClip>, ResourceKey3Hash> Clips;
    std::unordered_map<ResourceKey2, std::weak_ptr<const SkeletalMesh>, ResourceKey2Hash> Meshes;
    std::unordered_map<ResourceKey3, std::weak_ptr<const CompiledControllerProgram>, ResourceKey3Hash> Programs;
    std::unordered_map<ResourceKey3, std::weak_ptr<const PoseSearchDatabase>, ResourceKey3Hash> PoseDatabases;
};

AnimationResourceStorage& GetResourceStorage() {
    static AnimationResourceStorage s_Storage;
    return s_Storage;
}

template <typename MapT>
size_t CountAndPruneMap(MapT& entries) {
    size_t liveCount = 0;
    for (auto it = entries.begin(); it != entries.end();) {
        if (it->second.expired()) {
            it = entries.erase(it);
        } else {
            ++liveCount;
            ++it;
        }
    }
    return liveCount;
}
} // namespace

AnimationResourceCache& AnimationResourceCache::Get() {
    static AnimationResourceCache s_Instance;
    return s_Instance;
}

std::shared_ptr<const Skeleton> AnimationResourceCache::FindSkeleton(const std::string& pathKey, uint64_t revision) const {
    if (pathKey.empty() || revision == 0) return nullptr;
    auto& storage = GetResourceStorage();
    std::lock_guard<std::mutex> lock(storage.Mutex);
    auto it = storage.Skeletons.find({ pathKey, revision });
    if (it == storage.Skeletons.end()) return nullptr;
    auto locked = it->second.lock();
    if (!locked) { storage.Skeletons.erase(it); return nullptr; }
    return locked;
}

void AnimationResourceCache::StoreSkeleton(const std::string& pathKey, uint64_t revision, const std::shared_ptr<const Skeleton>& skeleton) {
    if (pathKey.empty() || revision == 0 || !skeleton) return;
    auto& storage = GetResourceStorage();
    std::lock_guard<std::mutex> lock(storage.Mutex);
    storage.Skeletons[{ pathKey, revision }] = skeleton;
}

std::shared_ptr<const AnimationClip> AnimationResourceCache::FindClip(const std::string& pathKey,
                                                                      uint64_t revision,
                                                                      const std::string& rigSignature) const {
    if (pathKey.empty() || revision == 0) return nullptr;
    auto& storage = GetResourceStorage();
    std::lock_guard<std::mutex> lock(storage.Mutex);
    auto it = storage.Clips.find({ pathKey, revision, rigSignature });
    if (it == storage.Clips.end()) return nullptr;
    auto locked = it->second.lock();
    if (!locked) { storage.Clips.erase(it); return nullptr; }
    return locked;
}

void AnimationResourceCache::StoreClip(const std::string& pathKey,
                                       uint64_t revision,
                                       const std::string& rigSignature,
                                       const std::shared_ptr<const AnimationClip>& clip) {
    if (pathKey.empty() || revision == 0 || !clip) return;
    auto& storage = GetResourceStorage();
    std::lock_guard<std::mutex> lock(storage.Mutex);
    storage.Clips[{ pathKey, revision, rigSignature }] = clip;
}

std::shared_ptr<const SkeletalMesh> AnimationResourceCache::FindMesh(const std::string& pathKey, uint64_t revision) const {
    if (pathKey.empty() || revision == 0) return nullptr;
    auto& storage = GetResourceStorage();
    std::lock_guard<std::mutex> lock(storage.Mutex);
    auto it = storage.Meshes.find({ pathKey, revision });
    if (it == storage.Meshes.end()) return nullptr;
    auto locked = it->second.lock();
    if (!locked) { storage.Meshes.erase(it); return nullptr; }
    return locked;
}

void AnimationResourceCache::StoreMesh(const std::string& pathKey, uint64_t revision, const std::shared_ptr<const SkeletalMesh>& mesh) {
    if (pathKey.empty() || revision == 0 || !mesh) return;
    auto& storage = GetResourceStorage();
    std::lock_guard<std::mutex> lock(storage.Mutex);
    storage.Meshes[{ pathKey, revision }] = mesh;
}

std::shared_ptr<const CompiledControllerProgram> AnimationResourceCache::FindProgram(const std::string& assetKey,
                                                                                     uint64_t semanticRevision,
                                                                                     const std::string& rigSignature) const {
    if (assetKey.empty()) return nullptr;
    auto& storage = GetResourceStorage();
    std::lock_guard<std::mutex> lock(storage.Mutex);
    auto it = storage.Programs.find({ assetKey, semanticRevision, rigSignature });
    if (it == storage.Programs.end()) return nullptr;
    auto locked = it->second.lock();
    if (!locked) { storage.Programs.erase(it); return nullptr; }
    return locked;
}

void AnimationResourceCache::StoreProgram(const std::string& assetKey,
                                          uint64_t semanticRevision,
                                          const std::string& rigSignature,
                                          const std::shared_ptr<const CompiledControllerProgram>& program) {
    if (assetKey.empty() || !program) return;
    auto& storage = GetResourceStorage();
    std::lock_guard<std::mutex> lock(storage.Mutex);
    storage.Programs[{ assetKey, semanticRevision, rigSignature }] = program;
}

std::shared_ptr<const PoseSearchDatabase> AnimationResourceCache::FindPoseDatabase(
    const std::string& pathKey, uint64_t revision, const std::string& rigSignature) const {
    if (pathKey.empty() || revision == 0) return nullptr;
    auto& storage = GetResourceStorage();
    std::lock_guard<std::mutex> lock(storage.Mutex);
    auto it = storage.PoseDatabases.find({ pathKey, revision, rigSignature });
    if (it == storage.PoseDatabases.end()) return nullptr;
    auto locked = it->second.lock();
    if (!locked) { storage.PoseDatabases.erase(it); return nullptr; }
    return locked;
}

void AnimationResourceCache::StorePoseDatabase(const std::string& pathKey,
                                               uint64_t revision,
                                               const std::string& rigSignature,
                                               const std::shared_ptr<const PoseSearchDatabase>& db) {
    if (pathKey.empty() || revision == 0 || !db) return;
    auto& storage = GetResourceStorage();
    std::lock_guard<std::mutex> lock(storage.Mutex);
    storage.PoseDatabases[{ pathKey, revision, rigSignature }] = db;
}

void AnimationResourceCache::Clear() {
    auto& storage = GetResourceStorage();
    std::lock_guard<std::mutex> lock(storage.Mutex);
    storage.Skeletons.clear();
    storage.Clips.clear();
    storage.Meshes.clear();
    storage.Programs.clear();
    storage.PoseDatabases.clear();
}

size_t AnimationResourceCache::GetCachedCount() const {
    auto& storage = GetResourceStorage();
    std::lock_guard<std::mutex> lock(storage.Mutex);
    return CountAndPruneMap(storage.Skeletons) +
           CountAndPruneMap(storage.Clips) +
           CountAndPruneMap(storage.Meshes) +
           CountAndPruneMap(storage.Programs) +
           CountAndPruneMap(storage.PoseDatabases);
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
        outEdges.push_back({ "sourceSkeletonRef", def.SourceSkeletonRef, AnimationDependencyKind::Skeleton, def.AllowRuntimeRetarget });
    }
    if (IsExternalAssetRef(def.TargetSkeletonRef)) {
        outEdges.push_back({ "targetSkeletonRef", def.TargetSkeletonRef, AnimationDependencyKind::Skeleton, def.AllowRuntimeRetarget });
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
        } else if (state.NodeType == AnimationNodeType::MotionMatching) {
            if (IsExternalAssetRef(state.MotionAssetRef)) {
                outEdges.push_back({ "states[" + state.Id + "].motionAssetRef", state.MotionAssetRef, AnimationDependencyKind::PoseSearchDatabase, true });
            }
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
    if (reference.empty() || reference.starts_with("inline:") || reference.starts_with("procedural://")) return {};
    const std::filesystem::path path(reference);
    // Child dependencies are relative to their owning asset, then to the project asset root.
    if (path.is_relative() && !owner.empty()) {
        const auto relative = (std::filesystem::path(owner).parent_path() / path).lexically_normal();
        if (FileSystem::Exists(relative)) return relative.generic_string();
    }
    if (FileSystem::Exists(path)) return path.lexically_normal().generic_string();
    return FileSystem::ResolveAssetPath(path).lexically_normal().generic_string();
}

std::shared_ptr<Skeleton> BuildAnimationSkeleton(const SkeletonDefinition& definition, std::string* diagnostic) {
    std::vector<std::string> errors;
    if (!definition.Validate(&errors) || definition.Bones.size() > Skeleton::MaxSupportedJoints) {
        if (diagnostic) *diagnostic = errors.empty() ? "Rig exceeds the 1024-joint limit" : errors.front();
        return nullptr;
    }
    auto rig = std::make_shared<Skeleton>(definition.Name);
    for (const auto& bone : definition.Bones) rig->AddBone(bone);
    if (!rig->RebuildDerivedData(&errors)) { if (diagnostic) *diagnostic = errors.front(); return nullptr; }
    return rig;
}

std::shared_ptr<const Skeleton> LoadAnimationSkeleton(const std::string& reference,
                                                      const std::string& owner,
                                                      std::string* diagnostic) {
    if (diagnostic) diagnostic->clear();
    const std::string resolved = ResolveAnimationReference(reference, owner);
    if (resolved.empty() || !FileSystem::Exists(resolved)) {
        if (diagnostic) *diagnostic = "Missing native skeleton asset: " + reference;
        return nullptr;
    }
    if (!IsNativeKiteAssetPath(resolved)) {
        if (diagnostic) *diagnostic = "Unsupported legacy skeleton format (expected .kiteasset): " + resolved;
        return nullptr;
    }
    const uint64_t revision = ComputeFileRevisionTag(resolved);
    if (auto cached = AnimationResourceCache::Get().FindSkeleton(resolved, revision)) {
        return cached;
    }
    SkeletonDefinition skeletonDef;
    if (!AnimationAssetCodec::LoadSkeleton(resolved, skeletonDef, diagnostic)) return nullptr;
    std::shared_ptr<const Skeleton> rig = BuildAnimationSkeleton(skeletonDef, diagnostic);
    if (!rig) return nullptr;
    AnimationResourceCache::Get().StoreSkeleton(resolved, revision, rig);
    return rig;
}

std::shared_ptr<const AnimationClip> LoadAnimationClipResource(const std::string& reference,
                                                               const std::shared_ptr<const Skeleton>& rig,
                                                               const std::string& owner,
                                                               std::string* diagnostic) {
    if (diagnostic) diagnostic->clear();
    if (!rig || !rig->IsValid()) {
        if (diagnostic) *diagnostic = "Clip load requires a validated target skeleton";
        return nullptr;
    }
    const std::string resolved = ResolveAnimationReference(reference, owner);
    if (resolved.empty() || !FileSystem::Exists(resolved)) {
        if (diagnostic) *diagnostic = "Missing clip resource: " + reference;
        return nullptr;
    }
    if (!IsNativeKiteAssetPath(resolved)) {
        if (diagnostic) *diagnostic = "Unsupported legacy clip format (expected .kiteasset): " + resolved;
        return nullptr;
    }
    const std::string signature = SkeletonDefinition::ComputeSignature(rig->GetBones());
    const uint64_t revision = ComputeFileRevisionTag(resolved);
    if (auto cached = AnimationResourceCache::Get().FindClip(resolved, revision, signature)) {
        return cached;
    }

    const std::vector<uint8_t> rawBytes = FileSystem::ReadBinaryFile(resolved);
    if (rawBytes.size() >= 4u && std::memcmp(rawBytes.data(), "KTDC", 4) == 0) {
        std::shared_ptr<QuantizedAnimationClip> quantized;
        if (!QuantizedAnimationClip::DeserializeFromKTDC(rawBytes, quantized, diagnostic) || !quantized) {
            return nullptr;
        }
        const std::string& compatSig = quantized->GetCompatibilitySignature();
        if (!compatSig.empty() && compatSig != signature) {
            if (diagnostic) *diagnostic = "Clip/rig compatibility mismatch: " + reference;
            return nullptr;
        }
        std::vector<std::string> errors;
        if (!quantized->Validate(rig.get(), &errors)) {
            if (diagnostic) *diagnostic = errors.empty() ? "Invalid quantized clip binding" : errors.front();
            return nullptr;
        }
        auto clip = std::make_shared<AnimationClip>();
        clip->AttachQuantizedBacking(std::move(quantized));
        std::shared_ptr<const AnimationClip> immutableClip = clip;
        AnimationResourceCache::Get().StoreClip(resolved, revision, signature, immutableClip);
        return immutableClip;
    }

    AnimationClipDefinition data;
    if (!AnimationAssetCodec::LoadAnimationClip(resolved, data, diagnostic)) return nullptr;
    if (!data.CompatibilitySignature.empty() && data.CompatibilitySignature != signature) {
        if (diagnostic) *diagnostic = "Clip/rig compatibility mismatch: " + reference;
        return nullptr;
    }
    if (data.CompatibilitySignature.empty() && !data.SkeletonRef.empty()) {
        auto declaredRig = LoadAnimationSkeleton(data.SkeletonRef, resolved, diagnostic);
        if (!declaredRig || SkeletonDefinition::ComputeSignature(declaredRig->GetBones()) != signature) {
            if (diagnostic) *diagnostic = "Unverified clip skeleton: " + reference;
            return nullptr;
        }
    }
    auto clip = std::make_shared<AnimationClip>(data.Name, data.Duration, data.FrameRate);
    clip->SetEvents(data.Events);
    clip->SetSyncMarkers(data.SyncMarkers);
    clip->SetRootMotion(data.RootMotion);
    clip->SetCurves(data.Curves);
    std::vector<std::string> errors;
    if (!clip->ReplaceChannels(data.Channels, rig.get(), &errors)) {
        if (diagnostic) *diagnostic = errors.empty() ? "Invalid clip binding" : errors.front();
        return nullptr;
    }
    std::shared_ptr<const AnimationClip> immutableClip = clip;
    AnimationResourceCache::Get().StoreClip(resolved, revision, signature, immutableClip);
    return immutableClip;
}

std::shared_ptr<const SkeletalMesh> LoadAnimationMesh(const std::string& reference,
                                                      const std::string& owner,
                                                      std::string* diagnostic) {
    if (diagnostic) diagnostic->clear();
    if (reference.empty() || reference.starts_with("procedural://") || reference.starts_with("inline:")) {
        if (diagnostic) *diagnostic = "Unsupported legacy or synthetic skeletal mesh URI (expected .kiteasset): " + reference;
        return nullptr;
    }
    const std::string path = ResolveAnimationReference(reference, owner);
    if (path.empty() || !FileSystem::Exists(path)) {
        if (diagnostic) *diagnostic = "Missing skeletal mesh: " + reference;
        return nullptr;
    }
    if (!IsNativeKiteAssetPath(path)) {
        if (diagnostic) *diagnostic = "Unsupported legacy or raw skeletal mesh format (expected .kiteasset): " + path;
        return nullptr;
    }
    SkeletalMeshDefinition definition;
    if (!AnimationAssetCodec::LoadSkeletalMesh(path, definition, diagnostic)) return nullptr;
    const std::string skelPath = ResolveAnimationReference(definition.SkeletonRef, path);
    const std::string geomPath = ResolveAnimationReference(definition.GeometryRef, path);
    uint64_t combinedRevision = ComputeFileRevisionTag(path);
    combinedRevision = MixRevisionHash(combinedRevision, ComputeFileRevisionTag(skelPath));
    combinedRevision = MixRevisionHash(combinedRevision, ComputeFileRevisionTag(geomPath));
    if (auto cached = AnimationResourceCache::Get().FindMesh(path, combinedRevision)) {
        return cached;
    }

    auto rig = LoadAnimationSkeleton(definition.SkeletonRef, path, diagnostic);
    if (!rig) return nullptr;
    if (geomPath.empty() || !FileSystem::Exists(geomPath)) {
        if (diagnostic) *diagnostic = "Missing skeletal geometry binary: " + definition.GeometryRef;
        return nullptr;
    }
    SkeletalMeshData geometry;
    const auto bytes = FileSystem::ReadBinaryFile(geomPath);
    const std::string rigSig = SkeletonDefinition::ComputeSignature(rig->GetBones());
    if (!AnimationAssetCodec::DecodeGeometry(bytes, geometry, nullptr, diagnostic, rigSig)) return nullptr;
    if (!definition.MaterialSlots.empty()) geometry.MaterialSlots = definition.MaterialSlots;
    if (geometry.LODChain && !geometry.LODChain->Levels.empty()) {
        geometry.SkeletonRef = rig;
        std::string lodValErr;
        if (!SkeletalMeshLODBuilder::ValidateChainAgainstBase(geometry, *geometry.LODChain, &lodValErr)) {
            geometry.LODChain = std::make_shared<SkeletalMeshLODChain>(
                SkeletalMeshLODBuilder::BuildLOD0FallbackChain(geometry));
            geometry.LODDiagnostic = "SKELETAL_LODS_FALLBACK_TO_LOD0: " + lodValErr;
        }
        geometry.SkeletonRef.reset();
    }

    auto published = SkeletalMesh::CreateWithPublishedRig(std::move(geometry), std::move(rig), diagnostic);
    if (!published) return nullptr;
    AnimationResourceCache::Get().StoreMesh(path, combinedRevision, published);
    return published;
}

std::shared_ptr<Animator> LoadAnimationAnimator(const std::string& reference,
                                                std::shared_ptr<const Skeleton> rig,
                                                const std::string& owner,
                                                std::string* diagnostic) {
    if (diagnostic) diagnostic->clear();
    if (reference.empty() || reference.starts_with("procedural://") || reference.starts_with("inline:")) {
        if (diagnostic) *diagnostic = "Missing or unsupported controller reference (expected .kiteasset): " + reference;
        return nullptr;
    }
    const std::string path = ResolveAnimationReference(reference, owner);
    if (path.empty() || !FileSystem::Exists(path)) {
        if (diagnostic) *diagnostic = "Missing animator controller asset: " + reference;
        return nullptr;
    }
    if (!IsNativeKiteAssetPath(path)) {
        if (diagnostic) *diagnostic = "Unsupported legacy animator controller format (expected .kiteasset): " + path;
        return nullptr;
    }
    AnimatorControllerDefinition definition;
    if (!AnimationAssetCodec::LoadAnimatorController(path, definition, diagnostic)) return nullptr;
    auto machine = AnimationAssetCodec::CompileStateMachineFromDefinition(definition, rig, path, diagnostic);
    if (!machine) return nullptr;
    if (!rig) rig = machine->GetResourceRig();
    if (!rig) return nullptr;
    auto animator = std::make_shared<Animator>(rig);
    animator->SetStateMachine(machine);
    animator->Update(0.0f);
    return animator;
}

std::shared_ptr<const PoseSearchDatabase> LoadPoseSearchDatabaseResource(
    const std::string& reference,
    const std::shared_ptr<const Skeleton>& rig,
    const std::string& owner,
    std::string* diagnostic) {
    if (diagnostic) diagnostic->clear();
    if (!rig || !rig->IsValid()) {
        if (diagnostic) *diagnostic = "PoseSearchDatabase load requires a validated target skeleton";
        return nullptr;
    }
    const std::string resolved = ResolveAnimationReference(reference, owner);
    if (resolved.empty() || !FileSystem::Exists(resolved)) {
        if (diagnostic) *diagnostic = "Missing PoseSearchDatabase resource: " + reference;
        return nullptr;
    }
    if (!IsNativeKiteAssetPath(resolved)) {
        if (diagnostic) *diagnostic = "Unsupported PoseSearchDatabase format (expected .kiteasset): " + resolved;
        return nullptr;
    }

    const std::string signature = SkeletonDefinition::ComputeSignature(rig->GetBones());
    const uint64_t revision = ComputeFileRevisionTag(resolved);
    if (auto cached = AnimationResourceCache::Get().FindPoseDatabase(resolved, revision, signature)) {
        return cached;
    }

    const std::vector<uint8_t> rawBytes = FileSystem::ReadBinaryFile(resolved);
    if (rawBytes.size() >= 4u && std::memcmp(rawBytes.data(), "KTDC", 4) == 0) {
        std::shared_ptr<PoseSearchDatabase> db;
        if (!PoseSearchDatabase::DeserializeFromKTDC(rawBytes, db, diagnostic) || !db) {
            return nullptr;
        }
        const std::string& compatSig = db->GetCompatibilitySignature();
        if (!compatSig.empty() && compatSig != signature) {
            if (diagnostic) *diagnostic = "PoseSearchDatabase/rig compatibility mismatch: " + reference;
            return nullptr;
        }
        std::shared_ptr<const PoseSearchDatabase> immutableDb = db;
        AnimationResourceCache::Get().StorePoseDatabase(resolved, revision, signature, immutableDb);
        return immutableDb;
    }

    PoseSearchDatabaseDefinition def;
    if (!AnimationAssetCodec::LoadPoseSearchDatabase(resolved, def, diagnostic)) {
        return nullptr;
    }
    if (!def.CompatibilitySignature.empty() && def.CompatibilitySignature != signature) {
        if (diagnostic) *diagnostic = "PoseSearchDatabase/rig compatibility mismatch: " + reference;
        return nullptr;
    }

    std::vector<std::shared_ptr<const AnimationClip>> clips;
    clips.reserve(def.ClipRefs.size());
    for (const auto& clipRef : def.ClipRefs) {
        auto clip = LoadAnimationClipResource(clipRef, rig, resolved, diagnostic);
        if (!clip) return nullptr;
        clips.push_back(std::move(clip));
    }

    std::shared_ptr<PoseSearchDatabase> builtDb;
    if (!PoseSearchDatabase::BuildFromClips(def, *rig, clips, builtDb, diagnostic) || !builtDb) {
        return nullptr;
    }
    std::shared_ptr<const PoseSearchDatabase> immutableDb = builtDb;
    AnimationResourceCache::Get().StorePoseDatabase(resolved, revision, signature, immutableDb);
    return immutableDb;
}
}
