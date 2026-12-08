#include <Kite/EditorAssetSpawnHelper.hpp>

#include <Kite/AssetDSL.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/Components.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/Scene.hpp>

#include <algorithm>
#include <cctype>

namespace Kite {

    namespace {
        std::string NormalizedLowerExtension(const std::filesystem::path& path) {
            std::string ext = PathToUtf8(path.extension());
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return ext;
        }

        bool IsModelAssetExtension(const std::string& ext) {
            return ext == ".kitemesh" || ext == ".kite" ||
                   ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx";
        }
    } // namespace

    bool IsSpawnableSceneAsset(const std::filesystem::path& path) {
        if (path.empty()) return false;
        const std::string ext = NormalizedLowerExtension(path);
        if (ext == ".kiteasset") {
            const AssetKind kind = AssetDSL::PeekAssetKindFromFile(PathToUtf8(path));
            return kind == AssetKind::Prefab || kind == AssetKind::Mesh || PrefabSerializer::IsPrefabFile(path);
        }
        return IsModelAssetExtension(ext);
    }

    AssetSpawnResult InstantiateSceneAsset(
        Scene& scene,
        PhysicsScene* physicsScene,
        const std::filesystem::path& assetPath,
        const glm::vec3& spawnPos,
        const SceneSerializerContext* serializerContext,
        const char* logContext)
    {
        AssetSpawnResult result{};
        if (assetPath.empty()) return result;

        const char* ctxLabel = (logContext && logContext[0] != '\0') ? logContext : "Editor";
        const std::string ext = NormalizedLowerExtension(assetPath);
        const AssetKind dslKind = (ext == ".kiteasset") ? AssetDSL::PeekAssetKindFromFile(PathToUtf8(assetPath)) : AssetKind::Unknown;

        if (ext == ".kiteasset" && (dslKind == AssetKind::Prefab || PrefabSerializer::IsPrefabFile(assetPath))) {
            result.Handled = true;
            Entity spawned = scene.InstantiatePrefab(assetPath, physicsScene, spawnPos, serializerContext);
            if (spawned) {
                result.SpawnedEntity = spawned;
                result.Summary = "Instantiated Prefab '" + PathToUtf8(assetPath.stem()) + "'";
                KITE_INFO("Instantiated Prefab '{0}' via {1} at ({2:.2f}, {3:.2f}, {4:.2f})",
                    PathToUtf8(assetPath.stem()), ctxLabel, spawnPos.x, spawnPos.y, spawnPos.z);
            }
            return result;
        }

        const bool isNativeAssetMesh = (ext == ".kiteasset" && dslKind == AssetKind::Mesh);
        if (!isNativeAssetMesh && !IsModelAssetExtension(ext)) {
            return result;
        }

        result.Handled = true;
        std::filesystem::path resolvedMeshPath = assetPath;
        if (!isNativeAssetMesh && ext != ".kitemesh" && ext != ".kite") {
            std::filesystem::path kitePath = assetPath.parent_path() / (PathToUtf8(assetPath.stem()) + ".kiteasset");
            std::error_code ec;
            if (!std::filesystem::exists(kitePath, ec)) {
                AssetSerializer::AutoConvertModel(assetPath, kitePath, true);
            }
            resolvedMeshPath = kitePath;
        }

        auto pkg = AssetSerializer::LoadPackage(resolvedMeshPath);
        if (!pkg.Success) {
            return result;
        }

        if (pkg.IsPackage) {
            std::string rootTag = pkg.Name.empty() ? PathToUtf8(resolvedMeshPath.stem()) : pkg.Name;
            auto rootEntity = scene.CreateEntity(rootTag);
            rootEntity.AddComponent<TransformComponent>(spawnPos, glm::vec3(1.0f));
            auto& rootHierarchy = rootEntity.AddComponent<HierarchyComponent>();

            for (const auto& part : pkg.Parts) {
                auto childEntity = scene.CreateEntity(part.Name);
                auto& ct = childEntity.AddComponent<TransformComponent>(part.LocalTranslation, part.LocalScale);
                ct.Rotation = part.LocalRotation;

                auto partFullPath = resolvedMeshPath.parent_path() / part.RelativePath;
                auto& mc = childEntity.AddComponent<MeshInstance3D>(
                    PathToUtf8(partFullPath),
                    part.LoadedMesh.SourceData.PatternMode,
                    part.LoadedMesh.SourceData.TileScale,
                    part.LoadedMesh.SourceData.ColorPrimary,
                    part.LoadedMesh.SourceData.ColorSecondary
                );
                mc.Source = std::make_shared<KiteMeshSource>(part.LoadedMesh.SourceData);

                childEntity.AddComponent<HierarchyComponent>(static_cast<entt::entity>(rootEntity));
                rootHierarchy.Children.push_back(static_cast<entt::entity>(childEntity));
            }

            result.SpawnedEntity = rootEntity;
            result.Summary = "Instantiated Model Package '" + rootTag + "'";
            KITE_INFO("Instantiated Model Package '{0}' ({1} submeshes) via {2} at ({3:.2f}, {4:.2f}, {5:.2f})",
                rootTag, pkg.Parts.size(), ctxLabel, spawnPos.x, spawnPos.y, spawnPos.z);
        } else if (!pkg.Parts.empty()) {
            const auto& part = pkg.Parts[0];
            std::string entityTag = pkg.Name.empty() ? PathToUtf8(resolvedMeshPath.stem()) : pkg.Name;
            auto newEnt = scene.CreateEntity(entityTag);
            newEnt.AddComponent<TransformComponent>(spawnPos, glm::vec3(1.0f));

            auto& mc = newEnt.AddComponent<MeshInstance3D>(
                PathToUtf8(resolvedMeshPath),
                part.LoadedMesh.SourceData.PatternMode,
                part.LoadedMesh.SourceData.TileScale,
                part.LoadedMesh.SourceData.ColorPrimary,
                part.LoadedMesh.SourceData.ColorSecondary
            );
            mc.Source = std::make_shared<KiteMeshSource>(part.LoadedMesh.SourceData);

            result.SpawnedEntity = newEnt;
            result.Summary = "Instantiated 3D model '" + entityTag + "'";
            KITE_INFO("Instantiated 3D model '{0}' via {1} at ({2:.2f}, {3:.2f}, {4:.2f})",
                entityTag, ctxLabel, spawnPos.x, spawnPos.y, spawnPos.z);
        }

        return result;
    }

} // namespace Kite
