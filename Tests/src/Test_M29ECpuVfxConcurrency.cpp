#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/ParticlePool.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/VFXCompileQueue.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/VFXRenderPlanner.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/VFXRibbonBuilder.hpp>
#include <Kite/WindComponents.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

namespace {

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    bool NearFloat(float a, float b, float eps = 1e-6f) {
        return std::abs(a - b) <= eps;
    }

    struct EmitterStateSnapshot {
        uint32_t ActiveParticles = 0u;
        uint64_t SpawnedThisTick = 0u;
        std::vector<glm::vec3> Positions;
        std::vector<glm::vec3> Velocities;
        std::vector<glm::vec4> Colors;
        std::vector<uint32_t> UIDs;
        std::vector<glm::vec3> RibbonNodePositions;
        std::vector<uint32_t> RibbonIndices;
    };

    struct SimRunSnapshot {
        uint32_t TotalActiveParticles = 0u;
        std::vector<EmitterStateSnapshot> Entities;
    };

    Kite::ParticleEmitterConfig MakeCpuEmitterConfig(bool isRibbon, uint32_t idx) {
        Kite::ParticleEmitterConfig cfg;
        cfg.Name = "CpuEmitter";
        cfg.MaxParticles = 400u;
        cfg.EmissionRate = isRibbon ? 20.0f : 60.0f;
        cfg.Duration = 4.0f;
        cfg.Looping = true;
        cfg.Lifetime = { 0.8f, 1.4f };
        cfg.InitialSpeed = { 1.5f + 0.05f * static_cast<float>(idx), 3.0f + 0.05f * static_cast<float>(idx) };
        cfg.GravityModifier = 0.35f;
        cfg.Drag = 0.25f;
        cfg.FollowSceneWind = true;
        cfg.StartColor = glm::vec4(0.9f, 0.5f, 0.2f, 1.0f);
        cfg.Modules.Emission = true;
        cfg.Modules.Forces = true;
        cfg.Modules.Size = true;
        cfg.Modules.Color = true;
        cfg.Modules.Rotation = true;
        cfg.Modules.TextureSheet = false;
        cfg.Bursts.push_back(Kite::ParticleBurst{ 0.1f, 8u, 12u, 1u, 0.0f });
        if (isRibbon) {
            cfg.Ribbon.Width = 0.35f;
            cfg.Ribbon.MinVertexDistance = 0.02f;
            cfg.Ribbon.MaxNodesPerTrail = 24u;
            cfg.Ribbon.MaxLifetime = 1.0f;
        }
        return cfg;
    }

    SimRunSnapshot RunCpuVfxDeterminismPass(Kite::u32 workerThreads) {
        Kite::JobSystem::Shutdown();
        Kite::JobSystem::Init(workerThreads);

        Kite::Scene scene;

        auto windEnt = scene.CreateEntity("GlobalWind");
        auto& wind = windEnt.AddComponent<Kite::GlobalWindComponent>();
        wind.Enabled = true;
        wind.Direction = glm::vec3(0.6f, 0.2f, -0.7f);
        wind.BaseSpeed = 4.0f;
        wind.GustStrength = 1.5f;
        wind.TurbulenceStrength = 0.8f;

        std::vector<Kite::Entity> vfxEntities;
        vfxEntities.reserve(24);
        for (uint32_t i = 0u; i < 24u; ++i) {
            auto e = scene.CreateEntity("VFXEntity");
            auto& tc = e.GetComponent<Kite::TransformComponent>();
            tc.Translation = glm::vec3(static_cast<float>(i % 6) * 2.0f, 1.0f, static_cast<float>(i / 6) * 2.0f);

            const bool isRibbon = (i % 6u == 5u);
            auto def = Kite::CreateDefaultParticleEffect("Effect");
            def.Seed = 1337u + i * 17u;
            def.SignificancePolicy = (i < 6u)
                ? Kite::VFXSignificancePolicy::AuthoritativeGameplay
                : Kite::VFXSignificancePolicy::Cosmetic;
            def.Emitters.resize(1);
            def.Emitters[0].Id = "emitter-0";
            def.Emitters[0].Name = "Emitter0";
            def.Emitters[0].RequestedRoute = Kite::VFXExecutionRoute::CPU;
            def.Emitters[0].OutputKind = isRibbon ? Kite::VFXOutputKind::Ribbon : Kite::VFXOutputKind::Billboard;
            def.Emitters[0].Config = MakeCpuEmitterConfig(isRibbon, i);

            auto& comp = e.AddComponent<Kite::VFXComponent>();
            comp.SetInlineDefinition(def);
            comp.SeedOverride = 500u + i;
            comp.AutoPlay = true;
            comp.Active = true;
            vfxEntities.push_back(e);
        }

        scene.OnRuntimeStart(nullptr);
        Kite::VFXSignificanceObserver manualObs{};
        manualObs.Valid = true;
        manualObs.CameraPosition = glm::vec3(5.0f, 2.0f, -15.0f);
        scene.GetVFXSystem().SetSignificanceObserver(manualObs);

        for (int tick = 0; tick < 40; ++tick) {
            scene.ExecuteFixedTick(Kite::Timestep(1.0f / 60.0f), nullptr);
        }

        SimRunSnapshot snap;
        snap.TotalActiveParticles = scene.GetVFXSystem().GetTotalActiveParticleCount();
        snap.Entities.reserve(vfxEntities.size());
        for (auto e : vfxEntities) {
            const auto& comp = e.GetComponent<Kite::VFXComponent>();
            const auto* inst = scene.GetVFXSystem().GetInstance(comp.RuntimeHandle);
            EmitterStateSnapshot es;
            if (inst && !inst->Emitters.empty()) {
                const auto& st = inst->Emitters[0];
                es.SpawnedThisTick = inst->SpawnedThisTick;
                if (st.System) {
                    const auto& pool = st.System->GetPool();
                    const uint32_t n = pool.GetActiveCount();
                    es.ActiveParticles = n;
                    es.Positions.assign(pool.GetPositions().begin(), pool.GetPositions().begin() + n);
                    es.Velocities.assign(pool.GetVelocities().begin(), pool.GetVelocities().begin() + n);
                    es.Colors.assign(pool.GetColors().begin(), pool.GetColors().begin() + n);
                    es.UIDs.assign(pool.GetParticleUIDs().begin(), pool.GetParticleUIDs().begin() + n);
                }
                const auto& ribOut = st.RibbonBuilder.GetOutput();
                es.RibbonIndices = ribOut.Indices;
                es.RibbonNodePositions.reserve(ribOut.Nodes.size());
                for (const auto& node : ribOut.Nodes) {
                    es.RibbonNodePositions.push_back(node.Position);
                }
            }
            snap.Entities.push_back(std::move(es));
        }

        scene.OnRuntimeStop(nullptr);
        return snap;
    }

    bool TestCpuVfxDeterminism() {
        std::cout << "[Test] CpuVfxDeterminism (1 vs 4 threads)...\n";
        bool ok = true;
        const auto s1 = RunCpuVfxDeterminismPass(1u);
        const auto s4 = RunCpuVfxDeterminismPass(4u);

        ok &= Check(s1.TotalActiveParticles > 100u, "Simulation must have active particles");
        ok &= Check(s1.TotalActiveParticles == s4.TotalActiveParticles, "1-vs-4 active particle total must match");
        ok &= Check(s1.Entities.size() == s4.Entities.size(), "Entity snapshot count mismatch");
        for (size_t i = 0; i < s1.Entities.size() && i < s4.Entities.size(); ++i) {
            const auto& a = s1.Entities[i];
            const auto& b = s4.Entities[i];
            ok &= Check(a.ActiveParticles == b.ActiveParticles, "Per-entity active count mismatch");
            ok &= Check(a.Positions == b.Positions, "Per-entity positions must be bit-identical");
            ok &= Check(a.Velocities == b.Velocities, "Per-entity velocities must be bit-identical");
            ok &= Check(a.Colors == b.Colors, "Per-entity colors must be bit-identical");
            ok &= Check(a.UIDs == b.UIDs, "Per-entity particle UIDs must be bit-identical");
            ok &= Check(a.RibbonIndices == b.RibbonIndices, "Per-entity ribbon indices must match");
            ok &= Check(a.RibbonNodePositions == b.RibbonNodePositions, "Per-entity ribbon nodes must match");
        }
        return ok;
    }

    struct PackAndSortResult {
        std::vector<Kite::VFXRenderParticle> Particles;
        std::vector<uint32_t> Indices;
    };

    PackAndSortResult RunPackAndSortPass(Kite::u32 threads) {
        Kite::JobSystem::Shutdown();
        Kite::JobSystem::Init(threads);

        constexpr uint32_t kCount = 4096u;
        Kite::ParticlePool pool(kCount);
        for (uint32_t i = 0u; i < kCount; ++i) {
            Kite::ParticleSpawnData sd{};
            sd.Position = glm::vec3(
                static_cast<float>((i * 37u) % 97u) - 48.0f,
                static_cast<float>((i * 19u) % 53u) - 26.0f,
                static_cast<float>((i * 73u) % 211u) - 105.0f);
            sd.Velocity = glm::vec3(0.5f, -0.25f, 0.1f);
            sd.Lifetime = 2.0f;
            sd.StartSize = 0.25f + 0.01f * static_cast<float>(i % 17u);
            sd.StartColor = glm::vec4(0.8f, 0.4f, 0.2f, 0.9f);
            sd.StartRotation = 0.1f * static_cast<float>(i % 31u);
            sd.ParticleUID = i + 1u;
            pool.Spawn(sd);
        }

        Kite::ParticleEmitterConfig cfg;
        cfg.TextureCols = 2u;
        cfg.TextureRows = 2u;
        cfg.TotalFrames = 4u;
        cfg.BlendMode = Kite::ParticleBlendMode::AlphaBlend;

        Kite::VFXMaterialSettings mat{};
        Kite::PerspectiveCamera camera(60.0f, 16.0f / 9.0f, 0.1f, 500.0f);
        camera.SetPosition(glm::vec3(0.0f, 0.0f, -160.0f));
        camera.SetRotation(glm::vec3(0.0f));

        const auto header = Kite::VFXRenderPlanner::BuildEmitterHeader(
            cfg, mat, glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));

        PackAndSortResult res;
        Kite::VFXRenderPlanner::PackPoolParticles(pool, cfg, res.Particles);

        Kite::RenderVFXEmitterBatch batch{};
        batch.ParticleCount = kCount;
        batch.BlendMode = Kite::VFXBlendMode::AlphaBlend;
        batch.SimulationSpace = Kite::VFXSimulationSpaceMode::World;

        std::vector<Kite::VFXSortKey> scratch;
        Kite::VFXRenderPlanner::BuildSortedIndices(res.Particles.data(), header, batch, camera, scratch, res.Indices);
        return res;
    }

    bool TestRenderPlannerParallelPackAndSort() {
        std::cout << "[Test] RenderPlannerParallelPackAndSort...\n";
        bool ok = true;
        const auto r1 = RunPackAndSortPass(1u);
        const auto r4 = RunPackAndSortPass(4u);

        ok &= Check(r1.Particles.size() == 4096u, "PackPoolParticles count mismatch");
        ok &= Check(r1.Particles.size() == r4.Particles.size(), "Parallel pack size mismatch");
        ok &= Check(std::memcmp(r1.Particles.data(), r4.Particles.data(),
                                r1.Particles.size() * sizeof(Kite::VFXRenderParticle)) == 0,
                    "Parallel PackPoolParticles must match serial byte-for-byte");
        ok &= Check(r1.Indices == r4.Indices, "Parallel BuildSortedIndices must match serial exactly");

        // Verify monotonic back-to-front depth ordering for camera looking toward +Z from z=-160
        // (view space -z increases as world.z increases, wait: let's check view matrix sign directly)
        Kite::PerspectiveCamera camera(60.0f, 16.0f / 9.0f, 0.1f, 500.0f);
        camera.SetPosition(glm::vec3(0.0f, 0.0f, -160.0f));
        camera.SetRotation(glm::vec3(0.0f));
        const glm::mat4& view = camera.GetViewMatrix();
        for (size_t k = 1; k < r4.Indices.size(); ++k) {
            const float dPrev = -(view * glm::vec4(r4.Particles[r4.Indices[k - 1u]].Position, 1.0f)).z;
            const float dCurr = -(view * glm::vec4(r4.Particles[r4.Indices[k]].Position, 1.0f)).z;
            if (dPrev + 1e-5f < dCurr) {
                ok &= Check(false, "Sorted indices must be non-increasing in view depth");
                break;
            }
        }
        return ok;
    }

    bool TestRibbonRingBufferScaleAndTeleportCut() {
        std::cout << "[Test] RibbonRingBufferScaleAndTeleportCut (1,000 trails)...\n";
        bool ok = true;

        constexpr uint32_t kTrails = 1000u;
        constexpr uint32_t kMaxNodes = 32u;
        Kite::ParticlePool pool(kTrails);
        for (uint32_t i = 0u; i < kTrails; ++i) {
            Kite::ParticleSpawnData sd{};
            sd.Position = glm::vec3(static_cast<float>(i), 0.0f, 0.0f);
            sd.Lifetime = 10.0f;
            sd.StartSize = 1.0f;
            sd.ParticleUID = i + 1u;
            pool.Spawn(sd);
        }

        Kite::ParticleEmitterConfig cfg;
        cfg.Ribbon.Width = 0.5f;
        cfg.Ribbon.MinVertexDistance = 0.01f;
        cfg.Ribbon.MaxNodesPerTrail = kMaxNodes;
        cfg.Ribbon.MaxLifetime = 5.0f;

        Kite::VFXRibbonBuilder builder;
        const auto t0 = std::chrono::steady_clock::now();
        for (int step = 0; step < 60; ++step) {
            auto& pos = pool.GetPositions();
            for (uint32_t i = 0u; i < kTrails; ++i) {
                pos[i].y += 0.25f;
                pos[i].x += 0.05f * std::sin(static_cast<float>(step) * 0.2f);
            }
            builder.Update(pool, cfg, 1u, 1.0f / 60.0f, false, glm::mat4(1.0f));
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double totalMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        std::cout << "[Metric] VFXRibbonBuilder 1000 trails x 60 steps = " << totalMs
                  << " ms (" << (totalMs / 60.0) << " ms/tick)\n";

        ok &= Check(builder.GetActiveTrailCount() == kTrails, "Expected 1000 active trails");
        const auto& out = builder.GetOutput();
        ok &= Check(out.Nodes.size() == kTrails * kMaxNodes, "Ring buffer must cap exactly at 1000 * 32 nodes");
        ok &= Check(out.Indices.size() == kTrails * (kMaxNodes - 1u) * 6u, "Ribbon index count mismatch");
        ok &= Check((out.Nodes.front().SegmentFlags & Kite::VFXRibbonSegmentFlag_StripStart) != 0u,
                    "Missing StripStart flag on trail head");
        ok &= Check((out.Nodes[kMaxNodes - 1u].SegmentFlags & Kite::VFXRibbonSegmentFlag_StripEnd) != 0u,
                    "Missing StripEnd flag on trail tail");

        const uint32_t epochBeforeCut = builder.GetContinuityEpoch();
        builder.Update(pool, cfg, 1u, 1.0f / 60.0f, true, glm::mat4(1.0f));
        ok &= Check(builder.GetContinuityEpoch() > epochBeforeCut, "Teleport cut must advance continuity epoch");
        ok &= Check(builder.GetActiveTrailCount() == kTrails, "New epoch trails re-created on teleport tick");

        // Advance past DeathFadeDuration so detached pre-cut trails retire cleanly
        for (int step = 0; step < 40; ++step) {
            pool.GetPositions()[0].y += 0.25f;
            builder.Update(pool, cfg, 1u, 0.05f, false, glm::mat4(1.0f));
        }
        ok &= Check(builder.GetOutput().Nodes.size() <= kTrails * kMaxNodes,
                    "Detached trails must retire after fadeout");
        return ok;
    }

    bool TestParticlePoolLazyMemoryAndTelemetry() {
        std::cout << "[Test] ParticlePoolLazyMemoryAndTelemetry...\n";
        bool ok = true;
        auto& reg = Kite::MemoryTelemetryRegistry::Get();
        const uint64_t baseVfxBytes = reg.GetDomainStats(Kite::MemoryDomain::VFXPools).CurrentBytes;

        constexpr uint32_t kCap = 10000u;
        uint64_t lazyBytes = 0ull;
        {
            Kite::ParticleEmitterConfig cfg;
            cfg.MaxParticles = kCap;
            cfg.EmissionRate = 1000.0f;
            cfg.Enable3DOrientation = false;
            cfg.Modules.TextureSheet = false;
            cfg.Modules.Color = true;
            cfg.Modules.Rotation = true;
            cfg.Modules.Size = true;

            Kite::ParticleSystem sys(cfg);
            for (int tick = 0; tick < 10; ++tick) {
                sys.Update(1.0f / 60.0f, glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
            }

            const auto& pool = sys.GetPool();
            ok &= Check(!pool.HasUVFlipbookStorage(), "2D billboard must not allocate UV/flipbook block");
            ok &= Check(!pool.HasColorMultiplierStorage(), "Default color multiplier must stay unallocated");
            ok &= Check(!pool.HasCustomDataStorage(), "Unused CustomData must stay unallocated");
            ok &= Check(!pool.Has3DTransformStorage(), "2D billboard must not allocate 3D transform block");

            lazyBytes = pool.GetMemoryUsageBytes();
            ok &= Check(lazyBytes == 136ull * kCap, "Expected 136 B/particle for core 2D SoA");

            const uint64_t liveAfterLazy = reg.GetDomainStats(Kite::MemoryDomain::VFXPools).CurrentBytes;
            ok &= Check(liveAfterLazy >= baseVfxBytes + lazyBytes, "MemoryTelemetry must reflect lazy pool allocation");
        }

        uint64_t fullBytes = 0ull;
        {
            Kite::ParticlePool fullPool(kCap);
            Kite::ParticleSpawnData sd{};
            sd.Has3DTransform = true;
            sd.Scale3D = glm::vec3(1.5f);
            sd.CustomData = glm::vec4(1.0f, 2.0f, 3.0f, 4.0f);
            sd.UVOffsetScale = glm::vec4(0.0f, 0.0f, 0.5f, 0.5f);
            sd.ColorMultiplier = glm::vec4(0.5f, 0.5f, 0.5f, 1.0f);
            fullPool.Spawn(sd);

            ok &= Check(fullPool.HasUVFlipbookStorage(), "Custom UV must allocate UV block");
            ok &= Check(fullPool.HasColorMultiplierStorage(), "Custom color multiplier must allocate ColorMul block");
            ok &= Check(fullPool.HasCustomDataStorage(), "Non-zero CustomData must allocate CustomData block");
            ok &= Check(fullPool.Has3DTransformStorage(), "3D spawn must allocate 3D transform block");

            fullBytes = fullPool.GetMemoryUsageBytes();
            ok &= Check(fullBytes == 241ull * kCap, "Expected 241 B/particle when all 4 optional blocks are active");

            const uint64_t liveDuringFull = reg.GetDomainStats(Kite::MemoryDomain::VFXPools).CurrentBytes;
            ok &= Check(liveDuringFull >= baseVfxBytes + fullBytes, "Telemetry must update when lazy blocks allocate");
        }

        const double savingsRatio = 1.0 - static_cast<double>(lazyBytes) / static_cast<double>(fullBytes);
        std::cout << "[Metric] ParticlePool 10K lazy=" << lazyBytes << " B vs full=" << fullBytes
                  << " B (savings=" << (savingsRatio * 100.0) << "%)\n";
        ok &= Check(savingsRatio >= 0.40, "Expected >= 40% RAM reduction on 2D billboards");

        const uint64_t endVfxBytes = reg.GetDomainStats(Kite::MemoryDomain::VFXPools).CurrentBytes;
        ok &= Check(endVfxBytes == baseVfxBytes, "VFXPools telemetry must return to baseline after pool destruction");
        return ok;
    }

    bool TestVfxCompileQueueEnkiTs(Kite::u32 threads) {
        std::cout << "[Test] VFXCompileQueue enkiTS (" << threads << " thread(s))...\n";
        bool ok = true;
        Kite::JobSystem::Shutdown();
        Kite::JobSystem::Init(threads);

        Kite::VFXCompileQueue queue;

        auto makeReq = [](uint64_t sessionId, uint64_t assetId, uint64_t rev, uint32_t delayMs) {
            Kite::VFXCompileRequest req{};
            req.AssetUUID = assetId;
            req.SemanticRevision = rev;
            req.SessionID = sessionId;
            req.EmitterId = "emitter-0";
            req.Target.Native = false;
            req.ArtificialDelayMsForTest = delayMs;
            req.EffectSnapshot = Kite::CreateDefaultParticleEffect("CompileTestEffect");
            req.EffectSnapshot.Emitters.resize(1);
            req.EffectSnapshot.Emitters[0].Id = "emitter-0";
            return req;
        };

        queue.Enqueue(makeReq(10ull, 1ull, 1ull, 5u));
        queue.Enqueue(makeReq(10ull, 1ull, 2ull, 5u));
        queue.Enqueue(makeReq(10ull, 1ull, 3ull, 0u));

        queue.Enqueue(makeReq(77ull, 2ull, 1ull, 10u));
        queue.CancelSession(77ull);

        queue.WaitForIdle();

        std::vector<Kite::VFXCompileResult> results;
        queue.PollCompleted(results);
        bool sawRev3 = false;
        bool sawCancelled = false;
        for (const auto& r : results) {
            if (r.SessionID == 77ull) sawCancelled = true;
            if (r.SessionID == 10ull && r.SemanticRevision == 3ull && r.Success) sawRev3 = true;
        }
        ok &= Check(!sawCancelled, "Cancelled session must produce no completed results");
        ok &= Check(sawRev3, "Latest non-cancelled revision must complete cleanly");

        queue.Shutdown();
        ok &= Check(!queue.HasPendingWork(), "CompileQueue must be idle after Shutdown");
        return ok;
    }

} // namespace

int main() {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    Kite::Log::Init();

    bool ok = true;
    ok &= TestCpuVfxDeterminism();
    ok &= TestRenderPlannerParallelPackAndSort();
    ok &= TestRibbonRingBufferScaleAndTeleportCut();
    ok &= TestParticlePoolLazyMemoryAndTelemetry();
    ok &= TestVfxCompileQueueEnkiTs(1u);
    ok &= TestVfxCompileQueueEnkiTs(4u);

    Kite::JobSystem::Shutdown();
    Kite::Log::Shutdown();

    if (!ok) {
        std::cerr << "[KiteM29ECpuVfxConcurrencyTests] FAILED\n";
        return 1;
    }
    std::cout << "[KiteM29ECpuVfxConcurrencyTests] PASSED\n";
    return 0;
}
