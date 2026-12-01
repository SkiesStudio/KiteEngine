#pragma once

#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Scene.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PrefabSerializer.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kite {

    static constexpr u32 MaxPrefabInheritanceDepth = 16;

    enum class PrefabCompositionStatus : u8 {
        Ok = 0,
        InvalidDocument,
        MissingBasePrefab,
        MissingNestedPrefab,
        InheritanceCycle,
        MaxDepthExceeded
    };

    struct ComposedPrefabResult {
        PrefabCompositionStatus Status = PrefabCompositionStatus::InvalidDocument;
        std::string ErrorMessage;
        PrefabDocument ComposedDocument;
        std::vector<UUID> InheritanceChainUUIDs;
        std::vector<std::filesystem::path> InheritanceChainPaths;
        std::vector<PrefabUnresolvedOverride> UnresolvedOverrides;

        bool IsOk() const {
            return Status == PrefabCompositionStatus::Ok && ComposedDocument.IsValid;
        }
    };

    class PrefabComposer {
    public:
        static bool ComposeDocument(const PrefabDocument& leafDoc, ComposedPrefabResult& outResult);

        static bool ComposeFromFile(const std::filesystem::path& filepath, ComposedPrefabResult& outResult);

        static PrefabDocument CreateVariantDocument(const std::filesystem::path& basePrefabPath,
                                                    const std::string& variantName,
                                                    std::string* outError = nullptr);

        static Entity InstantiatePrefab(const std::filesystem::path& filepath,
                                        Scene* targetScene,
                                        PhysicsScene* physicsScene = nullptr,
                                        const glm::vec3& spawnPosition = glm::vec3(0.0f),
                                        const SceneSerializerContext* context = nullptr,
                                        ComposedPrefabResult* outComposition = nullptr,
                                        std::string* outError = nullptr);

        static Entity FindPrefabInstanceRoot(Entity entity);

        static void CollectPrefabInstanceMembers(Entity rootEntity, std::vector<Entity>& outMembers);

        static bool ComputeInstanceDelta(Entity rootEntity,
                                         PrefabInstanceComponent& outDelta,
                                         PhysicsScene* physicsScene = nullptr,
                                         const SceneSerializerContext* context = nullptr,
                                         std::string* outError = nullptr);

        static bool ExpandScenePrefabInstance(
            Entity rootEntity,
            SceneData* targetSceneData,
            PhysicsScene* physicsScene = nullptr,
            const SceneSerializerContext* context = nullptr,
            const std::filesystem::path& sceneOwnerPath = {},
            bool createPhysicsBodies = false,
            std::vector<std::pair<Entity, std::vector<Entity>>>* outAuthoredChildOrder = nullptr,
            std::string* outError = nullptr);

        static bool RevertProperty(Entity targetEntity,
                                   std::string_view componentName,
                                   std::string_view propertyPath,
                                   PhysicsScene* physicsScene = nullptr,
                                   const SceneSerializerContext* context = nullptr,
                                   std::string* outError = nullptr);

        static bool RevertComponent(Entity targetEntity,
                                    std::string_view componentName,
                                    PhysicsScene* physicsScene = nullptr,
                                    const SceneSerializerContext* context = nullptr,
                                    std::string* outError = nullptr);

        static bool RevertAllOverrides(Entity rootEntity,
                                       PhysicsScene* physicsScene = nullptr,
                                       const SceneSerializerContext* context = nullptr,
                                       bool preserveRootTransform = true,
                                       std::string* outError = nullptr);

        static bool ApplyOverridesToBase(Entity rootEntity,
                                         PhysicsScene* physicsScene = nullptr,
                                         const SceneSerializerContext* context = nullptr,
                                         bool applyRootTransform = false,
                                         std::string* outError = nullptr);

        static bool UnpackPrefab(Entity rootEntity, bool recursive = true);

        static bool ClearUnresolvedOverride(Entity rootEntity, size_t index);
        static bool ClearAllUnresolvedOverrides(Entity rootEntity);

        static bool IsEntityRefProperty(std::string_view componentName, std::string_view propertyPath);
    };

} // namespace Kite
