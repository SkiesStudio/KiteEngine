#include <KiteTerrain/TerrainCollider.hpp>
#include <Kite/KiteJoltMaterial.hpp>
#include <Kite/PhysicsLayers.hpp>
#include <Kite/Log.hpp>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>

#include <algorithm>
#include <vector>

namespace Kite::Terrain {

    namespace {
        JPH::uint8 DominantSplatLayerIndex(const TerrainData& terrain, u32 cellX, u32 cellZ) {
            const glm::vec4 avg = 0.25f * (
                terrain.GetSplatWeight(cellX, cellZ) +
                terrain.GetSplatWeight(cellX + 1u, cellZ) +
                terrain.GetSplatWeight(cellX, cellZ + 1u) +
                terrain.GetSplatWeight(cellX + 1u, cellZ + 1u));
            const float w[4] = { avg.x, avg.y, avg.z, avg.w };
            JPH::uint8 bestIdx = 0;
            float bestVal = w[0];
            for (JPH::uint8 i = 1; i < 4; ++i) {
                if (w[i] > bestVal) {
                    bestVal = w[i];
                    bestIdx = i;
                }
            }
            return (bestVal > 0.0f) ? bestIdx : 0u;
        }

        JPH::PhysicsMaterialList BuildTerrainMaterialList(const TerrainColliderSettings& settings) {
            JPH::PhysicsMaterialList mats;
            if (!settings.UseSplatmapMaterials) {
                mats.emplace_back(
                    KiteJoltMaterial::CreateFrom(settings.SplatMaterials[0], settings.SplatMaterialAssetIDs[0]).GetPtr());
                return mats;
            }
            mats.reserve(4);
            for (size_t i = 0; i < 4; ++i) {
                mats.emplace_back(
                    KiteJoltMaterial::CreateFrom(settings.SplatMaterials[i], settings.SplatMaterialAssetIDs[i]).GetPtr());
            }
            return mats;
        }

        std::vector<JPH::uint8> BuildCellMaterialIndices(const TerrainData& terrain, const TerrainColliderSettings& settings) {
            const u32 cellsX = terrain.GetResolutionX() - 1u;
            const u32 cellsZ = terrain.GetResolutionZ() - 1u;
            std::vector<JPH::uint8> indices(static_cast<size_t>(cellsX) * cellsZ, 0u);
            if (!settings.UseSplatmapMaterials) {
                return indices;
            }
            for (u32 z = 0; z < cellsZ; ++z) {
                for (u32 x = 0; x < cellsX; ++x) {
                    indices[static_cast<size_t>(z) * cellsX + x] = DominantSplatLayerIndex(terrain, x, z);
                }
            }
            return indices;
        }
    } // namespace

    BodyID TerrainCollider::CreateTerrainCollider(
        const TerrainData& terrain,
        PhysicsScene& scene,
        const TerrainColliderSettings& settings
    ) {
        u32 resX = terrain.GetResolutionX();
        u32 resZ = terrain.GetResolutionZ();

        if (resX < 4 || resZ < 4) {
            KITE_ERROR("TerrainCollider: Resolution ({0}x{1}) too small for physics.", resX, resZ);
            return BodyID();
        }

        const auto& heights = terrain.GetHeights();
        const auto& origin = terrain.GetOrigin();
        const JPH::ObjectLayer staticLayer = Layers::Make(false, settings.LayerIndex);
        const JPH::PhysicsMaterialList materialList = BuildTerrainMaterialList(settings);
        const std::vector<JPH::uint8> cellMaterials = BuildCellMaterialIndices(terrain, settings);

        // 1. If grid is square (resX == resZ), use optimal JPH::HeightFieldShape
        if (resX == resZ) {
            JPH::Vec3 joltOffset(origin.x, origin.y, origin.z);
            JPH::Vec3 joltScale(terrain.GetSpacingX(), 1.0f, terrain.GetSpacingZ());

            JPH::HeightFieldShapeSettings hfSettings(
                heights.data(),
                joltOffset,
                joltScale,
                resX,
                cellMaterials.data(),
                materialList
            );
            hfSettings.mBlockSize = 2;
            hfSettings.mBitsPerSample = 8;

            JPH::ShapeSettings::ShapeResult shapeResult = hfSettings.Create();
            if (shapeResult.IsValid()) {
                JPH::ShapeRefC shape = shapeResult.Get();
                JPH::BodyCreationSettings bodySettings(
                    shape,
                    JPH::RVec3::sZero(),
                    JPH::Quat::sIdentity(),
                    JPH::EMotionType::Static,
                    staticLayer
                );
                bodySettings.mFriction = settings.Friction;
                bodySettings.mRestitution = settings.Restitution;

                JPH::BodyID bodyID = scene.GetBodyInterface().CreateAndAddBody(bodySettings, JPH::EActivation::DontActivate);
                return bodyID;
            } else {
                KITE_WARN("TerrainCollider: JPH::HeightFieldShape failed: {0}. Falling back to MeshShape.", shapeResult.GetError().c_str());
            }
        }

        // 2. Fallback to JPH::MeshShape for non-square or irregular terrains
        JPH::VertexList joltVertices;
        joltVertices.reserve(heights.size());
        for (u32 z = 0; z < resZ; ++z) {
            for (u32 x = 0; x < resX; ++x) {
                glm::vec3 wp = terrain.GridToWorld(x, z);
                joltVertices.emplace_back(wp.x, wp.y, wp.z);
            }
        }

        JPH::IndexedTriangleList joltTriangles;
        joltTriangles.reserve((resX - 1) * (resZ - 1) * 2);
        const u32 cellsX = resX - 1u;
        for (u32 z = 0; z < resZ - 1; ++z) {
            for (u32 x = 0; x < resX - 1; ++x) {
                u32 i00 = z * resX + x;
                u32 i10 = z * resX + (x + 1);
                u32 i01 = (z + 1) * resX + x;
                u32 i11 = (z + 1) * resX + (x + 1);
                const JPH::uint32 matIdx = cellMaterials[static_cast<size_t>(z) * cellsX + x];

                joltTriangles.emplace_back(i00, i01, i10, matIdx);
                joltTriangles.emplace_back(i10, i01, i11, matIdx);
            }
        }

        JPH::MeshShapeSettings meshShapeSettings(joltVertices, joltTriangles, materialList);
        JPH::ShapeSettings::ShapeResult shapeResult = meshShapeSettings.Create();

        if (shapeResult.IsValid()) {
            JPH::ShapeRefC shape = shapeResult.Get();
            JPH::BodyCreationSettings bodySettings(
                shape,
                JPH::RVec3::sZero(),
                JPH::Quat::sIdentity(),
                JPH::EMotionType::Static,
                staticLayer
            );
            bodySettings.mFriction = settings.Friction;
            bodySettings.mRestitution = settings.Restitution;

            JPH::BodyID bodyID = scene.GetBodyInterface().CreateAndAddBody(bodySettings, JPH::EActivation::DontActivate);
            return bodyID;
        }

        KITE_ERROR("TerrainCollider: Failed to create collision shape: {0}", shapeResult.GetError().c_str());
        return BodyID();
    }

    BodyID TerrainCollider::CreateTerrainCollider(
        const TerrainData& terrain,
        PhysicsScene& scene,
        f32 friction,
        f32 restitution,
        u8 layerIndex
    ) {
        TerrainColliderSettings settings;
        settings.Friction = friction;
        settings.Restitution = restitution;
        settings.LayerIndex = layerIndex;
        for (auto& mat : settings.SplatMaterials) {
            mat.Friction = friction;
            mat.Restitution = restitution;
        }
        return CreateTerrainCollider(terrain, scene, settings);
    }

    BodyID TerrainCollider::UpdateTerrainCollider(
        BodyID bodyID,
        const TerrainData& terrain,
        PhysicsScene& scene,
        const TerrainColliderSettings& settings
    ) {
        DestroyTerrainCollider(bodyID, scene);
        return CreateTerrainCollider(terrain, scene, settings);
    }

    BodyID TerrainCollider::UpdateTerrainCollider(
        BodyID bodyID,
        const TerrainData& terrain,
        PhysicsScene& scene,
        f32 friction,
        f32 restitution,
        u8 layerIndex
    ) {
        TerrainColliderSettings settings;
        settings.Friction = friction;
        settings.Restitution = restitution;
        settings.LayerIndex = layerIndex;
        for (auto& mat : settings.SplatMaterials) {
            mat.Friction = friction;
            mat.Restitution = restitution;
        }
        return UpdateTerrainCollider(bodyID, terrain, scene, settings);
    }

    void TerrainCollider::DestroyTerrainCollider(BodyID bodyID, PhysicsScene& scene) {
        if (!bodyID.IsInvalid() && scene.IsBodyValid(bodyID)) {
            scene.GetBodyInterface().RemoveBody(bodyID);
            scene.GetBodyInterface().DestroyBody(bodyID);
        }
    }

    bool TerrainCollider::RaycastTerrain(
        const glm::vec3& rayOrigin,
        const glm::vec3& rayDir,
        const TerrainData& terrain,
        glm::vec3& outHitPoint,
        f32 maxDistance,
        f32 stepSize
    ) {
        if (glm::dot(rayDir, rayDir) < 0.0001f) {
            return false;
        }

        glm::vec3 dir = glm::normalize(rayDir);
        f32 t = 0.0f;
        f32 prevT = 0.0f;
        bool wasAbove = true;

        glm::vec3 p = rayOrigin;
        f32 terrainH = terrain.SampleHeight(p.x, p.z);
        if (p.y <= terrainH) {
            outHitPoint = p;
            return true;
        }

        while (t < maxDistance) {
            t += stepSize;
            p = rayOrigin + dir * t;

            // Check if point is roughly within terrain bounds
            f32 gx = 0.0f, gz = 0.0f;
            terrain.WorldToGrid(p.x, p.z, gx, gz);
            terrainH = terrain.SampleHeight(p.x, p.z);

            if (p.y <= terrainH) {
                // Crossed beneath the surface -> refine with bisection
                f32 tLow = prevT;
                f32 tHigh = t;

                for (int iter = 0; iter < 12; ++iter) {
                    f32 tMid = (tLow + tHigh) * 0.5f;
                    glm::vec3 pMid = rayOrigin + dir * tMid;
                    f32 hMid = terrain.SampleHeight(pMid.x, pMid.z);

                    if (pMid.y <= hMid) {
                        tHigh = tMid;
                    } else {
                        tLow = tMid;
                    }
                }

                f32 finalT = (tLow + tHigh) * 0.5f;
                outHitPoint = rayOrigin + dir * finalT;
                return true;
            }

            prevT = t;
        }

        return false;
    }

}
