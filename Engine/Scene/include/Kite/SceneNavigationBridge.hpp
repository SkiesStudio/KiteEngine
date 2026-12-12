#pragma once
#include <Kite/Export.hpp>
#include <Kite/Navigation/NavGeometryBuilder.hpp>
#include <Kite/Navigation/NavMeshBaker.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/NavigationComponents.hpp>

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Kite {

    class Scene;
    class SceneData;

    struct NavExternalGeometryChunk {
        std::vector<glm::vec3> Vertices;
        std::vector<uint32_t> Indices;
        std::vector<uint32_t> PerTriangleSurfaceTags;
        std::vector<uint8_t> PerTriangleAreaOverrides;
        std::vector<Navigation::NavModifierInput> Modifiers;
    };

    class SceneNavigationBridge {
    public:
        using WalkableProviderFn = std::function<void(
            uint64_t sceneId,
            const glm::vec3& clipMin,
            const glm::vec3& clipMax,
            std::vector<NavExternalGeometryChunk>& outChunks)>;

        KITE_API static bool RegisterWalkableProvider(uint64_t ownerId, uint64_t providerId, WalkableProviderFn fn);
        KITE_API static bool UnregisterWalkableProvider(uint64_t ownerId, uint64_t providerId);
        KITE_API static void UnregisterAllProvidersForOwner(uint64_t ownerId);
        [[nodiscard]] KITE_API static size_t GetRegisteredWalkableProviderCount();

        KITE_API static bool ComputeVolumeWorldBounds(const SceneData& scene,
                                                      entt::entity volumeEntity,
                                                      const NavMeshVolumeComponent& volume,
                                                      glm::vec3& outMin,
                                                      glm::vec3& outMax);

        KITE_API static bool ExtractVolumeGeometry(const Scene& scene,
                                                   entt::entity volumeEntity,
                                                   Navigation::NavGeometryInput& outInput,
                                                   std::string* outError = nullptr);

        KITE_API static bool BakeVolumeSync(Scene& scene,
                                            entt::entity volumeEntity,
                                            std::string* outError = nullptr);

        KITE_API static bool StartAsyncBakeForVolume(Scene& scene,
                                                     entt::entity volumeEntity,
                                                     std::function<void(bool succeeded, const std::string& message)> onComplete = nullptr);

        KITE_API static bool RebuildDirtyVolumeTiles(Scene& scene,
                                                     entt::entity volumeEntity,
                                                     std::string* outError = nullptr);

        KITE_API static uint32_t InvalidateWalkableBounds(Scene& scene,
                                                          const glm::vec3& boundsMin,
                                                          const glm::vec3& boundsMax);

        KITE_API static bool SaveVolumeBakedAsset(const Scene& scene,
                                                  entt::entity volumeEntity,
                                                  const std::filesystem::path& outputPath,
                                                  std::string* outError = nullptr);

        KITE_API static void OnRuntimeStart(Scene& scene);
        KITE_API static void OnRuntimeStop(Scene& scene);
        KITE_API static void TeardownEntity(Scene& scene, entt::entity entity);

        // Fixed-tick simulation & M22 simulation scale hooks (implemented cleanly for M31-C1.2a/b)
        KITE_API static void SyncDynamicObstacles(Scene& scene, float dt);
        KITE_API static void UpdateCrowdAndAgents(Scene& scene, float dt);
        KITE_API static void SyncAgentsFromPhysics(Scene& scene);
        KITE_API static void OnEntityDormancyChanged(Scene& scene, entt::entity entity, bool dormant);
    };

} // namespace Kite
