#include <Kite/Profiler.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/ParticlePool.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

extern bool VerifyProfilerMacrosDisabledTU();

namespace {

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    std::string ReadTextFile(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open()) {
            return {};
        }
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

    bool TestDisabledOverhead(Kite::ProfilerSession& prof) {
        bool ok = true;
        prof.SetEnabled(false);
        ok &= Check(!Kite::ProfilerSession::IsEnabledFast(), "ProfilerSession::IsEnabledFast() must be false after SetEnabled(false)");

        volatile uint64_t sink = 0;
        // Warm instruction cache before timing loop.
        for (int i = 0; i < 1000; ++i) {
            KITE_PROFILE_SCOPE("WarmDisabledScope");
            sink += static_cast<uint64_t>(i);
        }

        constexpr int kIterations = 200000;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kIterations; ++i) {
            KITE_PROFILE_SCOPE("DisabledBenchmarkScope");
            sink += static_cast<uint64_t>(i & 1);
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double totalNs = std::chrono::duration<double, std::nano>(t1 - t0).count();
        const double nsPerCall = totalNs / static_cast<double>(kIterations);
        std::cout << "  Disabled KITE_PROFILE_SCOPE avg: " << nsPerCall << " ns/call (sink=" << sink << ")\n";

#if defined(NDEBUG)
        ok &= Check(nsPerCall < 50.0, "Disabled KITE_PROFILE_SCOPE average must be < 50 ns in Release");
#else
        ok &= Check(nsPerCall < 500.0, "Disabled KITE_PROFILE_SCOPE average must remain bounded in Debug");
#endif
        return ok;
    }

    bool TestMultithreadedRingsAndHistory(Kite::ProfilerSession& prof) {
        bool ok = true;
        prof.ClearHistory();
        prof.SetPaused(false);
        prof.SetEnabled(true);
        prof.SetThreadName("ProfilerTestMain");

        // Exercise thread-safe InternName across concurrent worker threads and job dispatch.
        std::vector<std::thread> workers;
        std::atomic<int> ready{ 0 };
        std::atomic<bool> go{ false };
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&, t]() {
                prof.SetThreadName("ProfilerWorker-" + std::to_string(t));
                ready.fetch_add(1, std::memory_order_relaxed);
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                for (int i = 0; i < 200; ++i) {
                    const char* interned = prof.InternName("DynamicWorker::Scope_" + std::to_string(i % 16));
                    prof.EmitScopeBegin(interned, prof.InternName("Worker"));
                    KITE_PROFILE_COUNTER("WorkerCounter", static_cast<double>(i));
                    prof.EmitScopeEnd();
                }
            });
        }

        prof.BeginFrame(1000ull);
        go.store(true, std::memory_order_release);
        for (auto& w : workers) {
            w.join();
        }
        {
            KITE_PROFILE_SCOPE("TestMain::FrameWork");
            std::atomic<int> jobRan{ 0 };
            auto job = Kite::JobSystem::Dispatch([&jobRan]() {
                KITE_PROFILE_SCOPE_CAT("EnkiWorker::Task", "JobSystem");
                jobRan.fetch_add(1, std::memory_order_relaxed);
            });
            job.Wait();
            ok &= Check(jobRan.load() == 1, "enkiTS dispatched task with KITE_PROFILE_SCOPE_CAT must execute");
        }
        prof.EndFrame();

        // Exercise 240-frame ring rollover keyed by monotonic ProfilerFrameIndex.
        for (uint64_t f = 1001ull; f <= 1300ull; ++f) {
            prof.BeginFrame(f);
            {
                KITE_PROFILE_SCOPE("RingRolloverFrame");
            }
            prof.EndFrame();
        }

        Kite::ProfilerFrameRecord evicted{};
        ok &= Check(!prof.GetFrameByIndex(1000ull, evicted), "Old frame outside 240-frame history must be evicted");

        Kite::ProfilerFrameRecord latest{};
        ok &= Check(prof.GetFrameByIndex(1300ull, latest), "Latest frame must be retrievable by exact FrameIndex");
        ok &= Check(!latest.Scopes.empty(), "Latest frame must contain captured scopes");

        // Exercise late GPU timing join, delta simulation phase ingestion, and all 17 physics telemetry fields.
        Kite::ProfilerGPUTimingFrame gpuFrame{};
        gpuFrame.FrameIndex = 1295ull;
        gpuFrame.TotalGPUTimeMs = 4.25;
        gpuFrame.Valid = true;
        Kite::ProfilerGPUTimingPass passSample{};
        passSample.Name = "ForwardOpaque";
        passSample.Group = "Opaque";
        passSample.CPUTimeMs = 0.85;
        passSample.GPUTimeMs = 2.75;
        passSample.DrawCalls = 128u;
        passSample.IndirectDrawCalls = 4u;
        passSample.Dispatches = 0u;
        passSample.TrianglesSubmitted = 12000ull;
        passSample.GPUValid = true;
        gpuFrame.Passes.push_back(std::move(passSample));
        ok &= Check(prof.AttachGPUTimingFrame(gpuFrame), "AttachGPUTimingFrame must join matching FrameIndex 1295");

        Kite::ProfilerSimulationPhaseCumulative cumBefore[2]{};
        cumBefore[0] = { "FrameScript", 10ull, 1000000ull };
        cumBefore[1] = { "FixedTick", 10ull, 2000000ull };
        prof.IngestSimulationPhases(1299ull, cumBefore, 2);

        Kite::ProfilerSimulationPhaseCumulative cumAfter[2]{};
        cumAfter[0] = { "FrameScript", 12ull, 2500000ull };
        cumAfter[1] = { "FixedTick", 11ull, 3000000ull };
        prof.IngestSimulationPhases(1300ull, cumAfter, 2);

        // Verify caller cumulative counters were never mutated/reset.
        ok &= Check(cumAfter[0].Invocations == 12ull && cumAfter[0].TotalNanoseconds == 2500000ull,
                    "IngestSimulationPhases must never reset caller cumulative counters");

        Kite::ProfilerPhysicsTelemetrySnapshot phys{};
        phys.LastUpdateErrorFlags = 1u;
        phys.TotalSteps = 42ull;
        phys.ManifoldCacheFullCount = 1ull;
        phys.BodyPairCacheFullCount = 2ull;
        phys.ContactConstraintsFullCount = 3ull;
        phys.CookedShapeRestores = 4ull;
        phys.LastStepTimeMs = 1.75f;
        phys.LastActiveBodies = 11u;
        phys.LastTotalBodies = 25u;
        phys.BodyCapacity = 10240u;
        phys.MaxBodyPairs = 10240u;
        phys.MaxContactConstraints = 10240u;
        phys.ActiveBroadPhaseQueries = 3u;
        phys.TempAllocatorCurrentBytes = 1024ull;
        phys.TempAllocatorPeakBytes = 4096ull;
        phys.TempAllocatorMallocFallbackCount = 1ull;
        phys.Valid = true;
        prof.AttachPhysicsTelemetry(1300ull, phys);

        Kite::ProfilerFrameRecord joined1295{};
        ok &= Check(prof.GetFrameByIndex(1295ull, joined1295) && joined1295.HasGPUTiming &&
                    std::abs(joined1295.GPUTiming.TotalGPUTimeMs - 4.25) < 1e-4,
                    "Joined GPU timing must appear on FrameIndex 1295");

        Kite::ProfilerFrameRecord frame1300{};
        ok &= Check(prof.GetFrameByIndex(1300ull, frame1300), "FrameIndex 1300 must remain available");
        ok &= Check(frame1300.SimulationPhases.size() == 2 &&
                    frame1300.SimulationPhases[0].DeltaInvocations == 2ull &&
                    std::abs(frame1300.SimulationPhases[0].DeltaMilliseconds - 1.5) < 1e-3,
                    "SimulationPhase delta ingestion must record exact increment between frames");
        ok &= Check(frame1300.PhysicsTelemetry.Valid &&
                    frame1300.PhysicsTelemetry.TotalSteps == 42ull &&
                    frame1300.PhysicsTelemetry.ActiveBroadPhaseQueries == 3u &&
                    frame1300.PhysicsTelemetry.TempAllocatorPeakBytes == 4096ull &&
                    frame1300.PhysicsTelemetry.TempAllocatorMallocFallbackCount == 1ull,
                    "AttachPhysicsTelemetry must preserve all M27 + TempAllocator telemetry fields");

        const auto tempDir = std::filesystem::temp_directory_path() / "KiteEngine" / "ProfilerCoreTests";
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        std::filesystem::create_directories(tempDir, ec);

        const auto tracePath = tempDir / "trace.json";
        const auto summaryPath = tempDir / "summary.json";
        ok &= Check(prof.ExportChromeTraceJson(tracePath), "ExportChromeTraceJson must succeed");
        ok &= Check(prof.ExportSummaryJson(summaryPath), "ExportSummaryJson must succeed");

        const std::string traceJson = ReadTextFile(tracePath);
        const std::string summaryJson = ReadTextFile(summaryPath);
        ok &= Check(traceJson.find("\"traceEvents\"") != std::string::npos &&
                    traceJson.find("RingRolloverFrame") != std::string::npos,
                    "Chrome Trace JSON must contain traceEvents and recorded scope names");
        ok &= Check(summaryJson.find("\"schemaVersion\": 2") != std::string::npos &&
                    summaryJson.find("\"cpuMs\"") != std::string::npos &&
                    summaryJson.find("\"gpuMs\"") != std::string::npos &&
                    summaryJson.find("\"p50\"") != std::string::npos &&
                    summaryJson.find("\"p99\"") != std::string::npos &&
                    summaryJson.find("\"vram\"") != std::string::npos &&
                    summaryJson.find("\"transientAliasingRatio\"") != std::string::npos &&
                    summaryJson.find("\"memory\"") != std::string::npos,
                    "Summary JSON must contain schemaVersion 2, cpuMs/gpuMs percentiles, memory, and vram/aliasing fields");

        std::filesystem::remove_all(tempDir, ec);
        prof.SetEnabled(false);
        return ok;
    }

    bool TestMemoryTelemetryDomainsAndHooks() {
        bool ok = true;
        auto& memReg = Kite::MemoryTelemetryRegistry::Get();
        memReg.ResetForTests();

        const uint32_t customDom = memReg.RegisterCustomDomain("TestGameModule::Entities", Kite::MemoryDomainKind::PhysicalBacking);
        ok &= Check(customDom != UINT32_MAX, "RegisterCustomDomain must succeed");

        memReg.RecordAlloc(Kite::MemoryDomain::Core, 1024ull);
        memReg.RecordAlloc(customDom, 2048ull);
        memReg.SetGauge(Kite::MemoryDomain::UnifiedGeometryArena, 999999ull);
        memReg.SetVRAMInfo(123456ull, 987654ull, true);

        auto snap = memReg.GetSnapshot();
        ok &= Check(snap.TotalPhysicalBytes == 3072ull,
                    "TotalPhysicalBytes must sum PhysicalBacking domains only and exclude LogicalBreakdown");
        ok &= Check(snap.TotalLogicalBytes == 999999ull,
                    "TotalLogicalBytes must sum LogicalBreakdown domains");
        ok &= Check(snap.VRAMQueryValid && snap.VRAMUsageBytes == 123456ull && snap.VRAMBudgetBytes == 987654ull,
                    "VRAM info must round-trip cleanly");

        memReg.RecordFree(Kite::MemoryDomain::Core, 1024ull);
        memReg.RecordFree(customDom, 2048ull);

        // Verify real TrackedTempAllocator + ParticlePool + PoseEvalScratch reporting and teardown.
        {
            Kite::PhysicsSettings psSettings{};
            psSettings.TempAllocatorSizeMB = 1u;
            Kite::PhysicsScene physicsScene(psSettings);
            const auto afterPhysCtor = memReg.GetDomainStats(Kite::MemoryDomain::PhysicsTempAllocator);
            ok &= Check(afterPhysCtor.CurrentBytes == 1024ull * 1024ull,
                        "PhysicsScene ctor must account fixed TrackedTempAllocator capacity");

            auto* tempAlloc = physicsScene.GetTempAllocator();
            ok &= Check(tempAlloc != nullptr, "GetTempAllocator must be non-null");
            void* huge = tempAlloc->Allocate(2u * 1024u * 1024u);
            const auto statsFallback = physicsScene.GetTempAllocatorStats();
            ok &= Check(statsFallback.MallocFallbackCount == 1ull &&
                        statsFallback.PeakBytes >= 2ull * 1024ull * 1024ull,
                        "TrackedTempAllocator must count malloc fallback and peak bytes on overflow");
            tempAlloc->Free(huge, 2u * 1024u * 1024u);
            ok &= Check(physicsScene.GetTempAllocatorStats().CurrentBytes == 0ull,
                        "TrackedTempAllocator CurrentBytes must return to 0 after Free");
        }
        ok &= Check(memReg.GetDomainStats(Kite::MemoryDomain::PhysicsTempAllocator).CurrentBytes == 0ull,
                    "PhysicsTempAllocator live bytes must return to 0 on PhysicsScene destruction");

        {
            Kite::ParticlePool pool(256u);
            const uint64_t expectedPoolBytes = pool.GetMemoryUsageBytes();
            ok &= Check(expectedPoolBytes > 0ull &&
                        memReg.GetDomainStats(Kite::MemoryDomain::VFXPools).CurrentBytes == expectedPoolBytes,
                        "ParticlePool must report backing bytes to MemoryDomain::VFXPools");
        }
        ok &= Check(memReg.GetDomainStats(Kite::MemoryDomain::VFXPools).CurrentBytes == 0ull,
                    "VFXPools live bytes must return to 0 after ParticlePool destruction");

        {
            Kite::PoseEvalScratch scratch;
            scratch.EnsureCapacity(2u, 32u, 4u, 8u);
            ok &= Check(scratch.TrackedMemoryBytes > 0ull &&
                        memReg.GetDomainStats(Kite::MemoryDomain::AnimationScratch).CurrentBytes == scratch.TrackedMemoryBytes,
                        "PoseEvalScratch::EnsureCapacity must report bytes to MemoryDomain::AnimationScratch");
        }
        ok &= Check(memReg.GetDomainStats(Kite::MemoryDomain::AnimationScratch).CurrentBytes == 0ull,
                    "AnimationScratch live bytes must return to 0 after PoseEvalScratch destruction");

        memReg.ResetForTests();
        return ok;
    }

    bool TestDynamicScopeAndCounterMacros(Kite::ProfilerSession& prof) {
        bool ok = true;
        prof.ClearHistory();
        prof.SetEnabled(true);
        prof.SetPaused(false);

        KITE_PROFILE_FRAME(9001);
        for (int i = 0; i < 3; ++i) {
            const std::string scopeName = "DynIter_" + std::to_string(i);
            const std::string catName = "DynCat_" + std::to_string(i);
            const std::string counterName = "DynCount_" + std::to_string(i);
            KITE_PROFILE_SCOPE_DYNAMIC_CAT(scopeName, catName);
            KITE_PROFILE_COUNTER_DYNAMIC(counterName, static_cast<double>(i * 10));
        }
        prof.EndFrame();

        Kite::ProfilerFrameRecord rec{};
        ok &= Check(prof.GetFrameByIndex(9001, rec), "Dynamic scope frame 9001 must exist");
        for (int i = 0; i < 3; ++i) {
            const std::string expectedScope = "DynIter_" + std::to_string(i);
            const std::string expectedCat = "DynCat_" + std::to_string(i);
            const std::string expectedCounter = "DynCount_" + std::to_string(i);
            bool foundScope = false;
            for (const auto& s : rec.Scopes) {
                if (s.Name && expectedScope == s.Name && s.Category && expectedCat == s.Category) {
                    foundScope = true;
                    break;
                }
            }
            bool foundCounter = false;
            for (const auto& c : rec.Counters) {
                if (c.Name && expectedCounter == c.Name && c.Value == static_cast<double>(i * 10)) {
                    foundCounter = true;
                    break;
                }
            }
            ok &= Check(foundScope, "KITE_PROFILE_SCOPE_DYNAMIC_CAT must not cache across loop iterations");
            ok &= Check(foundCounter, "KITE_PROFILE_COUNTER_DYNAMIC must not cache across loop iterations");
        }
        prof.ClearHistory();
        return ok;
    }

    bool TestUnboundedBenchmarkAccumulatorAndSchemaV2(Kite::ProfilerSession& prof) {
        bool ok = true;
        prof.ClearHistory();
        prof.SetPaused(false);
        prof.SetEnabled(true);

        Kite::BenchmarkMetadata meta{};
        meta.GpuName = "NVIDIA GeForce RTX 3070";
        meta.DriverVersion = "560.94";
        meta.VramBytes = 8589934592ull;
        meta.CpuName = "TestCPU";
        meta.OsBuild = "Windows11";
        meta.Backend = "Direct3D12";
        meta.BuildConfig = "Debug";
        meta.Resolution = "1920x1080";
        meta.RenderScale = 0.75f;
        meta.QualityPreset = "High";
        meta.CommitHash = "m30test";
        prof.BeginBenchmarkCapture(meta);

        constexpr uint64_t kFrames = 1200ull;
        for (uint64_t f = 1ull; f <= kFrames; ++f) {
            prof.BeginFrame(f);
            {
                KITE_PROFILE_SCOPE("M30::UnboundedTestFrame");
            }
            Kite::ProfilerSimulationPhaseCumulative sim[1] = {
                { "FrameScript", f, f * 200000ull }
            };
            prof.IngestSimulationPhases(f, sim, 1);

            Kite::ProfilerPhysicsTelemetrySnapshot phys{};
            phys.Valid = true;
            phys.TotalSteps = f;
            phys.LastStepTimeMs = 0.85f;
            phys.LastActiveBodies = 64u;
            phys.LastTotalBodies = 128u;
            phys.TempAllocatorPeakBytes = 1024ull * 1024ull;
            prof.AttachPhysicsTelemetry(f, phys);
            prof.EndFrame();

            // Attach GPU timing 4 frames late (forces rollout beyond 240-frame UI ring later)
            if (f > 4ull) {
                Kite::ProfilerGPUTimingFrame gpu{};
                gpu.FrameIndex = f - 4ull;
                gpu.TotalGPUTimeMs = 6.5 + static_cast<double>(gpu.FrameIndex % 5u) * 0.25;
                gpu.Valid = true;
                gpu.VRAMCommittedBytes = 512ull * 1024ull * 1024ull;
                gpu.VRAMBudgetBytes = 8ull * 1024ull * 1024ull * 1024ull;
                gpu.TransientUnaliasedBytes = 166ull * 1024ull * 1024ull;
                gpu.TransientAliasedBytes = 91ull * 1024ull * 1024ull;
                gpu.TransientAliasingRatio = 91.0f / 166.0f;
                gpu.AsyncQueueOverlapRatio = 0.35;
                gpu.ExtractionMs = 0.45;
                gpu.CommandRecordMs = 0.65;
                gpu.WorkerJobMs = 0.25;
                gpu.SimulationLodMs = 0.30;
                gpu.VfxCpuMs = 0.20;
                gpu.Passes.push_back({"VisibilityPass", "Visibility", "Graphics", 0.30, 3.20, 4u, 2u, 0u, 250000ull, true});
                gpu.Passes.push_back({"ClusterLightCull", "Visibility", "AsyncCompute", 0.12, 1.10, 0u, 0u, 3u, 0ull, true});
                ok &= Check(prof.AttachGPUTimingFrame(gpu), "Late AttachGPUTimingFrame must succeed for rolled-out frame");
            }
        }
        for (uint64_t f = kFrames - 3ull; f <= kFrames; ++f) {
            Kite::ProfilerGPUTimingFrame gpu{};
            gpu.FrameIndex = f;
            gpu.TotalGPUTimeMs = 6.5;
            gpu.Valid = true;
            gpu.AsyncQueueOverlapRatio = 0.35;
            gpu.CommandRecordMs = 0.65;
            gpu.Passes.push_back({"VisibilityPass", "Visibility", "Graphics", 0.30, 3.20, 4u, 2u, 0u, 250000ull, true});
            ok &= Check(prof.AttachGPUTimingFrame(gpu), "Trailing AttachGPUTimingFrame must succeed");
        }
        prof.EndBenchmarkCapture();

        ok &= Check(prof.GetBenchmarkFrameCount() == kFrames,
                    "BenchmarkTelemetryAccumulator must capture all 1200 frames without 240-frame truncation");
        ok &= Check(prof.GetRecentFrames().size() == Kite::ProfilerSession::FrameHistoryCapacity,
                    "Interactive 240-frame UI ring capacity must remain unchanged");
        const auto gpuSummary = prof.GetBenchmarkGPUSummary();
        const auto cmdRecSummary = prof.GetBenchmarkCommandRecordSummary();
        ok &= Check(gpuSummary.SampleCount == kFrames && gpuSummary.P95 >= gpuSummary.P50 &&
                    cmdRecSummary.SampleCount == kFrames && cmdRecSummary.P95 < 1.0,
                    "BenchmarkTelemetryAccumulator must preserve all 1200 GPU and CommandRecord samples");

        const auto tempDir = std::filesystem::temp_directory_path() / "KiteEngine" / "ProfilerSchemaV2Test";
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        std::filesystem::create_directories(tempDir, ec);
        const auto summaryV2Path = tempDir / "summary_v2.json";
        ok &= Check(prof.ExportSummaryJson(summaryV2Path), "ExportSummaryJson schema v2 must succeed");

        const std::string json = ReadTextFile(summaryV2Path);
        ok &= Check(json.find("\"schemaVersion\": 2") != std::string::npos &&
                    json.find("\"frameCount\": 1200") != std::string::npos &&
                    json.find("\"validFrameCount\": 1200") != std::string::npos &&
                    json.find("\"gpuName\": \"NVIDIA GeForce RTX 3070\"") != std::string::npos &&
                    json.find("\"commandRecordMs\"") != std::string::npos &&
                    json.find("\"asyncQueueOverlapRatio\"") != std::string::npos &&
                    json.find("\"gpuPasses\"") != std::string::npos &&
                    json.find("\"queue\": \"AsyncCompute\"") != std::string::npos &&
                    json.find("\"physicsTelemetry\"") != std::string::npos &&
                    json.find("\"physicalBacking\"") != std::string::npos &&
                    json.find("\"logicalBreakdown\"") != std::string::npos,
                    "ExportSummaryJson schema v2 must emit full 1200-frame benchmark metadata, queues, sub-budgets, physics, and memory domains");

        std::filesystem::remove_all(tempDir, ec);
        prof.BeginBenchmarkCapture({});
        prof.EndBenchmarkCapture();
        prof.ClearHistory();
        prof.SetEnabled(false);
        return ok;
    }

} // namespace

int main() {
    Kite::JobSystem::Init();
    Kite::PhysicsEngine::Init();
    auto& prof = Kite::ProfilerSession::Get();

    bool ok = true;
    ok &= Check(VerifyProfilerMacrosDisabledTU(), "KITE_ENABLE_PROFILER=0 TU macros must compile and succeed");
    ok &= TestDisabledOverhead(prof);
    ok &= TestMultithreadedRingsAndHistory(prof);
    ok &= TestMemoryTelemetryDomainsAndHooks();
    ok &= TestDynamicScopeAndCounterMacros(prof);
    ok &= TestUnboundedBenchmarkAccumulatorAndSchemaV2(prof);

    prof.Shutdown();
    Kite::MemoryTelemetryRegistry::Get().Shutdown();
    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (!ok) {
        std::cerr << "KiteProfilerCoreTests: FAIL\n";
        return 1;
    }
    std::cout << "KiteProfilerCoreTests: PASS\n";
    return 0;
}
