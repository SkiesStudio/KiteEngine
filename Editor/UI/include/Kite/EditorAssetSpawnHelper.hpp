#pragma once

#include <Kite/Entity.hpp>
#include <glm/glm.hpp>
#include <filesystem>
#include <string>

namespace Kite {

    class Scene;
    class PhysicsScene;
    struct SceneSerializerContext;

    struct AssetSpawnResult {
        Entity SpawnedEntity{};
        std::string Summary;
        bool Handled = false;
    };

    /**
     * @brief Returns true if the asset path is a spawnable Prefab or 3D Model (.kiteasset/.kitemesh/.kite/.obj/.gltf/.glb/.fbx).
     */
    bool IsSpawnableSceneAsset(const std::filesystem::path& path);

    /**
     * @brief Instantiates a Prefab or 3D Model asset into the target Scene at @p spawnPos.
     *        Unifies Prefab instantiation, external model auto-conversion, and multi-part package assembly.
     */
    AssetSpawnResult InstantiateSceneAsset(
        Scene& scene,
        PhysicsScene* physicsScene,
        const std::filesystem::path& assetPath,
        const glm::vec3& spawnPos,
        const SceneSerializerContext* serializerContext = nullptr,
        const char* logContext = "Editor");

} // namespace Kite
