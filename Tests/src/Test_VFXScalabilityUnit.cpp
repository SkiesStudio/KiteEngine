#include "VFXTestHarness.hpp"
#include <Axle/Components.hpp>
#include <Axle/VFXComponents.hpp>
#include <Axle/Entity.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneExtraction.hpp>
#include <Axle/SceneVFXSystem.hpp>
#include <Axle/VFXRenderPlanner.hpp>
#include <glm/gtc/matrix_transform.hpp>

namespace {

    bool TestFrustumAndDistanceCullingParity() {
        Axle::Scene scene;
        auto& vfxSys = scene.GetVFXSystem();

        Axle::PerspectiveCamera cam(60.0f, 1.0f, 0.1f, 300.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 0.0f),
                                        glm::vec3(0.0f, 0.0f, -1.0f),
                                        glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 0.0f, 0.0f));

        Axle::VFXSignificanceObserver obs{};
        obs.Valid = true;
        obs.CameraPosition = cam.GetPosition();
        obs.Frustum = Axle::VFXFrustumPlanes::FromViewProjection(cam.GetViewProjectionMatrixZO(), true);
        obs.HasFrustum = true;
        vfxSys.SetSignificanceObserver(obs);

        auto nearEnt = scene.CreateEntity("NearVFX");
        nearEnt.GetComponent<Axle::TransformComponent>().Translation = {0.0f, 0.0f, -10.0f};
        auto& nearComp = nearEnt.AddComponent<Axle::VFXComponent>();
        nearComp.MaxRenderDistance = 50.0f;
        nearComp.InlineDefinition = Axle::CreateDefaultParticleEffect("Near");
        nearComp.InlineDefinition.Emitters[0].Config.EmissionRate = 60.0f;

        auto farEnt = scene.CreateEntity("TooFarVFX");
        farEnt.GetComponent<Axle::TransformComponent>().Translation = {0.0f, 0.0f, -80.0f};
        auto& farComp = farEnt.AddComponent<Axle::VFXComponent>();
        farComp.MaxRenderDistance = 30.0f;
        farComp.InlineDefinition = nearComp.InlineDefinition;

        auto offscreenEnt = scene.CreateEntity("BehindCamVFX");
        offscreenEnt.GetComponent<Axle::TransformComponent>().Translation = {0.0f, 0.0f, 25.0f};
        auto& offComp = offscreenEnt.AddComponent<Axle::VFXComponent>();
        offComp.MaxRenderDistance = 100.0f;
        offComp.InlineDefinition = nearComp.InlineDefinition;

        scene.OnRuntimeStart(nullptr);
        scene.ExecuteAnimationVFXPhase(Axle::Timestep(1.0f / 30.0f), nullptr);
        scene.ExecuteAnimationVFXPhase(Axle::Timestep(1.0f / 30.0f), nullptr);

        const auto nearTel = vfxSys.GetInstanceTelemetry(nearComp.RuntimeHandle);
        const auto farTel = vfxSys.GetInstanceTelemetry(farComp.RuntimeHandle);
        const auto offTel = vfxSys.GetInstanceTelemetry(offComp.RuntimeHandle);
        VFX_TEST_CHECK(nearTel.Tier == Axle::VFXSignificanceTier::High && !nearTel.FrustumCulled && !nearTel.DistanceCulled && nearTel.AliveParticles > 0u,
                       "Near visible emitter simulates at High tier");
        VFX_TEST_CHECK(farTel.Tier == Axle::VFXSignificanceTier::CulledOffscreen && farTel.DistanceCulled && farTel.AliveParticles == 0u,
                       "Beyond MaxRenderDistance emitter culls and skips spawning");
        VFX_TEST_CHECK(offTel.Tier == Axle::VFXSignificanceTier::CulledOffscreen && offTel.FrustumCulled && offTel.AliveParticles == 0u,
                       "Behind-camera emitter frustum-culls cleanly");

        const auto world = Axle::ExtractRenderWorld(scene);
        std::vector<uint32_t> order;
        Axle::VFXRenderPlanner::OrderBatchesForView(world.VFX, cam, false, order);
        VFX_TEST_CHECK(order.size() == 1u, "Per-view OrderBatchesForView retains only the in-frustum in-range batch");

        vfxSys.ClearSignificanceObserver();
        scene.OnRuntimeStop(nullptr);
        return true;
    }

    bool TestOffscreenReturnContinuityAndRibbonBreak() {
        Axle::Scene scene;
        auto& vfxSys = scene.GetVFXSystem();

        Axle::PerspectiveCamera cam(60.0f, 1.0f, 0.1f, 300.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 0.0f),
                                        glm::vec3(0.0f, 0.0f, -1.0f),
                                        glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 0.0f, 0.0f));
        auto setObserver = [&](bool inFrustum) {
            Axle::VFXSignificanceObserver obs{};
            obs.Valid = true;
            obs.CameraPosition = inFrustum ? glm::vec3(0.0f, 0.0f, 0.0f) : glm::vec3(500.0f, 0.0f, 0.0f);
            obs.Frustum = Axle::VFXFrustumPlanes::FromViewProjection(cam.GetViewProjectionMatrixZO(), true);
            obs.HasFrustum = true;
            vfxSys.SetSignificanceObserver(obs);
        };

        // Case A: PauseAndHold + Ribbon teleport break on return
        auto ribEnt = scene.CreateEntity("CosmeticRibbon");
        auto& tc = ribEnt.GetComponent<Axle::TransformComponent>();
        tc.Translation = {0.0f, 0.0f, -10.0f};
        auto& comp = ribEnt.AddComponent<Axle::VFXComponent>();
        comp.OffscreenPolicy = Axle::VFXOffscreenPolicy::PauseAndHold;
        auto def = Axle::CreateDefaultParticleEffect("Rib");
        def.OffscreenPolicy = Axle::VFXOffscreenPolicy::PauseAndHold;
        def.Emitters[0].OutputKind = Axle::VFXOutputKind::Ribbon;
        def.Emitters[0].Config.EmissionRate = 0.0f;
        def.Emitters[0].Config.Lifetime = {5.0f, 5.0f};
        def.Emitters[0].Config.SimulationSpace = Axle::ParticleSimulationSpace::Local;
        def.Emitters[0].Config.Ribbon.MinVertexDistance = 0.05f;
        comp.InlineDefinition = def;

        // Case B: SleepAfterDrain drains existing particles then sleeps
        auto drainEnt = scene.CreateEntity("DrainEffect");
        drainEnt.GetComponent<Axle::TransformComponent>().Translation = {0.0f, 0.0f, -10.0f};
        auto& dComp = drainEnt.AddComponent<Axle::VFXComponent>();
        dComp.OffscreenPolicy = Axle::VFXOffscreenPolicy::SleepAfterDrain;
        auto dDef = Axle::CreateDefaultParticleEffect("Drain");
        dDef.OffscreenPolicy = Axle::VFXOffscreenPolicy::SleepAfterDrain;
        dDef.Emitters[0].Config.EmissionRate = 60.0f;
        dDef.Emitters[0].Config.Lifetime = {0.1f, 0.1f};
        dComp.InlineDefinition = dDef;

        scene.OnRuntimeStart(nullptr);
        setObserver(true);
        auto* ribInst = vfxSys.GetInstance(comp.RuntimeHandle);
        VFX_TEST_CHECK(ribInst != nullptr, "Ribbon entity instantiated");
        {
            Axle::ParticleSpawnData sp{};
            sp.ParticleUID = 42u;
            sp.Position = {0.0f, 0.0f, 0.0f};
            sp.Velocity = {3.0f, 0.0f, 0.0f};
            sp.Lifetime = 5.0f;
            ribInst->Emitters[0].System->GetPool().Spawn(sp);
        }
        scene.ExecuteAnimationVFXPhase(Axle::Timestep(1.0f / 30.0f), nullptr);
        scene.ExecuteAnimationVFXPhase(Axle::Timestep(1.0f / 30.0f), nullptr);
        const float heldAge = ribInst->Emitters[0].System->GetPool().GetAges()[0];
        const size_t nodesBeforeCull = ribInst->Emitters[0].RibbonBuilder.GetOutput().Nodes.size();
        VFX_TEST_CHECK(nodesBeforeCull >= 2u && vfxSys.GetActiveParticleCount(dComp.RuntimeHandle) > 0u,
                       "Visible warmup builds ribbon nodes and drains effect particles");

        // Move far offscreen -> PauseAndHold freezes ribbon particle age & stops SleepAfterDrain emissions
        ribEnt.GetComponent<Axle::TransformComponent>().Translation = {500.0f, 0.0f, -10.0f};
        drainEnt.GetComponent<Axle::TransformComponent>().Translation = {500.0f, 0.0f, -10.0f};
        setObserver(true);
        scene.ExecuteAnimationVFXPhase(Axle::Timestep(0.25f), nullptr);
        VFX_TEST_CHECK(std::abs(ribInst->Emitters[0].System->GetPool().GetAges()[0] - heldAge) < 1e-5f,
                       "PauseAndHold freezes particle age while offscreen");
        VFX_TEST_CHECK(vfxSys.GetActiveParticleCount(dComp.RuntimeHandle) == 0u &&
                           vfxSys.GetInstanceTelemetry(dComp.RuntimeHandle).Tier == Axle::VFXSignificanceTier::CulledOffscreen,
                       "SleepAfterDrain simulates offscreen long enough to drain live particles then goes idle");

        // Return onscreen -> ribbon issues teleport cut so returning strip restarts cleanly
        ribEnt.GetComponent<Axle::TransformComponent>().Translation = {0.0f, 0.0f, -10.0f};
        scene.ExecuteAnimationVFXPhase(Axle::Timestep(1.0f / 30.0f), nullptr);
        VFX_TEST_CHECK(ribInst->Emitters[0].System->GetTeleportCutCount() >= 1u &&
                           ribInst->LastSignificance.Tier == Axle::VFXSignificanceTier::High,
                       "Returning from offscreen restores High tier and fires clean teleport break");

        vfxSys.ClearSignificanceObserver();
        scene.OnRuntimeStop(nullptr);
        return true;
    }

    bool TestAuthoritativeGameplayEventInvariance() {
        auto runScenario = [](bool offscreenLowQuality) -> std::pair<uint64_t, uint64_t> {
            Axle::Scene scene;
            auto& vfxSys = scene.GetVFXSystem();
            Axle::VFXSceneBudget budget{};
            budget.QualityLevel = offscreenLowQuality ? Axle::VFXQualityLevel::Low : Axle::VFXQualityLevel::Ultra;
            vfxSys.SetBudget(budget);

            Axle::PerspectiveCamera cam(60.0f, 1.0f, 0.1f, 300.0f);
            cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 0.0f),
                                            glm::vec3(0.0f, 0.0f, -1.0f),
                                            glm::vec3(0.0f, 1.0f, 0.0f)),
                              glm::vec3(0.0f, 0.0f, 0.0f));
            Axle::VFXSignificanceObserver obs{};
            obs.Valid = true;
            obs.CameraPosition = offscreenLowQuality ? glm::vec3(0.0f, 0.0f, 500.0f) : glm::vec3(0.0f, 0.0f, -10.0f);
            obs.Frustum = Axle::VFXFrustumPlanes::FromViewProjection(cam.GetViewProjectionMatrixZO(), true);
            obs.HasFrustum = true;
            vfxSys.SetSignificanceObserver(obs);

            auto ent = scene.CreateEntity("AuthCollision");
            ent.GetComponent<Axle::TransformComponent>().Translation = {0.0f, 0.4f, -10.0f};
            auto& comp = ent.AddComponent<Axle::VFXComponent>();
            auto def = Axle::CreateDefaultParticleEffect("Auth");
            def.SignificancePolicy = Axle::VFXSignificancePolicy::AuthoritativeGameplay;
            def.Looping = false;
            def.Duration = 0.25f;
            def.Emitters[0].Config.Looping = false;
            def.Emitters[0].Config.Duration = 0.25f;
            def.Emitters[0].Config.EmissionRate = 40.0f;
            def.Emitters[0].Config.Lifetime = {0.5f, 0.5f};
            def.Emitters[0].Config.InitialSpeed = {0.0f, 0.0f};
            def.Emitters[0].Config.Drag = 0.0f;
            def.Emitters[0].Config.GravityModifier = 2.0f;
            def.Emitters[0].Config.Collision.Enabled = true;
            def.Emitters[0].Config.Collision.CollisionMode = Axle::ParticleCollisionMode::Floor;
            def.Emitters[0].Config.Collision.FloorHeight = 0.0f;
            def.Emitters[0].Config.Collision.KillOnCollision = false;
            comp.InlineDefinition = def;

            uint64_t collisionEvents = 0u;
            uint64_t finishedEvents = 0u;
            scene.OnRuntimeStart(nullptr);
            scene.GetEventBus().Subscribe("OnVFXCollision", Axle::UUID{0}, [&](const Axle::SceneEvent&) { ++collisionEvents; });
            scene.GetEventBus().Subscribe("OnVFXFinished", Axle::UUID{0}, [&](const Axle::SceneEvent&) { ++finishedEvents; });
            for (int tick = 0; tick < 80; ++tick) {
                scene.ExecuteAnimationVFXPhase(Axle::Timestep(1.0f / 60.0f), nullptr);
            }
            scene.OnRuntimeStop(nullptr);
            return {collisionEvents, finishedEvents};
        };

        const auto onHigh = runScenario(false);
        const auto offLow = runScenario(true);
        VFX_TEST_CHECK(onHigh.first > 0u && onHigh.second == 1u && onHigh == offLow,
                       "AuthoritativeGameplay produces identical collision and finished events offscreen & on Low quality");
        return true;
    }

    bool TestTransientPoolAndSaturationTelemetry() {
        Axle::Scene scene;
        auto& vfxSys = scene.GetVFXSystem();

        Axle::VFXSceneBudget budget{};
        budget.MaxActiveInstances = 3u;
        budget.MaxActiveParticles = 12u;
        budget.MaxSpawnsPerTick = 10u;
        budget.MaxPooledIdlePerAsset = 8u;
        vfxSys.SetBudget(budget);

        Axle::VFXSignificanceObserver obs{};
        obs.Valid = true;
        obs.CameraPosition = {0.0f, 0.0f, 0.0f};
        vfxSys.SetSignificanceObserver(obs);

        auto def = Axle::CreateDefaultParticleEffect("TransientOneShot");
        def.Looping = false;
        def.Duration = 0.5f;
        def.Emitters[0].Config.MaxParticles = 16u;
        def.Emitters[0].Config.EmissionRate = 0.0f;
        def.Emitters[0].Config.Looping = false;
        def.Emitters[0].Config.Duration = 0.5f;

        // Spawn, release, and re-acquire to verify slot reuse without pool reallocation and generation invalidation
        const auto h1 = vfxSys.SpawnTransientEffect(def, nullptr, {0.0f, 0.0f, -5.0f},
                                                    glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f), 1, 10u, nullptr, 777ull);
        VFX_TEST_CHECK(h1.IsValid() && vfxSys.GetInstance(h1) != nullptr, "Spawn first transient effect");
        const uint32_t origCap = vfxSys.GetInstance(h1)->Emitters[0].System->GetPool().GetCapacity();
        VFX_TEST_CHECK(vfxSys.ReleaseTransientEffect(h1) && vfxSys.GetInstance(h1) == nullptr,
                       "Release invalidates old transient handle immediately");

        const auto h2 = vfxSys.SpawnTransientEffect(def, nullptr, {0.0f, 0.0f, -6.0f},
                                                    glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f), 1, 11u, nullptr, 777ull);
        VFX_TEST_CHECK(h2.IsValid() && h2 != h1 && (h2.Slot == h1.Slot) && (h2.Generation != h1.Generation) &&
                           vfxSys.GetInstance(h2)->Emitters[0].System->GetPool().GetCapacity() == origCap &&
                           vfxSys.GetTransientPool().GetRecycleCount() == 1u,
                       "Recycled transient slot reuses existing ParticlePool capacity cleanly with bumped generation");
        vfxSys.ReleaseTransientEffect(h2);

        // Saturate instance pool (cap=3) + priority eviction + particle budget overflow (MaxSpawnsPerTick=10)
        auto defRate = def;
        defRate.Looping = true;
        defRate.Duration = 5.0f;
        defRate.Emitters[0].Config.Looping = true;
        defRate.Emitters[0].Config.EmissionRate = 600.0f; // 10 particles per 1/60s tick per emitter
        defRate.Emitters[0].Config.Lifetime = {2.0f, 2.0f};

        const auto s1 = vfxSys.SpawnTransientEffect(defRate, nullptr, {0.0f, 0.0f, -30.0f},
                                                    glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f), 1, 1u, nullptr, 888ull);
        const auto s2 = vfxSys.SpawnTransientEffect(defRate, nullptr, {0.0f, 0.0f, -20.0f},
                                                    glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f), 2, 2u, nullptr, 888ull);
        const auto s3 = vfxSys.SpawnTransientEffect(defRate, nullptr, {0.0f, 0.0f, -15.0f},
                                                    glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f), 3, 3u, nullptr, 888ull);
        const auto sLowRejected = vfxSys.SpawnTransientEffect(defRate, nullptr, {0.0f, 0.0f, -1.0f},
                                                              glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f), 0, 4u, nullptr, 888ull);
        const auto sHighEvict = vfxSys.SpawnTransientEffect(defRate, nullptr, {0.0f, 0.0f, -5.0f},
                                                            glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f), 10, 5u, nullptr, 888ull);

        VFX_TEST_CHECK(s1.IsValid() && s2.IsValid() && s3.IsValid() &&
                           !sLowRejected.IsValid() && sHighEvict.IsValid() &&
                           vfxSys.GetInstance(s1) == nullptr &&
                           vfxSys.GetInstance(sHighEvict) != nullptr,
                       "Priority admission drops lower-priority request and evicts lowest-priority active slot");

        // ExtractRenderWorld must carry active transient slots
        scene.ExecuteAnimationVFXPhase(Axle::Timestep(1.0f / 60.0f), nullptr);
        scene.ExecuteAnimationVFXPhase(Axle::Timestep(1.0f / 60.0f), nullptr);

        const auto& tel = vfxSys.GetTelemetry();
        VFX_TEST_CHECK(tel.ActiveInstances == 3u &&
                           tel.DroppedInstances == 1u &&
                           tel.EvictedInstances == 1u &&
                           tel.AliveParticles <= budget.MaxActiveParticles &&
                           tel.DroppedSpawns > 0u &&
                           tel.CpuPoolBytes > 0u,
                       "Telemetry reports exact saturation drops, evictions, particle budget clamp, and CPU pool bytes");

        const auto world = Axle::ExtractRenderWorld(scene);
        VFX_TEST_CHECK(!world.VFX.IsEmpty() && world.VFX.Particles.size() <= budget.MaxActiveParticles,
                       "ExtractRenderWorld exports active pooled transient VFX cleanly");

        vfxSys.ClearSignificanceObserver();
        vfxSys.Clear();
        return true;
    }

} // namespace

bool RunVFXScalabilityUnitTests() {
    if (!TestFrustumAndDistanceCullingParity()) return false;
    if (!TestOffscreenReturnContinuityAndRibbonBreak()) return false;
    if (!TestAuthoritativeGameplayEventInvariance()) return false;
    if (!TestTransientPoolAndSaturationTelemetry()) return false;
    return true;
}
