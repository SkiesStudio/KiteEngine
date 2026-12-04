#include <Kite/AudioComponents.hpp>
#include <Kite/AudioSource.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialBindingPlan.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneAudioBridge.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/SceneSignificance.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/VFXHlslGenerator.hpp>
#include <Kite/VFXProgramIR.hpp>
#include <Kite/ViewportDebugDrawSettings.hpp>
#include <Kite/WindComponents.hpp>
#include <Kite/WindField.hpp>
#include <Kite/WindRenderTypes.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f) {
        return std::abs(a.x - b.x) <= eps &&
               std::abs(a.y - b.y) <= eps &&
               std::abs(a.z - b.z) <= eps;
    }

    class TestWindScript final : public Kite::ScriptableEntity {
    public:
        void BindTestEntity(Kite::Entity e) { SetEntity(e); }

        Kite::WindSample QueryWind(const glm::vec3& pos, uint32_t mask = 0xFFFFFFFFu) const {
            return SampleWind(pos, mask);
        }
    };

    bool TestWindFieldDeterminismAndZones() {
        std::cout << "[Test] WindFieldDeterminismAndZones...\n";
        bool ok = true;

        auto buildScene = [](Kite::Scene& s) {
            auto gw = s.CreateEntity("GlobalWind");
            auto& g = gw.AddComponent<Kite::GlobalWindComponent>();
            g.Enabled = true;
            g.Direction = glm::vec3{ 1.0f, 0.0f, 0.0f };
            g.BaseSpeed = 10.0f;
            g.GustStrength = 4.0f;
            g.GustFrequency = 0.5f;
            g.TurbulenceStrength = 2.0f;
            g.TurbulenceFrequency = 0.8f;

            // Additive spherical zone (Linear falloff, Layer mask 0x1)
            auto z1 = s.CreateEntity("WindZoneAdd");
            z1.AddComponent<Kite::TransformComponent>(glm::vec3{ 5.0f, 0.0f, 0.0f });
            auto& wc1 = z1.AddComponent<Kite::WindZoneComponent>();
            wc1.Enabled = true;
            wc1.Shape = static_cast<uint32_t>(Kite::WindZoneShape::Spherical);
            wc1.Mode = static_cast<uint32_t>(Kite::WindZoneMode::Additive);
            wc1.Falloff = static_cast<uint32_t>(Kite::WindFalloff::Linear);
            wc1.Radius = 10.0f;
            wc1.Strength = 8.0f;
            wc1.Priority = 1;
            wc1.AffectLayerMask = 0x1u;

            // Higher-priority override box zone (Constant falloff)
            auto z2 = s.CreateEntity("WindZoneOverrideBox");
            z2.AddComponent<Kite::TransformComponent>(glm::vec3{ 30.0f, 0.0f, 0.0f });
            auto& wc2 = z2.AddComponent<Kite::WindZoneComponent>();
            wc2.Enabled = true;
            wc2.Shape = static_cast<uint32_t>(Kite::WindZoneShape::Box);
            wc2.Mode = static_cast<uint32_t>(Kite::WindZoneMode::Override);
            wc2.Falloff = static_cast<uint32_t>(Kite::WindFalloff::None);
            wc2.HalfExtents = glm::vec3{ 4.0f, 4.0f, 4.0f };
            wc2.Strength = 22.0f;
            wc2.Turbulence = 0.0f;
            wc2.GustAmplitude = 0.0f;
            wc2.Priority = 10;
            wc2.AffectLayerMask = 0xFFFFFFFFu;
        };

        Kite::Scene sceneA;
        Kite::Scene sceneB;
        buildScene(sceneA);
        buildScene(sceneB);

        sceneA.PropagateEntityState();
        sceneA.UpdateWorldTransforms();
        sceneB.PropagateEntityState();
        sceneB.UpdateWorldTransforms();

        sceneA.OnRuntimeStart(nullptr);
        sceneB.OnRuntimeStart(nullptr);

        for (int i = 0; i < 10; ++i) {
            sceneA.ExecuteFixedTick(1.0f / 60.0f, nullptr);
            sceneB.ExecuteFixedTick(1.0f / 60.0f, nullptr);
        }

        const double tA = sceneA.GetDeterministicSimTimeSeconds();
        const double tB = sceneB.GetDeterministicSimTimeSeconds();
        ok &= Check(std::abs(tA - tB) < 1e-12 && tA > 0.0,
                    "Deterministic fixed ticks advance committed wind simulation time identically");

        const glm::vec3 probes[] = {
            { 0.0f, 0.0f, 0.0f },
            { 5.0f, 0.0f, 0.0f },
            { 30.0f, 1.0f, 1.0f },
            { -25.0f, 3.0f, 7.0f }
        };
        for (const glm::vec3& p : probes) {
            const auto sa = sceneA.GetWindField().Sample(p, tA);
            const auto sb = sceneB.GetWindField().Sample(p, tB);
            ok &= Check(sa.Velocity == sb.Velocity && sa.Speed == sb.Speed,
                        "WindField::Sample is bit-exact across identical runs");
        }

        // AffectLayerMask filtering
        const auto maskMatch = sceneA.GetWindField().Sample({ 5.0f, 0.0f, 0.0f }, tA, 0x1u);
        const auto maskSkip = sceneA.GetWindField().Sample({ 5.0f, 0.0f, 0.0f }, tA, 0x2u);
        ok &= Check(maskMatch.Speed > maskSkip.Speed + 5.0f,
                    "AffectLayerMask filters non-matching WindZone contribution");

        // Box override zone replaces base wind inside core
        const auto boxSample = sceneA.GetWindField().Sample({ 30.0f, 0.0f, 0.0f }, tA);
        ok &= Check(std::abs(boxSample.Speed - 22.0f) < 0.25f,
                    "Override WindZone replaces underlying global wind inside bounds");

        // BatchSample parity
        std::vector<float> posXYZ(4u * 3u);
        std::vector<float> velXYZ(4u * 3u, 0.0f);
        for (size_t i = 0; i < 4; ++i) {
            posXYZ[i * 3 + 0] = probes[i].x;
            posXYZ[i * 3 + 1] = probes[i].y;
            posXYZ[i * 3 + 2] = probes[i].z;
        }
        sceneA.GetWindField().BatchSample(posXYZ.data(), velXYZ.data(), 4u, tA);
        for (size_t i = 0; i < 4; ++i) {
            const auto ref = sceneA.GetWindField().Sample(probes[i], tA);
            const glm::vec3 batchV{ velXYZ[i * 3 + 0], velXYZ[i * 3 + 1], velXYZ[i * 3 + 2] };
            ok &= Check(batchV == ref.Velocity, "WindField::BatchSample matches Sample bit-for-bit");
        }

        sceneA.OnRuntimeStop();
        sceneB.OnRuntimeStop();
        return ok;
    }

    bool TestSceneExtractionWindPackingAndOverlay() {
        std::cout << "[Test] SceneExtractionWindPackingAndOverlay...\n";
        bool ok = true;

        static_assert(sizeof(Kite::RenderWindZoneGPU) == 64);
        static_assert(sizeof(Kite::RenderWindEnvironment) == 1072);

        Kite::Scene scene;
        auto camEnt = scene.CreateEntity("Cam");
        camEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 2.0f, 0.0f });
        camEnt.AddComponent<Kite::CameraComponent>().Primary = true;

        auto gw = scene.CreateEntity("GlobalWind");
        auto& g = gw.AddComponent<Kite::GlobalWindComponent>();
        g.Enabled = true;
        g.Direction = glm::vec3{ 1.0f, 0.0f, 0.0f };
        g.BaseSpeed = 12.0f;
        g.GustStrength = 0.0f;
        g.TurbulenceStrength = 0.0f;

        // Create 20 WindZones: top 16 by Priority & camera proximity must survive extraction.
        for (int i = 0; i < 20; ++i) {
            auto ze = scene.CreateEntity("Zone_" + std::to_string(i));
            ze.AddComponent<Kite::TransformComponent>(glm::vec3{ static_cast<float>(i) * 5.0f, 0.0f, 0.0f });
            auto& z = ze.AddComponent<Kite::WindZoneComponent>();
            z.Enabled = true;
            z.Radius = 6.0f;
            z.Strength = static_cast<float>(i + 1);
            z.Priority = (i >= 18) ? 100 : (20 - i); // Ensure indices 18 & 19 win top-16 via high priority
        }

        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();
        scene.OnRuntimeStart(nullptr);
        scene.ExecuteFixedTick(1.0f / 60.0f, nullptr);
        scene.SetPresentationAlpha(0.5f);

        // Default ViewportDebugDrawSettings & Disabled() must have ShowWindFieldGrid == false
        Kite::ViewportDebugDrawSettings defaultDbg{};
        ok &= Check(!defaultDbg.ShowWindFieldGrid && !Kite::ViewportDebugDrawSettings::Disabled().ShowWindFieldGrid,
                    "ShowWindFieldGrid defaults to false (including Disabled())");

        Kite::SceneExtractionOptions opts{};
        const Kite::RenderWorld worldNoDebug = Kite::ExtractRenderWorld(scene, opts);
        ok &= Check(worldNoDebug.Wind.Enabled == 1u &&
                    worldNoDebug.Wind.ZoneCount == Kite::kMaxRenderWindZones &&
                    worldNoDebug.Wind.WindSimTime > 0.0f,
                    "ExtractRenderWorld packs GlobalWind, caps zones at 16, and packs WindSimTime");

        bool foundHighPriorityZone = false;
        for (uint32_t i = 0; i < worldNoDebug.Wind.ZoneCount; ++i) {
            if (std::abs(worldNoDebug.Wind.Zones[i].WorldDirAndStrength.w - 20.0f) < 0.01f) {
                foundHighPriorityZone = true;
                break;
            }
        }
        ok &= Check(foundHighPriorityZone, "Top-16 WindZone packing prioritizes high-Priority distant zones");
        ok &= Check(worldNoDebug.DebugLines.empty(), "Default off DebugDraw emits 0 wind grid lines");

        // Enable ShowWindFieldGrid overlay -> non-zero debug vector lines + zone wireframes
        opts.DebugDraw.Enabled = true;
        opts.DebugDraw.ShowWindFieldGrid = true;
        const Kite::RenderWorld worldWindDebug = Kite::ExtractRenderWorld(scene, opts);
        ok &= Check(worldWindDebug.DebugLines.size() > 100u,
                    "Enabling ShowWindFieldGrid emits wind vector arrows and zone debug lines");

        scene.OnRuntimeStop();
        return ok;
    }

    bool TestSceneWindMaterialGraphAndLayout() {
        std::cout << "[Test] SceneWindMaterialGraphAndLayout...\n";
        bool ok = true;

        const auto* sceneWindDef = Kite::MaterialNodeRegistry::Builtins().Find("SceneWind");
        ok &= Check(sceneWindDef != nullptr, "MaterialNodeRegistry registers builtin SceneWind node");
        if (!sceneWindDef) return false;

        Kite::MaterialGraphDocument doc = Kite::MaterialGraph::Create("TestSceneWindWPO");
        doc.Nodes[0].Inputs.push_back({
            "WorldPositionOffset",
            Kite::MaterialValueType::Float3,
            Kite::MaterialValue{ Kite::MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f } },
            {}
        });
        Kite::MaterialGraphNode windNode;
        windNode.ID = 2u;
        windNode.Type = "SceneWind";
        for (const auto& outPin : sceneWindDef->Signatures.front().Outputs) {
            windNode.Outputs.push_back({ outPin.Name, *outPin.Type, outPin.Default, {} });
        }
        doc.Nodes.push_back(std::move(windNode));
        doc.Connections.push_back({ { 2u, "windVector" }, { 1u, "WorldPositionOffset" }, {} });

        Kite::MaterialHLSLSource hlslSrc;
        Kite::MaterialGraphDiagnostic diag;
        const bool lowered = Kite::MaterialGraphHLSL::Lower(doc, hlslSrc, &diag);
        ok &= Check(lowered && hlslSrc.UsesWPO, "MaterialGraphHLSL::Lower succeeds for SceneWind -> WorldPositionOffset");
        ok &= Check(hlslSrc.WPOFunction.find("KiteSampleEngineWind(g_KiteGraphWorldPos, g_KiteGraphTime)") != std::string::npos,
                    "SceneWind lowering binds dual-time g_KiteGraphTime rather than static SimTimeSeconds");

        Kite::CompiledMaterialGraphProgram prog;
        const bool compiled = Kite::MaterialGraphProgram::Compile(doc, Kite::RHI::RHIShaderFormat::DXIL, prog, &diag);
        ok &= Check(compiled && prog.HasVisWPO,
                    "MaterialGraphProgram::Compile succeeds (DXIL) and marks HasVisWPO=true for SceneWind WPO");

        bool foundReflectedWindCB = false;
        for (const auto& cb : prog.Reflection.ConstantBuffers) {
            if (cb.Name == "EngineWind" &&
                cb.Space == 0u &&
                cb.BindPoint == 12u &&
                cb.Size == sizeof(Kite::RenderWindEnvironment)) {
                foundReflectedWindCB = true;
                break;
            }
        }
        ok &= Check(foundReflectedWindCB,
                    "MaterialGraphProgram reflection exposes EngineWind CB at space0, b12 with exact 1072-byte size");

        bool strippedFromEditablePlan = true;
        for (const auto& buf : prog.BindingPlan.Buffers) {
            if (buf.Name == "EngineWind") {
                strippedFromEditablePlan = false;
                break;
            }
        }
        ok &= Check(strippedFromEditablePlan,
                    "MaterialBindingPlan strips EngineWind so renderer owns b12 rather than material params");
        ok &= Check(prog.VisMaterialEvalHLSL.find("WindCommon.hlsli") != std::string::npos &&
                    prog.VisWPORasterHLSL.find("WindCommon.hlsli") != std::string::npos &&
                    prog.VisWPOMeshHLSL.find("WindCommon.hlsli") != std::string::npos,
                    "VisMaterialEval, VisWPORaster, and VisWPOMesh HLSL include WindCommon.hlsli");
        return ok;
    }

    bool TestVFXFollowSceneWindCpuAndHlslParity() {
        std::cout << "[Test] VFXFollowSceneWindCpuAndHlslParity...\n";
        bool ok = true;

        Kite::ParticleEmitterConfig neutral = Kite::ParticleEmitterConfig::CreateNeutral();
        ok &= Check(!neutral.FollowSceneWind, "ParticleEmitterConfig::FollowSceneWind defaults to false");

        Kite::ParticleEffectDefinition def = Kite::CreateDefaultParticleEffect("WindVFXTest");
        def.Emitters[0].Config.MaxParticles = 128u;
        def.Emitters[0].Config.EmissionRate = 0.0f;
        def.Emitters[0].Config.InitialSpeed = { 0.0f, 0.0f };
        def.Emitters[0].Config.GravityModifier = 0.0f;
        def.Emitters[0].Config.Drag = 0.0f;
        def.Emitters[0].Config.Modules.Forces = true;
        def.Emitters[0].Config.WindInfluence = 0.8f;
        def.Emitters[0].Config.FollowSceneWind = true;

        const std::string dsl = Kite::ParticleEffectSerializer::Serialize(def);
        Kite::ParticleEffectDefinition decoded;
        std::vector<Kite::VFXDiagnostic> diags;
        const bool deserializedOk = Kite::ParticleEffectSerializer::Deserialize(dsl, decoded, &diags);
        if (!deserializedOk && !diags.empty()) {
            std::cerr << "VFX Deserialize diag: " << diags.front().Message << "\n";
        }
        ok &= Check(deserializedOk &&
                    !decoded.Emitters.empty() && decoded.Emitters[0].Config.FollowSceneWind,
                    "ParticleEffectSerializer round-trips FollowSceneWind=true");

        Kite::VFXCompiledEmitterIR ir;
        std::vector<Kite::VFXGraphDiagnostic> irDiags;
        ok &= Check(Kite::VFXEffectCompiler::CompileEmitter(def, def.Emitters[0], 1ull, ir, irDiags) && ir.Valid,
                    "VFXEffectCompiler compiles FollowSceneWind emitter IR");
        const auto hlsl = Kite::VFXHlslGenerator::GenerateComputeShader(ir);
        ok &= Check(hlsl.Success &&
                    hlsl.HlslSource.find("cbuffer EngineWind : register(b12, space0)") != std::string::npos &&
                    hlsl.HlslSource.find("KiteSampleEngineWind(") != std::string::npos &&
                    hlsl.HlslSource.find("#include") == std::string::npos,
                    "VFXHlslGenerator injects self-contained EngineWind b12 without #include directives");

        // CPU VFX SceneWind coupling check (NoFollow vs World Follow vs Local rotated Follow)
        Kite::Scene scene;
        auto gw = scene.CreateEntity("GlobalWind");
        auto& g = gw.AddComponent<Kite::GlobalWindComponent>();
        g.Enabled = true;
        g.Direction = glm::vec3{ 1.0f, 0.0f, 0.0f };
        g.BaseSpeed = 20.0f;
        g.GustStrength = 0.0f;
        g.TurbulenceStrength = 0.0f;

        auto makeVfxEnt = [&](const char* name, bool follow, Kite::ParticleSimulationSpace space, float yawRad) {
            auto e = scene.CreateEntity(name);
            e.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f }, glm::vec3{ 0.0f, yawRad, 0.0f }, glm::vec3{ 1.0f });
            auto& vc = e.AddComponent<Kite::VFXComponent>(def.Emitters[0].Config);
            vc.InlineDefinition.Emitters[0].Config.FollowSceneWind = follow;
            vc.InlineDefinition.Emitters[0].Config.SimulationSpace = space;
            vc.InlineDefinition.Emitters[0].RequestedRoute = Kite::VFXExecutionRoute::CPU;
            vc.InlineDefinition.SignificancePolicy = Kite::VFXSignificancePolicy::AuthoritativeGameplay;
            vc.AutoPlay = true;
            return e;
        };

        auto camEnt = scene.CreateEntity("Cam");
        camEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 0.0f, 10.0f });
        camEnt.AddComponent<Kite::CameraComponent>().Primary = true;

        auto noFollowEnt = makeVfxEnt("NoFollow", false, Kite::ParticleSimulationSpace::World, 0.0f);
        auto worldFollowEnt = makeVfxEnt("WorldFollow", true, Kite::ParticleSimulationSpace::World, 0.0f);
        auto localFollowEnt = makeVfxEnt("LocalFollow", true, Kite::ParticleSimulationSpace::Local, glm::half_pi<float>());

        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();
        scene.OnRuntimeStart(nullptr);

        auto& vfxSys = scene.GetVFXSystem();
        for (auto e : { noFollowEnt, worldFollowEnt, localFollowEnt }) {
            const auto& vc = e.GetComponent<Kite::VFXComponent>();
            vfxSys.EmitBurst(vc.RuntimeHandle, 1u);
        }

        for (int i = 0; i < 15; ++i) {
            scene.ExecuteFixedTick(1.0f / 60.0f, nullptr);
        }

        const auto* noFollowInst = vfxSys.GetEntityInstance(scene, static_cast<entt::entity>(noFollowEnt));
        const auto* worldFollowInst = vfxSys.GetEntityInstance(scene, static_cast<entt::entity>(worldFollowEnt));
        const auto* localFollowInst = vfxSys.GetEntityInstance(scene, static_cast<entt::entity>(localFollowEnt));
        ok &= Check(noFollowInst && worldFollowInst && localFollowInst &&
                    noFollowInst->Emitters[0].System && worldFollowInst->Emitters[0].System && localFollowInst->Emitters[0].System &&
                    noFollowInst->Emitters[0].System->GetActiveParticleCount() == 1u &&
                    worldFollowInst->Emitters[0].System->GetActiveParticleCount() == 1u &&
                    localFollowInst->Emitters[0].System->GetActiveParticleCount() == 1u,
                    "All 3 CPU VFX runtime instances active with 1 burst particle each");
        if (ok) {
            const auto& noVel = noFollowInst->Emitters[0].System->GetPool().GetVelocities()[0];
            const auto& worldVel = worldFollowInst->Emitters[0].System->GetPool().GetVelocities()[0];
            const auto& localVel = localFollowInst->Emitters[0].System->GetPool().GetVelocities()[0];
            ok &= Check(glm::length(noVel) < 1e-4f,
                        "FollowSceneWind=false leaves particle velocity unaffected by SceneWind");
            if (!(worldVel.x > 2.0f && std::abs(worldVel.y) < 1e-2f && std::abs(worldVel.z) < 1e-2f)) {
                std::cerr << "  worldVel = (" << worldVel.x << ", " << worldVel.y << ", " << worldVel.z << ")\n";
            }
            ok &= Check(worldVel.x > 2.0f && std::abs(worldVel.y) < 1e-2f && std::abs(worldVel.z) < 1e-2f,
                        "FollowSceneWind=true (World) accelerates particle along +X scene wind");
            if (!(localVel.z > 2.0f && std::abs(localVel.x) < 1e-2f)) {
                std::cerr << "  localVel = (" << localVel.x << ", " << localVel.y << ", " << localVel.z << ")\n";
            }
            // Emitter yaw = +pi/2 rotates local +X to -Z (right-handed Y-up), so invRot(+X_world) = +Z_local
            ok &= Check(localVel.z > 2.0f && std::abs(localVel.x) < 1e-2f,
                        "FollowSceneWind=true (Local rotated) maps world wind into emitter local space");
        }

        scene.OnRuntimeStop();
        return ok;
    }

    bool TestPhysicsWindDragDormancyAndSleepSafety() {
        std::cout << "[Test] PhysicsWindDragDormancyAndSleepSafety...\n";
        bool ok = true;

        const bool initializedHere = !Kite::PhysicsEngine::IsInitialized();
        if (initializedHere) Kite::PhysicsEngine::Init();
        struct PhysicsGuard {
            bool ShutdownOnExit = false;
            ~PhysicsGuard() {
                if (ShutdownOnExit && Kite::PhysicsEngine::IsInitialized()) Kite::PhysicsEngine::Shutdown();
            }
        } guard{ initializedHere };

        Kite::PhysicsSettings pSettings;
        pSettings.DeterministicSimulation = true;
        pSettings.Gravity = glm::vec3{ 0.0f }; // Zero gravity so boxes stay isolated on drag axis
        Kite::PhysicsScene physicsScene(pSettings);

        Kite::Scene scene;
        Kite::SimulationScaleSettings scaleCfg;
        scaleCfg.DistanceThresholds = { 8.0f, 16.0f, 24.0f };
        scaleCfg.EnterHysteresis = 0.5f;
        scaleCfg.ExitHysteresis = 0.5f;
        scaleCfg.MinimumResidenceTicks = 1u;
        scene.SetSimulationScaleSettings(scaleCfg);

        auto obsPawn = scene.CreateEntity("ObserverPawn");
        obsPawn.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 0.0f, 0.0f });
        auto obsCtrl = scene.CreateEntity("ObserverCtrl");
        obsCtrl.AddComponent<Kite::TransformComponent>();
        auto& pcc = obsCtrl.AddComponent<Kite::PlayerControllerComponent>();
        pcc.PossessedPawnUUID = obsPawn.GetUUID();
        pcc.AutoPossessOnStart = true;

        auto gw = scene.CreateEntity("GlobalWind");
        auto& g = gw.AddComponent<Kite::GlobalWindComponent>();
        g.Enabled = true;
        g.Direction = glm::vec3{ 1.0f, 0.0f, 0.0f };
        g.BaseSpeed = 15.0f;

        auto makeBox = [&](const char* name, const glm::vec3& pos, float dragCoeff) {
            auto e = scene.CreateEntity(name);
            e.AddComponent<Kite::TransformComponent>(pos);
            auto& rb = e.AddComponent<Kite::RigidBody3D>();
            rb.MotionType = Kite::BodyMotionType::Dynamic;
            rb.Mass = 1.0f;
            rb.GravityFactor = 0.0f;
            rb.WindDragCoefficient = dragCoeff;
            auto& col = e.AddComponent<Kite::CollisionShape3D>();
            col.ShapeType = Kite::CollisionShapeType::Box;
            col.HalfExtent = glm::vec3{ 0.5f };
            return e;
        };

        auto defaultBox = makeBox("DefaultZeroDrag", { 0.0f, 0.0f, 0.0f }, 0.0f);
        auto windBox = makeBox("OptInWindBox", { 0.0f, 3.0f, 0.0f }, 4.0f);
        auto sleepBox = makeBox("SubThresholdSleepBox", { 0.0f, 6.0f, 0.0f }, 0.01f); // Force ~0.15N < 0.5N threshold
        auto dormantBox = makeBox("DormantBox", { 100.0f, 0.0f, 0.0f }, 10.0f);       // Beyond 24m Dormant threshold
        {
            auto& pol = dormantBox.AddComponent<Kite::SimulationPolicyComponent>();
            pol.OptIn = true;
            pol.AllowDormancy = true;
        }

        ok &= Check(defaultBox.GetComponent<Kite::RigidBody3D>().WindDragCoefficient == 0.0f,
                    "RigidBody3D::WindDragCoefficient defaults to 0.0");

        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();
        scene.OnRuntimeStart(&physicsScene);

        // Put sleepBox to sleep explicitly after body creation
        const auto sleepBodyId = sleepBox.GetComponent<Kite::RigidBody3D>().RuntimeBodyID;
        physicsScene.DeactivateBody(sleepBodyId);

        for (int i = 0; i < 10; ++i) {
            scene.ExecuteFixedTick(1.0f / 60.0f, &physicsScene);
        }

        const glm::vec3 vDefault = physicsScene.GetLinearVelocity(defaultBox.GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        const glm::vec3 vWind = physicsScene.GetLinearVelocity(windBox.GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        const glm::vec3 vDormant = physicsScene.GetLinearVelocity(dormantBox.GetComponent<Kite::RigidBody3D>().RuntimeBodyID);
        const bool sleepStillAsleep = !physicsScene.IsActive(sleepBodyId);

        ok &= Check(glm::length(vDefault) < 1e-4f, "Default WindDragCoefficient=0 applies zero wind force");
        ok &= Check(vWind.x > 1.0f, "Opt-in WindDragCoefficient accelerates dynamic body along wind");
        ok &= Check(scene.IsSimulationDormant(static_cast<entt::entity>(dormantBox)) && glm::length(vDormant) < 1e-4f,
                    "Dormant RigidBody receives zero wind drag");
        ok &= Check(sleepStillAsleep, "Sleeping RigidBody below wake threshold stays asleep");

        scene.OnRuntimeStop(&physicsScene);
        return ok;
    }

    bool TestAudioListenerWindSpeedAndModulation() {
        std::cout << "[Test] AudioListenerWindSpeedAndModulation...\n";
        bool ok = true;

        Kite::Scene scene;
        auto gw = scene.CreateEntity("GlobalWind");
        auto& g = gw.AddComponent<Kite::GlobalWindComponent>();
        g.Enabled = true;
        g.Direction = glm::vec3{ 1.0f, 0.0f, 0.0f };
        g.BaseSpeed = 12.0f;
        g.GustStrength = 0.0f;
        g.TurbulenceStrength = 0.0f;

        auto listener = scene.CreateEntity("Listener");
        listener.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f });
        listener.AddComponent<Kite::AudioListenerComponent>().Active = true;

        auto sDefault = scene.CreateEntity("DefaultAudio");
        sDefault.AddComponent<Kite::TransformComponent>(glm::vec3{ 2.0f, 0.0f, 0.0f });
        auto& ascDef = sDefault.AddComponent<Kite::AudioSourceComponent>();
        ascDef.PlayOnAwake = false;
        ascDef.Volume = 1.0f;
        ascDef.Pitch = 1.0f;
        ascDef.Source = std::make_shared<Kite::AudioSource>();
        ascDef.SyncProperties();

        auto sWind = scene.CreateEntity("WindModulatedAudio");
        sWind.AddComponent<Kite::TransformComponent>(glm::vec3{ 4.0f, 0.0f, 0.0f });
        auto& ascWind = sWind.AddComponent<Kite::AudioSourceComponent>();
        ascWind.PlayOnAwake = false;
        ascWind.Volume = 1.0f;
        ascWind.Pitch = 1.0f;
        ascWind.WindVolumeScale = 0.05f; // 12 * 0.05 = 0.60
        ascWind.WindPitchScale = 0.02f;  // 1 + 12 * 0.02 = 1.24
        ascWind.Source = std::make_shared<Kite::AudioSource>();
        ascWind.SyncProperties();

        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();
        scene.OnRuntimeStart(nullptr);
        // Re-bind headless AudioSource instances after OnRuntimeStart SyncProperties check
        ascDef.Source = std::make_shared<Kite::AudioSource>();
        ascDef.SyncProperties();
        ascWind.Source = std::make_shared<Kite::AudioSource>();
        ascWind.SyncProperties();

        Kite::SceneAudioBridge::OnUpdate(scene, Kite::Timestep(1.0f / 60.0f), nullptr);
        const float listenerSpeed = Kite::SceneAudioBridge::GetListenerWindSpeed(scene);
        ok &= Check(std::abs(listenerSpeed - 12.0f) < 1e-2f,
                    "SceneAudioBridge::GetListenerWindSpeed caches listener wind speed");
        ok &= Check(std::abs(ascDef.Source->GetVolume() - 1.0f) < 1e-4f &&
                    std::abs(ascDef.Source->GetPitch() - 1.0f) < 1e-4f,
                    "Default AudioSource (0 wind scale) remains unmodulated");
        ok &= Check(std::abs(ascWind.Source->GetVolume() - 0.60f) < 1e-3f &&
                    std::abs(ascWind.Source->GetPitch() - 1.24f) < 1e-3f,
                    "Opt-in AudioSource modulates volume & pitch from local wind speed");

        scene.OnRuntimeStop();
        return ok;
    }

    bool TestScriptableEntitySampleWind() {
        std::cout << "[Test] ScriptableEntitySampleWind...\n";
        bool ok = true;

        Kite::Scene scene;
        auto gw = scene.CreateEntity("GlobalWind");
        auto& g = gw.AddComponent<Kite::GlobalWindComponent>();
        g.Enabled = true;
        g.Direction = glm::vec3{ 0.0f, 0.0f, 1.0f };
        g.BaseSpeed = 9.5f;
        g.GustStrength = 0.0f;
        g.TurbulenceStrength = 0.0f;

        auto e = scene.CreateEntity("WindObserver");
        e.AddComponent<Kite::TransformComponent>();

        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();
        scene.OnRuntimeStart(nullptr);
        scene.ExecuteFixedTick(1.0f / 60.0f, nullptr);

        TestWindScript script;
        script.BindTestEntity(e);
        const glm::vec3 probe{ 3.0f, 4.0f, -5.0f };
        const auto fromScript = script.QueryWind(probe);
        const auto fromField = scene.GetWindField().Sample(probe, scene.GetDeterministicSimTimeSeconds());
        ok &= Check(NearVec3(fromScript.Velocity, fromField.Velocity, 1e-6f) &&
                    std::abs(fromScript.Speed - 9.5f) < 1e-4f,
                    "ScriptableEntity::SampleWind matches WindField::Sample at committed sim time");

        scene.OnRuntimeStop();
        return ok;
    }

} // namespace

int main() {
    bool ok = true;

    ok &= TestWindFieldDeterminismAndZones();
    ok &= TestSceneExtractionWindPackingAndOverlay();
    ok &= TestSceneWindMaterialGraphAndLayout();
    ok &= TestVFXFollowSceneWindCpuAndHlslParity();
    ok &= TestPhysicsWindDragDormancyAndSleepSafety();
    ok &= TestAudioListenerWindSpeedAndModulation();
    ok &= TestScriptableEntitySampleWind();

    if (Kite::RHI::RHIShaderCompiler::Get().IsInitialized()) {
        Kite::RHI::RHIShaderCompiler::Get().Shutdown();
    }
    Kite::JobSystem::Shutdown();
    Kite::MemoryTelemetryRegistry::Get().Shutdown();
    Kite::Log::Shutdown();

    if (!ok) {
        std::cerr << "KiteWindFieldTests: FAIL\n";
        return 1;
    }
    std::cout << "KiteWindFieldTests: PASS\n";
    return 0;
}
