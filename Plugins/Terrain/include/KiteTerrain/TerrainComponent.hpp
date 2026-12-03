#pragma once

#include <KiteTerrain/TerrainData.hpp>
#include <KiteTerrain/TerrainChunk.hpp>
#include <KiteTerrain/TerrainSculptTypes.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/UUID.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <array>
#include <memory>
#include <string>
#include <vector>

namespace Kite::Terrain {

    struct TerrainComponent {
        TerrainData Data;
        std::string DataFilePath;
        std::vector<TerrainChunk> Chunks;
        std::shared_ptr<RHI::RHIMesh> CombinedMesh;
        BodyID PhysicsBodyID;

        bool UseChunkedLOD = false;
        u32 ChunkSize = 32;
        bool GeneratePhysics = true;
        f32 Friction = 0.85f;
        f32 Restitution = 0.05f;
        u8 CollisionLayerIndex = 0;
        std::string PhysicsMaterialPath;
        UUID PhysicsMaterialAsset{ 0 };
        std::array<std::string, 4> SplatSurfaceTags{ "Grass", "Dirt", "Gravel", "Rock" };
        std::array<std::string, 4> SplatPhysicsMaterialPaths;
        std::array<UUID, 4> SplatPhysicsMaterialAssets{ UUID(0), UUID(0), UUID(0), UUID(0) };

        SculptSettings Sculpt;
        bool SculptingActive = false;

        TerrainComponent(u32 resX = 128, u32 resZ = 128, f32 spacingX = 1.0f, f32 spacingZ = 1.0f)
            : Data(resX, resZ, spacingX, spacingZ) {}
        TerrainComponent(int resX, int resZ, f32 spacingX = 1.0f, f32 spacingZ = 1.0f)
            : Data(static_cast<u32>(resX), static_cast<u32>(resZ), spacingX, spacingZ) {}
    };

} // namespace Kite::Terrain
