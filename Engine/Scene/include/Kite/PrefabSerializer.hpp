#pragma once
#include <Kite/Export.hpp>

#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Scene.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/Components.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/SceneComponentCodec.hpp>

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct PrefabNode {
        UUID NodeUUID{ 0 };
        UUID ParentUUID{ 0 };
        std::string Tag = "Entity";
        TransformComponent Transform;
        bool InheritTransform = true;
        bool InheritScale = true;
        UUID NestedPrefabUUID{ 0 };
        std::string NestedPrefabRef;

        std::map<std::string, ComponentPropertyTree> Components;
        std::vector<UnknownComponentSection> PassiveSections;
        std::vector<PrefabNode> Children;

        bool IsNestedPrefabMount() const {
            return static_cast<u64>(NestedPrefabUUID) != 0 || !NestedPrefabRef.empty();
        }

        bool HasComponent(std::string_view name) const {
            return Components.find(std::string(name)) != Components.end();
        }

        ComponentPropertyTree* FindComponent(std::string_view name) {
            auto it = Components.find(std::string(name));
            return it == Components.end() ? nullptr : &it->second;
        }

        const ComponentPropertyTree* FindComponent(std::string_view name) const {
            auto it = Components.find(std::string(name));
            return it == Components.end() ? nullptr : &it->second;
        }

        void SetComponentTree(ComponentPropertyTree tree) {
            if (tree.ComponentName.empty()) return;
            std::string name = tree.ComponentName;
            Components[std::move(name)] = std::move(tree);
        }

        void RemoveComponent(std::string_view name) {
            Components.erase(std::string(name));
        }

        const PropertyValue* FindProperty(std::string_view componentName, std::string_view propertyPath) const {
            const auto* comp = FindComponent(componentName);
            if (!comp) return nullptr;
            auto it = comp->Properties.find(std::string(propertyPath));
            return it == comp->Properties.end() ? nullptr : &it->second;
        }
    };

    struct PrefabDocument {
        u32 SchemaVersion = 1;
        std::string Name = "New_Prefab";
        std::filesystem::path SourcePath;
        UUID AssetUUID{ 0 };
        UUID BasePrefabUUID{ 0 };
        std::string BasePrefabRef;
        PrefabNode RootNode;
        std::vector<PrefabNode> AddedNodes;
        std::vector<UUID> RemovedNodeUUIDs;
        std::vector<PrefabComponentOverride> ComponentOverrides;
        std::vector<PrefabPropertyOverride> PropertyOverrides;
        bool IsValid = false;

        bool IsVariant() const {
            return static_cast<u64>(BasePrefabUUID) != 0 || !BasePrefabRef.empty();
        }
    };

    class PrefabSerializer {
    public:
        KITE_API static bool IsPrefabFile(const std::filesystem::path& filepath);
        KITE_API static bool IsPrefabSource(std::string_view source);

        KITE_API static PrefabDocument CaptureFromEntity(Entity rootEntity,
                                              PhysicsScene* physicsScene = nullptr,
                                              const SceneSerializerContext* context = nullptr);

        KITE_API static bool Serialize(const std::filesystem::path& filepath,
                              Entity rootEntity,
                              PhysicsScene* physicsScene = nullptr,
                              const SceneSerializerContext* context = nullptr,
                              std::string* outError = nullptr);

        KITE_API static PrefabDocument LoadPrefabDocument(const std::filesystem::path& filepath,
                                                 std::string* outError = nullptr);

        KITE_API static PrefabDocument LoadPrefabDocumentFromString(std::string_view source,
                                                           const std::filesystem::path& sourcePath = {},
                                                           std::string* outError = nullptr);

        KITE_API static std::string SerializeDocumentToString(const PrefabDocument& data,
                                                     std::string* outError = nullptr);

        KITE_API static bool SavePrefabDocument(const std::filesystem::path& filepath,
                                       const PrefabDocument& data,
                                       std::string* outError = nullptr);

        KITE_API static Entity Deserialize(const std::filesystem::path& filepath,
                                  Scene* targetScene,
                                  PhysicsScene* physicsScene = nullptr,
                                  const glm::vec3& spawnPosition = glm::vec3(0.0f),
                                  const SceneSerializerContext* context = nullptr,
                                  std::string* outError = nullptr);

        KITE_API static Entity InstantiateDocument(const PrefabDocument& data,
                                          Scene* targetScene,
                                          PhysicsScene* physicsScene = nullptr,
                                          const glm::vec3& spawnPosition = glm::vec3(0.0f),
                                          const SceneSerializerContext* context = nullptr,
                                          bool preserveAuthoredUUIDs = false,
                                          bool stampPrefabInstance = true,
                                          std::string* outError = nullptr);

        KITE_API static bool CreateEmptyPrefab(const std::filesystem::path& filepath,
                                      const std::string& name = "New_Prefab",
                                      std::string* outError = nullptr);
    };

} // namespace Kite
