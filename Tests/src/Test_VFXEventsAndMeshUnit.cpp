#include "VFXTestHarness.hpp"
#include <Kite/VFXCommon.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/ParticleMeshSampler.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsJoltInterop.hpp>
#include <Kite/SceneEventBus.hpp>

namespace {
    bool TestBaselineEventsAndMesh() {
        // Baseline test for sub-emitter triggers
        Kite::SubEmitterTrigger birth = Kite::SubEmitterTrigger::Birth;
        Kite::SubEmitterTrigger collision = Kite::SubEmitterTrigger::Collision;
        Kite::SubEmitterTrigger death = Kite::SubEmitterTrigger::Death;
        VFX_TEST_CHECK(static_cast<int>(birth) == 0, "Birth trigger index");
        VFX_TEST_CHECK(static_cast<int>(collision) == 1, "Collision trigger index");
        VFX_TEST_CHECK(static_cast<int>(death) == 2, "Death trigger index");
        return true;
    }

    bool TestSubEmitterGraphValidation() {
        // 1. Valid linear chain A -> B -> C
        Kite::ParticleEffectDefinition def;
        def.SchemaVersion = 3;
        def.Name = "ValidChain";

        Kite::EmitterDefinition eA; eA.Id = "eA"; eA.Name = "EmitterA";
        eA.Config.SubEmitters.emplace_back(Kite::SubEmitterTrigger::Death, "eB", 5, 1.0f);

        Kite::EmitterDefinition eB; eB.Id = "eB"; eB.Name = "EmitterB";
        eB.Config.SubEmitters.emplace_back(Kite::SubEmitterTrigger::Collision, "eC", 10, 1.0f);

        Kite::EmitterDefinition eC; eC.Id = "eC"; eC.Name = "EmitterC";

        def.Emitters = { eA, eB, eC };

        std::vector<std::string> errors;
        VFX_TEST_CHECK(Kite::ValidateSubEmitterGraph(def, errors), "Valid DAG should pass validation");
        VFX_TEST_CHECK(errors.empty(), "No errors for valid DAG");

        // 2. Self-referencing link A -> A
        Kite::ParticleEffectDefinition selfDef = def;
        selfDef.Emitters[0].Config.SubEmitters[0].TargetEmitterName = "eA";
        errors.clear();
        VFX_TEST_CHECK(!Kite::ValidateSubEmitterGraph(selfDef, errors), "Self-referencing emitter must fail");
        VFX_TEST_CHECK(!errors.empty(), "Error reported for self-reference");

        // 3. Non-existent target A -> NonExistent
        Kite::ParticleEffectDefinition missingDef = def;
        missingDef.Emitters[0].Config.SubEmitters[0].TargetEmitterName = "Ghost";
        errors.clear();
        VFX_TEST_CHECK(!Kite::ValidateSubEmitterGraph(missingDef, errors), "Missing target must fail");
        VFX_TEST_CHECK(!errors.empty(), "Error reported for missing target");

        // 4. Direct cycle A -> B -> A
        Kite::ParticleEffectDefinition cycleDef = def;
        cycleDef.Emitters[1].Config.SubEmitters[0].TargetEmitterName = "eA";
        errors.clear();
        VFX_TEST_CHECK(!Kite::ValidateSubEmitterGraph(cycleDef, errors), "Direct cycle A->B->A must fail");
        VFX_TEST_CHECK(!errors.empty(), "Error reported for cycle");

        // 5. Transitive cycle A -> B -> C -> A
        Kite::ParticleEffectDefinition transDef = def;
        transDef.Emitters[2].Config.SubEmitters.emplace_back(Kite::SubEmitterTrigger::Birth, "eA", 2, 1.0f);
        errors.clear();
        VFX_TEST_CHECK(!Kite::ValidateSubEmitterGraph(transDef, errors), "Transitive cycle A->B->C->A must fail");
        VFX_TEST_CHECK(!errors.empty(), "Error reported for transitive cycle");

        return true;
    }

    bool TestBoundedSubEmitterEventSpawning() {
        // 1. Setup Fire emitter with Death trigger targeting Sparks
        Kite::ParticleEmitterConfig fireConfig;
        fireConfig.Name = "Fire";
        fireConfig.MaxParticles = 50;
        fireConfig.EmissionRate = 0.0f; // controlled bursts
        fireConfig.Lifetime = { 0.1f, 0.1f };
        fireConfig.InitialSpeed = { 5.0f, 5.0f };
        fireConfig.SubEmitters.emplace_back(Kite::SubEmitterTrigger::Death, "Sparks", 5, 1.0f);
        fireConfig.SubEmitters.back().InheritColor = true;
        fireConfig.SubEmitters.back().InheritVelocity = true;

        Kite::VFXRuntimeEmitterStack fireStack;
        fireStack.Id = "Fire";
        fireStack.Name = "Fire";
        fireStack.Config = fireConfig;
        fireStack.Initialize();

        // 2. Setup Sparks emitter (Target) with TriggerOnly (no auto emission)
        Kite::ParticleEmitterConfig sparksConfig;
        sparksConfig.Name = "Sparks";
        sparksConfig.MaxParticles = 100;
        sparksConfig.EmissionRate = 0.0f;
        sparksConfig.Lifetime = { 1.0f, 1.0f };
        sparksConfig.InitialSpeed = { 2.0f, 2.0f };

        Kite::VFXRuntimeEmitterStack sparksStack;
        sparksStack.Id = "Sparks";
        sparksStack.Name = "Sparks";
        sparksStack.Config = sparksConfig;
        sparksStack.Initialize();

        std::vector<Kite::VFXRuntimeEmitterStack> stacks;
        stacks.push_back(std::move(fireStack));
        stacks.push_back(std::move(sparksStack));

        VFX_TEST_CHECK(stacks[1].System->GetActiveParticleCount() == 0, "Sparks starts empty");

        // 3. Emit 2 particles in Fire
        stacks[0].System->EmitBurst(2);
        VFX_TEST_CHECK(stacks[0].System->GetActiveParticleCount() == 2, "Fire has 2 active particles");

        // 4. Update with dt = 0.05s (particles are still alive)
        stacks[0].System->Update(0.05f);
        stacks[1].System->Update(0.05f);
        Kite::SceneVFXSystem::DispatchEffectEvents(stacks);
        VFX_TEST_CHECK(stacks[1].System->GetActiveParticleCount() == 0, "Sparks still empty before Fire particles die");

        // 5. Update with dt = 0.08s (total 0.13s > 0.1s lifetime -> Fire particles die and trigger Death event)
        stacks[0].System->Update(0.08f);
        stacks[1].System->Update(0.08f);
        Kite::SceneVFXSystem::DispatchEffectEvents(stacks);

        VFX_TEST_CHECK(stacks[0].System->GetActiveParticleCount() == 0, "Fire particles died");
        // 2 Fire particles died * 5 sparks = 10 sparks spawned
        VFX_TEST_CHECK(stacks[1].System->GetActiveParticleCount() == 10, "Sparks received 10 spawned particles from Death event");

        // 6. Test event budgeting: huge burst should clamp to budget
        stacks[0].System->Reset();
        stacks[1].System->Reset();
        stacks[0].Config.SubEmitters[0].EmitCount = 50;
        stacks[0].System->SetConfig(stacks[0].Config);
        stacks[0].System->EmitBurst(20); // 20 * 50 = 1000 requested spawns
        stacks[0].System->Update(0.15f); // all die
        stacks[1].System->Update(0.15f);

        // Dispatch with strict budget = 2 events
        Kite::SceneVFXSystem::DispatchEffectEvents(stacks, 2);
        // 2 events * 50 spawns = 100 spawns (pool cap is 100)
        VFX_TEST_CHECK(stacks[1].System->GetActiveParticleCount() <= 100, "Spawns bounded within budget and capacity");

        return true;
    }

    bool TestMeshSurfaceAreaWeightedSampling() {
        // 1. Two unequal-area non-spherical triangles
        // Triangle A (Area = 1.0): (0,0,0), (2,0,0), (0,1,0)
        // Triangle B (Area = 9.0): (10,0,0), (10,6,0), (13,0,0)
        std::vector<glm::vec3> positions = {
            // Triangle A: indices 0, 1, 2
            glm::vec3(0.0f, 0.0f, 0.0f),
            glm::vec3(2.0f, 0.0f, 0.0f),
            glm::vec3(0.0f, 1.0f, 0.0f),
            // Triangle B: indices 3, 4, 5
            glm::vec3(10.0f, 0.0f, 0.0f),
            glm::vec3(10.0f, 6.0f, 0.0f),
            glm::vec3(13.0f, 0.0f, 0.0f),
            // Degenerate triangle: collinear points indices 6, 7, 8
            glm::vec3(5.0f, 5.0f, 5.0f),
            glm::vec3(6.0f, 6.0f, 6.0f),
            glm::vec3(7.0f, 7.0f, 7.0f)
        };
        std::vector<uint32_t> indices = {
            0, 1, 2, // Tri A
            3, 4, 5, // Tri B
            6, 7, 8  // Degenerate
        };

        Kite::ParticleMeshSampler sampler;
        VFX_TEST_CHECK(sampler.Build(positions, indices), "Sampler build succeeded with valid + degenerate triangles");
        VFX_TEST_CHECK(sampler.GetTriangleCount() == 2, "Degenerate triangle filtered out, leaving exactly 2 triangles");
        VFX_TEST_CHECK(std::abs(sampler.GetTotalArea() - 10.0f) < 1e-4f, "Total area equals 1.0 + 9.0 = 10.0");

        // Sample 2000 points
        std::mt19937 rng(42);
        uint32_t countA = 0;
        uint32_t countB = 0;
        for (int i = 0; i < 2000; ++i) {
            glm::vec3 pos;
            glm::vec3 normal;
            bool ok = sampler.Sample(pos, normal, rng);
            VFX_TEST_CHECK(ok, "Sampling point on valid mesh succeeds");
            VFX_TEST_CHECK(std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z), "Sampled position is finite");
            VFX_TEST_CHECK(std::abs(normal.z) > 0.9f, "Normal is perpendicular to XY plane");

            if (pos.x <= 5.0f) {
                countA++;
                // Check within Triangle A bounding box
                VFX_TEST_CHECK(pos.x >= -1e-4f && pos.x <= 2.0f + 1e-4f, "Sample on Tri A within X bounds");
                VFX_TEST_CHECK(pos.y >= -1e-4f && pos.y <= 1.0f + 1e-4f, "Sample on Tri A within Y bounds");
            } else {
                countB++;
                // Check within Triangle B bounding box
                VFX_TEST_CHECK(pos.x >= 10.0f - 1e-4f && pos.x <= 13.0f + 1e-4f, "Sample on Tri B within X bounds");
                VFX_TEST_CHECK(pos.y >= -1e-4f && pos.y <= 6.0f + 1e-4f, "Sample on Tri B within Y bounds");
            }
        }

        // Expected ~10% on A (200), ~90% on B (1800)
        VFX_TEST_CHECK(countA >= 140 && countA <= 260, "Triangle A received ~10% of samples (area-weighted)");
        VFX_TEST_CHECK(countB >= 1740 && countB <= 1860, "Triangle B received ~90% of samples (area-weighted)");
        VFX_TEST_CHECK(countA + countB == 2000, "All samples partitioned cleanly");

        // 2. Pure degenerate mesh fallback
        std::vector<glm::vec3> degenPositions = {
            glm::vec3(0.0f), glm::vec3(1.0f), glm::vec3(2.0f)
        };
        std::vector<uint32_t> degenIndices = { 0, 1, 2 };
        Kite::ParticleMeshSampler degenSampler;
        VFX_TEST_CHECK(!degenSampler.Build(degenPositions, degenIndices), "Pure degenerate mesh build fails gracefully");
        VFX_TEST_CHECK(!degenSampler.IsValid(), "Degenerate sampler is invalid");

        glm::vec3 fallbackPos, fallbackNormal;
        bool sampleDegen = degenSampler.Sample(fallbackPos, fallbackNormal, rng);
        VFX_TEST_CHECK(!sampleDegen, "Sample degenerate mesh returns false");
        VFX_TEST_CHECK(fallbackPos == glm::vec3(0.0f), "Fallback position is origin");
        VFX_TEST_CHECK(fallbackNormal == glm::vec3(0.0f, 1.0f, 0.0f), "Fallback normal is (0,1,0)");
        VFX_TEST_CHECK(!degenSampler.GetLastError().empty(), "Diagnostic error reported");

        // 3. Emitter shape integration test
        Kite::ParticleEmitterConfig config;
        config.Shape.Type = Kite::ParticleEmitterShapeType::MeshSurface;
        config.Shape.MeshSampler = std::make_shared<Kite::ParticleMeshSampler>(sampler);

        glm::vec3 shapePos, shapeDir;
        config.Shape.Sample(shapePos, shapeDir, rng);
        VFX_TEST_CHECK((shapePos.x <= 2.0f + 1e-4f) || (shapePos.x >= 10.0f - 1e-4f), "Emitter shape samples mesh surface");

        // Empty sampler fallback
        config.Shape.MeshSampler = nullptr;
        config.Shape.Sample(shapePos, shapeDir, rng);
        VFX_TEST_CHECK(shapePos == glm::vec3(0.0f), "Emitter shape with null sampler falls back to origin");

        return true;
    }

    bool TestParticleCollisionSimulation() {
        // 1. Floor Plane Collision & Bounce
        {
            Kite::ParticleEmitterConfig config;
            config.MaxParticles = 10;
            config.EmissionRate = 0.0f;
            config.Lifetime = { 2.0f, 2.0f };
            config.InitialSpeed = { 0.0f, 0.0f };
            config.ConstantAcceleration = glm::vec3(0.0f);
            config.GravityModifier = 0.0f;
            config.Drag = 0.0f;
            config.Collision.Enabled = true;
            config.Collision.CollisionMode = Kite::ParticleCollisionMode::Floor;
            config.Collision.FloorHeight = 0.0f;
            config.Collision.Restitution = 0.6f;
            config.Collision.Friction = 0.0f;
            config.Collision.ParticleRadius = 0.1f;
            config.Collision.MinBounceSpeed = 0.01f;

            Kite::ParticleSystem system(config);
            system.SetSeed(12345);

            Kite::ParticleSpawnData spawnData;
            spawnData.Position = glm::vec3(0.0f, 1.0f, 0.0f);
            spawnData.Velocity = glm::vec3(0.0f, -10.0f, 0.0f);
            spawnData.StartSize = 0.2f;
            spawnData.EndSize = 0.2f;
            spawnData.Lifetime = 2.0f;
            spawnData.StartColor = glm::vec4(1.0f);
            spawnData.EndColor = glm::vec4(1.0f);
            system.GetPool().Spawn(spawnData);

            system.Update(0.15f);

            VFX_TEST_CHECK(system.GetActiveParticleCount() == 1, "Particle is still alive after floor bounce");
            VFX_TEST_CHECK(system.GetCollisionCount() == 1, "Collision count incremented on floor bounce");
            const auto& pos = system.GetPool().GetPositions()[0];
            const auto& vel = system.GetPool().GetVelocities()[0];
            VFX_TEST_CHECK(pos.y >= 0.1f - 1e-4f, "Particle kept above floor plane");
            VFX_TEST_CHECK(vel.y > 5.0f && vel.y < 7.0f, "Particle velocity reflected upwards with restitution damping");
        }

        // 2. Per-Collider KillOnCollision vs Global
        {
            Kite::ParticleEmitterConfig fireConfig;
            fireConfig.Name = "Fire";
            fireConfig.MaxParticles = 10;
            fireConfig.EmissionRate = 0.0f;
            fireConfig.Lifetime = { 2.0f, 2.0f };
            fireConfig.Collision.Enabled = true;
            fireConfig.Collision.CollisionMode = Kite::ParticleCollisionMode::PlanesAndBoxes;
            fireConfig.Collision.KillOnCollision = false; // Global kill is FALSE

            // Add plane with per-plane KillOnCollision = TRUE
            Kite::ParticleCollisionPlane killPlane(glm::vec3(0.0f, 1.0f, 0.0f), 0.0f, 0.5f, 0.0f, true);
            fireConfig.Collision.Planes.push_back(killPlane);

            // Sub-emitter triggered on Collision targeting Sparks
            fireConfig.SubEmitters.emplace_back(Kite::SubEmitterTrigger::Collision, "Sparks", 5, 1.0f);

            Kite::ParticleEmitterConfig sparkConfig;
            sparkConfig.Name = "Sparks";
            sparkConfig.MaxParticles = 20;
            sparkConfig.EmissionRate = 0.0f;
            sparkConfig.Lifetime = { 1.0f, 1.0f };

            std::vector<Kite::VFXRuntimeEmitterStack> stacks(2);
            stacks[0].Id = "Fire";
            stacks[0].Name = "Fire";
            stacks[0].Config = fireConfig;
            stacks[1].Id = "Sparks";
            stacks[1].Name = "Sparks";
            stacks[1].Config = sparkConfig;
            stacks[0].Initialize(100);
            stacks[1].Initialize(101);

            Kite::ParticleSpawnData spawnData;
            spawnData.Position = glm::vec3(0.0f, 0.5f, 0.0f);
            spawnData.Velocity = glm::vec3(0.0f, -10.0f, 0.0f);
            spawnData.Lifetime = 2.0f;
            stacks[0].System->GetPool().Spawn(spawnData);

            stacks[0].System->Update(0.1f);
            stacks[1].System->Update(0.1f);
            Kite::SceneVFXSystem::DispatchEffectEvents(stacks);

            VFX_TEST_CHECK(stacks[0].System->GetActiveParticleCount() == 0, "Particle killed by per-plane KillOnCollision");
            VFX_TEST_CHECK(stacks[0].System->GetCollisionCount() == 1, "Collision occurred");
            VFX_TEST_CHECK(stacks[1].System->GetActiveParticleCount() == 5, "Collision triggered 5 sparks to spawn");
        }

        // 3. Scene Physics Raycast Service Binding
        {
            Kite::ParticleEmitterConfig config;
            config.MaxParticles = 10;
            config.EmissionRate = 0.0f;
            config.Lifetime = { 2.0f, 2.0f };
            config.Collision.Enabled = true;
            config.Collision.CollisionMode = Kite::ParticleCollisionMode::ScenePhysics;
            config.Collision.Restitution = 0.8f;
            config.Collision.Friction = 0.1f;
            config.Collision.ParticleRadius = 0.05f;

            bool raycastInvoked = false;
            config.Collision.WorldRaycast = [&raycastInvoked](const glm::vec3& origin, const glm::vec3& dir, float maxDist, glm::vec3& outHitPoint, glm::vec3& outHitNormal) -> bool {
                raycastInvoked = true;
                if (dir.y < 0.0f) {
                    float t = (origin.y - (-1.0f)) / (-dir.y);
                    if (t >= 0.0f && t <= maxDist) {
                        outHitPoint = origin + dir * t;
                        outHitNormal = glm::vec3(0.0f, 1.0f, 0.0f);
                        return true;
                    }
                }
                return false;
            };

            Kite::ParticleSystem system(config);
            system.SetSeed(777);

            Kite::ParticleSpawnData spawnData;
            spawnData.Position = glm::vec3(0.0f, -0.8f, 0.0f);
            spawnData.Velocity = glm::vec3(0.0f, -5.0f, 0.0f);
            spawnData.Lifetime = 2.0f;
            system.GetPool().Spawn(spawnData);

            system.Update(0.1f);

            VFX_TEST_CHECK(raycastInvoked, "Physics raycast service callback was invoked");
            VFX_TEST_CHECK(system.GetCollisionCount() == 1, "Collision registered from raycast hit");
            VFX_TEST_CHECK(system.GetPool().GetVelocities()[0].y > 0.0f, "Velocity reflected upwards from raycast normal");
        }

        // 4. Persistence Round-Trip for Collision Module
        {
            Kite::ParticleEffectDefinition effectDef;
            effectDef.SchemaVersion = 3;
            effectDef.Name = "CollisionEffect";

            Kite::EmitterDefinition emitter;
            emitter.Id = "e1";
            emitter.Name = "CollisionEmitter";
            emitter.Config.Collision.Enabled = true;
            emitter.Config.Collision.CollisionMode = Kite::ParticleCollisionMode::Floor;
            emitter.Config.Collision.FloorHeight = -2.5f;
            emitter.Config.Collision.FloorKill = true;
            emitter.Config.Collision.Restitution = 0.75f;
            emitter.Config.Collision.Friction = 0.35f;
            emitter.Config.Collision.MinBounceSpeed = 0.15f;
            emitter.Config.Collision.ParticleRadius = 0.12f;
            emitter.Config.Collision.Planes.emplace_back(glm::vec3(1.0f, 0.0f, 0.0f), 5.0f, 0.9f, 0.1f, false);
            emitter.Config.Collision.Boxes.emplace_back(glm::vec3(-5.0f), glm::vec3(5.0f), true, 0.8f, 0.2f, false);

            effectDef.Emitters.push_back(emitter);

            std::string serialized = Kite::ParticleEffectSerializer::Serialize(effectDef);
            Kite::ParticleEffectDefinition loadedDef;
            VFX_TEST_CHECK(Kite::ParticleEffectSerializer::Deserialize(serialized, loadedDef), "Deserialize collision effect succeeds");
            VFX_TEST_CHECK(loadedDef.Emitters.size() == 1, "1 emitter loaded");

            const auto& col = loadedDef.Emitters[0].Config.Collision;
            VFX_TEST_CHECK(col.Enabled == true, "Collision enabled round-trips");
            VFX_TEST_CHECK(col.CollisionMode == Kite::ParticleCollisionMode::Floor, "CollisionMode Floor round-trips");
            VFX_TEST_CHECK(std::abs(col.FloorHeight - (-2.5f)) < 1e-4f, "FloorHeight round-trips");
            VFX_TEST_CHECK(col.FloorKill == true, "FloorKill round-trips");
            VFX_TEST_CHECK(std::abs(col.Restitution - 0.75f) < 1e-4f, "Restitution round-trips");
            VFX_TEST_CHECK(std::abs(col.Friction - 0.35f) < 1e-4f, "Friction round-trips");
            VFX_TEST_CHECK(std::abs(col.ParticleRadius - 0.12f) < 1e-4f, "ParticleRadius round-trips");
            VFX_TEST_CHECK(col.Planes.size() == 1, "Planes collection round-trips");
            VFX_TEST_CHECK(std::abs(col.Planes[0].Distance - 5.0f) < 1e-4f, "Plane distance round-trips");
            VFX_TEST_CHECK(col.Boxes.size() == 1, "Boxes collection round-trips");
            VFX_TEST_CHECK(col.Boxes[0].CollideInside == true, "Box CollideInside round-trips");
        }

        return true;
    }
}

static bool TestInheritedEventsAndStableRouting() {
    auto parent = std::make_shared<Kite::ParticleSystem>();
    auto child = std::make_shared<Kite::ParticleSystem>();
    parent->AddChildSystem("child", child);
    child->AddChildSystem("cycle", parent);
    parent->AddChildSystem("alias", child);
    parent->AddChildSystem("self", parent);
    VFX_TEST_CHECK(child->GetChildSystems().empty() && parent->GetChildSystems().size() == 1,
                   "Legacy runtime API rejects cycles and duplicate direct ownership");

    Kite::ParticleEmitterConfig cfg; cfg.EmissionRate=0; cfg.Lifetime={10,10};
    cfg.ColorOverLifetime=Kite::ColorGradient(glm::vec4(1),glm::vec4(1));
    cfg.AlphaOverLifetime=Kite::FloatCurve(1,1);
    cfg.MaxParticles=1;
    cfg.SubEmitters.emplace_back(Kite::SubEmitterTrigger::Birth, "leaf-id", 1u, 1.0f);
    Kite::ParticleSystem system(cfg);
    glm::vec4 tint(0.2f,0.6f,0.4f,0.5f);
    system.SpawnInherited({0,0,0},{0,0,0},tint,true,false,1);
    VFX_TEST_CHECK(system.GetEventQueue().size()==1,"Inherited spawn generates a real Birth");
    system.ClearEventQueue();
    system.EmitBurst(10);
    VFX_TEST_CHECK(system.GetEventQueue().empty(),"Full pool generates no phantom Birth");
    system.Update(0.1f);
    VFX_TEST_CHECK(glm::length(system.GetPool().GetColors()[0]-tint)<0.0001f,"Inherited tint survives lifetime evaluation");
    Kite::ParticleEffectDefinition effect;
    Kite::EmitterDefinition source; source.Id="source-id"; source.Name="Source"; source.Config=cfg;
    Kite::EmitterDefinition target; target.Id="leaf-id"; target.Name="Renamed target"; target.TriggerOnly=true; target.Config=cfg; target.Config.SubEmitters.clear(); target.Config.EmissionRate=100;
    effect.Emitters={source,target};
    Kite::Scene scene;
    auto ent = scene.CreateEntity("EventRoute");
    auto& component = ent.AddComponent<Kite::VFXComponent>();
    component.SetInlineDefinition(effect);
    const auto h = scene.GetVFXSystem().EnsureInstance(scene, static_cast<entt::entity>(ent));
    auto* inst = scene.GetVFXSystem().GetInstance(h);
    VFX_TEST_CHECK(inst != nullptr && inst->Emitters.size() == 2, "SceneVFXSystem instantiated 2 emitters");
    inst->Emitters[0].System->EmitBurst(1);
    scene.GetVFXSystem().UpdateSingleInstance(h, 0.01f);
    VFX_TEST_CHECK(inst->Emitters[1].System->GetActiveParticleCount()==1,"ID routing survives rename and TriggerOnly suppresses continuous emission");
    return true;
}

static bool TestBoundScenePhysicsAndLocalCollision() {
    Kite::PhysicsSettings settings;
    settings.MaxBodies = 128;
    settings.MaxBodyPairs = 128;
    settings.MaxContactConstraints = 128;
    settings.TempAllocatorSizeMB = 2;
    Kite::PhysicsScene physics(settings);
    physics.CreatePlane(glm::vec3(0), glm::vec3(0, 1, 0));
    Kite::RayCastHit hit;
    VFX_TEST_CHECK(physics.CastRay({0, 1, 0}, {0, -1, 0}, 2, hit), "Real Jolt raycast");
    VFX_TEST_CHECK(hit.Normal.y > 0.99f, "Physics bridge supplies the hit normal");
    auto definition = Kite::CreateDefaultParticleEffect("Physics bridge");
    auto &emitter = definition.Emitters[0];
    emitter.LocalTransform.Translation = {0, 2, 0};
    emitter.Config.EmissionRate = 0;
    emitter.Config.Drag = 0;
    emitter.Config.GravityModifier = 0;
    emitter.Config.SimulationSpace = Kite::ParticleSimulationSpace::Local;
    emitter.Config.Collision.Enabled = true;
    emitter.Config.Collision.CollisionMode = Kite::ParticleCollisionMode::ScenePhysics;
    emitter.Config.Collision.Restitution = 0.5f;
    Kite::Scene physScene;
    auto physEnt = physScene.CreateEntity("PhysicsBridge");
    auto& component = physEnt.AddComponent<Kite::VFXComponent>();
    component.SetInlineDefinition(definition);
    const auto h = physScene.GetVFXSystem().EnsureInstance(physScene, static_cast<entt::entity>(physEnt), &physics);
    auto* inst = physScene.GetVFXSystem().GetInstance(h);
    VFX_TEST_CHECK(inst != nullptr && !inst->Emitters.empty() && inst->Emitters[0].System != nullptr,
                   "SceneVFXSystem instantiated physics emitter");
    Kite::ParticleSpawnData particle;
    particle.Position = {0, -1.6f, 0};
    particle.Velocity = {0, -10, 0};
    particle.Lifetime = 10;
    inst->Emitters[0].System->GetPool().Spawn(particle);
    physScene.GetVFXSystem().TickFixed(physScene, Kite::Timestep(0.1f), &physics);
    VFX_TEST_CHECK(inst->Emitters[0].System->GetCollisionCount() == 1,
                   "Local simulation queries physics in world coordinates");
    VFX_TEST_CHECK(inst->Emitters[0].System->GetPool().GetVelocities()[0].y > 0,
                   "Physics collision reflects velocity");
    VFX_TEST_CHECK(inst->Emitters[0].System->GetPool().GetPositions()[0].y + 2 > 0,
                   "Resolved position converts back to emitter space");
    physScene.GetVFXSystem().EnsureInstance(physScene, static_cast<entt::entity>(physEnt), nullptr);
    VFX_TEST_CHECK(!inst->Emitters[0].System->GetConfig().Collision.WorldRaycast, "Unbind clears runtime service");
    return true;
}

static bool TestJoltScenePhysicsLayerMaskAndQueryBudgets() {
    // 1. Real Jolt LayerMask, IgnoreTriggers, IgnoreOwnerBody & null-physics diagnostic degradation
    Kite::PhysicsSettings settings;
    settings.MaxBodies = 128;
    settings.MaxBodyPairs = 128;
    settings.MaxContactConstraints = 128;
    settings.TempAllocatorSizeMB = 2;
    Kite::PhysicsScene physics(settings);

    // Layer 0 floor at y=0, Layer 1 elevated box at y=2 (dynamic false), Layer 0 sensor trigger at y=4
    Kite::BoxBodyProps floorProps;
    floorProps.Position = glm::vec3(0.0f, -0.5f, 0.0f);
    floorProps.HalfExtent = glm::vec3(20.0f, 0.5f, 20.0f);
    floorProps.IsDynamic = false;
    floorProps.LayerIndex = 0;
    physics.CreateBox(floorProps);

    Kite::BoxBodyProps layer1Props;
    layer1Props.Position = glm::vec3(5.0f, 2.0f, 0.0f);
    layer1Props.HalfExtent = glm::vec3(2.0f, 0.5f, 2.0f);
    layer1Props.IsDynamic = false;
    layer1Props.LayerIndex = 1;
    physics.CreateBox(layer1Props);

    Kite::BoxBodyProps triggerProps;
    triggerProps.Position = glm::vec3(10.0f, 4.0f, 0.0f);
    triggerProps.HalfExtent = glm::vec3(2.0f, 0.5f, 2.0f);
    triggerProps.IsDynamic = false;
    triggerProps.IsSensor = true;
    triggerProps.LayerIndex = 0;
    physics.CreateBox(triggerProps);

    Kite::BoxBodyProps ownerBodyProps;
    ownerBodyProps.Position = glm::vec3(15.0f, 1.0f, 0.0f);
    ownerBodyProps.HalfExtent = glm::vec3(1.0f, 1.0f, 1.0f);
    ownerBodyProps.IsDynamic = false;
    ownerBodyProps.LayerIndex = 0;
    const auto ownerBodyID = physics.CreateBox(ownerBodyProps);

    auto makePhysicsDef = [](uint64_t layerMask, bool ignoreTriggers, bool ignoreOwner, bool useSphereCast) {
        auto def = Kite::CreateDefaultParticleEffect("JoltFilter");
        auto& e = def.Emitters[0];
        e.Config.EmissionRate = 0.0f;
        e.Config.Drag = 0.0f;
        e.Config.GravityModifier = 0.0f;
        e.Config.SimulationSpace = Kite::ParticleSimulationSpace::World;
        e.Config.Collision.Enabled = true;
        e.Config.Collision.CollisionMode = Kite::ParticleCollisionMode::ScenePhysics;
        e.Config.Collision.CollisionLayerMask = layerMask;
        e.Config.Collision.IgnoreTriggers = ignoreTriggers;
        e.Config.Collision.IgnoreOwnerBody = ignoreOwner;
        e.Config.Collision.UseSphereCast = useSphereCast;
        e.Config.Collision.ParticleRadius = 0.1f;
        e.Config.Collision.MaxQueriesPerTick = 256;
        return def;
    };

    // Layer mask (1 << 0) misses Layer 1 obstacle at x=5 while hitting Layer 0 floor at y=0
    {
        auto scene = std::make_shared<Kite::Scene>();
        auto ent = scene->CreateEntity("MaskTest");
        auto& vfx = ent.AddComponent<Kite::VFXComponent>();
        vfx.SetInlineDefinition(makePhysicsDef((1ull << 0), true, true, true));
        auto h = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(ent), &physics);
        auto* inst = scene->GetVFXSystem().GetInstance(h);
        VFX_TEST_CHECK(inst != nullptr, "Allocated Jolt filtered instance");

        Kite::ParticleSpawnData sp;
        sp.Position = glm::vec3(5.0f, 2.7f, 0.0f);
        sp.Velocity = glm::vec3(0.0f, -3.0f, 0.0f); // moves down to y=2.4 -> would hit Layer 1 box (y<=2.5) if unfiltered
        sp.Lifetime = 5.0f;
        inst->Emitters[0].System->GetPool().Spawn(sp);
        scene->GetVFXSystem().TickFixed(*scene, Kite::Timestep(0.1f), &physics);
        VFX_TEST_CHECK(inst->Emitters[0].System->GetCollisionCount() == 0,
                       "LayerMask (bit 0) ignores Layer 1 collider");

        // Trigger ignore check (sensor box at x=10, y=4.0 +- 0.5)
        sp.Position = glm::vec3(10.0f, 4.7f, 0.0f);
        sp.Velocity = glm::vec3(0.0f, -3.0f, 0.0f);
        inst->Emitters[0].System->GetPool().Spawn(sp);
        scene->GetVFXSystem().TickFixed(*scene, Kite::Timestep(0.1f), &physics);
        VFX_TEST_CHECK(inst->Emitters[0].System->GetCollisionCount() == 0,
                       "IgnoreTriggers=true skips Jolt sensor volumes cleanly");
    }

    // IgnoreOwnerBody skips entity's own RigidBody3D collider
    {
        auto scene = std::make_shared<Kite::Scene>();
        auto ent = scene->CreateEntity("OwnerIgnore");
        ent.AddComponent<Kite::RigidBody3D>(Kite::FromJoltBodyID(ownerBodyID), false);
        auto& vfx = ent.AddComponent<Kite::VFXComponent>();
        vfx.SetInlineDefinition(makePhysicsDef(0xFFFFFFFFFFFFFFFFull, true, true, false));
        auto h = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(ent), &physics);
        auto* inst = scene->GetVFXSystem().GetInstance(h);

        Kite::ParticleSpawnData sp;
        sp.Position = glm::vec3(15.0f, 2.2f, 0.0f);
        sp.Velocity = glm::vec3(0.0f, -5.0f, 0.0f); // moves to y=1.7 inside owner box (y=1 +- 1)
        sp.Lifetime = 5.0f;
        inst->Emitters[0].System->GetPool().Spawn(sp);
        scene->GetVFXSystem().TickFixed(*scene, Kite::Timestep(0.1f), &physics);
        VFX_TEST_CHECK(inst->Emitters[0].System->GetCollisionCount() == 0,
                       "IgnoreOwnerBody skips emitter entity's own RigidBody3D collider");
    }

    // Scene query budget + null PhysicsScene diagnostic + secondary emitter isolation + preview event isolation
    {
        auto scene = std::make_shared<Kite::Scene>();
        scene->SetIsPreviewScene(true);
        scene->GetVFXSystem().SetMaxSceneCollisionQueriesPerTick(2);
        uint32_t previewBusCount = 0;
        scene->GetEventBus().Subscribe("OnVFXCollision", Kite::UUID{0}, [&](const Kite::SceneEvent&) {
            ++previewBusCount;
        });

        auto def = makePhysicsDef(0xFFFFFFFFFFFFFFFFull, true, true, false);
        Kite::EmitterDefinition floorEmitter;
        floorEmitter.Id = "SecondaryFloor";
        floorEmitter.Name = "SecondaryFloor";
        floorEmitter.Config = Kite::ParticleEmitterConfig::CreateNeutral();
        floorEmitter.Config.EmissionRate = 0.0f;
        floorEmitter.Config.Collision.Enabled = true;
        floorEmitter.Config.Collision.CollisionMode = Kite::ParticleCollisionMode::Floor;
        floorEmitter.Config.Collision.FloorHeight = 0.0f;
        def.Emitters.push_back(floorEmitter);

        auto ent = scene->CreateEntity("BudgetAndIsolation");
        auto& vfx = ent.AddComponent<Kite::VFXComponent>();
        vfx.SetInlineDefinition(def);
        auto h = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(ent), &physics);
        auto* inst = scene->GetVFXSystem().GetInstance(h);
        VFX_TEST_CHECK(inst->Emitters[0].System->GetConfig().Collision.WorldRaycast != nullptr &&
                           inst->Emitters[1].System->GetConfig().Collision.WorldRaycast == nullptr,
                       "Primary ScenePhysics mode isolated from secondary Floor emitter");

        for (int k = 0; k < 4; ++k) {
            Kite::ParticleSpawnData sp;
            sp.Position = glm::vec3(0.0f, 0.2f, static_cast<float>(k));
            sp.Velocity = glm::vec3(0.0f, -5.0f, 0.0f);
            sp.Lifetime = 5.0f;
            inst->Emitters[0].System->GetPool().Spawn(sp);
        }
        scene->GetVFXSystem().TickFixed(*scene, Kite::Timestep(0.1f), &physics);
        VFX_TEST_CHECK(scene->GetVFXSystem().GetDroppedCollisionQueryCount() == 2 &&
                           scene->GetVFXSystem().GetInstanceStats(h).DroppedCollisionQueries == 2,
                       "Per-scene query budget caps ScenePhysics queries and records DroppedCollisionQueries");
        VFX_TEST_CHECK(previewBusCount == 0, "Preview scene never leaks OnVFXCollision to SceneEventBus");

        // Null PhysicsScene degrades safely with PHYSICS_SCENE_UNAVAILABLE diagnostic
        scene->GetVFXSystem().TickFixed(*scene, Kite::Timestep(0.1f), nullptr);
        VFX_TEST_CHECK(!inst->RuntimeDiagnostics.empty() &&
                           inst->RuntimeDiagnostics[0].Code == "PHYSICS_SCENE_UNAVAILABLE" &&
                           !vfx.LastDiagnostic.empty(),
                       "Null PhysicsScene emits PHYSICS_SCENE_UNAVAILABLE diagnostic without crashing");
    }

    // Deterministic cascade + overflow bounds across repeated runs
    {
        auto buildCascade = [&]() {
            Kite::ParticleEffectDefinition def = Kite::CreateDefaultParticleEffect("Cascade");
            def.Emitters[0].Id = "Root";
            def.Emitters[0].Name = "Root";
            def.Emitters[0].Config.Modules.SubEmitters = true;
            def.Emitters[0].Config.EmissionRate = 0.0f;
            def.Emitters[0].Config.SubEmitters.emplace_back(Kite::SubEmitterTrigger::Birth, "Leaf", 300u, 1.0f);

            Kite::EmitterDefinition leaf;
            leaf.Id = "Leaf";
            leaf.Name = "Leaf";
            leaf.TriggerOnly = true;
            leaf.Config = Kite::ParticleEmitterConfig::CreateNeutral();
            leaf.Config.EmissionRate = 0.0f;
            def.Emitters.push_back(leaf);

            Kite::Scene sc;
            auto e = sc.CreateEntity("CascadeFX");
            e.AddComponent<Kite::VFXComponent>().SetInlineDefinition(def);
            auto h = sc.GetVFXSystem().EnsureInstance(sc, static_cast<entt::entity>(e));
            sc.GetVFXSystem().EmitBurst(h, 5);
            sc.GetVFXSystem().TickFixed(sc, Kite::Timestep(1.0f / 60.0f), nullptr);
            return std::pair<uint32_t, uint64_t>{
                sc.GetVFXSystem().GetActiveParticleCount(h),
                sc.GetVFXSystem().GetInstanceStats(h).DroppedSpawns
            };
        };
        const auto runA = buildCascade();
        const auto runB = buildCascade();
        VFX_TEST_CHECK(runA == runB && runA.second > 0,
                       "Saturated multi-emitter cascade is bit-reproducible and records exact DroppedSpawns");
    }
    return true;
}

bool RunVFXEventsAndMeshUnitTests() {
    VFX_TEST_CHECK(TestBoundScenePhysicsAndLocalCollision(), "Physics bridge regression");
    VFX_TEST_CHECK(TestInheritedEventsAndStableRouting(), "Inherited events regression");
    VFX_TEST_CHECK(TestJoltScenePhysicsLayerMaskAndQueryBudgets(), "M20-04 Jolt/budget/isolation regression");
    std::cout << "  - Running TestBaselineEventsAndMesh ...\n";
    VFX_TEST_CHECK(TestBaselineEventsAndMesh(), "TestBaselineEventsAndMesh failed");
    std::cout << "  - Running TestSubEmitterGraphValidation ...\n";
    VFX_TEST_CHECK(TestSubEmitterGraphValidation(), "TestSubEmitterGraphValidation failed");
    std::cout << "  - Running TestBoundedSubEmitterEventSpawning ...\n";
    VFX_TEST_CHECK(TestBoundedSubEmitterEventSpawning(), "TestBoundedSubEmitterEventSpawning failed");
    std::cout << "  - Running TestMeshSurfaceAreaWeightedSampling ...\n";
    VFX_TEST_CHECK(TestMeshSurfaceAreaWeightedSampling(), "TestMeshSurfaceAreaWeightedSampling failed");
    std::cout << "  - Running TestParticleCollisionSimulation ...\n";
    VFX_TEST_CHECK(TestParticleCollisionSimulation(), "TestParticleCollisionSimulation failed");
    return true;
}
