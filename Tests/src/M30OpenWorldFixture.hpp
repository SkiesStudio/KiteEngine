#pragma once

#include "M30BenchmarkFixtures.hpp"

#include <Kite/NavigationComponents.hpp>
#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/WindComponents.hpp>
#include <Kite/WindField.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Kite::M30Bench {

    inline float SampleOpenWorldTerrainHeight(float x, float z) noexcept {
        return 0.65f * std::sin(x * 0.14f) * std::cos(z * 0.14f) +
               0.25f * std::sin(x * 0.35f + z * 0.25f);
    }

    inline std::shared_ptr<RHI::RHIMesh> BuildHeightfieldTerrainMesh(uint32_t gridN = 48u,
                                                                     float extentMeters = 64.0f) {
        const uint32_t stride = gridN + 1u;
        std::vector<RHI::RHIVertex3D> verts(static_cast<size_t>(stride) * stride);
        std::vector<uint32_t> indices;
        indices.reserve(static_cast<size_t>(gridN) * gridN * 6ull);

        const float half = extentMeters * 0.5f;
        for (uint32_t z = 0; z <= gridN; ++z) {
            const float v = static_cast<float>(z) / static_cast<float>(gridN);
            const float wz = v * extentMeters - half;
            for (uint32_t x = 0; x <= gridN; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(gridN);
                const float wx = u * extentMeters - half;
                const float wy = SampleOpenWorldTerrainHeight(wx, wz);

                const float eps = 0.25f;
                const float hx = SampleOpenWorldTerrainHeight(wx + eps, wz) - SampleOpenWorldTerrainHeight(wx - eps, wz);
                const float hz = SampleOpenWorldTerrainHeight(wx, wz + eps) - SampleOpenWorldTerrainHeight(wx, wz - eps);
                const glm::vec3 n = glm::normalize(glm::vec3{ -hx / (2.0f * eps), 1.0f, -hz / (2.0f * eps) });

                const size_t idx = static_cast<size_t>(z) * stride + x;
                verts[idx].Position = { wx, wy, wz };
                verts[idx].Normal = n;
                verts[idx].TexCoord = { u * 16.0f, v * 16.0f };
                verts[idx].Color = { 0.34f, 0.46f, 0.28f, 1.0f };
            }
        }
        for (uint32_t z = 0; z < gridN; ++z) {
            for (uint32_t x = 0; x < gridN; ++x) {
                const uint32_t i00 = z * stride + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + stride;
                const uint32_t i11 = i01 + 1u;
                indices.push_back(i00); indices.push_back(i01); indices.push_back(i10);
                indices.push_back(i10); indices.push_back(i01); indices.push_back(i11);
            }
        }
        auto mesh = std::make_shared<RHI::RHIMesh>();
        if (!mesh->Init(verts, indices, "M30_OpenWorldTerrain")) {
            return nullptr;
        }
        return mesh;
    }

    inline std::shared_ptr<RHI::RHIMesh> BuildSplineRoadRibbonMesh(uint32_t segments = 32u,
                                                                   float halfWidth = 1.6f) {
        std::vector<RHI::RHIVertex3D> verts((static_cast<size_t>(segments) + 1u) * 2u);
        std::vector<uint32_t> indices;
        indices.reserve(static_cast<size_t>(segments) * 6ull);
        for (uint32_t i = 0; i <= segments; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(segments);
            const float wz = (t - 0.5f) * 48.0f;
            const float wx = 4.0f * std::sin(wz * 0.12f);
            const float wy = SampleOpenWorldTerrainHeight(wx, wz) + 0.08f;
            const size_t base = static_cast<size_t>(i) * 2u;
            verts[base + 0u].Position = { wx - halfWidth, wy, wz };
            verts[base + 1u].Position = { wx + halfWidth, wy, wz };
            for (size_t k = 0; k < 2u; ++k) {
                verts[base + k].Normal = { 0.0f, 1.0f, 0.0f };
                verts[base + k].TexCoord = { static_cast<float>(k), t * 12.0f };
                verts[base + k].Color = { 0.25f, 0.24f, 0.23f, 1.0f };
            }
        }
        for (uint32_t i = 0; i < segments; ++i) {
            const uint32_t b0 = i * 2u;
            const uint32_t b1 = b0 + 2u;
            indices.push_back(b0); indices.push_back(b1); indices.push_back(b0 + 1u);
            indices.push_back(b0 + 1u); indices.push_back(b1); indices.push_back(b1 + 1u);
        }
        auto mesh = std::make_shared<RHI::RHIMesh>();
        if (!mesh->Init(verts, indices, "M30_SplineRoadRibbon")) {
            return nullptr;
        }
        return mesh;
    }

    inline std::shared_ptr<RHI::RHIMesh> BuildWaterRibbonMesh(uint32_t segments = 24u,
                                                              float halfWidth = 2.4f) {
        std::vector<RHI::RHIVertex3D> verts((static_cast<size_t>(segments) + 1u) * 2u);
        std::vector<uint32_t> indices;
        indices.reserve(static_cast<size_t>(segments) * 6ull);
        for (uint32_t i = 0; i <= segments; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(segments);
            const float wx = (t - 0.5f) * 48.0f;
            const float wz = -8.0f + 2.5f * std::cos(wx * 0.14f);
            const float wy = -0.10f;
            const size_t base = static_cast<size_t>(i) * 2u;
            verts[base + 0u].Position = { wx, wy, wz - halfWidth };
            verts[base + 1u].Position = { wx, wy, wz + halfWidth };
            for (size_t k = 0; k < 2u; ++k) {
                verts[base + k].Normal = { 0.0f, 1.0f, 0.0f };
                verts[base + k].TexCoord = { t * 10.0f, static_cast<float>(k) };
                verts[base + k].Color = { 0.14f, 0.42f, 0.62f, 0.90f };
            }
        }
        for (uint32_t i = 0; i < segments; ++i) {
            const uint32_t b0 = i * 2u;
            const uint32_t b1 = b0 + 2u;
            indices.push_back(b0); indices.push_back(b0 + 1u); indices.push_back(b1);
            indices.push_back(b0 + 1u); indices.push_back(b1 + 1u); indices.push_back(b1);
        }
        auto mesh = std::make_shared<RHI::RHIMesh>();
        if (!mesh->Init(verts, indices, "M30_WaterRibbon")) {
            return nullptr;
        }
        return mesh;
    }

    inline std::shared_ptr<RHI::RHIMesh> BuildFoliageBladeMesh() {
        std::vector<RHI::RHIVertex3D> verts(3);
        verts[0].Position = { -0.14f, 0.0f, 0.0f };
        verts[1].Position = {  0.14f, 0.0f, 0.0f };
        verts[2].Position = {  0.00f, 0.95f, 0.06f };
        for (auto& v : verts) {
            v.Normal = { 0.0f, 0.4f, 0.9165f };
            v.Color = { 0.26f, 0.62f, 0.22f, 1.0f };
        }
        auto mesh = std::make_shared<RHI::RHIMesh>();
        if (!mesh->Init(verts, { 0u, 1u, 2u }, "M30_FoliageBlade")) {
            return nullptr;
        }
        return mesh;
    }

    struct OpenWorldFixtureState {
        std::unique_ptr<Scene> WorldScene;
        WindField Wind;
        std::shared_ptr<RHI::RHIMesh> TerrainMesh;
        std::shared_ptr<RHI::RHIMesh> RoadMesh;
        std::shared_ptr<RHI::RHIMesh> WaterMesh;
        std::shared_ptr<RHI::RHIMesh> FoliageMesh;
        RenderInstancedBatch FoliageBatch;
        std::vector<entt::entity> NavAgents;
        std::vector<entt::entity> StreamingChunkBoxes;
        double SimTimeSeconds = 0.0;

        bool Init(uint32_t foliageInstances = 1024u, uint32_t agentCount = 12u) {
            Shutdown();
            WorldScene = std::make_unique<Scene>();
            SimTimeSeconds = 0.0;

            TerrainMesh = BuildHeightfieldTerrainMesh(48u, 64.0f);
            RoadMesh = BuildSplineRoadRibbonMesh(32u, 1.6f);
            WaterMesh = BuildWaterRibbonMesh(24u, 2.4f);
            FoliageMesh = BuildFoliageBladeMesh();
            auto chunkBox = BuildBoxMesh("M30_StreamingChunkMarker");
            if (!TerrainMesh || !RoadMesh || !WaterMesh || !FoliageMesh || !chunkBox) {
                return false;
            }

            // Materials
            RHI::RHIMaterialDesc terrainMd{};
            terrainMd.Name = "M30_OWTerrainMat";
            terrainMd.ShadingModel = RHI::RHIShadingModel::TerrainSplat;
            terrainMd.BaseColor = { 0.34f, 0.48f, 0.26f, 1.0f };
            terrainMd.Roughness = 0.85f;
            auto terrainMat = std::make_shared<RHI::RHIMaterial>(terrainMd);

            RHI::RHIMaterialDesc roadMd{};
            roadMd.Name = "M30_OWRoadMat";
            roadMd.ShadingModel = RHI::RHIShadingModel::SolidColor;
            roadMd.BaseColor = { 0.28f, 0.27f, 0.25f, 1.0f };
            roadMd.Roughness = 0.82f;
            auto roadMat = std::make_shared<RHI::RHIMaterial>(roadMd);

            RHI::RHIMaterialDesc waterMd{};
            waterMd.Name = "M30_OWWaterMat";
            waterMd.ShadingModel = RHI::RHIShadingModel::SolidColor;
            waterMd.BaseColor = { 0.14f, 0.44f, 0.66f, 1.0f };
            waterMd.Roughness = 0.12f;
            waterMd.Metallic = 0.10f;
            auto waterMat = std::make_shared<RHI::RHIMaterial>(waterMd);

            // Terrain + Road + Water entities
            {
                Entity eTerrain = WorldScene->CreateEntity("OW_Terrain");
                auto& mc = WorldScene->GetRegistry().emplace<MeshInstance3D>(static_cast<entt::entity>(eTerrain));
                mc.RHIMeshAsset = TerrainMesh;
                mc.RHIMaterialAsset = terrainMat;
            }
            {
                Entity eRoad = WorldScene->CreateEntity("OW_SplineRoad");
                auto& mc = WorldScene->GetRegistry().emplace<MeshInstance3D>(static_cast<entt::entity>(eRoad));
                mc.RHIMeshAsset = RoadMesh;
                mc.RHIMaterialAsset = roadMat;
            }
            {
                Entity eWater = WorldScene->CreateEntity("OW_WaterRibbon");
                auto& mc = WorldScene->GetRegistry().emplace<MeshInstance3D>(static_cast<entt::entity>(eWater));
                mc.RHIMeshAsset = WaterMesh;
                mc.RHIMaterialAsset = waterMat;
            }

            // Streaming chunk prop markers (M34 churn representation)
            StreamingChunkBoxes.clear();
            for (uint32_t c = 0; c < 16u; ++c) {
                Entity eChunk = WorldScene->CreateEntity("OW_ChunkLandmark_" + std::to_string(c));
                const entt::entity ent = static_cast<entt::entity>(eChunk);
                auto& mc = WorldScene->GetRegistry().emplace<MeshInstance3D>(ent);
                mc.RHIMeshAsset = chunkBox;
                mc.RHIMaterialAsset = roadMat;
                const float wx = (static_cast<float>(c % 4u) - 1.5f) * 11.0f;
                const float wz = (static_cast<float>(c / 4u) - 1.5f) * 11.0f;
                auto& tr = WorldScene->GetRegistry().get<TransformComponent>(ent);
                tr.Translation = { wx, SampleOpenWorldTerrainHeight(wx, wz) + 0.6f, wz };
                tr.Scale = { 0.9f, 1.2f, 0.9f };
                WorldScene->MarkTransformDirty(ent);
                StreamingChunkBoxes.push_back(ent);
            }

            // M32 Wind
            {
                Entity eGlobalWind = WorldScene->CreateEntity("OW_GlobalWind");
                auto& gw = WorldScene->GetRegistry().emplace<GlobalWindComponent>(static_cast<entt::entity>(eGlobalWind));
                gw.Direction = { 0.8f, 0.0f, 0.6f };
                gw.BaseSpeed = 4.5f;
                gw.GustStrength = 2.5f;
                gw.Enabled = true;

                Entity eZone = WorldScene->CreateEntity("OW_WindZone");
                const entt::entity zEnt = static_cast<entt::entity>(eZone);
                auto& wz = WorldScene->GetRegistry().emplace<WindZoneComponent>(zEnt);
                wz.Strength = 7.0f;
                wz.Radius = 14.0f;
                wz.Enabled = true;
                WorldScene->GetRegistry().get<TransformComponent>(zEnt).Translation = { 0.0f, 1.0f, 0.0f };
                WorldScene->MarkTransformDirty(zEnt);
            }

            // Sun + Fill Lights
            {
                Entity eSun = WorldScene->CreateEntity("OW_Sun");
                const entt::entity ent = static_cast<entt::entity>(eSun);
                auto& dl = WorldScene->GetRegistry().emplace<DirectionalLightComponent>(ent);
                dl.Intensity = 3.1f;
                dl.CastShadows = true;
                WorldScene->GetRegistry().get<TransformComponent>(ent).Rotation =
                    glm::quat(glm::radians(glm::vec3{ -42.0f, 38.0f, 0.0f }));
                WorldScene->MarkTransformDirty(ent);
            }

            // M31 NavMeshVolume + Crowd Agents
            entt::entity navVolEnt = entt::null;
            {
                Entity eVol = WorldScene->CreateEntity("OW_NavVolume");
                navVolEnt = static_cast<entt::entity>(eVol);
                auto& vol = WorldScene->GetRegistry().emplace<NavMeshVolumeComponent>(navVolEnt);
                vol.HalfExtents = { 28.0f, 6.0f, 28.0f };
                vol.GeometrySourceMask = NavGeoSource_Meshes;
            }

            NavAgents.clear();
            for (uint32_t a = 0; a < agentCount; ++a) {
                Entity eAgent = WorldScene->CreateEntity("OW_NavAgent_" + std::to_string(a));
                const entt::entity ent = static_cast<entt::entity>(eAgent);
                auto& ag = WorldScene->GetRegistry().emplace<NavAgentComponent>(ent);
                ag.DriveMode = static_cast<uint32_t>(NavAgentDriveMode::TransformOnly);
                ag.Speed = 3.2f;
                const float ang = static_cast<float>(a) * 6.2831853f / static_cast<float>(std::max(1u, agentCount));
                const float ax = std::cos(ang) * 8.0f;
                const float az = std::sin(ang) * 8.0f;
                WorldScene->GetRegistry().get<TransformComponent>(ent).Translation = {
                    ax, SampleOpenWorldTerrainHeight(ax, az) + 0.1f, az
                };
                WorldScene->MarkTransformDirty(ent);
                ag.HasDestination = true;
                ag.Destination = { -ax, SampleOpenWorldTerrainHeight(-ax, -az) + 0.1f, -az };
                NavAgents.push_back(ent);
            }

            WorldScene->UpdateWorldTransforms();
            std::string navErr;
            (void)SceneNavigationBridge::BakeVolumeSync(*WorldScene, navVolEnt, &navErr);
            SceneNavigationBridge::OnRuntimeStart(*WorldScene);

            // M35 Dense Instanced Foliage Batch
            auto instances = std::make_shared<std::vector<RenderFoliageInstancePOD>>();
            instances->reserve(foliageInstances);
            const uint32_t side = static_cast<uint32_t>(std::ceil(std::sqrt(static_cast<double>(std::max(1u, foliageInstances)))));
            for (uint32_t i = 0; i < foliageInstances; ++i) {
                const uint32_t gx = i % side;
                const uint32_t gz = i / side;
                const float fx = (static_cast<float>(gx) / static_cast<float>(std::max(1u, side - 1u)) - 0.5f) * 44.0f;
                const float fz = (static_cast<float>(gz) / static_cast<float>(std::max(1u, side - 1u)) - 0.5f) * 44.0f;
                const float fy = SampleOpenWorldTerrainHeight(fx, fz);
                const float scale = 0.85f + 0.35f * static_cast<float>((i * 37u) % 10u) * 0.1f;

                RenderFoliageInstancePOD pod{};
                pod.TransformRow0[0] = scale; pod.TransformRow0[3] = fx;
                pod.TransformRow1[1] = scale; pod.TransformRow1[3] = fy;
                pod.TransformRow2[2] = scale; pod.TransformRow2[3] = fz;
                pod.Seed = i + 1u;
                pod.GroundColorTintRGBA8 = 0xFF4A9B3Cu;
                pod.ScaleBias = scale;
                pod.DensityAndMaskFlags = 0x1u;
                instances->push_back(pod);
            }

            FoliageBatch = {};
            FoliageBatch.OwnerId = 1ull;
            FoliageBatch.BatchId = 100ull;
            FoliageBatch.ContentRevision = 1ull;
            FoliageBatch.BoundsMin = { -24.0f, -2.0f, -24.0f };
            FoliageBatch.BoundsMax = {  24.0f,  4.0f,  24.0f };
            FoliageBatch.CullDistance = 120.0f;
            FoliageBatch.ScaleToZeroStart = 95.0f;
            FoliageBatch.SpeciesId = "M30_MeadowGrass";
            FoliageBatch.Material.PatternMode = 3; // SolidColor
            FoliageBatch.Material.AlbedoColor = { 0.25f, 0.58f, 0.22f, 1.0f };
            FoliageBatch.Material.Roughness = 0.72f;
            FoliageBatch.NativeMesh = FoliageMesh;
            FoliageBatch.LODCount = 1u;
            FoliageBatch.Instances = std::move(instances);
            return true;
        }

        void StepFixedTick(uint32_t tickIndex, float dt, RenderWorld& outWorld) {
            SimTimeSeconds += static_cast<double>(dt);

            // 1. M31 Navigation Crowd tick
            SceneNavigationBridge::UpdateCrowdAndAgents(*WorldScene, dt);

            // 2. M34 Streaming chunk landmark gentle bobbing / dirty transform update
            for (size_t i = 0; i < std::min<size_t>(4u, StreamingChunkBoxes.size()); ++i) {
                const entt::entity ent = StreamingChunkBoxes[i];
                auto& tr = WorldScene->GetRegistry().get<TransformComponent>(ent);
                const float baseH = SampleOpenWorldTerrainHeight(tr.Translation.x, tr.Translation.z);
                tr.Translation.y = baseH + 0.6f + 0.12f * std::sin(static_cast<float>(SimTimeSeconds * 1.8) + static_cast<float>(i));
                WorldScene->MarkTransformDirty(ent);
            }

            // 3. M32 Wind deterministic sample
            Wind.SyncFromScene(*WorldScene);
            const WindSample wSample = Wind.Sample({ 0.0f, 1.0f, 0.0f }, SimTimeSeconds);

            WorldScene->UpdateWorldTransforms();
            ExtractRenderWorldInto(*WorldScene, outWorld, {});

            // 4. M35 Instanced Foliage + Dynamic Foliage Bend Stamps pushed onto RenderWorld
            outWorld.Wind.GlobalDirAndSpeed = { wSample.Direction.x, wSample.Direction.y, wSample.Direction.z, wSample.Speed };
            outWorld.Wind.WindSimTime = static_cast<float>(SimTimeSeconds);
            outWorld.Wind.Enabled = 1u;
            outWorld.InstancedBatches.push_back(FoliageBatch);

            RenderFoliageBendStamp stamp{};
            stamp.OwnerId = 1ull;
            stamp.StampId = 1ull;
            const float stampZ = std::fmod(static_cast<float>(tickIndex) * 0.35f, 24.0f) - 12.0f;
            stamp.Position = { 4.0f * std::sin(stampZ * 0.12f), SampleOpenWorldTerrainHeight(0.0f, stampZ), stampZ };
            stamp.Radius = 2.2f;
            stamp.Velocity = { 0.0f, 0.0f, 3.5f };
            stamp.Strength = 1.0f;
            outWorld.FoliageBendStamps.push_back(stamp);
        }

        void Shutdown() {
            if (WorldScene) {
                SceneNavigationBridge::OnRuntimeStop(*WorldScene);
                WorldScene.reset();
            }
            TerrainMesh.reset();
            RoadMesh.reset();
            WaterMesh.reset();
            FoliageMesh.reset();
            FoliageBatch = {};
            NavAgents.clear();
            StreamingChunkBoxes.clear();
        }
    };

} // namespace Kite::M30Bench
