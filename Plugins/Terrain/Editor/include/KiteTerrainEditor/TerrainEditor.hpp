#pragma once

#include <KiteTerrain/TerrainComponent.hpp>
#include <Kite/Entity.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Scene.hpp>

namespace Kite::Terrain {

    class TerrainEditor {
    public:
        // Draw Inspector UI for TerrainComponent
        static void DrawInspector(
            Entity entity,
            PhysicsScene* physicsScene,
            Scene* scene = nullptr
        );

        // Rebuild terrain GPU meshes and Jolt physics shape
        static void RebuildTerrain(
            TerrainComponent& tc,
            PhysicsScene* physicsScene,
            Entity entity = {}
        );
    };

} // namespace Kite::Terrain
