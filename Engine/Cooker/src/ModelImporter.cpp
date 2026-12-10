#include <Kite/ModelImporter.hpp>

#include <Kite/AssetDSL.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace Kite {
namespace {

    using namespace AssetImportCommon;

    bool IsSupportedModelExt(const std::string& ext) {
        return ext == ".fbx" || ext == ".glb" || ext == ".gltf" || ext == ".obj" || ext == ".kiteasset";
    }

    bool IsRawModelExt(const std::string& ext) {
        return ext == ".fbx" || ext == ".glb" || ext == ".gltf" || ext == ".obj";
    }

    int ScoreModelCandidate(const std::filesystem::path& p, const std::string& selectorLower) {
        const std::string ext = NormalizedExt(p);
        const std::string relLower = ToLowerAscii(PathToUtf8(p));
        const auto tokens = SplitLowerTokens(PathToUtf8(p.stem()));

        int score = 0;
        if (!selectorLower.empty() && relLower.find(selectorLower) != std::string::npos) {
            score += 1000;
        }
        if (HasAnyToken(tokens, { "collision", "collider", "ucx", "ubx", "usp", "hull" })) {
            score -= 500;
        }
        if (HasAnyToken(tokens, { "lod0", "high", "hi" })) score += 120;
        else if (HasAnyToken(tokens, { "lod1", "med", "medium" })) score += 40;
        else if (HasAnyToken(tokens, { "lod2", "lod3", "low", "proxy" })) score -= 40;

        if (ext == ".glb") score += 35;
        else if (ext == ".gltf") score += 30;
        else if (ext == ".fbx") score += 25;
        else if (ext == ".obj") score += 15;
        else if (ext == ".kiteasset") score += 10;

        std::error_code ec;
        const auto fsize = std::filesystem::file_size(p, ec);
        if (!ec) {
            score += static_cast<int>((std::min<uintmax_t>)(fsize / (1024u * 1024u), 50u));
        }
        return score;
    }

    bool DiscoverModels(const std::filesystem::path& sourcePath,
                        const std::string& modelSelector,
                        std::vector<std::filesystem::path>& outCandidates,
                        std::filesystem::path& outSelected,
                        std::string& outError) {
        outCandidates.clear();
        std::error_code ec;
        if (std::filesystem::is_regular_file(sourcePath, ec)) {
            const std::string ext = NormalizedExt(sourcePath);
            if (!IsSupportedModelExt(ext)) {
                outError = "Unsupported source model format: " + ext;
                return false;
            }
            if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(sourcePath) != AssetKind::Mesh) {
                outError = "Source .kiteasset is not AssetKind::Mesh: " + PathToUtf8(sourcePath);
                return false;
            }
            outSelected = std::filesystem::weakly_canonical(sourcePath, ec);
            if (ec || outSelected.empty()) outSelected = sourcePath;
            outCandidates.push_back(outSelected);
            return true;
        }

        if (!std::filesystem::is_directory(sourcePath, ec)) {
            outError = "Source path does not exist: " + PathToUtf8(sourcePath);
            return false;
        }

        const std::string selectorLower = ToLowerAscii(modelSelector);
        if (!modelSelector.empty()) {
            const std::filesystem::path direct = PathFromUtf8(modelSelector);
            const std::filesystem::path candidate = direct.is_absolute() ? direct : (sourcePath / direct);
            if (std::filesystem::is_regular_file(candidate, ec) && IsSupportedModelExt(NormalizedExt(candidate))) {
                outSelected = std::filesystem::weakly_canonical(candidate, ec);
                if (ec || outSelected.empty()) outSelected = candidate;
                outCandidates.push_back(outSelected);
                return true;
            }
        }

        for (std::filesystem::recursive_directory_iterator it(sourcePath, std::filesystem::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec) continue;
            if (!it->is_regular_file(ec)) continue;
            const auto& p = it->path();
            const std::string ext = NormalizedExt(p);
            if (!IsRawModelExt(ext)) {
                if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(p) == AssetKind::Mesh) {
                    outCandidates.push_back(p);
                }
                continue;
            }
            outCandidates.push_back(p);
        }

        if (outCandidates.empty()) {
            outError = "No supported model files (.fbx/.glb/.gltf/.obj/.kiteasset) found under: " + PathToUtf8(sourcePath);
            return false;
        }

        std::sort(outCandidates.begin(), outCandidates.end(), [&](const auto& a, const auto& b) {
            const int sa = ScoreModelCandidate(a, selectorLower);
            const int sb = ScoreModelCandidate(b, selectorLower);
            if (sa != sb) return sa > sb;
            return PathToUtf8(a) < PathToUtf8(b);
        });

        if (!selectorLower.empty()) {
            const std::string topLower = ToLowerAscii(PathToUtf8(outCandidates.front()));
            if (topLower.find(selectorLower) == std::string::npos) {
                outError = "No model matching '--model " + modelSelector + "' found under: " + PathToUtf8(sourcePath);
                return false;
            }
        }

        outSelected = std::filesystem::weakly_canonical(outCandidates.front(), ec);
        if (ec || outSelected.empty()) outSelected = outCandidates.front();
        return true;
    }

    std::shared_ptr<AssetBlock> MakePropStr(const std::string& path, const std::string& val) {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", "string");
        b->SetString("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakePropBool(const std::string& path, bool val) {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", "bool");
        b->SetBool("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakePropInt(const std::string& path, int64_t val) {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", "int64");
        b->SetInt64("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakePropFloat(const std::string& path, float val) {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", "float");
        b->SetFloat("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakePropVec2(const std::string& path, const glm::vec2& val) {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", "vec2");
        b->SetVec2("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakePropVec3(const std::string& path, const glm::vec3& val) {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", "vec3");
        b->SetVec3("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakePropVec4(const std::string& path, const glm::vec4& val, const char* kind = "vec4") {
        auto b = std::make_shared<AssetBlock>();
        b->Type = "Property";
        b->SetString("path", path);
        b->SetString("kind", kind);
        b->SetVec4("value", val);
        return b;
    }

    std::shared_ptr<AssetBlock> MakeMeshComponentBlock(const std::string& meshVfsRef,
                                                       const KiteMeshSource& src,
                                                       bool textured) {
        auto comp = std::make_shared<AssetBlock>();
        comp->Type = "Component";
        comp->SetString("type", "MeshInstance3D");
        comp->Children.push_back(MakePropStr("AssetPath", meshVfsRef));
        comp->Children.push_back(MakePropInt("PatternMode", textured ? 0 : src.PatternMode));
        comp->Children.push_back(MakePropFloat("TileScale", src.TileScale));
        comp->Children.push_back(MakePropVec4("Color1", textured ? glm::vec4(1.0f) : src.ColorPrimary));
        comp->Children.push_back(MakePropVec4("Color2", textured ? glm::vec4(0.8f, 0.8f, 0.8f, 1.0f) : src.ColorSecondary));
        return comp;
    }

    std::shared_ptr<AssetBlock> MakeMaterialComponentBlock(const ResolvedMaterialSettings& mat) {
        auto comp = std::make_shared<AssetBlock>();
        comp->Type = "Component";
        comp->SetString("type", "MaterialComponent");
        comp->Children.push_back(MakePropStr("TextureMode", mat.TextureMode));
        comp->Children.push_back(MakePropStr("AlbedoPath", mat.AlbedoPath));
        comp->Children.push_back(MakePropBool("UseAlbedoMap", mat.UseAlbedoMap));
        comp->Children.push_back(MakePropVec4("AlbedoColor", mat.AlbedoColor));
        comp->Children.push_back(MakePropStr("NormalPath", mat.NormalPath));
        comp->Children.push_back(MakePropBool("UseNormalMap", mat.UseNormalMap));
        comp->Children.push_back(MakePropFloat("NormalStrength", mat.NormalStrength));
        comp->Children.push_back(MakePropStr("RoughnessPath", mat.RoughnessPath));
        comp->Children.push_back(MakePropBool("UseRoughnessMap", mat.UseRoughnessMap));
        comp->Children.push_back(MakePropFloat("Roughness", mat.Roughness));
        comp->Children.push_back(MakePropStr("MetallicPath", mat.MetallicPath));
        comp->Children.push_back(MakePropBool("UseMetallicMap", mat.UseMetallicMap));
        comp->Children.push_back(MakePropFloat("Metallic", mat.Metallic));
        comp->Children.push_back(MakePropStr("AOPath", mat.AOPath));
        comp->Children.push_back(MakePropBool("UseAOMap", mat.UseAOMap));
        comp->Children.push_back(MakePropFloat("AOStrength", mat.AOStrength));
        comp->Children.push_back(MakePropStr("EmissivePath", mat.EmissivePath));
        comp->Children.push_back(MakePropBool("UseEmissiveMap", mat.UseEmissiveMap));
        comp->Children.push_back(MakePropVec3("EmissionColor", mat.EmissionColor));
        comp->Children.push_back(MakePropFloat("EmissionIntensity", mat.EmissionIntensity));
        comp->Children.push_back(MakePropStr("ORMPath", mat.ORMPath));
        comp->Children.push_back(MakePropBool("UseORMMap", mat.UseORMMap));
        comp->Children.push_back(MakePropVec2("UVScale", mat.UVScale));
        comp->Children.push_back(MakePropVec2("UVOffset", mat.UVOffset));
        comp->Children.push_back(MakePropStr("SurfaceType", mat.SurfaceType));
        comp->Children.push_back(MakePropStr("CullMode", mat.CullMode));
        comp->Children.push_back(MakePropFloat("AlphaCutoff", mat.AlphaCutoff));
        comp->Children.push_back(MakePropBool("DepthWrite", true));
        return comp;
    }

    std::shared_ptr<AssetBlock> MakePrefabNodeBlock(u64 nodeUUID,
                                                    u64 parentUUID,
                                                    const std::string& tag,
                                                    const glm::vec3& translation,
                                                    const glm::quat& rotation,
                                                    const glm::vec3& scale) {
        auto node = std::make_shared<AssetBlock>();
        node->Type = "Node";
        node->SetUInt64("nodeUUID", nodeUUID);
        node->SetUInt64("parentUUID", parentUUID);
        node->SetString("tag", tag);
        node->SetBool("inheritTransform", true);
        node->SetBool("inheritScale", true);

        auto tagComp = std::make_shared<AssetBlock>();
        tagComp->Type = "Component";
        tagComp->SetString("type", "TagComponent");
        tagComp->Children.push_back(MakePropStr("Tag", tag));
        node->Children.push_back(std::move(tagComp));

        auto trComp = std::make_shared<AssetBlock>();
        trComp->Type = "Component";
        trComp->SetString("type", "TransformComponent");
        trComp->Children.push_back(MakePropVec3("Translation", translation));
        trComp->Children.push_back(MakePropVec4("Rotation", glm::vec4(rotation.w, rotation.x, rotation.y, rotation.z), "quat"));
        trComp->Children.push_back(MakePropVec3("Scale", scale));
        node->Children.push_back(std::move(trComp));
        return node;
    }

    bool WritePrefabAsset(const std::filesystem::path& prefabAbsPath,
                          const std::string& assetName,
                          const KiteLoadedPackage& pkg,
                          const std::filesystem::path& meshDestPath,
                          const std::string& meshVfsRef,
                          const ResolvedMaterialSettings& mat,
                          u64& outRootNodeUUID,
                          std::string& outError) {
        AssetDocument doc;
        doc.Kind = AssetKind::Prefab;
        doc.Root = std::make_shared<AssetBlock>();
        doc.Root->Type = "Prefab";
        doc.Root->SetUInt("schemaVersion", 1u);
        doc.Root->SetString("name", assetName);

        const u64 rootNodeUUID = static_cast<u64>(UUID());
        outRootNodeUUID = rootNodeUUID;
        doc.Root->SetUInt64("rootNodeUUID", rootNodeUUID);
        doc.Root->SetUInt64("basePrefabUUID", 0ull);
        doc.Root->SetString("basePrefabRef", "");

        if (!pkg.IsPackage && !pkg.Parts.empty()) {
            const auto& part = pkg.Parts[0];
            auto rootNode = MakePrefabNodeBlock(rootNodeUUID, 0ull, assetName,
                                                glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            rootNode->Children.push_back(MakeMeshComponentBlock(meshVfsRef, part.LoadedMesh.SourceData, mat.Textured));
            if (mat.Textured) rootNode->Children.push_back(MakeMaterialComponentBlock(mat));
            doc.Root->Children.push_back(std::move(rootNode));
        } else {
            auto rootNode = MakePrefabNodeBlock(rootNodeUUID, 0ull, assetName,
                                                glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            doc.Root->Children.push_back(std::move(rootNode));

            for (const auto& part : pkg.Parts) {
                const u64 childNodeUUID = static_cast<u64>(UUID());
                const std::string childTag = part.Name.empty() ? assetName : part.Name;
                auto childNode = MakePrefabNodeBlock(childNodeUUID, rootNodeUUID, childTag,
                                                     part.LocalTranslation, part.LocalRotation, part.LocalScale);
                const std::filesystem::path partAbs = meshDestPath.parent_path() / PathFromUtf8(part.RelativePath);
                std::string partVfsRef = part.RelativePath;
                FileSystem::MakeAssetReference(partAbs, partVfsRef);
                childNode->Children.push_back(MakeMeshComponentBlock(partVfsRef, part.LoadedMesh.SourceData, mat.Textured));
                if (mat.Textured) childNode->Children.push_back(MakeMaterialComponentBlock(mat));
                doc.Root->Children.push_back(std::move(childNode));
            }
        }

        const std::string dslText = AssetDSL::SerializeDocument(doc);
        if (!FileSystem::WriteIdentifiedTextFile(prefabAbsPath, dslText, &outError)) {
            if (outError.empty()) outError = "Failed writing Prefab .kiteasset";
            return false;
        }
        return true;
    }

    std::vector<std::string> BuildMeshSectionLines(const std::string& meshVfsRef,
                                                   const KiteMeshSource& src,
                                                   bool textured) {
        std::ostringstream s1, s2;
        const glm::vec4 c1 = textured ? glm::vec4(1.0f) : src.ColorPrimary;
        const glm::vec4 c2 = textured ? glm::vec4(0.8f, 0.8f, 0.8f, 1.0f) : src.ColorSecondary;
        s1 << "      Color1: [ " << c1.r << " , " << c1.g << " , " << c1.b << " , " << c1.a << " ]";
        s2 << "      Color2: [ " << c2.r << " , " << c2.g << " , " << c2.b << " , " << c2.a << " ]";

        return {
            "      AssetPath: " + meshVfsRef,
            "      PatternMode: " + std::to_string(textured ? 0 : src.PatternMode),
            "      TileScale: " + std::to_string(src.TileScale),
            s1.str(),
            s2.str()
        };
    }

    u64 PlaceImportedEntityInSceneData(SceneData& sceneData,
                                       const KiteLoadedPackage& pkg,
                                       const std::filesystem::path& meshDestPath,
                                       const std::string& meshVfsRef,
                                       const ResolvedMaterialSettings& mat,
                                       const std::string& prefabVfsRef,
                                       u64 prefabAssetUUID,
                                       u64 prefabRootNodeUUID,
                                       const std::string& tag,
                                       const glm::vec3& pos,
                                       const glm::vec3& rotEulerDeg,
                                       const glm::vec3& scale) {
        const glm::quat rotQuat = glm::quat(glm::radians(rotEulerDeg));

        auto stampTransform = [](Entity e, const glm::vec3& p, const glm::quat& r, const glm::vec3& s) {
            auto& tr = e.GetComponent<TransformComponent>();
            tr = TransformComponent(p, r, s);
        };

        auto stampPrefabRef = [&](Entity e) {
            if (prefabVfsRef.empty()) return;
            sceneData.StorePassiveSection(e, "PrefabInstanceComponent", {
                "      SourceAssetPath: " + prefabVfsRef,
                "      SourceUUID: " + std::to_string(prefabAssetUUID),
                "      InstanceNodeUUID: " + std::to_string(prefabRootNodeUUID),
                "      IsRoot: true"
            });
        };

        if (!pkg.IsPackage && !pkg.Parts.empty()) {
            const auto& part = pkg.Parts[0];
            Entity e = sceneData.CreateEntity(tag);
            stampTransform(e, pos, rotQuat, scale);
            sceneData.StorePassiveSection(e, "MeshInstance3D",
                BuildMeshSectionLines(meshVfsRef, part.LoadedMesh.SourceData, mat.Textured));
            if (mat.Textured) {
                sceneData.StorePassiveSection(e, "MaterialComponent", BuildMaterialSectionLines(mat));
            }
            stampPrefabRef(e);
            sceneData.UpdateWorldTransforms();
            return static_cast<u64>(e.GetUUID());
        }

        Entity root = sceneData.CreateEntity(tag);
        stampTransform(root, pos, rotQuat, scale);
        stampPrefabRef(root);

        for (const auto& part : pkg.Parts) {
            Entity child = sceneData.CreateEntity(part.Name.empty() ? tag : part.Name);
            stampTransform(child, part.LocalTranslation, part.LocalRotation, part.LocalScale);

            const std::filesystem::path partAbs = meshDestPath.parent_path() / PathFromUtf8(part.RelativePath);
            std::string partVfsRef = part.RelativePath;
            FileSystem::MakeAssetReference(partAbs, partVfsRef);

            sceneData.StorePassiveSection(child, "MeshInstance3D",
                BuildMeshSectionLines(partVfsRef, part.LoadedMesh.SourceData, mat.Textured));
            if (mat.Textured) {
                sceneData.StorePassiveSection(child, "MaterialComponent", BuildMaterialSectionLines(mat));
            }
            child.SetParent(root, false);
        }

        sceneData.UpdateWorldTransforms();
        return static_cast<u64>(root.GetUUID());
    }

} // namespace

    ModelImportResult ModelImporter::Import(const ModelImportRequest& rawRequest) {
        ModelImportResult result{};
        result.DryRun = rawRequest.DryRun;

        std::error_code ec;
        const std::filesystem::path callerCwd = std::filesystem::current_path(ec);
        ModelImportRequest request = rawRequest;
        request.ProjectPath = AbsolutizeFromCallerCwd(request.ProjectPath, callerCwd);
        request.SourcePath = AbsolutizeFromCallerCwd(request.SourcePath, callerCwd);
        request.EnginePluginRoot = AbsolutizeFromCallerCwd(request.EnginePluginRoot, callerCwd);
        request.ExplicitTextures.Albedo = AbsolutizeFromCallerCwd(request.ExplicitTextures.Albedo, callerCwd);
        request.ExplicitTextures.Normal = AbsolutizeFromCallerCwd(request.ExplicitTextures.Normal, callerCwd);
        request.ExplicitTextures.Roughness = AbsolutizeFromCallerCwd(request.ExplicitTextures.Roughness, callerCwd);
        request.ExplicitTextures.Metallic = AbsolutizeFromCallerCwd(request.ExplicitTextures.Metallic, callerCwd);
        request.ExplicitTextures.AO = AbsolutizeFromCallerCwd(request.ExplicitTextures.AO, callerCwd);
        request.ExplicitTextures.Emissive = AbsolutizeFromCallerCwd(request.ExplicitTextures.Emissive, callerCwd);
        request.ExplicitTextures.ORM = AbsolutizeFromCallerCwd(request.ExplicitTextures.ORM, callerCwd);

        if (request.SourcePath.empty()) {
            result.ErrorMessage = "Missing required SourcePath (model file or pack folder)";
            return result;
        }

        ResolvedProjectContext projCtx{};
        if (!ResolveProjectContext(request.ProjectPath, projCtx, result.ErrorMessage)) {
            return result;
        }
        result.ProjectPath = projCtx.ProjectPath;
        result.AssetDirectory = projCtx.AssetDirectory;

        if (!request.ScenePath.empty() && !request.ScenePath.is_absolute()) {
            const std::filesystem::path cwdScene = (callerCwd / request.ScenePath).lexically_normal();
            if (IsInsideDirectory(projCtx.AssetDirectory, cwdScene) &&
                (std::filesystem::exists(cwdScene, ec) || request.CreateSceneIfMissing)) {
                request.ScenePath = cwdScene;
            }
        }

        std::optional<ScopedAssetDirectoryGuard> assetDirGuard;
        assetDirGuard.emplace(projCtx.AssetDirectory, projCtx.ProjectRoot);

        if (!DiscoverModels(request.SourcePath, request.ModelSelector, result.CandidateModels, result.SelectedModelSource, result.ErrorMessage)) {
            return result;
        }

        result.ResolvedName = SanitizeIdentifier(
            request.AssetName.empty() ? PathToUtf8(result.SelectedModelSource.stem()) : request.AssetName);
        result.SpawnedEntityTag = request.EntityTag.empty() ? result.ResolvedName : request.EntityTag;

        const std::filesystem::path meshRel = request.MeshRelativePath.empty()
            ? (std::filesystem::path("models") / (result.ResolvedName + ".kiteasset"))
            : NormalizeExtension(request.MeshRelativePath, ".kiteasset");
        result.MeshDestinationPath = ResolveRelativeInsideRoot(projCtx.AssetDirectory, meshRel, result.ErrorMessage);
        if (!result.ErrorMessage.empty()) return result;
        FileSystem::MakeAssetReference(result.MeshDestinationPath, result.MeshVfsReference);

        const std::filesystem::path texRelDir = request.TextureRelativeDir.empty()
            ? (std::filesystem::path("textures") / result.ResolvedName)
            : request.TextureRelativeDir;
        const std::filesystem::path texDestDir = ResolveRelativeInsideRoot(projCtx.AssetDirectory, texRelDir, result.ErrorMessage);
        if (!result.ErrorMessage.empty()) return result;

        if (request.CreatePrefab || !request.PrefabRelativePath.empty()) {
            const std::filesystem::path prefabRel = request.PrefabRelativePath.empty()
                ? (std::filesystem::path("prefabs") / (result.ResolvedName + ".kiteasset"))
                : NormalizeExtension(request.PrefabRelativePath, ".kiteasset");
            result.PrefabDestinationPath = ResolveRelativeInsideRoot(projCtx.AssetDirectory, prefabRel, result.ErrorMessage);
            if (!result.ErrorMessage.empty()) return result;
            FileSystem::MakeAssetReference(result.PrefabDestinationPath, result.PrefabVfsReference);
        }

        if (!request.ScenePath.empty()) {
            result.ScenePath = ResolveSceneTargetPath(request.ScenePath, projCtx.AssetDirectory, request.CreateSceneIfMissing, result.ErrorMessage);
            if (!result.ErrorMessage.empty()) return result;
        }

        DiscoverPBRTextures(request.SourcePath, result.SelectedModelSource, texDestDir,
                            request.ImportTextures, request.CopyAllTextures,
                            request.PreferredResolution, request.MaxTextureResolution,
                            request.ExplicitTextures, result.Textures, result.IgnoredTextures, result.ErrorMessage);
        if (!result.ErrorMessage.empty()) return result;

        if (request.DryRun) {
            result.Success = true;
            return result;
        }

        if (!MaterializeImportedTextures(result.Textures, request.MaxTextureResolution, request.SkipExisting, result.ErrorMessage)) {
            return result;
        }

        const std::string modelExt = NormalizedExt(result.SelectedModelSource);
        std::filesystem::create_directories(result.MeshDestinationPath.parent_path(), ec);
        if (modelExt == ".kiteasset") {
            if (!SameExistingFile(result.SelectedModelSource, result.MeshDestinationPath) &&
                !(request.SkipExisting && std::filesystem::exists(result.MeshDestinationPath, ec))) {
                if (!std::filesystem::copy_file(result.SelectedModelSource, result.MeshDestinationPath,
                                                std::filesystem::copy_options::overwrite_existing, ec)) {
                    result.ErrorMessage = "Failed copying .kiteasset mesh: " + ec.message();
                    return result;
                }
            }
        } else if (!(request.SkipExisting && std::filesystem::exists(result.MeshDestinationPath, ec))) {
            if (!AssetSerializer::AutoConvertModel(result.SelectedModelSource, result.MeshDestinationPath, request.SplitSubmeshes)) {
                result.ErrorMessage = "AssetSerializer::AutoConvertModel failed for: " + PathToUtf8(result.SelectedModelSource);
                return result;
            }
        }

        const KiteLoadedPackage loadedPkg = AssetSerializer::LoadPackage(result.MeshDestinationPath);
        if (!loadedPkg.Success || loadedPkg.Parts.empty()) {
            result.ErrorMessage = "Converted mesh failed LoadPackage verification: " + PathToUtf8(result.MeshDestinationPath);
            return result;
        }
        result.IsModelPackage = loadedPkg.IsPackage;
        result.MeshPartCount = loadedPkg.Parts.size();

        const ResolvedMaterialSettings matSettings = BuildMaterialSettings(result.Textures);

        u64 prefabAssetUUID = 0ull;
        u64 prefabRootNodeUUID = 0ull;
        if (!result.PrefabDestinationPath.empty()) {
            std::filesystem::create_directories(result.PrefabDestinationPath.parent_path(), ec);
            if (!WritePrefabAsset(result.PrefabDestinationPath, result.ResolvedName, loadedPkg,
                                  result.MeshDestinationPath, result.MeshVfsReference,
                                  matSettings, prefabRootNodeUUID, result.ErrorMessage)) {
                return result;
            }
            FileSystem::ReadFileIdentity(result.PrefabDestinationPath, prefabAssetUUID, nullptr);
        }

        if (!result.ScenePath.empty()) {
            SceneData sceneData;
            sceneData.SetPassiveOnlyDocument(true);

            std::string sceneName = PathToUtf8(result.ScenePath.stem());
            if (std::filesystem::exists(result.ScenePath, ec)) {
                const std::string rawSceneText = StripCarriageReturns(FileSystem::ReadTextFile(result.ScenePath));
                if (rawSceneText.empty() || !SceneDataDocument::Deserialize(rawSceneText, sceneData)) {
                    result.ErrorMessage = "SceneDataDocument::Deserialize failed on: " + PathToUtf8(result.ScenePath);
                    return result;
                }
                sceneName = ExtractSceneHeaderName(rawSceneText, sceneName);
            } else if (!request.CreateSceneIfMissing) {
                result.ErrorMessage = "Target scene does not exist: " + PathToUtf8(result.ScenePath);
                return result;
            }

            if (request.ReplaceExistingEntity) {
                std::vector<Entity> toDestroy;
                auto tagView = sceneData.GetRegistry().view<TagComponent>();
                for (const auto id : tagView) {
                    Entity candidate{ id, &sceneData };
                    if (candidate.GetComponent<TagComponent>().Tag != result.SpawnedEntityTag) continue;
                    const bool isRoot = !candidate.HasComponent<HierarchyComponent>() ||
                                        candidate.GetComponent<HierarchyComponent>().Parent == entt::null;
                    if (isRoot) toDestroy.push_back(candidate);
                }
                for (Entity ent : toDestroy) {
                    sceneData.DestroyEntity(ent);
                }
            }

            result.SpawnedEntityUUID = PlaceImportedEntityInSceneData(
                sceneData, loadedPkg, result.MeshDestinationPath, result.MeshVfsReference,
                matSettings, result.PrefabVfsReference, prefabAssetUUID, prefabRootNodeUUID,
                result.SpawnedEntityTag, request.Position, request.RotationEulerDeg, request.Scale);

            const std::string outSceneText = ReplaceSceneHeaderName(SceneDataDocument::Serialize(sceneData), sceneName);
            std::filesystem::create_directories(result.ScenePath.parent_path(), ec);
            if (!FileSystem::WriteIdentifiedTextFile(result.ScenePath, outSceneText, &result.ErrorMessage)) {
                if (result.ErrorMessage.empty()) {
                    result.ErrorMessage = "Failed writing updated scene: " + PathToUtf8(result.ScenePath);
                }
                return result;
            }
        }

        assetDirGuard.reset();

        if (request.RunLint) {
            result.LintReport = RunProjectLint(result.ProjectPath, request.EnginePluginRoot);
            result.LintExecuted = true;
            result.LintPassed = result.LintReport.Passed();
            result.LintErrorCount = result.LintReport.ErrorCount;
            result.LintWarningCount = result.LintReport.WarningCount;
        }

        result.Success = true;
        return result;
    }

    std::string ModelImportResult::FormatText() const {
        std::ostringstream oss;
        if (!Success) {
            oss << "KiteCooker import-model FAIL: " << ErrorMessage << "\n";
            return oss.str();
        }
        oss << "KiteCooker import-model " << (DryRun ? "DRY-RUN PASS" : "PASS")
            << " [" << ResolvedName << "]\n"
            << "  Project:   " << PathToUtf8(ProjectPath) << "\n"
            << "  AssetDir:  " << PathToUtf8(AssetDirectory) << "\n"
            << "  Source:    " << PathToUtf8(SelectedModelSource) << "\n"
            << "  Mesh:      " << PathToUtf8(MeshDestinationPath) << " (vfs=" << MeshVfsReference;
        if (!DryRun) {
            oss << ", package=" << (IsModelPackage ? "true" : "false") << ", parts=" << MeshPartCount;
        }
        oss << ")\n"
            << "  Textures:  " << Textures.size() << " mapped, " << IgnoredTextures.size() << " skipped\n";
        for (const auto& tex : Textures) {
            oss << "    - " << tex.Slot << ": " << tex.VfsReference << " <- " << PathToUtf8(tex.SourcePath) << "\n";
        }
        if (!PrefabDestinationPath.empty()) {
            oss << "  Prefab:    " << PathToUtf8(PrefabDestinationPath) << " (vfs=" << PrefabVfsReference << ")\n";
        }
        if (!ScenePath.empty()) {
            oss << "  Scene:     " << PathToUtf8(ScenePath) << " (tag=" << SpawnedEntityTag;
            if (!DryRun) oss << ", entityUUID=" << SpawnedEntityUUID;
            oss << ")\n";
        }
        if (LintExecuted) {
            oss << "  Lint:      " << (LintPassed ? "PASS" : "FAIL")
                << " (" << LintErrorCount << " errors, " << LintWarningCount << " warnings)\n";
            for (const auto& d : LintReport.Diagnostics) {
                oss << "    [" << (d.Severity == CookGraphDiagnosticSeverity::Error ? "ERROR" : "WARN") << "] "
                    << d.Code << " " << d.TargetPath << ": " << d.Message << "\n";
            }
        }
        return oss.str();
    }

    std::string ModelImportResult::FormatJsonV1() const {
        std::ostringstream out;
        out << "{\"schemaVersion\":1"
            << ",\"importer\":\"model\""
            << ",\"status\":\"" << (Success ? "pass" : "fail") << "\""
            << ",\"dryRun\":" << (DryRun ? "true" : "false")
            << ",\"error\":\"" << EscapeJsonString(ErrorMessage) << "\""
            << ",\"projectPath\":\"" << EscapeJsonString(PathToUtf8(ProjectPath)) << "\""
            << ",\"assetDirectory\":\"" << EscapeJsonString(PathToUtf8(AssetDirectory)) << "\""
            << ",\"resolvedName\":\"" << EscapeJsonString(ResolvedName) << "\""
            << ",\"selectedModel\":\"" << EscapeJsonString(PathToUtf8(SelectedModelSource)) << "\""
            << ",\"candidateModels\":[";
        for (size_t i = 0; i < CandidateModels.size(); ++i) {
            if (i > 0) out << ",";
            out << "\"" << EscapeJsonString(PathToUtf8(CandidateModels[i])) << "\"";
        }
        out << "]"
            << ",\"meshDestination\":\"" << EscapeJsonString(PathToUtf8(MeshDestinationPath)) << "\""
            << ",\"meshVfs\":\"" << EscapeJsonString(MeshVfsReference) << "\""
            << ",\"isModelPackage\":" << (IsModelPackage ? "true" : "false")
            << ",\"meshPartCount\":" << MeshPartCount
            << ",\"prefabDestination\":\"" << EscapeJsonString(PathToUtf8(PrefabDestinationPath)) << "\""
            << ",\"prefabVfs\":\"" << EscapeJsonString(PrefabVfsReference) << "\""
            << ",\"scenePath\":\"" << EscapeJsonString(PathToUtf8(ScenePath)) << "\""
            << ",\"spawnedEntityTag\":\"" << EscapeJsonString(SpawnedEntityTag) << "\""
            << ",\"spawnedEntityUUID\":" << SpawnedEntityUUID
            << ",\"textures\":[";
        for (size_t i = 0; i < Textures.size(); ++i) {
            if (i > 0) out << ",";
            const auto& tex = Textures[i];
            out << "{\"slot\":\"" << EscapeJsonString(tex.Slot) << "\""
                << ",\"source\":\"" << EscapeJsonString(PathToUtf8(tex.SourcePath)) << "\""
                << ",\"destination\":\"" << EscapeJsonString(PathToUtf8(tex.DestinationPath)) << "\""
                << ",\"vfs\":\"" << EscapeJsonString(tex.VfsReference) << "\"}";
        }
        out << "]"
            << ",\"ignoredTextures\":[";
        for (size_t i = 0; i < IgnoredTextures.size(); ++i) {
            if (i > 0) out << ",";
            out << "\"" << EscapeJsonString(PathToUtf8(IgnoredTextures[i])) << "\"";
        }
        out << "]"
            << ",\"lintExecuted\":" << (LintExecuted ? "true" : "false")
            << ",\"lintPassed\":" << (LintPassed ? "true" : "false")
            << ",\"lintErrorCount\":" << LintErrorCount
            << ",\"lintWarningCount\":" << LintWarningCount
            << "}";
        return out.str();
    }

} // namespace Kite
