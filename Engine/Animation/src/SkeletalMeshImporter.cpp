#include <Kite/SkeletalMeshImporter.hpp>
#include <Kite/SkeletalMorphTargets.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/Log.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <iostream>
#include <fstream>
#include <sstream>
#include <cmath>
#include <cctype>
#include <unordered_map>
#include <unordered_set>

namespace Kite {

    namespace {
        std::string SanitizeFileToken(std::string_view raw, std::string_view fallback) {
            std::string out;
            out.reserve(raw.size());
            for (unsigned char c : raw) {
                if (std::isalnum(c) || c == '_' || c == '-') {
                    out.push_back(static_cast<char>(c));
                } else if (!out.empty() && out.back() != '_') {
                    out.push_back('_');
                }
            }
            while (!out.empty() && out.back() == '_') out.pop_back();
            return out.empty() ? std::string(fallback) : out;
        }

        std::string MakeAssetOrRelativeRef(const std::filesystem::path& filePath, const std::filesystem::path& fallbackBaseDir) {
            std::string ref;
            if (FileSystem::MakeAssetReference(filePath, ref) && !ref.empty()) {
                return ref;
            }
            std::error_code ec;
            auto rel = std::filesystem::relative(filePath, fallbackBaseDir, ec);
            if (!ec && !rel.empty()) {
                return rel.lexically_normal().generic_string();
            }
            return PathToUtf8(filePath.filename());
        }

        class TransactionalFileGuard {
        public:
            TransactionalFileGuard() = default;
            ~TransactionalFileGuard() {
                if (!m_Committed) {
                    Rollback();
                }
            }

            bool CapturePrewriteState(const std::filesystem::path& path, std::string* diagnostic) {
                std::error_code ec;
                const std::string key = path.lexically_normal().generic_string();
                if (m_CapturedKeys.count(key)) return true;
                m_CapturedKeys.insert(key);

                if (std::filesystem::exists(path, ec)) {
                    std::ifstream in(path, std::ios::binary);
                    if (!in) {
                        if (diagnostic) *diagnostic = "Cannot read existing file before overwrite: " + PathToUtf8(path);
                        return false;
                    }
                    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    m_Backups.push_back({ path, std::move(bytes) });
                } else {
                    m_Created.push_back(path);
                }
                return true;
            }

            void Commit() { m_Committed = true; }

            void Rollback() {
                std::error_code ec;
                for (const auto& created : m_Created) {
                    std::filesystem::remove(created, ec);
                }
                for (const auto& backup : m_Backups) {
                    std::string err;
                    FileSystem::WriteBinaryFileAtomically(backup.Path, backup.Bytes.data(), backup.Bytes.size(), &err);
                }
                m_Created.clear();
                m_Backups.clear();
            }

        private:
            struct BackupEntry {
                std::filesystem::path Path;
                std::vector<uint8_t> Bytes;
            };
            bool m_Committed = false;
            std::unordered_set<std::string> m_CapturedKeys;
            std::vector<BackupEntry> m_Backups;
            std::vector<std::filesystem::path> m_Created;
        };

        AnimationClipDefinition ClipToDefinition(const AnimationClip& clip,
                                                  const std::string& existingClipId,
                                                  const std::string& skeletonRef,
                                                  const std::string& rigSignature) {
            AnimationClipDefinition def;
            def.SchemaVersion = 1;
            def.Id = !existingClipId.empty() ? existingClipId : GenerateAnimationId();
            def.Name = clip.GetName().empty() ? "Clip" : clip.GetName();
            def.SkeletonRef = skeletonRef;
            def.CompatibilitySignature = rigSignature;
            def.Duration = std::max(0.001f, clip.GetDuration());
            def.FrameRate = clip.GetTicksPerSecond() > 0.0f ? clip.GetTicksPerSecond() : 30.0f;
            def.Channels = clip.GetChannels();
            def.Events = clip.GetEvents();
            def.SyncMarkers = clip.GetSyncMarkers();
            def.RootMotion = clip.GetRootMotion();
            def.Curves = clip.GetCurves();
            return def;
        }

        std::string NormalizeSourceProvenance(const std::filesystem::path& sourcePath) {
            std::string ref;
            if (FileSystem::MakeAssetReference(sourcePath, ref) && !ref.empty()) {
                return ref;
            }
            std::error_code ec;
            auto canon = std::filesystem::weakly_canonical(sourcePath, ec);
            return (ec ? sourcePath.lexically_normal() : canon).generic_string();
        }
    }

    SkeletalSourceProbe SkeletalMeshImporter::ProbeSource(const std::filesystem::path& path) {
        SkeletalSourceProbe probe;
        if (path.empty()) {
            probe.Diagnostic = "Empty source path";
            return probe;
        }
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) {
            probe.Diagnostic = "Source file does not exist: " + PathToUtf8(path);
            return probe;
        }

        SkeletalMeshData meshData;
        std::shared_ptr<Skeleton> skeleton;
        std::vector<std::shared_ptr<AnimationClip>> clips;
        std::string diag;
        if (Load(path, meshData, skeleton, clips, &diag) && !meshData.Vertices.empty() && skeleton && skeleton->GetBoneCount() > 0) {
            probe.Valid = true;
            probe.HasSkinnedMesh = true;
            probe.HasSkeleton = true;
            probe.HasClips = !clips.empty();
            probe.BoneCount = static_cast<uint32_t>(skeleton->GetBoneCount());
            probe.SubmeshCount = static_cast<uint32_t>(std::max<size_t>(1, meshData.Submeshes.size()));
            probe.ClipCount = static_cast<uint32_t>(clips.size());
            return probe;
        }

        std::shared_ptr<Skeleton> animRig;
        std::vector<std::shared_ptr<AnimationClip>> animClips;
        std::string animDiag;
        if (LoadAnimation(path, nullptr, animRig, animClips, &animDiag) && !animClips.empty()) {
            probe.Valid = true;
            probe.HasSkinnedMesh = false;
            probe.HasSkeleton = animRig && animRig->GetBoneCount() > 0;
            probe.HasClips = true;
            probe.BoneCount = animRig ? static_cast<uint32_t>(animRig->GetBoneCount()) : 0u;
            probe.ClipCount = static_cast<uint32_t>(animClips.size());
            return probe;
        }

        probe.Diagnostic = !animDiag.empty() ? animDiag : diag;
        return probe;
    }

    bool SkeletalMeshImporter::ImportCharacterToAssets(const std::filesystem::path& sourcePath,
                                                       const std::filesystem::path& targetDir,
                                                       const CharacterImportOptions& options,
                                                       CharacterImportResult& outResult,
                                                       std::string* diagnostic) {
        outResult = {};
        if (sourcePath.empty() || targetDir.empty()) {
            if (diagnostic) *diagnostic = "Source path and target directory must not be empty";
            return false;
        }

        SkeletalMeshData meshData;
        std::shared_ptr<Skeleton> skeleton;
        std::vector<std::shared_ptr<AnimationClip>> clips;
        if (!Load(sourcePath, meshData, skeleton, clips, diagnostic)) {
            return false;
        }
        if (!skeleton || skeleton->GetBoneCount() == 0) {
            if (diagnostic) *diagnostic = "Imported character does not contain a valid skeleton";
            return false;
        }
        if (meshData.Vertices.empty() || meshData.Indices.empty()) {
            if (diagnostic) *diagnostic = "Imported character does not contain valid mesh geometry";
            return false;
        }

        const std::string baseToken = SanitizeFileToken(
            !options.BaseName.empty() ? options.BaseName : PathToUtf8(sourcePath.stem()), "Character");

        std::error_code ec;
        std::filesystem::create_directories(targetDir, ec);
        if (ec) {
            if (diagnostic) *diagnostic = "Failed to create target directory: " + ec.message();
            return false;
        }

        const std::filesystem::path skelPath = targetDir / (baseToken + "_Skeleton.kiteasset");
        const std::filesystem::path geomPath = targetDir / (baseToken + ".skelgeom");
        const std::filesystem::path meshPath = targetDir / (baseToken + "_Mesh.kiteasset");

        // Preserve IDs if reimporting over an existing character generation.
        std::string existingSkelId;
        if (std::filesystem::exists(skelPath, ec)) {
            SkeletonDefinition prevSkel;
            if (AnimationAssetCodec::LoadSkeleton(PathToUtf8(skelPath), prevSkel)) {
                existingSkelId = prevSkel.Id;
            }
        }
        std::string existingMeshId;
        std::vector<SkeletalMaterialSlot> existingSlots;
        if (std::filesystem::exists(meshPath, ec)) {
            SkeletalMeshDefinition prevMesh;
            if (AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(meshPath), prevMesh)) {
                existingMeshId = prevMesh.Id;
                existingSlots = std::move(prevMesh.MaterialSlots);
            }
        }

        SkeletonDefinition skelDef;
        skelDef.SchemaVersion = 1;
        skelDef.Id = !existingSkelId.empty() ? existingSkelId : GenerateAnimationId();
        skelDef.Name = baseToken + "_Skeleton";
        skelDef.Bones = skeleton->GetBones();
        skelDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(skelDef.Bones);

        std::vector<std::string> skelErrors;
        if (!skelDef.Validate(&skelErrors)) {
            if (diagnostic) *diagnostic = skelErrors.empty() ? "Invalid skeleton definition" : skelErrors.front();
            return false;
        }

        const std::string skelRef = MakeAssetOrRelativeRef(skelPath, targetDir);
        const std::string geomRef = MakeAssetOrRelativeRef(geomPath, targetDir);

        SkeletalMeshDefinition meshDef;
        meshDef.SchemaVersion = 1;
        meshDef.Id = !existingMeshId.empty() ? existingMeshId : GenerateAnimationId();
        meshDef.Name = baseToken + "_Mesh";
        meshDef.SkeletonRef = skelRef;
        meshDef.GeometryRef = geomRef;
        meshDef.SourceImportPath = NormalizeSourceProvenance(sourcePath);
        meshDef.MaterialSlots = meshData.MaterialSlots;
        if (meshDef.MaterialSlots.empty()) {
            SkeletalMaterialSlot slot;
            slot.Id = "slot_0";
            slot.Name = "Default";
            meshDef.MaterialSlots.push_back(std::move(slot));
        }
        for (size_t i = 0; i < meshDef.MaterialSlots.size() && i < existingSlots.size(); ++i) {
            if (meshDef.MaterialSlots[i].Name == existingSlots[i].Name || meshDef.MaterialSlots[i].Id == existingSlots[i].Id) {
                meshDef.MaterialSlots[i].Id = existingSlots[i].Id;
                if (meshDef.MaterialSlots[i].DefaultMaterialRef.empty()) {
                    meshDef.MaterialSlots[i].DefaultMaterialRef = existingSlots[i].DefaultMaterialRef;
                }
            }
        }
        if (!meshData.SkeletonRef) {
            meshData.SkeletonRef = skeleton;
        }
        if (meshData.JointBounds.size() != skeleton->GetBoneCount()) {
            meshData.ComputeJointInfluenceBounds();
        }

        struct PendingClipWrite {
            std::filesystem::path Path;
            AnimationClipDefinition Def;
        };
        std::vector<PendingClipWrite> clipWrites;
        std::unordered_set<std::string> usedClipNames;
        if (options.ImportClips) {
            for (size_t i = 0; i < clips.size(); ++i) {
                if (!clips[i]) continue;
                std::string takeToken = SanitizeFileToken(clips[i]->GetName(), "Take_" + std::to_string(i));
                std::string uniqueToken = takeToken;
                int suffix = 1;
                while (usedClipNames.count(uniqueToken)) {
                    uniqueToken = takeToken + "_" + std::to_string(suffix++);
                }
                usedClipNames.insert(uniqueToken);

                std::filesystem::path clipPath = targetDir / (baseToken + "_" + uniqueToken + ".kiteasset");
                std::string existingClipId;
                if (std::filesystem::exists(clipPath, ec)) {
                    AnimationClipDefinition prevClip;
                    if (AnimationAssetCodec::LoadAnimationClip(PathToUtf8(clipPath), prevClip)) {
                        existingClipId = prevClip.Id;
                    }
                }
                AnimationClipDefinition clipDef = ClipToDefinition(*clips[i], existingClipId, skelRef, skelDef.CompatibilitySignature);
                clipWrites.push_back({ clipPath, std::move(clipDef) });
            }
        }

        const std::filesystem::path controllerPath = targetDir / (baseToken + "_Controller.kiteasset");

        TransactionalFileGuard guard;
        if (!guard.CapturePrewriteState(skelPath, diagnostic) ||
            !guard.CapturePrewriteState(geomPath, diagnostic) ||
            !guard.CapturePrewriteState(meshPath, diagnostic)) {
            return false;
        }
        for (const auto& cw : clipWrites) {
            if (!guard.CapturePrewriteState(cw.Path, diagnostic)) return false;
        }
        if (options.CreateStarterController && !guard.CapturePrewriteState(controllerPath, diagnostic)) {
            return false;
        }

        if (!AnimationAssetCodec::SaveSkeleton(PathToUtf8(skelPath), skelDef, diagnostic)) return false;
        const bool hasMorphs = (meshData.MorphData != nullptr && !meshData.MorphData->Targets.empty());
        if (options.GenerateLODs || hasMorphs) {
            SkeletalMeshLODProfile lodProfile = options.UseCustomLODProfile
                ? options.LODProfile
                : [&]() {
                      SkeletalMeshLODProfile p;
                      p.ActiveBoneCountTargets =
                          SkeletalMeshLODBuilder::ComputeDefaultActiveBoneTargets(skeleton->GetBoneCount());
                      p.DeformationSupport = meshData.DeformationSupport;
                      return p;
                  }();
            SHA256Hasher keyHasher;
            keyHasher.Update("KITE_IMPORT_SKELGEOM_V1");
            keyHasher.Update(skelDef.CompatibilitySignature);
            keyHasher.Update(meshData.Name);
            keyHasher.Update(SkeletalMeshLODBuilder::ComputeProfileHash(lodProfile).Bytes.data(), 32u);
            const SHA256Digest productKey = keyHasher.Finalize();
            if (!AnimationAssetCodec::BakeSkeletalMeshGeometryWithLODs(
                    PathToUtf8(geomPath),
                    meshData,
                    skelDef.CompatibilitySignature,
                    productKey,
                    lodProfile,
                    options.GenerateLODs,
                    diagnostic)) {
                return false;
            }
        } else {
            if (!AnimationAssetCodec::BakeSkeletalMeshGeometry(PathToUtf8(geomPath), meshData, skelDef.CompatibilitySignature, diagnostic)) return false;
        }
        if (!AnimationAssetCodec::SaveSkeletalMesh(PathToUtf8(meshPath), meshDef, diagnostic)) return false;

        for (const auto& cw : clipWrites) {
            if (!AnimationAssetCodec::SaveAnimationClip(PathToUtf8(cw.Path), cw.Def, diagnostic)) return false;
        }

        if (options.CreateStarterController) {
            AnimatorControllerDefinition ctrlDef;
            if (std::filesystem::exists(controllerPath, ec)) {
                AnimatorControllerDefinition prevCtrl;
                if (AnimationAssetCodec::LoadAnimatorController(PathToUtf8(controllerPath), prevCtrl)) {
                    ctrlDef.Id = prevCtrl.Id;
                }
            }
            if (ctrlDef.Id.empty()) ctrlDef.Id = GenerateAnimationId();
            ctrlDef.SchemaVersion = 1;
            ctrlDef.Name = baseToken + "_Controller";
            ctrlDef.SkeletonRef = skelRef;
            ctrlDef.CompatibilitySignature = skelDef.CompatibilitySignature;

            StateDefinition defaultState;
            defaultState.Id = GenerateAnimationId();
            defaultState.Name = !clipWrites.empty() ? clipWrites[0].Def.Name : "Idle";
            defaultState.NodeType = AnimationNodeType::Clip;
            defaultState.MotionAssetRef = !clipWrites.empty()
                ? MakeAssetOrRelativeRef(clipWrites[0].Path, targetDir)
                : std::string{};
            defaultState.Loop = true;
            defaultState.GraphPosition = { 240.0f, 160.0f };
            ctrlDef.EntryStateId = defaultState.Id;
            ctrlDef.States.push_back(std::move(defaultState));

            if (!AnimationAssetCodec::SaveAnimatorController(PathToUtf8(controllerPath), ctrlDef, diagnostic)) return false;
        }

        // Read back and validate every written artifact before committing.
        SkeletonDefinition checkSkel;
        if (!AnimationAssetCodec::LoadSkeleton(PathToUtf8(skelPath), checkSkel, diagnostic)) return false;
        SkeletalMeshData checkGeom;
        std::string checkSig;
        if (!AnimationAssetCodec::LoadSkeletalMeshGeometry(PathToUtf8(geomPath), checkGeom, &checkSig, diagnostic)) return false;
        if (checkSig != skelDef.CompatibilitySignature) {
            if (diagnostic) *diagnostic = "Readback signature mismatch on baked geometry";
            return false;
        }
        SkeletalMeshDefinition checkMesh;
        if (!AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(meshPath), checkMesh, diagnostic)) return false;
        for (const auto& cw : clipWrites) {
            AnimationClipDefinition checkClip;
            if (!AnimationAssetCodec::LoadAnimationClip(PathToUtf8(cw.Path), checkClip, diagnostic)) return false;
        }
        if (options.CreateStarterController) {
            AnimatorControllerDefinition checkCtrl;
            if (!AnimationAssetCodec::LoadAnimatorController(PathToUtf8(controllerPath), checkCtrl, diagnostic)) return false;
        }

        guard.Commit();

        // Update asset registry metadata if files reside in active project asset directory.
        std::string tmpRef;
        if (FileSystem::MakeAssetReference(skelPath, tmpRef)) AssetManager::GetOrCreateMetadata(skelPath);
        if (FileSystem::MakeAssetReference(meshPath, tmpRef)) AssetManager::GetOrCreateMetadata(meshPath);
        for (const auto& cw : clipWrites) {
            if (FileSystem::MakeAssetReference(cw.Path, tmpRef)) AssetManager::GetOrCreateMetadata(cw.Path);
        }
        if (options.CreateStarterController && FileSystem::MakeAssetReference(controllerPath, tmpRef)) {
            AssetManager::GetOrCreateMetadata(controllerPath);
        }

        outResult.SkeletonPath = skelPath;
        outResult.GeometryPath = geomPath;
        outResult.MeshPath = meshPath;
        for (const auto& cw : clipWrites) outResult.ClipPaths.push_back(cw.Path);
        if (options.CreateStarterController) outResult.ControllerPath = controllerPath;
        outResult.BoneCount = static_cast<uint32_t>(skelDef.Bones.size());
        outResult.SubmeshCount = static_cast<uint32_t>(meshData.Submeshes.size());
        outResult.ClipCount = static_cast<uint32_t>(clipWrites.size());
        return true;
    }

    bool SkeletalMeshImporter::ImportMotionToAssets(const std::filesystem::path& sourcePath,
                                                    const std::filesystem::path& targetDir,
                                                    const MotionImportOptions& options,
                                                    MotionImportResult& outResult,
                                                    std::string* diagnostic) {
        outResult = {};
        if (sourcePath.empty() || targetDir.empty()) {
            if (diagnostic) *diagnostic = "Source path and target directory must not be empty";
            return false;
        }

        std::error_code ec;
        std::filesystem::create_directories(targetDir, ec);
        if (ec) {
            if (diagnostic) *diagnostic = "Failed to create target directory: " + ec.message();
            return false;
        }

        const bool attachToExisting = !options.TargetSkeletonPath.empty();
        std::shared_ptr<const Skeleton> targetRig;
        SkeletonDefinition targetSkelDef;
        if (attachToExisting) {
            if (!AnimationAssetCodec::LoadSkeleton(PathToUtf8(options.TargetSkeletonPath), targetSkelDef, diagnostic)) {
                return false;
            }
            targetRig = BuildAnimationSkeleton(targetSkelDef, diagnostic);
            if (!targetRig) return false;
        }

        std::shared_ptr<Skeleton> importedRig;
        std::vector<std::shared_ptr<AnimationClip>> clips;
        if (!LoadAnimation(sourcePath, attachToExisting ? targetRig.get() : nullptr, importedRig, clips, diagnostic)) {
            return false;
        }
        if (clips.empty()) {
            if (diagnostic) *diagnostic = "No animation clips found in motion file";
            return false;
        }
        if (!attachToExisting && (!importedRig || importedRig->GetBoneCount() == 0)) {
            if (diagnostic) *diagnostic = "Standalone motion file did not contain a complete reference skeleton";
            return false;
        }

        const std::string baseToken = SanitizeFileToken(
            !options.BaseName.empty() ? options.BaseName : PathToUtf8(sourcePath.stem()), "Motion");

        std::filesystem::path resolvedSkelPath = options.TargetSkeletonPath;
        if (!attachToExisting) {
            resolvedSkelPath = targetDir / (baseToken + "_Skeleton.kiteasset");
            std::string existingSkelId;
            if (std::filesystem::exists(resolvedSkelPath, ec)) {
                SkeletonDefinition prevSkel;
                if (AnimationAssetCodec::LoadSkeleton(PathToUtf8(resolvedSkelPath), prevSkel)) {
                    existingSkelId = prevSkel.Id;
                }
            }
            targetSkelDef.SchemaVersion = 1;
            targetSkelDef.Id = !existingSkelId.empty() ? existingSkelId : GenerateAnimationId();
            targetSkelDef.Name = baseToken + "_Skeleton";
            targetSkelDef.Bones = importedRig->GetBones();
            targetSkelDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(targetSkelDef.Bones);
        }

        const std::string skelRef = MakeAssetOrRelativeRef(resolvedSkelPath, targetDir);

        struct PendingClipWrite {
            std::filesystem::path Path;
            AnimationClipDefinition Def;
        };
        std::vector<PendingClipWrite> clipWrites;
        std::unordered_set<std::string> usedClipNames;
        for (size_t i = 0; i < clips.size(); ++i) {
            if (!clips[i]) continue;
            std::string takeToken = SanitizeFileToken(clips[i]->GetName(), "Take_" + std::to_string(i));
            std::string uniqueToken = takeToken;
            int suffix = 1;
            while (usedClipNames.count(uniqueToken)) {
                uniqueToken = takeToken + "_" + std::to_string(suffix++);
            }
            usedClipNames.insert(uniqueToken);

            std::filesystem::path clipPath = targetDir / (baseToken + "_" + uniqueToken + ".kiteasset");
            std::string existingClipId;
            if (std::filesystem::exists(clipPath, ec)) {
                AnimationClipDefinition prevClip;
                if (AnimationAssetCodec::LoadAnimationClip(PathToUtf8(clipPath), prevClip)) {
                    existingClipId = prevClip.Id;
                }
            }
            clipWrites.push_back({ clipPath, ClipToDefinition(*clips[i], existingClipId, skelRef, targetSkelDef.CompatibilitySignature) });
        }

        TransactionalFileGuard guard;
        if (!attachToExisting && !guard.CapturePrewriteState(resolvedSkelPath, diagnostic)) {
            return false;
        }
        for (const auto& cw : clipWrites) {
            if (!guard.CapturePrewriteState(cw.Path, diagnostic)) return false;
        }

        if (!attachToExisting) {
            if (!AnimationAssetCodec::SaveSkeleton(PathToUtf8(resolvedSkelPath), targetSkelDef, diagnostic)) return false;
        }
        for (const auto& cw : clipWrites) {
            if (!AnimationAssetCodec::SaveAnimationClip(PathToUtf8(cw.Path), cw.Def, diagnostic)) return false;
        }

        if (!attachToExisting) {
            SkeletonDefinition checkSkel;
            if (!AnimationAssetCodec::LoadSkeleton(PathToUtf8(resolvedSkelPath), checkSkel, diagnostic)) return false;
        }
        for (const auto& cw : clipWrites) {
            AnimationClipDefinition checkClip;
            if (!AnimationAssetCodec::LoadAnimationClip(PathToUtf8(cw.Path), checkClip, diagnostic)) return false;
        }

        guard.Commit();

        std::string tmpRef;
        if (!attachToExisting && FileSystem::MakeAssetReference(resolvedSkelPath, tmpRef)) {
            AssetManager::GetOrCreateMetadata(resolvedSkelPath);
        }
        for (const auto& cw : clipWrites) {
            if (FileSystem::MakeAssetReference(cw.Path, tmpRef)) AssetManager::GetOrCreateMetadata(cw.Path);
        }

        outResult.SkeletonPath = resolvedSkelPath;
        for (const auto& cw : clipWrites) outResult.ClipPaths.push_back(cw.Path);
        outResult.BoneCount = static_cast<uint32_t>(targetSkelDef.Bones.size());
        outResult.ClipCount = static_cast<uint32_t>(clipWrites.size());
        outResult.AttachedToExistingSkeleton = attachToExisting;
        return true;
    }

    bool SkeletalMeshImporter::Load(const std::filesystem::path& path,
                                    SkeletalMeshData& outMesh,
                                    std::shared_ptr<Skeleton>& outSkeleton,
                                    std::vector<std::shared_ptr<AnimationClip>>& outClips, std::string* diagnostic) {
        std::string ext = path.extension().string();
        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        if (ext == ".fbx") {
            return LoadFBX(path, outMesh, outSkeleton, outClips, diagnostic);
        } else if (ext == ".gltf" || ext == ".glb") {
            return LoadGLTF(path, outMesh, outSkeleton, outClips, diagnostic);
        }

        if (diagnostic) *diagnostic = "Unsupported skeletal source format";
        KITE_CORE_ERROR("[SkeletalMeshImporter] Unsupported asset format: {}", path.string());
        return false;
    }

    bool SkeletalMeshImporter::LoadAnimation(const std::filesystem::path& path,
                                             const Skeleton* targetSkeleton,
                                             std::shared_ptr<Skeleton>& outSkeleton,
                                             std::vector<std::shared_ptr<AnimationClip>>& outClips,
                                             std::string* diagnostic) {
        std::string ext = path.extension().string();
        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        if (ext == ".fbx") {
            return LoadAnimationFBX(path, targetSkeleton, outSkeleton, outClips, diagnostic);
        } else if (ext == ".gltf" || ext == ".glb") {
            return LoadAnimationGLTF(path, targetSkeleton, outSkeleton, outClips, diagnostic);
        }

        if (diagnostic) *diagnostic = "Unsupported animation source format";
        KITE_CORE_ERROR("[SkeletalMeshImporter] Unsupported animation asset format: {}", path.string());
        return false;
    }

    bool SkeletalMeshImporter::CreateProceduralBiped(SkeletalMeshData& outMesh,
                                                    std::shared_ptr<Skeleton>& outSkeleton,
                                                    std::vector<std::shared_ptr<AnimationClip>>& outClips) {
        outSkeleton = std::make_shared<Skeleton>("ProceduralBipedSkeleton");

        // 1. Define 8-bone Humanoid Hierarchy
        // 0: Root (Origin)
        // 1: Hips (Pelvis)
        // 2: Spine (Torso)
        // 3: Head
        // 4: LeftArm
        // 5: RightArm
        // 6: LeftLeg
        // 7: RightLeg
        Bone root;
        root.Name = "Root";
        root.LocalTransform = glm::mat4(1.0f);
        outSkeleton->AddBone(root);

        Bone hips;
        hips.Name = "Hips";
        hips.ParentID = 0;
        hips.LocalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        outSkeleton->AddBone(hips);

        Bone spine;
        spine.Name = "Spine";
        spine.ParentID = 1;
        spine.LocalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.4f, 0.0f));
        outSkeleton->AddBone(spine);

        Bone head;
        head.Name = "Head";
        head.ParentID = 2;
        head.LocalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.45f, 0.0f));
        outSkeleton->AddBone(head);

        Bone leftArm;
        leftArm.Name = "LeftArm";
        leftArm.ParentID = 2;
        leftArm.LocalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(-0.35f, 0.15f, 0.0f));
        outSkeleton->AddBone(leftArm);

        Bone rightArm;
        rightArm.Name = "RightArm";
        rightArm.ParentID = 2;
        rightArm.LocalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.35f, 0.15f, 0.0f));
        outSkeleton->AddBone(rightArm);

        Bone leftLeg;
        leftLeg.Name = "LeftLeg";
        leftLeg.ParentID = 1;
        leftLeg.LocalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(-0.18f, -0.45f, 0.0f));
        outSkeleton->AddBone(leftLeg);

        Bone rightLeg;
        rightLeg.Name = "RightLeg";
        rightLeg.ParentID = 1;
        rightLeg.LocalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.18f, -0.45f, 0.0f));
        outSkeleton->AddBone(rightLeg);

        // Precompute Inverse Bind Matrices for all bones
        outSkeleton->ComputeInverseBindMatrices();

        // 2. Build Character Geometry (Torso, Head, Limbs)
        outMesh.Name = "ProceduralBipedMesh";
        outMesh.SkeletonRef = outSkeleton;

        auto AddBox = [&](glm::vec3 center, glm::vec3 halfExtents, int boneID, glm::vec3 colorTint) {
            u32 baseIdx = static_cast<u32>(outMesh.Vertices.size());
            glm::vec3 h = halfExtents;

            // 8 Box Corners
            glm::vec3 p[8] = {
                center + glm::vec3(-h.x, -h.y,  h.z),
                center + glm::vec3( h.x, -h.y,  h.z),
                center + glm::vec3( h.x,  h.y,  h.z),
                center + glm::vec3(-h.x,  h.y,  h.z),
                center + glm::vec3(-h.x, -h.y, -h.z),
                center + glm::vec3( h.x, -h.y, -h.z),
                center + glm::vec3( h.x,  h.y, -h.z),
                center + glm::vec3(-h.x,  h.y, -h.z),
            };

            // 6 Faces (Front, Back, Left, Right, Top, Bottom)
            struct Face { int i0, i1, i2, i3; glm::vec3 normal; };
            Face faces[6] = {
                { 0, 1, 2, 3, glm::vec3( 0.0f,  0.0f,  1.0f) }, // Front
                { 5, 4, 7, 6, glm::vec3( 0.0f,  0.0f, -1.0f) }, // Back
                { 4, 0, 3, 7, glm::vec3(-1.0f,  0.0f,  0.0f) }, // Left
                { 1, 5, 6, 2, glm::vec3( 1.0f,  0.0f,  0.0f) }, // Right
                { 3, 2, 6, 7, glm::vec3( 0.0f,  1.0f,  0.0f) }, // Top
                { 4, 5, 1, 0, glm::vec3( 0.0f, -1.0f,  0.0f) }, // Bottom
            };

            for (int f = 0; f < 6; ++f) {
                u32 fStart = static_cast<u32>(outMesh.Vertices.size());
                int idxs[4] = { faces[f].i0, faces[f].i1, faces[f].i2, faces[f].i3 };
                glm::vec2 uvs[4] = { {0,0}, {1,0}, {1,1}, {0,1} };

                for (int v = 0; v < 4; ++v) {
                    SkeletalVertexUnpacked vert;
                    vert.Position = p[idxs[v]];
                    vert.Normal = faces[f].normal;
                    vert.TexCoord = uvs[v];
                    vert.Color = glm::vec4(colorTint, 1.0f);
                    vert.AddBoneData(boneID, 1.0f);
                    outMesh.Vertices.push_back(SkeletalVertex::FromUnpacked(vert));
                }

                outMesh.Indices.push_back(fStart + 0);
                outMesh.Indices.push_back(fStart + 1);
                outMesh.Indices.push_back(fStart + 2);
                outMesh.Indices.push_back(fStart + 2);
                outMesh.Indices.push_back(fStart + 3);
                outMesh.Indices.push_back(fStart + 0);
            }
        };

        // Pelvis (Hips: Bone 1)
        AddBox(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.2f, 0.1f, 0.15f), 1, glm::vec3(0.2f, 0.4f, 0.8f));
        // Torso / Chest (Spine: Bone 2)
        AddBox(glm::vec3(0.0f, 1.35f, 0.0f), glm::vec3(0.22f, 0.22f, 0.16f), 2, glm::vec3(0.8f, 0.3f, 0.2f));
        // Head (Head: Bone 3)
        AddBox(glm::vec3(0.0f, 1.75f, 0.0f), glm::vec3(0.14f, 0.15f, 0.14f), 3, glm::vec3(0.9f, 0.8f, 0.6f));
        // Left Arm (Bone 4)
        AddBox(glm::vec3(-0.35f, 1.3f, 0.0f), glm::vec3(0.08f, 0.25f, 0.08f), 4, glm::vec3(0.3f, 0.7f, 0.3f));
        // Right Arm (Bone 5)
        AddBox(glm::vec3(0.35f, 1.3f, 0.0f), glm::vec3(0.08f, 0.25f, 0.08f), 5, glm::vec3(0.3f, 0.7f, 0.3f));
        // Left Leg (Bone 6)
        AddBox(glm::vec3(-0.16f, 0.5f, 0.0f), glm::vec3(0.09f, 0.45f, 0.09f), 6, glm::vec3(0.2f, 0.2f, 0.7f));
        // Right Leg (Bone 7)
        AddBox(glm::vec3(0.16f, 0.5f, 0.0f), glm::vec3(0.09f, 0.45f, 0.09f), 7, glm::vec3(0.2f, 0.2f, 0.7f));

        outMesh.MaterialSlots = { { "slot_default", "Default", "" } };
        outMesh.Submeshes = { { 0u, static_cast<uint32_t>(outMesh.Indices.size()), 0u } };
        outMesh.Normalize(0);
        outMesh.ComputeTangents();
        outMesh.ComputeJointInfluenceBounds();

        // 3. Create Procedural Animation Clips: "Idle" and "Walk"
        // --- Clip A: "Idle" (Duration: 2.0s) ---
        auto idleClip = std::make_shared<AnimationClip>("Idle", 2.0f, 30.0f);
        {
            // Spine breathing channel
            AnimationChannel spineCh;
            spineCh.BoneName = "Spine";
            spineCh.BoneIndex = 2;
            for (int i = 0; i <= 20; ++i) {
                float t = i * 0.1f;
                float breath = std::sin(t * 3.14159f);
                glm::quat rot = glm::angleAxis(glm::radians(breath * 3.0f), glm::vec3(1.0f, 0.0f, 0.0f));
                spineCh.Rotations.push_back({ t, rot });
                spineCh.Positions.push_back({ t, glm::vec3(0.0f, 0.4f, 0.0f) });
                spineCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            idleClip->AddChannel(spineCh);

            // Hips gentle vertical idle bob
            AnimationChannel hipsCh;
            hipsCh.BoneName = "Hips";
            hipsCh.BoneIndex = 1;
            for (int i = 0; i <= 20; ++i) {
                float t = i * 0.1f;
                float bob = std::sin(t * 3.14159f) * 0.015f;
                hipsCh.Positions.push_back({ t, glm::vec3(0.0f, 1.0f + bob, 0.0f) });
                hipsCh.Rotations.push_back({ t, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) });
                hipsCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            idleClip->AddChannel(hipsCh);
        }
        outClips.push_back(idleClip);

        // --- Clip B: "Walk" (Duration: 1.0s, cyclic) ---
        auto walkClip = std::make_shared<AnimationClip>("Walk", 1.0f, 30.0f);
        {
            float twoPi = 6.2831853f;

            // Left Leg swinging forward & backward (+/- 30 deg)
            AnimationChannel lLegCh;
            lLegCh.BoneName = "LeftLeg";
            lLegCh.BoneIndex = 6;
            for (int i = 0; i <= 20; ++i) {
                float t = i * 0.05f;
                float angle = std::sin(t * twoPi) * glm::radians(30.0f);
                lLegCh.Rotations.push_back({ t, glm::angleAxis(angle, glm::vec3(1.0f, 0.0f, 0.0f)) });
                lLegCh.Positions.push_back({ t, glm::vec3(-0.18f, -0.45f, 0.0f) });
                lLegCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            walkClip->AddChannel(lLegCh);

            // Right Leg swinging opposite (+/- 30 deg)
            AnimationChannel rLegCh;
            rLegCh.BoneName = "RightLeg";
            rLegCh.BoneIndex = 7;
            for (int i = 0; i <= 20; ++i) {
                float t = i * 0.05f;
                float angle = -std::sin(t * twoPi) * glm::radians(30.0f);
                rLegCh.Rotations.push_back({ t, glm::angleAxis(angle, glm::vec3(1.0f, 0.0f, 0.0f)) });
                rLegCh.Positions.push_back({ t, glm::vec3(0.18f, -0.45f, 0.0f) });
                rLegCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            walkClip->AddChannel(rLegCh);

            // Left Arm swings opposite to Left Leg
            AnimationChannel lArmCh;
            lArmCh.BoneName = "LeftArm";
            lArmCh.BoneIndex = 4;
            for (int i = 0; i <= 20; ++i) {
                float t = i * 0.05f;
                float angle = -std::sin(t * twoPi) * glm::radians(25.0f);
                lArmCh.Rotations.push_back({ t, glm::angleAxis(angle, glm::vec3(1.0f, 0.0f, 0.0f)) });
                lArmCh.Positions.push_back({ t, glm::vec3(-0.35f, 0.15f, 0.0f) });
                lArmCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            walkClip->AddChannel(lArmCh);

            // Right Arm swings opposite to Right Leg
            AnimationChannel rArmCh;
            rArmCh.BoneName = "RightArm";
            rArmCh.BoneIndex = 5;
            for (int i = 0; i <= 20; ++i) {
                float t = i * 0.05f;
                float angle = std::sin(t * twoPi) * glm::radians(25.0f);
                rArmCh.Rotations.push_back({ t, glm::angleAxis(angle, glm::vec3(1.0f, 0.0f, 0.0f)) });
                rArmCh.Positions.push_back({ t, glm::vec3(0.35f, 0.15f, 0.0f) });
                rArmCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            walkClip->AddChannel(rArmCh);

            // Hips bounce twice per step cycle
            AnimationChannel hipsCh;
            hipsCh.BoneName = "Hips";
            hipsCh.BoneIndex = 1;
            for (int i = 0; i <= 20; ++i) {
                float t = i * 0.05f;
                float bounce = std::cos(t * twoPi * 2.0f) * 0.03f;
                hipsCh.Positions.push_back({ t, glm::vec3(0.0f, 1.0f + bounce, 0.0f) });
                hipsCh.Rotations.push_back({ t, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) });
                hipsCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            walkClip->AddChannel(hipsCh);
        }
        outClips.push_back(walkClip);

        KITE_CORE_INFO("[SkeletalMeshImporter] Created Procedural Biped: {} verts, {} indices, {} bones, {} clips",
                 outMesh.Vertices.size(), outMesh.Indices.size(), outSkeleton->GetBoneCount(), outClips.size());
        return true;
    }

    void SkeletalMeshImporter::GenerateHumanoidClips(const Skeleton& skeleton,
                                                     std::vector<std::shared_ptr<AnimationClip>>& outClips) {
        float twoPi = 6.2831853f;

        // 1. Idle (2.0s)
        auto idleClip = std::make_shared<AnimationClip>("Idle", 2.0f, 30.0f);
        {
            AnimationChannel spineCh;
            spineCh.BoneName = "Spine";
            spineCh.BoneIndex = skeleton.FindBoneIndex("Spine");
            for (int i = 0; i <= 20; ++i) {
                float t = i * 0.1f;
                float breath = std::sin(t * 3.14159f);
                spineCh.Rotations.push_back({ t, glm::angleAxis(glm::radians(breath * 3.0f), glm::vec3(1.0f, 0.0f, 0.0f)) });
                spineCh.Positions.push_back({ t, glm::vec3(0.0f, 0.4f, 0.0f) });
                spineCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            idleClip->AddChannel(spineCh);

            AnimationChannel hipsCh;
            hipsCh.BoneName = "Hips";
            hipsCh.BoneIndex = skeleton.FindBoneIndex("Hips");
            for (int i = 0; i <= 20; ++i) {
                float t = i * 0.1f;
                float bob = std::sin(t * 3.14159f) * 0.015f;
                hipsCh.Positions.push_back({ t, glm::vec3(0.0f, 1.0f + bob, 0.0f) });
                hipsCh.Rotations.push_back({ t, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) });
                hipsCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            idleClip->AddChannel(hipsCh);
        }
        outClips.push_back(idleClip);

        // 2. Walk (1.0s)
        auto walkClip = std::make_shared<AnimationClip>("Walk", 1.0f, 30.0f);
        {
            AnimationChannel lLegCh;
            lLegCh.BoneName = "LeftLeg";
            lLegCh.BoneIndex = skeleton.FindBoneIndex("LeftLeg");
            AnimationChannel rLegCh;
            rLegCh.BoneName = "RightLeg";
            rLegCh.BoneIndex = skeleton.FindBoneIndex("RightLeg");
            AnimationChannel lArmCh;
            lArmCh.BoneName = "LeftArm";
            lArmCh.BoneIndex = skeleton.FindBoneIndex("LeftArm");
            AnimationChannel rArmCh;
            rArmCh.BoneName = "RightArm";
            rArmCh.BoneIndex = skeleton.FindBoneIndex("RightArm");
            AnimationChannel hipsCh;
            hipsCh.BoneName = "Hips";
            hipsCh.BoneIndex = skeleton.FindBoneIndex("Hips");

            for (int i = 0; i <= 20; ++i) {
                float t = i * 0.05f;
                float phase = t * twoPi;

                lLegCh.Rotations.push_back({ t, glm::angleAxis(std::sin(phase) * glm::radians(30.0f), glm::vec3(1.0f, 0.0f, 0.0f)) });
                lLegCh.Positions.push_back({ t, glm::vec3(-0.18f, -0.45f, 0.0f) });
                lLegCh.Scales.push_back({ t, glm::vec3(1.0f) });

                rLegCh.Rotations.push_back({ t, glm::angleAxis(-std::sin(phase) * glm::radians(30.0f), glm::vec3(1.0f, 0.0f, 0.0f)) });
                rLegCh.Positions.push_back({ t, glm::vec3(0.18f, -0.45f, 0.0f) });
                rLegCh.Scales.push_back({ t, glm::vec3(1.0f) });

                lArmCh.Rotations.push_back({ t, glm::angleAxis(-std::sin(phase) * glm::radians(25.0f), glm::vec3(1.0f, 0.0f, 0.0f)) });
                lArmCh.Positions.push_back({ t, glm::vec3(-0.35f, 0.15f, 0.0f) });
                lArmCh.Scales.push_back({ t, glm::vec3(1.0f) });

                rArmCh.Rotations.push_back({ t, glm::angleAxis(std::sin(phase) * glm::radians(25.0f), glm::vec3(1.0f, 0.0f, 0.0f)) });
                rArmCh.Positions.push_back({ t, glm::vec3(0.35f, 0.15f, 0.0f) });
                rArmCh.Scales.push_back({ t, glm::vec3(1.0f) });

                float bounce = std::cos(phase * 2.0f) * 0.03f;
                hipsCh.Positions.push_back({ t, glm::vec3(0.0f, 1.0f + bounce, 0.0f) });
                hipsCh.Rotations.push_back({ t, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) });
                hipsCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            walkClip->AddChannel(lLegCh);
            walkClip->AddChannel(rLegCh);
            walkClip->AddChannel(lArmCh);
            walkClip->AddChannel(rArmCh);
            walkClip->AddChannel(hipsCh);
        }
        outClips.push_back(walkClip);

        // 3. Run (0.6s)
        auto runClip = std::make_shared<AnimationClip>("Run", 0.6f, 30.0f);
        {
            AnimationChannel lLegCh;
            lLegCh.BoneName = "LeftLeg";
            lLegCh.BoneIndex = skeleton.FindBoneIndex("LeftLeg");
            AnimationChannel rLegCh;
            rLegCh.BoneName = "RightLeg";
            rLegCh.BoneIndex = skeleton.FindBoneIndex("RightLeg");
            AnimationChannel lArmCh;
            lArmCh.BoneName = "LeftArm";
            lArmCh.BoneIndex = skeleton.FindBoneIndex("LeftArm");
            AnimationChannel rArmCh;
            rArmCh.BoneName = "RightArm";
            rArmCh.BoneIndex = skeleton.FindBoneIndex("RightArm");
            AnimationChannel hipsCh;
            hipsCh.BoneName = "Hips";
            hipsCh.BoneIndex = skeleton.FindBoneIndex("Hips");
            AnimationChannel spineCh;
            spineCh.BoneName = "Spine";
            spineCh.BoneIndex = skeleton.FindBoneIndex("Spine");

            for (int i = 0; i <= 20; ++i) {
                float t = i * (0.6f / 20.0f);
                float phase = (t / 0.6f) * twoPi;

                lLegCh.Rotations.push_back({ t, glm::angleAxis(std::sin(phase) * glm::radians(50.0f), glm::vec3(1.0f, 0.0f, 0.0f)) });
                lLegCh.Positions.push_back({ t, glm::vec3(-0.18f, -0.45f, 0.0f) });
                lLegCh.Scales.push_back({ t, glm::vec3(1.0f) });

                rLegCh.Rotations.push_back({ t, glm::angleAxis(-std::sin(phase) * glm::radians(50.0f), glm::vec3(1.0f, 0.0f, 0.0f)) });
                rLegCh.Positions.push_back({ t, glm::vec3(0.18f, -0.45f, 0.0f) });
                rLegCh.Scales.push_back({ t, glm::vec3(1.0f) });

                lArmCh.Rotations.push_back({ t, glm::angleAxis(-std::sin(phase) * glm::radians(45.0f), glm::vec3(1.0f, 0.0f, 0.0f)) });
                lArmCh.Positions.push_back({ t, glm::vec3(-0.35f, 0.15f, 0.0f) });
                lArmCh.Scales.push_back({ t, glm::vec3(1.0f) });

                rArmCh.Rotations.push_back({ t, glm::angleAxis(std::sin(phase) * glm::radians(45.0f), glm::vec3(1.0f, 0.0f, 0.0f)) });
                rArmCh.Positions.push_back({ t, glm::vec3(0.35f, 0.15f, 0.0f) });
                rArmCh.Scales.push_back({ t, glm::vec3(1.0f) });

                float bounce = std::cos(phase * 2.0f) * 0.06f;
                hipsCh.Positions.push_back({ t, glm::vec3(0.0f, 1.0f + bounce, 0.0f) });
                hipsCh.Rotations.push_back({ t, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) });
                hipsCh.Scales.push_back({ t, glm::vec3(1.0f) });

                // Athletic forward torso lean (12 degrees)
                spineCh.Rotations.push_back({ t, glm::angleAxis(glm::radians(12.0f), glm::vec3(1.0f, 0.0f, 0.0f)) });
                spineCh.Positions.push_back({ t, glm::vec3(0.0f, 0.4f, 0.0f) });
                spineCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            runClip->AddChannel(lLegCh);
            runClip->AddChannel(rLegCh);
            runClip->AddChannel(lArmCh);
            runClip->AddChannel(rArmCh);
            runClip->AddChannel(hipsCh);
            runClip->AddChannel(spineCh);
        }
        outClips.push_back(runClip);

        // 4. Jump (0.5s)
        auto jumpClip = std::make_shared<AnimationClip>("Jump", 0.5f, 30.0f);
        {
            AnimationChannel hipsCh;
            hipsCh.BoneName = "Hips";
            hipsCh.BoneIndex = skeleton.FindBoneIndex("Hips");
            AnimationChannel lArmCh;
            lArmCh.BoneName = "LeftArm";
            lArmCh.BoneIndex = skeleton.FindBoneIndex("LeftArm");
            AnimationChannel rArmCh;
            rArmCh.BoneName = "RightArm";
            rArmCh.BoneIndex = skeleton.FindBoneIndex("RightArm");
            AnimationChannel lLegCh;
            lLegCh.BoneName = "LeftLeg";
            lLegCh.BoneIndex = skeleton.FindBoneIndex("LeftLeg");
            AnimationChannel rLegCh;
            rLegCh.BoneName = "RightLeg";
            rLegCh.BoneIndex = skeleton.FindBoneIndex("RightLeg");

            for (int i = 0; i <= 20; ++i) {
                float t = i * (0.5f / 20.0f);
                float lift = std::sin((t / 0.5f) * 3.14159f) * 0.25f;

                hipsCh.Positions.push_back({ t, glm::vec3(0.0f, 1.0f + lift, 0.0f) });
                hipsCh.Rotations.push_back({ t, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) });
                hipsCh.Scales.push_back({ t, glm::vec3(1.0f) });

                // Arms raised upward for momentum
                glm::quat armUp = glm::angleAxis(glm::radians(-40.0f), glm::vec3(1.0f, 0.0f, 0.0f));
                lArmCh.Rotations.push_back({ t, armUp });
                lArmCh.Positions.push_back({ t, glm::vec3(-0.35f, 0.15f, 0.0f) });
                lArmCh.Scales.push_back({ t, glm::vec3(1.0f) });

                rArmCh.Rotations.push_back({ t, armUp });
                rArmCh.Positions.push_back({ t, glm::vec3(0.35f, 0.15f, 0.0f) });
                rArmCh.Scales.push_back({ t, glm::vec3(1.0f) });

                // Legs tucked slightly up/back
                glm::quat legTuck = glm::angleAxis(glm::radians(20.0f), glm::vec3(1.0f, 0.0f, 0.0f));
                lLegCh.Rotations.push_back({ t, legTuck });
                lLegCh.Positions.push_back({ t, glm::vec3(-0.18f, -0.45f, 0.0f) });
                lLegCh.Scales.push_back({ t, glm::vec3(1.0f) });

                rLegCh.Rotations.push_back({ t, legTuck });
                rLegCh.Positions.push_back({ t, glm::vec3(0.18f, -0.45f, 0.0f) });
                rLegCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            jumpClip->AddChannel(hipsCh);
            jumpClip->AddChannel(lArmCh);
            jumpClip->AddChannel(rArmCh);
            jumpClip->AddChannel(lLegCh);
            jumpClip->AddChannel(rLegCh);
        }
        outClips.push_back(jumpClip);

        // 5. Fall (0.8s)
        auto fallClip = std::make_shared<AnimationClip>("Fall", 0.8f, 30.0f);
        {
            AnimationChannel hipsCh;
            hipsCh.BoneName = "Hips";
            hipsCh.BoneIndex = skeleton.FindBoneIndex("Hips");
            AnimationChannel lArmCh;
            lArmCh.BoneName = "LeftArm";
            lArmCh.BoneIndex = skeleton.FindBoneIndex("LeftArm");
            AnimationChannel rArmCh;
            rArmCh.BoneName = "RightArm";
            rArmCh.BoneIndex = skeleton.FindBoneIndex("RightArm");

            for (int i = 0; i <= 20; ++i) {
                float t = i * (0.8f / 20.0f);
                hipsCh.Positions.push_back({ t, glm::vec3(0.0f, 1.0f, 0.0f) });
                hipsCh.Rotations.push_back({ t, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) });
                hipsCh.Scales.push_back({ t, glm::vec3(1.0f) });

                // Arms spread out sideways for aerodynamic balance
                lArmCh.Rotations.push_back({ t, glm::angleAxis(glm::radians(-25.0f), glm::vec3(0.0f, 0.0f, 1.0f)) });
                lArmCh.Positions.push_back({ t, glm::vec3(-0.35f, 0.15f, 0.0f) });
                lArmCh.Scales.push_back({ t, glm::vec3(1.0f) });

                rArmCh.Rotations.push_back({ t, glm::angleAxis(glm::radians(25.0f), glm::vec3(0.0f, 0.0f, 1.0f)) });
                rArmCh.Positions.push_back({ t, glm::vec3(0.35f, 0.15f, 0.0f) });
                rArmCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            fallClip->AddChannel(hipsCh);
            fallClip->AddChannel(lArmCh);
            fallClip->AddChannel(rArmCh);
        }
        outClips.push_back(fallClip);

        // 6. Land (0.4s)
        auto landClip = std::make_shared<AnimationClip>("Land", 0.4f, 30.0f);
        {
            AnimationChannel hipsCh;
            hipsCh.BoneName = "Hips";
            hipsCh.BoneIndex = skeleton.FindBoneIndex("Hips");
            AnimationChannel spineCh;
            spineCh.BoneName = "Spine";
            spineCh.BoneIndex = skeleton.FindBoneIndex("Spine");

            for (int i = 0; i <= 20; ++i) {
                float t = i * (0.4f / 20.0f);
                float normT = t / 0.4f;
                // Compression curve: dips down to -0.15m at t=0.15s, then rebounds
                float dip = std::sin(normT * 3.14159f) * 0.15f;

                hipsCh.Positions.push_back({ t, glm::vec3(0.0f, 1.0f - dip, 0.0f) });
                hipsCh.Rotations.push_back({ t, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) });
                hipsCh.Scales.push_back({ t, glm::vec3(1.0f) });

                // Torso crouch pitch
                float pitch = std::sin(normT * 3.14159f) * glm::radians(18.0f);
                spineCh.Rotations.push_back({ t, glm::angleAxis(pitch, glm::vec3(1.0f, 0.0f, 0.0f)) });
                spineCh.Positions.push_back({ t, glm::vec3(0.0f, 0.4f, 0.0f) });
                spineCh.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            landClip->AddChannel(hipsCh);
            landClip->AddChannel(spineCh);
        }
        outClips.push_back(landClip);
    }

}
