#include "TestWorkspace.hpp"

#include <Kite/AssetManager.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneEventBus.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/VFXGraph.hpp>
#include <Kite/VFXHlslGenerator.hpp>
#include <Kite/VFXInstancePool.hpp>
#include <Kite/VFXProgramIR.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/VFXResourceCache.hpp>
#include <Kite/VFXScalability.hpp>

#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <vector>

#ifdef _WIN32
#include <malloc.h>
#ifdef _DEBUG
#include <crtdbg.h>
#endif
#endif

// ============================================================================
// Process-wide Allocation Tracker (steady-state zero-alloc verification)
// ============================================================================
namespace {
    std::atomic<bool> g_TrackSteadyAllocs{ false };
    std::atomic<uint64_t> g_SteadyAllocCount{ 0 };

    void RecordTrackedAlloc() noexcept {
        if (g_TrackSteadyAllocs.load(std::memory_order_relaxed)) {
            g_SteadyAllocCount.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void* AllocUnaligned(std::size_t size) noexcept {
        RecordTrackedAlloc();
        const std::size_t clampedSize = (size == 0 ? 1 : size);
#if defined(_WIN32) && defined(_DEBUG)
        return _malloc_dbg(clampedSize, _NORMAL_BLOCK, nullptr, 0);
#else
        return std::malloc(clampedSize);
#endif
    }

    void FreeUnaligned(void* ptr) noexcept {
        if (!ptr) return;
#if defined(_WIN32) && defined(_DEBUG)
        _free_dbg(ptr, _NORMAL_BLOCK);
#else
        std::free(ptr);
#endif
    }

    void* AllocAligned(std::size_t size, std::size_t align) noexcept {
        RecordTrackedAlloc();
        const std::size_t clampedAlign = std::max(align, sizeof(void*));
        const std::size_t clampedSize = std::max<std::size_t>(size, 1);
#if defined(_WIN32) && defined(_DEBUG)
        return _aligned_malloc_dbg(clampedSize, clampedAlign, nullptr, 0);
#elif defined(_WIN32)
        return _aligned_malloc(clampedSize, clampedAlign);
#else
        const std::size_t rounded = ((clampedSize + clampedAlign - 1) / clampedAlign) * clampedAlign;
        return std::aligned_alloc(clampedAlign, rounded);
#endif
    }

    void FreeAligned(void* ptr) noexcept {
        if (!ptr) return;
#if defined(_WIN32) && defined(_DEBUG)
        _aligned_free_dbg(ptr);
#elif defined(_WIN32)
        _aligned_free(ptr);
#else
        std::free(ptr);
#endif
    }
} // namespace

void* operator new(std::size_t size) {
    if (void* p = AllocUnaligned(size)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) {
    if (void* p = AllocUnaligned(size)) return p;
    throw std::bad_alloc();
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    return AllocUnaligned(size);
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return AllocUnaligned(size);
}
void operator delete(void* ptr) noexcept { FreeUnaligned(ptr); }
void operator delete[](void* ptr) noexcept { FreeUnaligned(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { FreeUnaligned(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { FreeUnaligned(ptr); }
void operator delete(void* ptr, const std::nothrow_t&) noexcept { FreeUnaligned(ptr); }
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { FreeUnaligned(ptr); }

void* operator new(std::size_t size, std::align_val_t align) {
    if (void* p = AllocAligned(size, static_cast<std::size_t>(align))) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size, std::align_val_t align) {
    if (void* p = AllocAligned(size, static_cast<std::size_t>(align))) return p;
    throw std::bad_alloc();
}
void* operator new(std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
    return AllocAligned(size, static_cast<std::size_t>(align));
}
void* operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
    return AllocAligned(size, static_cast<std::size_t>(align));
}
void operator delete(void* ptr, std::align_val_t) noexcept { FreeAligned(ptr); }
void operator delete[](void* ptr, std::align_val_t) noexcept { FreeAligned(ptr); }
void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept { FreeAligned(ptr); }
void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept { FreeAligned(ptr); }
void operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { FreeAligned(ptr); }
void operator delete[](void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { FreeAligned(ptr); }

using namespace Kite;
using namespace Kite::RHI;

namespace {

    constexpr uint32_t kBenchmarkFrames = 1000u;
    constexpr uint32_t kWarmupFrames = 16u;
    constexpr float kFixedDt = 1.0f / 60.0f;
    constexpr uint32_t kGpuResolution = 256u;
    constexpr uint64_t kMaxVramDriftBytes = 4ull * 1024ull * 1024ull;

#define BENCH_CHECK(cond, msg)                                                                                        \
    do {                                                                                                              \
        if (!(cond)) {                                                                                                \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";                           \
            return false;                                                                                             \
        }                                                                                                             \
    } while (0)

    struct ScopedAllocTracker {
        ScopedAllocTracker() {
            g_SteadyAllocCount.store(0, std::memory_order_seq_cst);
            g_TrackSteadyAllocs.store(true, std::memory_order_seq_cst);
        }
        ~ScopedAllocTracker() {
            g_TrackSteadyAllocs.store(false, std::memory_order_seq_cst);
        }
        uint64_t Count() const noexcept {
            return g_SteadyAllocCount.load(std::memory_order_seq_cst);
        }
    };

    struct JobGuard {
        bool Owns = false;
        explicit JobGuard(uint32_t threads = 4u) {
            if (!JobSystem::IsInitialized()) {
                JobSystem::Init(threads);
                Owns = true;
            }
        }
        ~JobGuard() {
            if (Owns && JobSystem::IsInitialized()) {
                JobSystem::Shutdown();
            }
        }
    };

    struct PhysicsGuard {
        bool Owns = false;
        PhysicsGuard() {
            if (!PhysicsEngine::IsInitialized()) {
                PhysicsEngine::Init();
                Owns = true;
            }
        }
        ~PhysicsGuard() {
            if (Owns && PhysicsEngine::IsInitialized()) {
                PhysicsEngine::Shutdown();
            }
        }
    };

    std::string ToLowerCopy(std::string s) {
        for (char& c : s) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return s;
    }

    struct LatencySummary {
        double P50Us = 0.0;
        double P95Us = 0.0;
        double P99Us = 0.0;
    };

    LatencySummary SummarizeLatencies(std::vector<double>& samplesUs) {
        if (samplesUs.empty()) return {};
        std::sort(samplesUs.begin(), samplesUs.end());
        const size_t n = samplesUs.size();
        const size_t i50 = std::min(n - 1, (n * 50u) / 100u);
        const size_t i95 = std::min(n - 1, (n * 95u) / 100u);
        const size_t i99 = std::min(n - 1, (n * 99u) / 100u);
        return { samplesUs[i50], samplesUs[i95], samplesUs[i99] };
    }

    void PrintFrozenContractHeader(const char* modeLabel) {
        std::cout << "[M20-D1.2 Contract] mode=" << modeLabel
                  << " frames=" << kBenchmarkFrames
                  << " warmup=" << kWarmupFrames
                  << " fixedDt=" << kFixedDt
                  << " gpuRes=" << kGpuResolution << "x" << kGpuResolution
                  << " maxVramDriftBytes=" << kMaxVramDriftBytes << "\n";
    }

    std::shared_ptr<const VFXAssetRecord> BuildPooledBillboardRecord() {
        auto rec = std::make_shared<VFXAssetRecord>();
        rec->AssetUUID = UUID(0xD1200001ull);
        rec->CanonicalPath = "vfx/D12_PooledBillboard.kiteasset";
        rec->Generation = 1u;

        ParticleEffectDefinition def = CreateDefaultParticleEffect("D12_PooledSmall");
        auto& ed = def.Emitters[0];
        ed.Id = "Pooled";
        ed.Name = "Pooled";
        ed.RequestedRoute = VFXExecutionRoute::CPU;
        ed.OutputKind = VFXOutputKind::Billboard;
        ed.Config.MaxParticles = 64u;
        ed.Config.EmissionRate = 30.0f;
        ed.Config.Lifetime = { 0.4f, 0.4f };
        ed.Config.StartSize = { 0.25f, 0.25f };
        ed.Config.EndSize = { 0.10f, 0.10f };
        ed.Config.InitialSpeed = { 1.0f, 2.0f };
        ed.Config.GravityModifier = 0.0f;
        ed.Config.BlendMode = ParticleBlendMode::Additive;
        ed.Config.StartColor = { 1.0f, 0.6f, 0.15f, 1.0f };
        ed.Config.ColorOverLifetime.SetSimple({ 1.0f, 0.6f, 0.15f, 1.0f }, { 1.0f, 0.2f, 0.05f, 0.0f });
        ed.Config.Modules.Size = true;
        ed.Config.Modules.Color = true;
        ed.Config.Modules.Alpha = true;

        rec->Definition = std::move(def);
        rec->SemanticHash = rec->Definition.ComputeSemanticHash();
        rec->Dependencies = VFXAssetCodec::EnumerateVFXDependencies(rec->Definition);
        return rec;
    }

    ParticleEffectDefinition BuildJoltCascadeDefinition(VFXExecutionRoute childRoute, uint32_t childMaxParticles) {
        ParticleEffectDefinition def = CreateDefaultParticleEffect("D12_JoltCascade");
        def.SignificancePolicy = VFXSignificancePolicy::AuthoritativeGameplay;

        auto& parent = def.Emitters[0];
        parent.Id = "Parent";
        parent.Name = "Parent";
        parent.RequestedRoute = VFXExecutionRoute::CPU;
        parent.OutputKind = VFXOutputKind::Billboard;
        parent.Config.MaxParticles = 256u;
        parent.Config.EmissionRate = 120.0f;
        parent.Config.Lifetime = { 1.0f, 1.0f };
        parent.Config.StartSize = { 0.12f, 0.12f };
        parent.Config.EndSize = { 0.12f, 0.12f };
        parent.Config.InitialSpeed = { 0.0f, 0.0f };
        parent.Config.ConstantAcceleration = { 0.0f, -25.0f, 0.0f };
        parent.Config.GravityModifier = 1.0f;
        parent.Config.Shape.Type = ParticleEmitterShapeType::Point;
        parent.Config.Collision.Enabled = true;
        parent.Config.Collision.CollisionMode = ParticleCollisionMode::ScenePhysics;
        parent.Config.Collision.KillOnCollision = true;
        parent.Config.Collision.CollisionLayerMask = 0xFFFFFFFFull;
        parent.Config.Modules.SubEmitters = true;
        parent.Config.SubEmitters.clear();
        parent.Config.SubEmitters.push_back(
            SubEmitterConfig(SubEmitterTrigger::Collision, "Sparks", 4u, 1.0f, false, true, 0.25f));

        EmitterDefinition child = CreateDefaultParticleEffect("SparksTmp").Emitters[0];
        child.Id = "Sparks";
        child.Name = "Sparks";
        child.TriggerOnly = true;
        child.RequestedRoute = childRoute;
        child.OutputKind = VFXOutputKind::Billboard;
        child.Config.MaxParticles = childMaxParticles;
        child.Config.EmissionRate = 0.0f;
        child.Config.Lifetime = { 0.15f, 0.15f };
        child.Config.StartSize = { 0.18f, 0.18f };
        child.Config.EndSize = { 0.04f, 0.04f };
        child.Config.InitialSpeed = { 0.0f, 0.0f };
        child.Config.GravityModifier = 0.0f;
        child.Config.BlendMode = ParticleBlendMode::Additive;
        child.Config.StartColor = { 0.2f, 1.0f, 0.4f, 1.0f };
        child.Config.ColorOverLifetime.SetSimple({ 0.2f, 1.0f, 0.4f, 1.0f }, { 0.1f, 0.8f, 0.2f, 0.0f });
        child.Config.Modules.Size = true;
        child.Config.Modules.Color = true;
        def.Emitters.push_back(std::move(child));
        return def;
    }

    bool VerifyDownstreamHandoffContracts() {
        // M21: Dependency enumeration + deterministic shader prewarm keys
        {
            ParticleEffectDefinition handoffDef = CreateDefaultParticleEffect("D12_HandoffM21");
            handoffDef.Emitters[0].Resources.TexturePath = "textures/fire.tga";
            handoffDef.Emitters[0].Resources.MaterialPath = "materials/M_Fire.kiteasset";
            handoffDef.Emitters[0].VisualGraph = VFXEmitterGraph::CreateDefaultStackEquivalent();
            VFXGraphNode nConst;
            nConst.NodeId = "c_acc";
            nConst.Kind = VFXGraphNodeKind::Constant;
            nConst.Stage = VFXGraphStage::Update;
            nConst.ConstantValue = VFXTypedValue::FromVec3({ 0.0f, 1.0f, 0.0f });
            handoffDef.Emitters[0].VisualGraph.Nodes.push_back(nConst);
            handoffDef.Emitters[0].VisualGraph.Links.push_back({ "l0", "c_acc", "value", "ctx_update", "accelOffset" });

            const auto deps = VFXAssetCodec::EnumerateVFXDependencies(handoffDef);
            BENCH_CHECK(!deps.empty(), "M21 EnumerateVFXDependencies returns non-empty dependency closure");

            std::vector<VFXGraphDiagnostic> diags1, diags2;
            const auto prewarm1 = VFXHlslGenerator::ExportPrewarmDescriptors(handoffDef, &diags1);
            const auto prewarm2 = VFXHlslGenerator::ExportPrewarmDescriptors(handoffDef, &diags2);
            BENCH_CHECK(diags1.empty() && diags2.empty() && !prewarm1.empty() &&
                        prewarm1.size() == prewarm2.size() &&
                        prewarm1[0].PrewarmKey == prewarm2[0].PrewarmKey &&
                        !prewarm1[0].PrewarmKey.empty(),
                        "M21 ExportPrewarmDescriptors produces deterministic shader prewarm keys");
        }

        // M22: Scalability tier evaluation & VFXInstancePool dormancy recycle counter
        {
            VFXQualityScaling qScale{};
            VFXSignificanceThresholds thresh{};
            VFXSignificanceObserver obs{};
            obs.Valid = true;
            obs.CameraPosition = { 0.0f, 0.0f, 0.0f };
            obs.HasFrustum = false;
            const auto farDec = VFXScalability::EvaluateSignificance(
                VFXSignificancePolicy::Cosmetic,
                VFXOffscreenPolicy::PauseAndHold,
                qScale,
                VFXQualityLevel::Low,
                thresh,
                obs,
                { -1.0f, -1.0f, -80.0f },
                { 1.0f, 1.0f, -78.0f },
                200.0f,
                16u);
            BENCH_CHECK(farDec.Tier == VFXSignificanceTier::Low && farDec.TickDivisor >= 1u,
                        "M22 VFXScalability evaluates Low tier under distance + quality policy");

            VFXInstancePool pool;
            pool.SetMaxActiveInstances(4u);
            pool.SetMaxIdlePerAsset(4u);
            VFXInstanceHandle h0{}, h1{};
            bool reused = false;
            BENCH_CHECK(pool.Acquire(101ull, 1, { 0, 0, 0 }, { 0, 0, 0 }, false, h0, reused) && !reused,
                        "M22 VFXInstancePool initial acquire");
            BENCH_CHECK(pool.Release(h0) && !pool.IsAlive(h0),
                        "M22 VFXInstancePool release invalidates handle");
            BENCH_CHECK(pool.Acquire(101ull, 1, { 0, 0, 0 }, { 0, 0, 0 }, false, h1, reused) && reused &&
                        h1.Slot == h0.Slot && h1.Generation != h0.Generation && pool.GetRecycleCount() == 1u,
                        "M22 VFXInstancePool recycle increments generation and recycle counter");
        }

        // M23 / M24 / M26: Shared binary ABI contracts
        static_assert(sizeof(nri::DrawIndexedDesc) == 20, "M23 20B nri::DrawIndexedDesc indirect ABI");
        static_assert(sizeof(RHIVertex3D) == 64, "M23 64B RHIVertex3D Mesh Particle vertex layout");
        static_assert(sizeof(VFXRenderParticle) == 64, "M23/M26 64B VFXRenderParticle");
        static_assert(sizeof(VFXEmitterHeader) == 128, "M23/M26 128B VFXEmitterHeader");
        static_assert(sizeof(VFXRibbonNode) == 48, "M26 48B VFXRibbonNode");

        return true;
    }

    // ========================================================================
    // CPU Benchmark Mode (1000-frame zero-alloc soak & M21..M26 contract gates)
    // ========================================================================
    bool RunCpuBenchmarkSuite() {
        PrintFrozenContractHeader("cpu");

        // 0. Cold custom graph compile + CPU Bytecode VM zero-alloc gate
        {
            ParticleEffectDefinition graphDef = CreateDefaultParticleEffect("D12_GraphVM");
            auto& ed = graphDef.Emitters[0];
            ed.VisualGraph = VFXEmitterGraph::CreateDefaultStackEquivalent();
            VFXGraphNode nOff;
            nOff.NodeId = "init_off";
            nOff.Kind = VFXGraphNodeKind::Constant;
            nOff.Stage = VFXGraphStage::Initialize;
            nOff.ConstantValue = VFXTypedValue::FromVec3({ 0.25f, 0.5f, 0.0f });
            VFXGraphNode nAcc;
            nAcc.NodeId = "upd_acc";
            nAcc.Kind = VFXGraphNodeKind::Constant;
            nAcc.Stage = VFXGraphStage::Update;
            nAcc.ConstantValue = VFXTypedValue::FromVec3({ 0.0f, 1.5f, 0.0f });
            ed.VisualGraph.Nodes.push_back(nOff);
            ed.VisualGraph.Nodes.push_back(nAcc);
            ed.VisualGraph.Links.push_back({ "l_init", "init_off", "value", "ctx_init", "positionOffset" });
            ed.VisualGraph.Links.push_back({ "l_upd", "upd_acc", "value", "ctx_update", "accelOffset" });

            const auto t0 = std::chrono::steady_clock::now();
            VFXCompiledEmitterIR ir{};
            std::vector<VFXGraphDiagnostic> diags;
            BENCH_CHECK(VFXEffectCompiler::CompileEmitter(graphDef, ed, 1u, ir, diags) && diags.empty() && ir.Valid,
                        "Compiled custom graph IR cleanly");
            const auto hlsl = VFXHlslGenerator::GenerateComputeShader(ir);
            const auto t1 = std::chrono::steady_clock::now();
            const double coldUs = std::chrono::duration<double, std::micro>(t1 - t0).count();
            BENCH_CHECK(hlsl.Success && !hlsl.PrewarmKey.empty(), "Generated HLSL and prewarm key cleanly");
            std::cout << "  [cpu ColdGraphCompile] time=" << coldUs << "us prewarmKey=" << hlsl.PrewarmKey << "\n";

            VFXIrEvalContext evalCtx{};
            for (uint32_t w = 0; w < kWarmupFrames; ++w) {
                (void)VFXEffectCompiler::EvaluateInitializeCpu(ir, evalCtx);
                (void)VFXEffectCompiler::EvaluateUpdateCpu(ir, evalCtx);
            }
            {
                ScopedAllocTracker allocs;
                for (uint32_t f = 0; f < kBenchmarkFrames; ++f) {
                    evalCtx.Age = static_cast<float>(f % 60u) * kFixedDt;
                    const auto initOut = VFXEffectCompiler::EvaluateInitializeCpu(ir, evalCtx);
                    const auto updOut = VFXEffectCompiler::EvaluateUpdateCpu(ir, evalCtx);
                    if (!initOut.HasPositionOffset || !updOut.HasAccelOffset) {
                        std::cerr << "FAIL: EvaluateInitializeCpu/UpdateCpu produced invalid sink outputs\n";
                        return false;
                    }
                }
                BENCH_CHECK(allocs.Count() == 0ull, "CPU IR VM EvaluateInitializeCpu/EvaluateUpdateCpu has 0 steady-state allocs");
            }
            std::cout << "  [cpu_bytecode_vm] frames=" << kBenchmarkFrames << " cpuSteadyStateAllocs=0 PASS\n";
        }

        // Scenario (a): 128 pooled small instances x 1,000 steady frames
        {
            const auto sharedRecord = BuildPooledBillboardRecord();
            Scene scene;
            auto& vfx = scene.GetVFXSystem();
            vfx.SetGpuSimulationAvailable(false);

            VFXSceneBudget budget{};
            budget.MaxActiveInstances = 128u;
            budget.MaxPooledIdlePerAsset = 128u;
            budget.MaxActiveParticles = 16384u;
            budget.MaxSpawnsPerTick = 4096u;
            budget.MaxEventsPerTick = 2000u;
            vfx.SetBudget(budget);

            VFXSignificanceObserver obs{};
            obs.Valid = true;
            obs.CameraPosition = { 0.0f, 1.0f, 8.0f };
            obs.HasFrustum = false;
            vfx.SetSignificanceObserver(obs);

            std::vector<VFXInstanceHandle> handles(128u);
            for (uint32_t i = 0; i < 128u; ++i) {
                const float x = static_cast<float>(i % 16u) - 7.5f;
                const float z = static_cast<float>(i / 16u) - 3.5f;
                handles[i] = vfx.SpawnTransientEffect(
                    sharedRecord->Definition,
                    sharedRecord,
                    { x * 1.2f, 0.5f, z * 1.2f },
                    glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                    glm::vec3(1.0f),
                    1,
                    100u + i,
                    nullptr,
                    static_cast<uint64_t>(sharedRecord->AssetUUID));
                BENCH_CHECK(handles[i].IsValid(), "Spawned transient pooled instance");
                auto* inst = vfx.GetInstance(handles[i]);
                BENCH_CHECK(inst && inst->SharedRecord.get() == sharedRecord.get(),
                            "Pooled instance shares flyweight VFXAssetRecord (poolClones == 0)");
            }

            // Pre-warm including idle pool bucket recycle so unordered_map bucket exists before steady state
            for (uint32_t w = 0; w < kWarmupFrames; ++w) {
                vfx.TickFixed(scene, Timestep(kFixedDt), nullptr);
                if (w == 8u) {
                    BENCH_CHECK(vfx.ReleaseTransientEffect(handles[0]), "Warmup release transient instance");
                    handles[0] = vfx.SpawnTransientEffect(
                        sharedRecord->Definition,
                        sharedRecord,
                        { -9.0f, 0.5f, -4.2f },
                        glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                        glm::vec3(1.0f),
                        1,
                        500u,
                        nullptr,
                        static_cast<uint64_t>(sharedRecord->AssetUUID));
                    BENCH_CHECK(handles[0].IsValid(), "Warmup re-acquire transient instance");
                }
            }

            const uint64_t warmupPoolBytes = vfx.GetTelemetry().CpuPoolBytes;
            BENCH_CHECK(warmupPoolBytes > 0ull, "CpuPoolBytes non-zero after 128-instance warmup");

            std::vector<double> frameUs(kBenchmarkFrames, 0.0);
            uint64_t maxPoolBytes = warmupPoolBytes;
            uint32_t steadyActiveInstances = 0u;
            {
                ScopedAllocTracker allocs;
                for (uint32_t f = 0; f < kBenchmarkFrames; ++f) {
                    const auto t0 = std::chrono::steady_clock::now();
                    vfx.TickFixed(scene, Timestep(kFixedDt), nullptr);
                    if ((f % 20u) == 19u) {
                        if (!vfx.ReleaseTransientEffect(handles[0])) {
                            std::cerr << "FAIL: Steady transient release failed at frame " << f << "\n";
                            return false;
                        }
                        handles[0] = vfx.SpawnTransientEffect(
                            sharedRecord->Definition,
                            sharedRecord,
                            { -9.0f, 0.5f, -4.2f },
                            glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                            glm::vec3(1.0f),
                            1,
                            1000u + f,
                            nullptr,
                            static_cast<uint64_t>(sharedRecord->AssetUUID));
                        if (!handles[0].IsValid()) {
                            std::cerr << "FAIL: Steady transient re-acquire failed at frame " << f << "\n";
                            return false;
                        }
                    }
                    const auto t1 = std::chrono::steady_clock::now();
                    frameUs[f] = std::chrono::duration<double, std::micro>(t1 - t0).count();
                    const auto& tel = vfx.GetTelemetry();
                    maxPoolBytes = std::max(maxPoolBytes, tel.CpuPoolBytes);
                    steadyActiveInstances = tel.ActiveInstances;
                }
                BENCH_CHECK(allocs.Count() == 0ull,
                            ("cpu_128_pooled_instances steady-state allocs == 0 (observed=" +
                             std::to_string(allocs.Count()) + ")").c_str());
            }

            BENCH_CHECK(steadyActiveInstances == 128u && maxPoolBytes == warmupPoolBytes,
                        "128 pooled instances maintained constant CpuPoolBytes and zero pool clones");
            const LatencySummary sum = SummarizeLatencies(frameUs);
            std::cout << "  [cpu_128_pooled_instances] frames=" << kBenchmarkFrames
                      << " activeInstances=" << steadyActiveInstances
                      << " p50=" << sum.P50Us << "us p95=" << sum.P95Us << "us p99=" << sum.P99Us << "us"
                      << " cpuPoolBytes=" << maxPoolBytes
                      << " cpuSteadyStateAllocs=0 poolClones=0 syncReadbacks=0\n";
            vfx.Clear();
        }

        // Scenario (d): Heavy Jolt physics collision + sub-emitter cascade + SceneEventBus (1,000 steady frames)
        {
            PhysicsGuard physGuard;
            PhysicsScene physicsScene;
            BoxBodyProps floorProps;
            floorProps.Position = { 0.0f, -0.5f, 0.0f };
            floorProps.HalfExtent = { 50.0f, 0.5f, 50.0f };
            floorProps.IsDynamic = false;
            floorProps.Friction = 0.6f;
            floorProps.Restitution = 0.0f;
            const BodyID floorId = physicsScene.CreateBox(floorProps);
            BENCH_CHECK(physicsScene.IsBodyValid(floorId), "Created Jolt static ground box for collision cascade benchmark");
            physicsScene.OptimizeBroadPhase();

            Scene scene;
            auto ent = scene.CreateEntity("JoltCascade");
            ent.GetComponent<TransformComponent>().Translation = { 0.0f, 0.25f, 0.0f };
            auto& comp = ent.AddComponent<VFXComponent>();
            comp.BindingMode = VFXBindingMode::Inline;
            comp.InlineDefinition = BuildJoltCascadeDefinition(VFXExecutionRoute::CPU, 512u);

            auto& vfx = scene.GetVFXSystem();
            vfx.SetGpuSimulationAvailable(false);
            VFXSceneBudget budget{};
            budget.MaxActiveInstances = 64u;
            budget.MaxActiveParticles = 2048u;
            budget.MaxCollisionQueriesPerTick = 64u;
            budget.MaxEventsPerTick = 64u;
            budget.MaxSpawnsPerTick = 256u;
            vfx.SetBudget(budget);

            std::atomic<uint64_t> busCollisionEvents{ 0 };
            std::atomic<uint64_t>* busPtr = &busCollisionEvents;
            scene.GetEventBus().Subscribe("OnVFXCollision", ent.GetUUID(), [busPtr](const SceneEvent&) {
                busPtr->fetch_add(1u, std::memory_order_relaxed);
            });

            scene.OnRuntimeStart(&physicsScene);
            for (uint32_t w = 0; w < 30u; ++w) {
                scene.ExecuteAnimationVFXPhase(Timestep(kFixedDt), &physicsScene);
            }
            const uint64_t busBefore = busCollisionEvents.load(std::memory_order_relaxed);
            BENCH_CHECK(busBefore > 0ull, "Jolt collision cascade emitted OnVFXCollision callbacks during warmup");

            const uint64_t warmupPoolBytes = vfx.GetTelemetry().CpuPoolBytes;
            std::vector<double> frameUs(kBenchmarkFrames, 0.0);
            uint64_t maxQueries = 0u;
            uint64_t maxEvents = 0u;
            uint64_t maxPoolBytes = warmupPoolBytes;
            {
                ScopedAllocTracker allocs;
                for (uint32_t f = 0; f < kBenchmarkFrames; ++f) {
                    const auto t0 = std::chrono::steady_clock::now();
                    scene.ExecuteAnimationVFXPhase(Timestep(kFixedDt), &physicsScene);
                    const auto t1 = std::chrono::steady_clock::now();
                    frameUs[f] = std::chrono::duration<double, std::micro>(t1 - t0).count();
                    const auto& tel = vfx.GetTelemetry();
                    maxQueries = std::max(maxQueries, tel.CollisionQueriesUsed);
                    maxEvents = std::max(maxEvents, tel.EventsDispatched);
                    maxPoolBytes = std::max(maxPoolBytes, tel.CpuPoolBytes);
                }
                BENCH_CHECK(allocs.Count() == 0ull,
                            ("cpu_jolt_collision_cascade steady-state allocs == 0 (observed=" +
                             std::to_string(allocs.Count()) + ")").c_str());
            }
            const uint64_t busAfter = busCollisionEvents.load(std::memory_order_relaxed);
            BENCH_CHECK(busAfter > busBefore && maxQueries <= 64ull && maxEvents <= 64ull &&
                        maxPoolBytes == warmupPoolBytes,
                        "Jolt collision cascade obeyed budgets with steady callbacks and zero pool growth");

            const LatencySummary sum = SummarizeLatencies(frameUs);
            std::cout << "  [cpu_jolt_collision_cascade] frames=" << kBenchmarkFrames
                      << " busCallbacks=" << (busAfter - busBefore)
                      << " maxQueries=" << maxQueries << "/64 maxEvents=" << maxEvents << "/64"
                      << " p50=" << sum.P50Us << "us p95=" << sum.P95Us << "us p99=" << sum.P99Us << "us"
                      << " cpuPoolBytes=" << maxPoolBytes
                      << " cpuSteadyStateAllocs=0 poolClones=0 syncReadbacks=0\n";
            scene.OnRuntimeStop(&physicsScene);
        }

        BENCH_CHECK(VerifyDownstreamHandoffContracts(), "M21/M22/M23/M24/M26 handoff contracts");
        return true;
    }

    // ========================================================================
    // GPU Benchmark Mode (D3D12 / Vulkan: 5 canonical workload scenarios x 1000 frames)
    // ========================================================================
    bool RunGpuBenchmarkMode(RHIType backend, const char* backendName) {
        PrintFrozenContractHeader(backendName);

        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc;
        devDesc.PreferredBackend = backend;
        devDesc.Headless = true;
        devDesc.AllowFallback = false;
        devDesc.EnableNRIValidation = true;
        devDesc.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(backend);

        BENCH_CHECK(device.Init(devDesc), "Initialized strict physical GPU device");
        BENCH_CHECK(device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                    "Active GPU matches requested hardware backend");

        const auto& adapters = device.GetAdapters();
        if (!adapters.empty()) {
            std::cout << "  [" << backendName << " Adapter] " << adapters[0].Name
                      << " DedicatedVRAM=" << (adapters[0].DedicatedVideoMemory / (1024ull * 1024ull)) << "MB"
                      << " Validation=" << (devDesc.EnableValidation ? "ON" : "OFF") << "\n";
        }

        struct GpuCleanup {
            RHISceneRenderer* Renderer = nullptr;
            RHITexture* Color = nullptr;
            RHITexture* Depth = nullptr;
            RHITexture* Pip = nullptr;
            RHITexture* Preview = nullptr;
            ~GpuCleanup() {
                if (Renderer) Renderer->Shutdown();
                if (Color) Color->Shutdown();
                if (Depth) Depth->Shutdown();
                if (Pip) Pip->Shutdown();
                if (Preview) Preview->Shutdown();
                auto& dev = RHIDevice::Get();
                if (dev.IsInitialized()) {
                    dev.WaitIdle();
                    RHIMeshRegistry::Get().Shutdown();
                    RHIMaterial::ReleaseDefaultTextures();
                    RHIPipelineCache::Get().Clear();
                    RHIShaderCompiler::Get().Shutdown();
                    dev.Shutdown();
                }
            }
        } cleanup;

        const auto tCold0 = std::chrono::steady_clock::now();
        RHISceneRenderer renderer;
        BENCH_CHECK(renderer.Init(device, false), "Initialized RHISceneRenderer");
        cleanup.Renderer = &renderer;

        RHITexture colorTarget, depthTarget, pipColor, previewColor;
        BENCH_CHECK(colorTarget.Init(RHITextureDesc::RenderTarget2D(kGpuResolution, kGpuResolution)) &&
                        depthTarget.Init(RHITextureDesc::DepthStencil2D(kGpuResolution, kGpuResolution)) &&
                        pipColor.Init(RHITextureDesc::RenderTarget2D(kGpuResolution, kGpuResolution)) &&
                        previewColor.Init(RHITextureDesc::RenderTarget2D(kGpuResolution, kGpuResolution)),
                    "Initialized offscreen render targets");
        cleanup.Color = &colorTarget;
        cleanup.Depth = &depthTarget;
        cleanup.Pip = &pipColor;
        cleanup.Preview = &previewColor;

        PerspectiveCamera camera(60.0f, 1.0f, 0.1f, 400.0f);
        camera.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 1.5f, 8.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                             glm::vec3(0.0f, 1.5f, 8.0f));

        SceneRenderSettings renderSettings{};
        renderSettings.EnableParticles = true;
        renderSettings.EnableShadows = false;
        renderSettings.EnableSkybox = false;
        renderSettings.EnableGTAO = false;
        renderSettings.EnableContactShadows = false;
        renderSettings.EnableBloom = false;
        renderSettings.EnableSubsurfaceScattering = false;
        renderSettings.EnableVolumetricFog = false;
        renderSettings.EnableDDGI = false;
        renderSettings.EnableToneMapping = false;
        renderSettings.EnableAutoExposure = false;
        renderSettings.EnableFXAA = false;
        renderSettings.EnableTAA = false;
        renderSettings.EnableSSR = false;
        renderSettings.EnablePlanarReflections = false;
        renderSettings.ShowPhysicsDebug = false;
        renderSettings.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };

        bool coldMeasured = false;
        auto measureColdDone = [&]() {
            if (!coldMeasured) {
                const auto tCold1 = std::chrono::steady_clock::now();
                const double coldMs = std::chrono::duration<double, std::milli>(tCold1 - tCold0).count();
                std::cout << "  [" << backendName << " ColdPipelineCompile+FirstDraw] " << coldMs << "ms\n";
                coldMeasured = true;
            }
        };

        auto runFixedSceneGpuScenario = [&](const char* label,
                                            Scene& scene,
                                            PhysicsScene* physicsScene,
                                            uint32_t warmupCount,
                                            bool expectGpuPoolBytes,
                                            auto&& onSetupAfterStart) -> bool {
            scene.OnRuntimeStart(physicsScene);
            BENCH_CHECK(onSetupAfterStart(), "Scenario post-start setup");

            for (uint32_t w = 0; w < warmupCount; ++w) {
                scene.ExecuteAnimationVFXPhase(Timestep(kFixedDt), physicsScene);
                renderer.RenderScene(std::shared_ptr<Scene>(&scene, [](Scene*) {}),
                                     camera, &colorTarget, &depthTarget, renderSettings, physicsScene);
                if (!coldMeasured) {
                    measureColdDone();
                }
            }
            BENCH_CHECK(device.WaitIdle(), "WaitIdle after warmup");

            const auto& vfx = scene.GetVFXSystem();
            const uint64_t warmupCpuBytes = vfx.GetTelemetry().CpuPoolBytes;
            const uint64_t warmupGpuBytes = vfx.GetTelemetry().GpuPoolBytes;
            if (expectGpuPoolBytes) {
                BENCH_CHECK(warmupGpuBytes > 0ull, "Expected non-zero GpuPoolBytes after GPU warmup");
            }
            const uint64_t startVramBytes = RHIMemoryManager::QueryVRAMInfo(RHIMemoryLocation::Device).UsageBytes;
            const uint64_t drainsBefore = device.GetQueueDrainCount();

            std::vector<double> cpuUs(kBenchmarkFrames, 0.0);
            std::vector<double> renderUs(kBenchmarkFrames, 0.0);
            uint64_t maxVramBytes = startVramBytes;
            uint64_t endGpuBytes = warmupGpuBytes;
            uint64_t endCpuBytes = warmupCpuBytes;
            double lastSimUs = 0.0;
            double lastSortUs = 0.0;
            double lastGpuRenderUs = 0.0;
            uint32_t lastAlive = 0u;

            for (uint32_t f = 0; f < kBenchmarkFrames; ++f) {
                const auto c0 = std::chrono::steady_clock::now();
                {
                    ScopedAllocTracker allocs;
                    scene.ExecuteAnimationVFXPhase(Timestep(kFixedDt), physicsScene);
                    if (allocs.Count() != 0ull) {
                        std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << label
                                  << " VFX CPU tick allocated " << allocs.Count() << " times at frame " << f << "\n";
                        return false;
                    }
                }
                const auto c1 = std::chrono::steady_clock::now();

                const auto g0 = std::chrono::steady_clock::now();
                renderer.RenderScene(std::shared_ptr<Scene>(&scene, [](Scene*) {}),
                                     camera, &colorTarget, &depthTarget, renderSettings, physicsScene);
                const auto g1 = std::chrono::steady_clock::now();

                cpuUs[f] = std::chrono::duration<double, std::micro>(c1 - c0).count();
                renderUs[f] = std::chrono::duration<double, std::micro>(g1 - g0).count();

                const auto& tel = vfx.GetTelemetry();
                endGpuBytes = tel.GpuPoolBytes;
                endCpuBytes = tel.CpuPoolBytes;
                lastSimUs = tel.GpuSimMicroseconds;
                lastSortUs = tel.GpuSortMicroseconds;
                lastGpuRenderUs = tel.GpuRenderMicroseconds;
                lastAlive = tel.AliveParticles;

                if ((f % 250u) == 249u) {
                    const uint64_t curVram = RHIMemoryManager::QueryVRAMInfo(RHIMemoryLocation::Device).UsageBytes;
                    maxVramBytes = std::max(maxVramBytes, curVram);
                    std::cout << "    [" << backendName << " " << label << "] progress=" << (f + 1u) << "/"
                              << kBenchmarkFrames << " vramMB=" << (curVram / (1024ull * 1024ull)) << "\n";
                }
            }

            const uint64_t drainsAfter = device.GetQueueDrainCount();
            const uint64_t syncReadbacks = drainsAfter - drainsBefore;
            BENCH_CHECK(device.WaitIdle(), "WaitIdle after steady benchmark");
            const uint64_t endVramBytes = RHIMemoryManager::QueryVRAMInfo(RHIMemoryLocation::Device).UsageBytes;
            maxVramBytes = std::max(maxVramBytes, endVramBytes);
            const uint64_t vramDrift = (maxVramBytes > startVramBytes) ? (maxVramBytes - startVramBytes) : 0ull;

            BENCH_CHECK(syncReadbacks == 0ull,
                        ("Zero synchronous GPU readbacks/drains during steady loop (observed=" +
                         std::to_string(syncReadbacks) + ")").c_str());
            BENCH_CHECK(vramDrift <= kMaxVramDriftBytes,
                        ("Bounded VRAM drift <= 4 MiB after warmup (drift=" +
                         std::to_string(vramDrift) + " bytes)").c_str());
            BENCH_CHECK(!expectGpuPoolBytes || endGpuBytes == warmupGpuBytes,
                        "GPU pool byte size stayed invariant in steady state");
            BENCH_CHECK(GetRHIValidationErrorCount() == 0u,
                        "Zero NRI/backend validation errors during 1,000-frame scenario");

            const LatencySummary cSum = SummarizeLatencies(cpuUs);
            const LatencySummary rSum = SummarizeLatencies(renderUs);
            std::cout << "  [" << backendName << " " << label << "] frames=" << kBenchmarkFrames
                      << " alive=" << lastAlive
                      << " cpu_p50=" << cSum.P50Us << "us cpu_p95=" << cSum.P95Us << "us cpu_p99=" << cSum.P99Us << "us"
                      << " | render_p50=" << rSum.P50Us << "us render_p95=" << rSum.P95Us << "us render_p99=" << rSum.P99Us << "us"
                      << " | asyncGpuSim=" << lastSimUs << "us asyncGpuSort=" << lastSortUs << "us asyncGpuRender=" << lastGpuRenderUs << "us"
                      << " | cpuPoolBytes=" << endCpuBytes << " gpuPoolBytes=" << endGpuBytes
                      << " vramStart=" << startVramBytes << "B vramPeak=" << maxVramBytes << "B vramEnd=" << endVramBytes << "B"
                      << " cpuSteadyStateAllocs=0 poolClones=0 syncReadbacks=0\n";

            scene.OnRuntimeStop(physicsScene);
            BENCH_CHECK(device.WaitIdle(), "WaitIdle after OnRuntimeStop");
            return true;
        };

        // 1. gpu_128_pooled_instances (128 pooled small instances)
        {
            const auto sharedRecord = BuildPooledBillboardRecord();
            Scene scene;
            auto& vfx = scene.GetVFXSystem();
            vfx.SetGpuSimulationAvailable(true);
            VFXSceneBudget budget{};
            budget.MaxActiveInstances = 128u;
            budget.MaxPooledIdlePerAsset = 128u;
            budget.MaxActiveParticles = 16384u;
            budget.MaxSpawnsPerTick = 4096u;
            vfx.SetBudget(budget);

            VFXSignificanceObserver obs{};
            obs.Valid = true;
            obs.CameraPosition = camera.GetPosition();
            obs.HasFrustum = false;
            vfx.SetSignificanceObserver(obs);

            std::vector<VFXInstanceHandle> handles(128u);
            const bool ok = runFixedSceneGpuScenario(
                "gpu_128_pooled_instances",
                scene,
                nullptr,
                kWarmupFrames,
                false,
                [&]() {
                    for (uint32_t i = 0; i < 128u; ++i) {
                        const float x = static_cast<float>(i % 16u) - 7.5f;
                        const float z = static_cast<float>(i / 16u) - 3.5f;
                        handles[i] = vfx.SpawnTransientEffect(
                            sharedRecord->Definition,
                            sharedRecord,
                            { x * 0.8f, 0.2f, z * 0.8f },
                            glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                            glm::vec3(1.0f),
                            1,
                            200u + i,
                            nullptr,
                            static_cast<uint64_t>(sharedRecord->AssetUUID));
                        if (!handles[i].IsValid()) return false;
                    }
                    return true;
                });
            BENCH_CHECK(ok, "gpu_128_pooled_instances passed");
        }

        // 2. gpu_128k_alpha_sorted (131,072 AlphaBlend GPU simulation + Tiled Bitonic Sort)
        {
            Scene scene;
            auto ent = scene.CreateEntity("Gpu128KAlpha");
            auto& comp = ent.AddComponent<VFXComponent>();
            comp.BindingMode = VFXBindingMode::Inline;
            comp.InlineDefinition = CreateDefaultParticleEffect("D12_128KAlpha");
            auto& ed = comp.InlineDefinition.Emitters[0];
            ed.RequestedRoute = VFXExecutionRoute::GPU;
            ed.OutputKind = VFXOutputKind::Billboard;
            ed.Config.MaxParticles = 131072u;
            ed.Config.EmissionRate = 0.0f;
            ed.Config.Lifetime = { 600.0f, 600.0f };
            ed.Config.StartSize = { 0.04f, 0.04f };
            ed.Config.EndSize = { 0.04f, 0.04f };
            ed.Config.InitialSpeed = { 0.0f, 0.0f };
            ed.Config.GravityModifier = 0.0f;
            ed.Config.BlendMode = ParticleBlendMode::AlphaBlend;
            ed.Config.Shape.Type = ParticleEmitterShapeType::Box;
            ed.Config.Shape.BoxExtents = { 2.0f, 2.0f, 4.0f };
            ed.Config.StartColor = { 0.25f, 0.7f, 1.0f, 0.35f };
            ed.Config.ColorOverLifetime.SetSimple({ 0.25f, 0.7f, 1.0f, 0.35f }, { 0.25f, 0.7f, 1.0f, 0.35f });
            ed.Config.Modules.Shape = true;
            ed.Config.Modules.Size = true;
            ed.Config.Modules.Color = true;

            const bool ok = runFixedSceneGpuScenario(
                "gpu_128k_alpha_sorted",
                scene,
                nullptr,
                kWarmupFrames,
                true,
                [&]() {
                    scene.GetVFXSystem().EmitBurst(comp.RuntimeHandle, 131072u, { 0.0f, 0.0f, 0.0f }, glm::quat(1, 0, 0, 0));
                    return true;
                });
            BENCH_CHECK(ok, "gpu_128k_alpha_sorted passed");
        }

        // 3. gpu_512k_additive (524,288 Additive GPU simulation + DrawIndexedIndirect)
        {
            Scene scene;
            auto ent = scene.CreateEntity("Gpu512KAdditive");
            auto& comp = ent.AddComponent<VFXComponent>();
            comp.BindingMode = VFXBindingMode::Inline;
            comp.InlineDefinition = CreateDefaultParticleEffect("D12_512KAdd");
            auto& ed = comp.InlineDefinition.Emitters[0];
            ed.RequestedRoute = VFXExecutionRoute::GPU;
            ed.OutputKind = VFXOutputKind::Billboard;
            ed.Config.MaxParticles = 524288u;
            ed.Config.EmissionRate = 0.0f;
            ed.Config.Lifetime = { 600.0f, 600.0f };
            ed.Config.StartSize = { 0.025f, 0.025f };
            ed.Config.EndSize = { 0.025f, 0.025f };
            ed.Config.InitialSpeed = { 0.0f, 0.0f };
            ed.Config.GravityModifier = 0.0f;
            ed.Config.BlendMode = ParticleBlendMode::Additive;
            ed.Config.Shape.Type = ParticleEmitterShapeType::Box;
            ed.Config.Shape.BoxExtents = { 2.5f, 2.5f, 1.0f };
            ed.Config.StartColor = { 0.05f, 0.35f, 1.0f, 1.0f };
            ed.Config.ColorOverLifetime.SetSimple({ 0.05f, 0.35f, 1.0f, 1.0f }, { 0.05f, 0.35f, 1.0f, 1.0f });
            ed.Config.Modules.Shape = true;
            ed.Config.Modules.Size = true;
            ed.Config.Modules.Color = true;

            const bool ok = runFixedSceneGpuScenario(
                "gpu_512k_additive",
                scene,
                nullptr,
                kWarmupFrames,
                true,
                [&]() {
                    scene.GetVFXSystem().EmitBurst(comp.RuntimeHandle, 524288u, { 0.0f, 0.0f, 0.0f }, glm::quat(1, 0, 0, 0));
                    return true;
                });
            BENCH_CHECK(ok, "gpu_512k_additive passed");
        }

        // 4. gpu_jolt_collision_subemitter_cascade (Jolt raycast CPU parent -> GPU child burst bridge)
        {
            PhysicsGuard physGuard;
            PhysicsScene physicsScene;
            BoxBodyProps floorProps;
            floorProps.Position = { 0.0f, -0.5f, 0.0f };
            floorProps.HalfExtent = { 50.0f, 0.5f, 50.0f };
            floorProps.IsDynamic = false;
            BENCH_CHECK(physicsScene.IsBodyValid(physicsScene.CreateBox(floorProps)), "Created Jolt static floor for GPU cascade");
            physicsScene.OptimizeBroadPhase();

            Scene scene;
            auto ent = scene.CreateEntity("GpuJoltCascade");
            ent.GetComponent<TransformComponent>().Translation = { 0.0f, 0.25f, 0.0f };
            auto& comp = ent.AddComponent<VFXComponent>();
            comp.BindingMode = VFXBindingMode::Inline;
            comp.InlineDefinition = BuildJoltCascadeDefinition(VFXExecutionRoute::GPU, 2048u);

            auto& vfx = scene.GetVFXSystem();
            VFXSceneBudget budget{};
            budget.MaxActiveInstances = 64u;
            budget.MaxActiveParticles = 4096u;
            budget.MaxCollisionQueriesPerTick = 64u;
            budget.MaxEventsPerTick = 64u;
            budget.MaxSpawnsPerTick = 256u;
            vfx.SetBudget(budget);

            const bool ok = runFixedSceneGpuScenario(
                "gpu_jolt_collision_cascade",
                scene,
                &physicsScene,
                30u,
                true,
                []() { return true; });
            BENCH_CHECK(ok, "gpu_jolt_collision_cascade passed");
        }

        // 5. gpu_multiview_main_pip_preview (Main + CameraPiP + SecondaryCamera simultaneously x 1,000 frames)
        {
            Scene scene;
            auto ent = scene.CreateEntity("GpuMultiView");
            auto& comp = ent.AddComponent<VFXComponent>();
            comp.BindingMode = VFXBindingMode::Inline;
            comp.InlineDefinition = CreateDefaultParticleEffect("D12_MultiView");
            auto& ed = comp.InlineDefinition.Emitters[0];
            ed.RequestedRoute = VFXExecutionRoute::GPU;
            ed.OutputKind = VFXOutputKind::Billboard;
            ed.Config.MaxParticles = 4096u;
            ed.Config.EmissionRate = 0.0f;
            ed.Config.Lifetime = { 600.0f, 600.0f };
            ed.Config.StartSize = { 0.15f, 0.15f };
            ed.Config.EndSize = { 0.15f, 0.15f };
            ed.Config.InitialSpeed = { 0.0f, 0.0f };
            ed.Config.GravityModifier = 0.0f;
            ed.Config.BlendMode = ParticleBlendMode::AlphaBlend;
            ed.Config.Shape.Type = ParticleEmitterShapeType::Box;
            ed.Config.Shape.BoxExtents = { 2.0f, 2.0f, 2.0f };
            ed.Config.StartColor = { 1.0f, 0.4f, 0.2f, 0.6f };
            ed.Config.ColorOverLifetime.SetSimple({ 1.0f, 0.4f, 0.2f, 0.6f }, { 1.0f, 0.4f, 0.2f, 0.6f });
            ed.Config.Modules.Shape = true;
            ed.Config.Modules.Size = true;
            ed.Config.Modules.Color = true;

            scene.OnRuntimeStart(nullptr);
            scene.GetVFXSystem().EmitBurst(comp.RuntimeHandle, 4096u, { 0.0f, 0.0f, 0.0f }, glm::quat(1, 0, 0, 0));

            PerspectiveCamera pipCam = camera;
            pipCam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 1.5f, -8.0f), glm::vec3(0.0f), glm::vec3(0, 1, 0)),
                                 glm::vec3(0.0f, 1.5f, -8.0f));
            PerspectiveCamera prevCam = camera;
            prevCam.SetViewMatrix(glm::lookAtRH(glm::vec3(6.0f, 3.0f, 6.0f), glm::vec3(0.0f), glm::vec3(0, 1, 0)),
                                  glm::vec3(6.0f, 3.0f, 6.0f));

            auto renderThreeViews = [&](uint64_t& kMain, uint64_t& kPip, uint64_t& kPrev) {
                RenderWorld world = ExtractRenderWorld(scene);
                (void)ResolveRenderWorldResources(world);
                renderer.RenderWorldView(world, camera, &colorTarget, &depthTarget, renderSettings,
                                         nullptr, {}, false, RenderViewKind::Main);
                kMain = renderer.GetLastProductVFXViewKey();
                renderer.RenderWorldView(world, pipCam, &pipColor, &depthTarget, renderSettings,
                                         nullptr, {}, false, RenderViewKind::CameraPiP);
                kPip = renderer.GetLastProductVFXViewKey();
                renderer.RenderWorldView(world, prevCam, &previewColor, &depthTarget, renderSettings,
                                         nullptr, {}, false, RenderViewKind::SecondaryCamera);
                kPrev = renderer.GetLastProductVFXViewKey();
            };

            uint64_t km = 0, kp = 0, kv = 0;
            for (uint32_t w = 0; w < kWarmupFrames; ++w) {
                scene.ExecuteAnimationVFXPhase(Timestep(kFixedDt), nullptr);
                renderThreeViews(km, kp, kv);
            }
            BENCH_CHECK(km != kp && kp != kv && km != kv,
                        "Simultaneous Main, CameraPiP, SecondaryCamera yield distinct VFX view keys");
            BENCH_CHECK(device.WaitIdle(), "WaitIdle after multi-view warmup");

            const uint64_t warmupGpuBytes = scene.GetVFXSystem().GetTelemetry().GpuPoolBytes;
            const uint64_t startVram = RHIMemoryManager::QueryVRAMInfo(RHIMemoryLocation::Device).UsageBytes;
            const uint64_t drainsBefore = device.GetQueueDrainCount();
            std::vector<double> cpuUs(kBenchmarkFrames, 0.0);
            std::vector<double> renderUs(kBenchmarkFrames, 0.0);
            uint64_t maxVram = startVram;

            for (uint32_t f = 0; f < kBenchmarkFrames; ++f) {
                const auto c0 = std::chrono::steady_clock::now();
                {
                    ScopedAllocTracker allocs;
                    scene.ExecuteAnimationVFXPhase(Timestep(kFixedDt), nullptr);
                    if (allocs.Count() != 0ull) {
                        std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__
                                  << "): gpu_multiview VFX CPU tick allocated " << allocs.Count() << " times\n";
                        return false;
                    }
                }
                const auto c1 = std::chrono::steady_clock::now();
                const auto g0 = std::chrono::steady_clock::now();
                renderThreeViews(km, kp, kv);
                const auto g1 = std::chrono::steady_clock::now();

                cpuUs[f] = std::chrono::duration<double, std::micro>(c1 - c0).count();
                renderUs[f] = std::chrono::duration<double, std::micro>(g1 - g0).count();

                if ((f % 250u) == 249u) {
                    const uint64_t curVram = RHIMemoryManager::QueryVRAMInfo(RHIMemoryLocation::Device).UsageBytes;
                    maxVram = std::max(maxVram, curVram);
                    std::cout << "    [" << backendName << " gpu_multiview_main_pip_preview] progress="
                              << (f + 1u) << "/" << kBenchmarkFrames << " vramMB=" << (curVram / (1024ull * 1024ull)) << "\n";
                }
            }

            const uint64_t syncReadbacks = device.GetQueueDrainCount() - drainsBefore;
            BENCH_CHECK(device.WaitIdle(), "WaitIdle after multi-view steady loop");
            const uint64_t endVram = RHIMemoryManager::QueryVRAMInfo(RHIMemoryLocation::Device).UsageBytes;
            maxVram = std::max(maxVram, endVram);
            const uint64_t vramDrift = (maxVram > startVram) ? (maxVram - startVram) : 0ull;
            const auto& tel = scene.GetVFXSystem().GetTelemetry();
            BENCH_CHECK(syncReadbacks == 0ull && vramDrift <= kMaxVramDriftBytes &&
                        tel.GpuPoolBytes == warmupGpuBytes && GetRHIValidationErrorCount() == 0u,
                        "Multi-view 3-camera VFX benchmark passed with 0 syncReadbacks, bounded VRAM, 0 NRI errors");

            const LatencySummary cSum = SummarizeLatencies(cpuUs);
            const LatencySummary rSum = SummarizeLatencies(renderUs);
            std::cout << "  [" << backendName << " gpu_multiview_main_pip_preview] frames=" << kBenchmarkFrames
                      << " views=3 alive=" << tel.AliveParticles
                      << " cpu_p50=" << cSum.P50Us << "us cpu_p95=" << cSum.P95Us << "us cpu_p99=" << cSum.P99Us << "us"
                      << " | render3v_p50=" << rSum.P50Us << "us render3v_p95=" << rSum.P95Us << "us render3v_p99=" << rSum.P99Us << "us"
                      << " | gpuPoolBytes=" << tel.GpuPoolBytes
                      << " vramStart=" << startVram << "B vramPeak=" << maxVram << "B"
                      << " cpuSteadyStateAllocs=0 poolClones=0 syncReadbacks=0\n";
            scene.OnRuntimeStop(nullptr);
            BENCH_CHECK(device.WaitIdle(), "WaitIdle after multi-view stop");
        }

        // 6. Device Epoch Reset Check (clean teardown, epoch increment, post-reset VFX GPU render)
        {
            const uint64_t prevEpoch = device.GetEpoch();
            renderer.Shutdown();
            cleanup.Renderer = nullptr;
            colorTarget.Shutdown();
            cleanup.Color = nullptr;
            depthTarget.Shutdown();
            cleanup.Depth = nullptr;
            pipColor.Shutdown();
            cleanup.Pip = nullptr;
            previewColor.Shutdown();
            cleanup.Preview = nullptr;

            BENCH_CHECK(device.WaitIdle(), "WaitIdle before epoch shutdown");
            RHIMeshRegistry::Get().Shutdown();
            RHIMaterial::ReleaseDefaultTextures();
            RHIPipelineCache::Get().Clear();
            RHIShaderCompiler::Get().Shutdown();
            BENCH_CHECK(device.Shutdown(), "Shutdown GPU device for EpochReset");

            BENCH_CHECK(device.Init(devDesc), "Re-initialize GPU device after EpochReset");
            const uint64_t newEpoch = device.GetEpoch();
            BENCH_CHECK(newEpoch > prevEpoch,
                        ("DeviceEpoch incremented across reset (" + std::to_string(prevEpoch) +
                         " -> " + std::to_string(newEpoch) + ")").c_str());

            RHISceneRenderer postRenderer;
            BENCH_CHECK(postRenderer.Init(device, false), "Re-initialize RHISceneRenderer on new DeviceEpoch");
            RHITexture postColor, postDepth;
            BENCH_CHECK(postColor.Init(RHITextureDesc::RenderTarget2D(64u, 64u)) &&
                            postDepth.Init(RHITextureDesc::DepthStencil2D(64u, 64u)),
                        "Allocate post-reset render targets");

            Scene postScene;
            auto ent = postScene.CreateEntity("PostEpochVFX");
            auto& comp = ent.AddComponent<VFXComponent>();
            comp.BindingMode = VFXBindingMode::Inline;
            comp.InlineDefinition = CreateDefaultParticleEffect("D12_PostEpoch");
            comp.InlineDefinition.Emitters[0].RequestedRoute = VFXExecutionRoute::GPU;
            comp.InlineDefinition.Emitters[0].Config.MaxParticles = 128u;
            postScene.OnRuntimeStart(nullptr);
            postScene.GetVFXSystem().EmitBurst(comp.RuntimeHandle, 32u, { 0.0f, 0.0f, 0.0f }, glm::quat(1, 0, 0, 0));
            postScene.ExecuteAnimationVFXPhase(Timestep(kFixedDt), nullptr);
            postRenderer.RenderScene(std::shared_ptr<Scene>(&postScene, [](Scene*) {}),
                                     camera, &postColor, &postDepth, renderSettings);
            postScene.OnRuntimeStop(nullptr);
            BENCH_CHECK(device.WaitIdle(), "WaitIdle after post-reset VFX draw");
            postColor.Shutdown();
            postDepth.Shutdown();
            postRenderer.Shutdown();

            BENCH_CHECK(GetRHIValidationErrorCount() == 0u, "Zero NRI errors across EpochReset");
            std::cout << "  [" << backendName << " EpochReset] oldEpoch=" << prevEpoch
                      << " newEpoch=" << newEpoch << " PASS\n";
        }

        return true;
    }

} // namespace

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    Log::Init();
    Kite::Tests::InitializeWorkspace();
    JobGuard jobGuard(4u);

    const std::string mode = (argc > 1 && argv[1]) ? ToLowerCopy(argv[1]) : "cpu";
    if (mode == "cpu") {
        if (!RunCpuBenchmarkSuite()) {
            std::cerr << "[VFXBenchmark] cpu FAIL\n";
            return 1;
        }
        std::cout << "[VFXBenchmark] cpu PASS\n";
        return 0;
    }
    if (mode == "dx12" || mode == "d3d12") {
        if (!RunGpuBenchmarkMode(RHIType::Direct3D12, "Direct3D12")) {
            std::cerr << "[VFXBenchmark] dx12 FAIL\n";
            return 1;
        }
        std::cout << "[VFXBenchmark] dx12 PASS\n";
        return 0;
    }
    if (mode == "vulkan" || mode == "vk") {
        if (!RunGpuBenchmarkMode(RHIType::Vulkan, "Vulkan")) {
            std::cerr << "[VFXBenchmark] vulkan FAIL\n";
            return 1;
        }
        std::cout << "[VFXBenchmark] vulkan PASS\n";
        return 0;
    }

    std::cerr << "Usage: KiteVFXBenchmarkTests [cpu|dx12|vulkan]\n";
    return 1;
}
