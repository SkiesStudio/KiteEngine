#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include "Test_MinimalRenderSettings.hpp"
#include <Kite/VFXCompileQueue.hpp>
#include <Kite/VFXGraph.hpp>
#include <Kite/VFXProgramIR.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    Kite::RenderVFXGpuEmitterStep MakeBasicGpuStep(uint64_t poolKey,
                                                   uint32_t capacity,
                                                   uint64_t logicalTickId,
                                                   uint32_t pendingSpawns,
                                                   uint32_t batchIndex,
                                                   bool resetPool,
                                                   const glm::vec4& startColor = glm::vec4(1.0f),
                                                   float lifeMin = 0.08f,
                                                   float lifeMax = 0.14f) {
        Kite::RenderVFXGpuEmitterStep step{};
        step.PersistentPoolKey = poolKey;
        step.LogicalTickID = logicalTickId;
        step.PoolCapacity = capacity;
        step.BatchIndex = batchIndex;
        step.ResetPool = resetPool;
        step.SimulateStep = true;
        step.RequiresViewSort = false;

        auto& p = step.Params;
        p.LocalToWorld = glm::mat4(1.0f);
        p.TimeAndDrag = glm::vec4(1.0f / 60.0f, static_cast<float>(logicalTickId) / 60.0f, 0.0f, 0.0f);
        p.Ranges0 = glm::vec4(lifeMin, lifeMax, 0.5f, 1.0f);
        p.Ranges1 = glm::vec4(0.3f, 0.3f, 0.3f, 0.3f);
        p.StartColor = startColor;
        p.EndColor = startColor;
        p.ShapeParams = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);
        p.ShapeDirAndSurface = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
        p.CountsAndSeed = glm::uvec4(capacity, pendingSpawns, 12345u, static_cast<uint32_t>(poolKey & 0xFFFFu));
        p.FlagsAndBridge = glm::uvec4(0u, 0u, 0u, resetPool ? 4u : 0u);
        p.IndirectAndFlipbook = glm::uvec4(6u, 1u, 1000u, (1u) | (1u << 8u));
        return step;
    }

    Kite::RenderVFXEmitterBatch MakeBasicGpuBatch(uint64_t poolKey, uint32_t capacity) {
        Kite::RenderVFXEmitterBatch batch{};
        batch.IsGpuIndirect = true;
        batch.RequiresViewSort = false;
        batch.GpuPoolKey = poolKey;
        batch.GpuPoolCapacity = capacity;
        batch.GeometryMode = Kite::VFXGeometryMode::Billboard;
        batch.BlendMode = Kite::VFXBlendMode::Additive;
        batch.ShadingModel = Kite::VFXShadingModel::Unlit;
        batch.BoundsMin = glm::vec3(-50.0f);
        batch.BoundsMax = glm::vec3(50.0f);
        batch.HasValidBounds = true;
        return batch;
    }

    bool RunBackendTests(Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        std::cout << "[Backend] Testing " << tag << "...\n";

        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
            return true;
        }
        struct DeviceGuard {
            ~DeviceGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } dGuard;

        bool ok = true;
        RHISceneRenderer renderer;
        if (!renderer.Init(device, false)) {
            return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed");
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev;
            RHISceneRenderer* R;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (R) R->Shutdown();
            }
        } rGuard{ &device, &renderer };

        constexpr uint32_t kW = 128u;
        constexpr uint32_t kH = 128u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M29E_Col");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!col.Init(colDesc) ||
            !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M29E_Dep"))) {
            return Check(false, std::string(tag) + ": Failed creating RT textures");
        }

        auto viewTargets = std::make_shared<RHI::RHIViewTargets>();
        RHI::RHIViewTargetDesc vtDesc{};
        vtDesc.Width = kW;
        vtDesc.Height = kH;
        vtDesc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        vtDesc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
        vtDesc.Samples = 1u;
        vtDesc.HistoryCount = 2u;
        vtDesc.OwnPrimary = false;
        vtDesc.EnableNormal = true;
        vtDesc.EnableVelocity = true;
        if (!viewTargets->Configure(vtDesc, &col, &dep)) {
            return Check(false, std::string(tag) + ": RHIViewTargets::Configure failed");
        }

        PerspectiveCamera cam;
        cam.SetPosition(glm::vec3(0.0f, 1.0f, 12.0f));
        cam.SetPerspective(60.0f, 1.0f, 0.1f, 500.0f);

        SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        settings.EnableClusteredLighting = false;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableDecals = false;
        settings.EnableTAA = false;

        // 1. 32 Concurrent GPU Emitters — Alive + Free == Capacity & Barrier Budget <= 4
        {
            constexpr uint32_t kEmitterCount = 32u;
            uint32_t maxSteadyBarriers = 0u;
            for (uint32_t frame = 0u; frame < 16u; ++frame) {
                RenderWorld world{};
                for (uint32_t i = 0u; i < kEmitterCount; ++i) {
                    const uint64_t poolKey = 0x10000ull + i;
                    const uint32_t cap = 256u + (i % 4u) * 128u;
                    VFXEmitterHeader hdr{};
                    hdr.LocalToWorld = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<float>(i % 8u), 0.0f, 0.0f));
                    world.VFX.EmitterHeaders.push_back(hdr);
                    world.VFX.Batches.push_back(MakeBasicGpuBatch(poolKey, cap));
                    world.VFX.GpuEmitters.push_back(
                        MakeBasicGpuStep(poolKey, cap, static_cast<uint64_t>(frame) + 1ull, 32u, i, frame == 0u));
                }

                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, frame == 0u);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + ": 32-emitter frame failed");
                if (frame > 0u) {
                    const uint32_t barriers = renderer.GetLastVFXSimulationBarrierCount();
                    maxSteadyBarriers = std::max(maxSteadyBarriers, barriers);
                    ok &= Check(barriers <= 4u,
                                std::string(tag) + ": Expected <= 4 barriers on steady-state stage-batched frame, got " +
                                std::to_string(barriers));
                }
            }
            std::cout << "[Metric] " << tag << " 32 emitters max steady barriers = " << maxSteadyBarriers << "\n";

            for (uint32_t i = 0u; i < kEmitterCount; ++i) {
                VFXGpuPoolCountersReadback rb{};
                const uint64_t poolKey = 0x10000ull + i;
                ok &= Check(renderer.InspectVFXGpuPoolCountersForTest(poolKey, rb) && rb.Valid,
                            std::string(tag) + ": Counter readback missing for pool " + std::to_string(i));
                ok &= Check(rb.AliveCount + rb.FreeCount == rb.Capacity,
                            std::string(tag) + ": Pool invariant Alive + Free == Capacity violated");
                ok &= Check(rb.AliveCount > 0u && rb.IndirectInstanceNum == rb.AliveCount,
                            std::string(tag) + ": IndirectInstanceNum must match AliveCount > 0");
            }
        }

        // 2. Zero-Recompile Live ExposedParam CBV (0 DXC recompiles across 10 mutations + live GPU readback change)
        {
            ParticleEffectDefinition effect = CreateDefaultParticleEffect("ExposedParamGpuTest");
            VFXExposedParameter colorParam{};
            colorParam.ParamId = "tintColor";
            colorParam.DisplayName = "Tint Color";
            colorParam.Type = VFXValueType::Color;
            colorParam.DefaultValue = VFXTypedValue::FromColor(glm::vec4(0.1f, 0.9f, 0.2f, 1.0f));
            effect.ExposedParameters.push_back(colorParam);

            effect.Emitters.resize(1);
            auto& em = effect.Emitters[0];
            em.Id = "em-cbv";
            em.RequestedRoute = VFXExecutionRoute::GPU;
            em.VisualGraph.Enabled = true;

            VFXGraphNode initCtx{};
            initCtx.NodeId = "init";
            initCtx.Kind = VFXGraphNodeKind::InitializeContext;
            initCtx.Stage = VFXGraphStage::Initialize;

            VFXGraphNode updateCtx{};
            updateCtx.NodeId = "update";
            updateCtx.Kind = VFXGraphNodeKind::UpdateContext;
            updateCtx.Stage = VFXGraphStage::Update;

            VFXGraphNode epNode{};
            epNode.NodeId = "ep-tint";
            epNode.Kind = VFXGraphNodeKind::ExposedParam;
            epNode.Stage = VFXGraphStage::Initialize;
            epNode.ParamId = "tintColor";

            em.VisualGraph.Nodes = { initCtx, updateCtx, epNode };
            em.VisualGraph.Links = {
                VFXGraphLink{ "l1", "ep-tint", "value", "init", "colorOverride" }
            };

            const uint64_t hash0 = VFXEffectCompiler::ComputeStructuralHash(effect, em);

            VFXCompileQueue queue;
            VFXCompileRequest req{};
            req.AssetUUID = 0x5555ull;
            req.SemanticRevision = 1ull;
            req.DeviceEpoch = device.GetEpoch();
            req.SessionID = 1ull;
            req.EmitterId = em.Id;
            req.Target.Backend = backend;
            req.Target.Format = (backend == RHI::RHIType::Vulkan)
                ? RHI::RHIShaderFormat::SPIRV
                : RHI::RHIShaderFormat::DXIL;
            req.Target.Native = true;
            req.EffectSnapshot = effect;

            queue.Enqueue(req);
            queue.WaitForIdle();

            std::vector<VFXCompileResult> results;
            queue.PollCompleted(results);
            ok &= Check(results.size() == 1u && results[0].Success && results[0].UsesCustomShader,
                        std::string(tag) + ": Custom ExposedParam shader compile failed");
            const uint64_t compilesAfterFirst = queue.ShaderCompileCount();
            ok &= Check(compilesAfterFirst == 1ull,
                        std::string(tag) + ": Expected exactly 1 initial DXC compile");

            std::shared_ptr<const VFXReadyGeneration> gen;
            std::vector<VFXGraphDiagnostic> genDiags;
            ok &= Check(VFXCompileQueue::FinalizeGeneration(
                            results[0], device.GetEpoch(), renderer.GetVFXSimulationPipelineLayout(), gen, &genDiags) &&
                        gen && gen->SpawnPipeline && gen->UpdateAndCompactPipeline,
                        std::string(tag) + ": FinalizeGeneration with m_LayoutIndirectDispatch must succeed");

            renderer.RegisterVFXCustomGeneration(hash0, gen);

            // Mutate ExposedParam default value 10 times; hash must remain invariant and 0 DXC recompiles occur!
            for (int mut = 1; mut <= 10; ++mut) {
                effect.ExposedParameters[0].DefaultValue =
                    VFXTypedValue::FromColor(glm::vec4(0.95f, 0.1f, 0.05f * static_cast<float>(mut), 1.0f));
                const uint64_t hashMut = VFXEffectCompiler::ComputeStructuralHash(effect, em);
                ok &= Check(hashMut == hash0,
                            std::string(tag) + ": StructuralHash changed when mutating ExposedParam value");

                VFXCompileRequest mutReq = req;
                mutReq.SemanticRevision = static_cast<uint64_t>(mut + 1);
                mutReq.EffectSnapshot = effect;
                queue.Enqueue(mutReq);
                queue.WaitForIdle();
                queue.PollCompleted(results);
                ok &= Check(results.size() == 1u && results[0].Success && results[0].CacheHit,
                            std::string(tag) + ": Expected bytecode cache hit after ExposedParam value edit");
            }
            ok &= Check(queue.ShaderCompileCount() == compilesAfterFirst,
                        std::string(tag) + ": ExposedParam mutations must trigger 0 DXC recompiles");
            std::cout << "[Metric] " << tag << " ExposedParam DXC compile count after 10 value edits = "
                      << queue.ShaderCompileCount() << "\n";

            // Render tick 1 with green ExposedParam value (0.1, 0.9, 0.2, 1.0)
            const uint64_t cbvPoolKey = 0x20001ull;
            const auto bindings = VFXEffectCompiler::BuildExposedParamBindings(effect);
            ok &= Check(bindings.size() == 1u && bindings[0].SlotIndex == 0u,
                        std::string(tag) + ": ExposedParam binding slot mismatch");

            auto runCbvFrame = [&](uint64_t tickId, const glm::vec4& liveColor, bool reset) {
                RenderWorld world{};
                VFXEmitterHeader hdr{};
                hdr.LocalToWorld = glm::mat4(1.0f);
                world.VFX.EmitterHeaders.push_back(hdr);
                world.VFX.Batches.push_back(MakeBasicGpuBatch(cbvPoolKey, 128u));
                auto step = MakeBasicGpuStep(cbvPoolKey, 128u, tickId, 2u, 0u, reset, glm::vec4(1.0f), 2.0f, 2.0f);
                step.CustomShaderKey = hash0;
                step.Params.BridgeSliceAndReserved = glm::uvec4(0u, 1u, 0u, 0u);
                step.Params.ExposedParams[0] = liveColor;
                world.VFX.GpuEmitters.push_back(step);
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
                return device.WaitIdle() && renderer.WasLastRenderSuccessful();
            };

            ok &= Check(runCbvFrame(1ull, glm::vec4(0.1f, 0.9f, 0.2f, 1.0f), true),
                        std::string(tag) + ": Live ExposedParam frame 1 failed");
            ok &= Check(runCbvFrame(2ull, glm::vec4(0.95f, 0.1f, 0.15f, 1.0f), false),
                        std::string(tag) + ": Live ExposedParam frame 2 failed");

            std::vector<VFXRenderParticle> particles;
            ok &= Check(renderer.InspectVFXRenderParticlesForTest(cbvPoolKey, particles) && particles.size() == 128u,
                        std::string(tag) + ": RenderParticles readback failed");

            bool foundGreen = false;
            bool foundRed = false;
            for (const auto& rp : particles) {
                if (rp.ParticleUID == 1u || rp.ParticleUID == 2u) {
                    const glm::vec2 rg = glm::unpackHalf2x16(rp.ColorRG_Half);
                    if (rg.y > rg.x + 0.4f) foundGreen = true;
                } else if (rp.ParticleUID == 3u || rp.ParticleUID == 4u) {
                    const glm::vec2 rg = glm::unpackHalf2x16(rp.ColorRG_Half);
                    if (rg.x > rg.y + 0.4f) foundRed = true;
                }
            }
            ok &= Check(foundGreen && foundRed,
                        std::string(tag) + ": Live ExposedParam CBV update must change GPU particle output without recompiling");

            renderer.UnregisterVFXCustomGeneration(hash0);
            queue.Shutdown();
        }

        // 3. Multi-Emitter BridgeSpawnOffset Isolation
        {
            const uint64_t poolA = 0x30001ull;
            const uint64_t poolB = 0x30002ull;
            RenderWorld world{};
            VFXEmitterHeader hdr{};
            hdr.LocalToWorld = glm::mat4(1.0f);
            world.VFX.EmitterHeaders.push_back(hdr);
            world.VFX.EmitterHeaders.push_back(hdr);
            world.VFX.Batches.push_back(MakeBasicGpuBatch(poolA, 64u));
            world.VFX.Batches.push_back(MakeBasicGpuBatch(poolB, 64u));

            VFXGpuBridgeSpawn bsA{};
            bsA.Position = glm::vec3(100.0f, 2.0f, 0.0f);
            bsA.Scale = 1.0f;
            bsA.Color = glm::vec4(1.0f);
            bsA.SeedSalt = 11u;

            VFXGpuBridgeSpawn bsB{};
            bsB.Position = glm::vec3(-200.0f, 5.0f, 0.0f);
            bsB.Scale = 1.0f;
            bsB.Color = glm::vec4(1.0f);
            bsB.SeedSalt = 22u;

            world.VFX.GpuBridgeSpawns = { bsA, bsB };

            auto stepA = MakeBasicGpuStep(poolA, 64u, 1ull, 0u, 0u, true, glm::vec4(1.0f), 2.0f, 2.0f);
            stepA.BridgeSpawnOffset = 0u;
            stepA.BridgeSpawnCount = 1u;
            stepA.Params.FlagsAndBridge.z = 1u;
            stepA.Params.BridgeSliceAndReserved.x = 0u;

            auto stepB = MakeBasicGpuStep(poolB, 64u, 1ull, 0u, 1u, true, glm::vec4(1.0f), 2.0f, 2.0f);
            stepB.BridgeSpawnOffset = 1u;
            stepB.BridgeSpawnCount = 1u;
            stepB.Params.FlagsAndBridge.z = 1u;
            stepB.Params.BridgeSliceAndReserved.x = 1u;

            world.VFX.GpuEmitters = { stepA, stepB };

            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": BridgeSpawnOffset frame failed");

            std::vector<VFXRenderParticle> partA, partB;
            ok &= Check(renderer.InspectVFXRenderParticlesForTest(poolA, partA) &&
                        renderer.InspectVFXRenderParticlesForTest(poolB, partB),
                        std::string(tag) + ": Failed readback for bridge pools");

            bool hitA = false;
            bool hitB = false;
            for (const auto& rp : partA) {
                if (rp.ParticleUID == 1u && std::abs(rp.Position.x - 100.0f) < 1.0f) hitA = true;
            }
            for (const auto& rp : partB) {
                if (rp.ParticleUID == 1u && std::abs(rp.Position.x - (-200.0f)) < 1.0f) hitB = true;
            }
            ok &= Check(hitA && hitB,
                        std::string(tag) + ": BridgeSpawnOffset must isolate multi-emitter bridge spawns cleanly");
        }

        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(tag) + ": Zero RHI validation errors allowed");
        return ok;
    }

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }

    bool ok = true;
    ok &= RunBackendTests(Kite::RHI::RHIType::Direct3D12);
    ok &= RunBackendTests(Kite::RHI::RHIType::Vulkan);

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "[KiteM29EGpuSimAndExposedCBVTests] FAILED\n";
        return 1;
    }
    std::cout << "[KiteM29EGpuSimAndExposedCBVTests] PASSED\n";
    return 0;
}
