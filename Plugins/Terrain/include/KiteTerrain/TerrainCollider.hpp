#pragma once

#include <KiteTerrain/TerrainData.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Types.hpp>

#include <array>

namespace Kite::Terrain {

    struct TerrainColliderSettings {
        f32 Friction = 0.85f;
        f32 Restitution = 0.05f;
        u8 LayerIndex = 0;
        bool UseSplatmapMaterials = true;
        std::array<PhysicsMaterial, 4> SplatMaterials;
        std::array<u64, 4> SplatMaterialAssetIDs{ 0, 0, 0, 0 };

        TerrainColliderSettings() {
            static constexpr const char* kDefaultTags[4] = { "Grass", "Dirt", "Gravel", "Rock" };
            for (size_t i = 0; i < 4; ++i) {
                SplatMaterials[i].Name = kDefaultTags[i];
                SplatMaterials[i].SurfaceTag = kDefaultTags[i];
                SplatMaterials[i].Friction = Friction;
                SplatMaterials[i].Restitution = Restitution;
            }
        }
    };

    class TerrainCollider {
    public:
        // Create static Jolt HeightField collision body with splatmap materials and layer
        static BodyID CreateTerrainCollider(
            const TerrainData& terrain,
            PhysicsScene& scene,
            const TerrainColliderSettings& settings
        );

        static BodyID CreateTerrainCollider(
            const TerrainData& terrain,
            PhysicsScene& scene,
            f32 friction = 0.85f,
            f32 restitution = 0.05f,
            u8 layerIndex = 0
        );

        // Update heights or recreate body if necessary
        static BodyID UpdateTerrainCollider(
            BodyID bodyID,
            const TerrainData& terrain,
            PhysicsScene& scene,
            const TerrainColliderSettings& settings
        );

        static BodyID UpdateTerrainCollider(
            BodyID bodyID,
            const TerrainData& terrain,
            PhysicsScene& scene,
            f32 friction = 0.85f,
            f32 restitution = 0.05f,
            u8 layerIndex = 0
        );

        // Remove and destroy body
        static void DestroyTerrainCollider(BodyID bodyID, PhysicsScene& scene);

        // Analytical raycast against terrain heightfield (useful in Editor when physics is stopped)
        static bool RaycastTerrain(
            const glm::vec3& rayOrigin,
            const glm::vec3& rayDir,
            const TerrainData& terrain,
            glm::vec3& outHitPoint,
            f32 maxDistance = 1000.0f,
            f32 stepSize = 0.5f
        );
    };

}
