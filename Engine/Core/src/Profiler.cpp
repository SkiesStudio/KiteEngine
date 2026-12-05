#include <Kite/Profiler.hpp>

#if KITE_ENABLE_PROFILER

#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

namespace Kite {

    namespace {

        int64_t NowNs() noexcept {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        uint32_t HashThreadId(std::thread::id id) noexcept {
            const size_t h = std::hash<std::thread::id>{}(id);
            const uint32_t folded = static_cast<uint32_t>(h ^ (h >> 32u));
            return folded != 0u ? folded : 1u;
        }

        struct alignas(64) ProfileEventSlot {
            ProfileEventType Type = ProfileEventType::ScopeBegin;
            const char* Name = nullptr;
            const char* Category = nullptr;
            int64_t TimestampNs = 0;
            double CounterValue = 0.0;
        };

        struct ThreadProfileRing {
            static constexpr size_t Capacity = ProfilerSession::RingSlotCapacity;
            static constexpr size_t Mask = Capacity - 1;
            static_assert((Capacity & Mask) == 0, "RingSlotCapacity must be power of two");

            uint32_t ThreadId = 0;
            alignas(64) std::atomic<size_t> WriteIndex{ 0 };
            alignas(64) std::atomic<size_t> ReadIndex{ 0 };
            alignas(64) std::atomic<uint64_t> DroppedEvents{ 0 };
            alignas(64) std::atomic<bool> Retired{ false };
            std::array<ProfileEventSlot, Capacity> Slots{};
            std::string ThreadName;
            std::vector<ProfileEventSlot> OpenScopeStack;

            bool TryPush(const ProfileEventSlot& slot) noexcept {
                const size_t write = WriteIndex.load(std::memory_order_relaxed);
                const size_t read = ReadIndex.load(std::memory_order_acquire);
                if ((write - read) >= Capacity) {
                    DroppedEvents.fetch_add(1ull, std::memory_order_relaxed);
                    return false;
                }
                Slots[write & Mask] = slot;
                WriteIndex.store(write + 1u, std::memory_order_release);
                return true;
            }

            size_t Drain(std::vector<ProfileEventSlot>& out) {
                const size_t write = WriteIndex.load(std::memory_order_acquire);
                size_t read = ReadIndex.load(std::memory_order_relaxed);
                size_t count = 0;
                while (read < write) {
                    out.push_back(Slots[read & Mask]);
                    ++read;
                    ++count;
                }
                if (count > 0) {
                    ReadIndex.store(read, std::memory_order_release);
                }
                return count;
            }
        };

        struct PendingSimPhaseBaseline {
            std::unordered_map<std::string, uint64_t> LastInvocations;
            std::unordered_map<std::string, uint64_t> LastTotalNs;
        };

        struct ProfilerState {
            std::atomic<bool> Enabled{ true };
            std::atomic<bool> Paused{ false };

            // Hot-reload safe pointer-stable string pool
            mutable std::shared_mutex InternMutex;
            std::deque<std::string> InternStorage;
            std::unordered_map<std::string_view, const char*> InternLookup;

            // SPSC producer ring registry (all rings owned by KiteEngine)
            std::mutex RingsMutex;
            std::vector<std::shared_ptr<ThreadProfileRing>> Rings;
            std::unordered_map<uint32_t, std::string> KnownThreadNames;

            // Completed 240-frame history + live frame metadata
            mutable std::mutex HistoryMutex;
            std::deque<ProfilerFrameRecord> FrameHistory;
            std::unordered_map<uint64_t, std::vector<ProfilerSimulationPhaseDelta>> PendingPhaseDeltas;
            std::unordered_map<uint64_t, ProfilerPhysicsTelemetrySnapshot> PendingPhysicsTelemetry;
            std::unordered_map<uint64_t, ProfilerGPUTimingFrame> PendingGPUTiming;
            PendingSimPhaseBaseline SimBaseline;
            BenchmarkTelemetryAccumulator BenchmarkAccumulator;
            bool BenchmarkCaptureActive = false;
            uint64_t LastEndedFrameIndex = 0;

            uint64_t CurrentFrameIndex = 0;
            int64_t CurrentFrameStartNs = 0;
            bool FrameActive = false;
            std::atomic<uint64_t> TotalDroppedEvents{ 0 };
            std::atomic<bool> ShutdownRequested{ false };
        };

        ProfilerState& GetProfilerState() {
            static ProfilerState s_State;
            return s_State;
        }

        struct ThreadRingHandle {
            std::shared_ptr<ThreadProfileRing> Ring;

            ThreadRingHandle() {
                auto& state = GetProfilerState();
                if (state.ShutdownRequested.load(std::memory_order_acquire)) {
                    return;
                }
                auto ring = std::make_shared<ThreadProfileRing>();
                ring->ThreadId = HashThreadId(std::this_thread::get_id());
                std::lock_guard<std::mutex> lock(state.RingsMutex);
                if (!state.ShutdownRequested.load(std::memory_order_acquire)) {
                    state.Rings.push_back(ring);
                    Ring = std::move(ring);
                }
            }

            ~ThreadRingHandle() {
                if (Ring) {
                    Ring->Retired.store(true, std::memory_order_release);
                }
            }
        };

        ThreadProfileRing* GetThreadLocalRing() noexcept {
            auto& state = GetProfilerState();
            if (state.ShutdownRequested.load(std::memory_order_acquire)) {
                return nullptr;
            }
            thread_local ThreadRingHandle tlsHandle;
            if (!tlsHandle.Ring || tlsHandle.Ring->Retired.load(std::memory_order_acquire)) {
                return nullptr;
            }
            return tlsHandle.Ring.get();
        }

        std::string EscapeJson(std::string_view input) {
            std::string out;
            out.reserve(input.size() + 8);
            for (const unsigned char ch : input) {
                switch (ch) {
                    case '"':  out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\b': out += "\\b"; break;
                    case '\f': out += "\\f"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default:
                        if (ch < 0x20u) {
                            char buf[8];
                            std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                            out += buf;
                        } else {
                            out.push_back(static_cast<char>(ch));
                        }
                        break;
                }
            }
            return out;
        }

        BenchmarkMetricSummary ComputeBenchmarkMetricStats(std::vector<double> values) {
            BenchmarkMetricSummary stats{};
            if (values.empty()) {
                return stats;
            }
            stats.SampleCount = static_cast<uint64_t>(values.size());
            std::sort(values.begin(), values.end());
            double sum = 0.0;
            for (const double v : values) {
                sum += v;
            }
            stats.Min = values.front();
            stats.Avg = sum / static_cast<double>(values.size());
            stats.Max = values.back();

            auto percentile = [&values](double p) -> double {
                if (values.size() == 1) {
                    return values.front();
                }
                const double rank = p * static_cast<double>(values.size() - 1);
                const size_t lo = static_cast<size_t>(std::floor(rank));
                const size_t hi = static_cast<size_t>(std::ceil(rank));
                const double frac = rank - static_cast<double>(lo);
                return values[lo] * (1.0 - frac) + values[hi] * frac;
            };
            stats.P50 = percentile(0.50);
            stats.P95 = percentile(0.95);
            stats.P99 = percentile(0.99);
            return stats;
        }

        void WriteMetricSummaryJson(std::ofstream& out, const BenchmarkMetricSummary& s) {
            out << "{\"sampleCount\": " << s.SampleCount
                << ", \"min\": " << s.Min
                << ", \"p50\": " << s.P50
                << ", \"p95\": " << s.P95
                << ", \"p99\": " << s.P99
                << ", \"max\": " << s.Max
                << ", \"avg\": " << s.Avg << "}";
        }

    } // namespace

    void BenchmarkTelemetryAccumulator::Reset(const BenchmarkMetadata& metadata) {
        m_Metadata = metadata;
        m_CPUSamples.clear();
        m_GPUSamples.clear();
        m_ExtractionSamples.clear();
        m_CommandRecordSamples.clear();
        m_WorkerJobSamples.clear();
        m_SimulationLodSamples.clear();
        m_PhysicsStepSamples.clear();
        m_VfxCpuSamples.clear();
        m_SimPhases.clear();
        m_PassAccum.clear();
        m_LastPhysicsTelemetry = {};
        m_AsyncOverlapSum = 0.0;
        m_AsyncOverlapCount = 0;
        m_LastVRAMCommitted = 0;
        m_LastVRAMBudget = 0;
        m_LastTransientUnaliased = 0;
        m_LastTransientAliased = 0;
        m_LastAliasingRatio = 1.0f;
    }

    void BenchmarkTelemetryAccumulator::SetMetadata(const BenchmarkMetadata& metadata) {
        m_Metadata = metadata;
    }

    void BenchmarkTelemetryAccumulator::RecordFrame(const ProfilerFrameRecord& frame) {
        m_CPUSamples.push_back(frame.TotalCPUMs);
        for (const auto& phase : frame.SimulationPhases) {
            SimPhaseAccum* target = nullptr;
            for (auto& existing : m_SimPhases) {
                if (existing.Name == phase.Name) {
                    target = &existing;
                    break;
                }
            }
            if (!target) {
                m_SimPhases.push_back({phase.Name, 0, 0.0, 0});
                target = &m_SimPhases.back();
            }
            target->TotalInvocations += phase.DeltaInvocations;
            target->TotalMilliseconds += phase.DeltaMilliseconds;
            target->SampleCount += 1ull;
        }
        if (frame.PhysicsTelemetry.Valid) {
            m_LastPhysicsTelemetry = frame.PhysicsTelemetry;
            m_PhysicsStepSamples.push_back(static_cast<double>(frame.PhysicsTelemetry.LastStepTimeMs));
        }
        if (frame.HasGPUTiming) {
            RecordGPUTiming(frame.GPUTiming);
        }
    }

    void BenchmarkTelemetryAccumulator::RecordGPUTiming(const ProfilerGPUTimingFrame& gpuFrame) {
        if (gpuFrame.Valid) {
            m_GPUSamples.push_back(gpuFrame.TotalGPUTimeMs);
        }
        m_LastVRAMCommitted = gpuFrame.VRAMCommittedBytes;
        m_LastVRAMBudget = gpuFrame.VRAMBudgetBytes;
        m_LastTransientUnaliased = gpuFrame.TransientUnaliasedBytes;
        m_LastTransientAliased = gpuFrame.TransientAliasedBytes;
        m_LastAliasingRatio = gpuFrame.TransientAliasingRatio;
        if (gpuFrame.AsyncQueueOverlapRatio > 0.0 || gpuFrame.Valid) {
            m_AsyncOverlapSum += std::max(0.0, gpuFrame.AsyncQueueOverlapRatio);
            m_AsyncOverlapCount += 1ull;
        }
        if (gpuFrame.ExtractionMs > 0.0) m_ExtractionSamples.push_back(gpuFrame.ExtractionMs);
        if (gpuFrame.CommandRecordMs > 0.0) m_CommandRecordSamples.push_back(gpuFrame.CommandRecordMs);
        if (gpuFrame.WorkerJobMs > 0.0) m_WorkerJobSamples.push_back(gpuFrame.WorkerJobMs);
        if (gpuFrame.SimulationLodMs > 0.0) m_SimulationLodSamples.push_back(gpuFrame.SimulationLodMs);
        if (gpuFrame.PhysicsStepMs > 0.0 && m_PhysicsStepSamples.size() < m_CPUSamples.size()) {
            m_PhysicsStepSamples.push_back(gpuFrame.PhysicsStepMs);
        }
        if (gpuFrame.VfxCpuMs > 0.0) m_VfxCpuSamples.push_back(gpuFrame.VfxCpuMs);

        for (const auto& pass : gpuFrame.Passes) {
            PassAccum* target = nullptr;
            for (auto& existing : m_PassAccum) {
                if (existing.Name == pass.Name && existing.Queue == pass.Queue) {
                    target = &existing;
                    break;
                }
            }
            if (!target) {
                m_PassAccum.push_back({pass.Name, pass.Group, pass.Queue.empty() ? std::string("Graphics") : pass.Queue, {}, 0, 0, 0, 0});
                target = &m_PassAccum.back();
            }
            if (pass.GPUValid) {
                target->GpuSamplesMs.push_back(pass.GPUTimeMs);
            }
            target->DrawCalls += pass.DrawCalls;
            target->IndirectDraws += pass.IndirectDrawCalls;
            target->Dispatches += pass.Dispatches;
            target->Triangles += pass.TrianglesSubmitted;
        }
    }

    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetCPUSummary() const {
        return ComputeBenchmarkMetricStats(m_CPUSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetGPUSummary() const {
        return ComputeBenchmarkMetricStats(m_GPUSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetCommandRecordSummary() const {
        return ComputeBenchmarkMetricStats(m_CommandRecordSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetExtractionSummary() const {
        return ComputeBenchmarkMetricStats(m_ExtractionSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetWorkerJobSummary() const {
        return ComputeBenchmarkMetricStats(m_WorkerJobSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetSimulationLodSummary() const {
        return ComputeBenchmarkMetricStats(m_SimulationLodSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetPhysicsStepSummary() const {
        return ComputeBenchmarkMetricStats(m_PhysicsStepSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetVfxCpuSummary() const {
        return ComputeBenchmarkMetricStats(m_VfxCpuSamples);
    }
    double BenchmarkTelemetryAccumulator::GetAverageAsyncQueueOverlapRatio() const noexcept {
        return m_AsyncOverlapCount > 0 ? (m_AsyncOverlapSum / static_cast<double>(m_AsyncOverlapCount)) : 0.0;
    }

    std::vector<BenchmarkPassSummary> BenchmarkTelemetryAccumulator::GetPassSummaries() const {
        std::vector<BenchmarkPassSummary> out;
        out.reserve(m_PassAccum.size());
        for (const auto& p : m_PassAccum) {
            const auto stats = ComputeBenchmarkMetricStats(p.GpuSamplesMs);
            out.push_back({
                p.Name,
                p.Group,
                p.Queue,
                stats.P50,
                stats.P95,
                stats.Max,
                stats.Avg,
                p.DrawCalls,
                p.IndirectDraws,
                p.Dispatches,
                p.Triangles,
                stats.SampleCount
            });
        }
        return out;
    }

    bool BenchmarkTelemetryAccumulator::ExportSummaryJson(const std::filesystem::path& outputPath,
                                                          const MemoryTelemetrySnapshot* memorySnapshot,
                                                          uint64_t droppedEvents) const {
        std::error_code ec;
        if (outputPath.has_parent_path()) {
            std::filesystem::create_directories(outputPath.parent_path(), ec);
        }
        std::ofstream out(outputPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            return false;
        }

        const BenchmarkMetricSummary cpuStats = GetCPUSummary();
        const BenchmarkMetricSummary gpuStats = GetGPUSummary();
        const BenchmarkMetricSummary extractionStats = GetExtractionSummary();
        const BenchmarkMetricSummary cmdRecStats = GetCommandRecordSummary();
        const BenchmarkMetricSummary workerStats = GetWorkerJobSummary();
        const BenchmarkMetricSummary simLodStats = GetSimulationLodSummary();
        const BenchmarkMetricSummary physStats = GetPhysicsStepSummary();
        const BenchmarkMetricSummary vfxStats = GetVfxCpuSummary();
        const auto passes = GetPassSummaries();

        MemoryTelemetrySnapshot fallbackSnapshot{};
        const MemoryTelemetrySnapshot* mem = memorySnapshot;
        if (!mem) {
            fallbackSnapshot = MemoryTelemetryRegistry::Get().GetSnapshot();
            mem = &fallbackSnapshot;
        }

        out << std::fixed << std::setprecision(4);
        out << "{\n";
        out << "  \"schemaVersion\": 2,\n";
        out << "  \"metadata\": {"
            << "\"gpuName\": \"" << EscapeJson(m_Metadata.GpuName) << "\", "
            << "\"driverVersion\": \"" << EscapeJson(m_Metadata.DriverVersion) << "\", "
            << "\"vramBytes\": " << m_Metadata.VramBytes << ", "
            << "\"cpuName\": \"" << EscapeJson(m_Metadata.CpuName) << "\", "
            << "\"osBuild\": \"" << EscapeJson(m_Metadata.OsBuild) << "\", "
            << "\"backend\": \"" << EscapeJson(m_Metadata.Backend) << "\", "
            << "\"buildConfig\": \"" << EscapeJson(m_Metadata.BuildConfig) << "\", "
            << "\"resolution\": \"" << EscapeJson(m_Metadata.Resolution) << "\", "
            << "\"renderScale\": " << m_Metadata.RenderScale << ", "
            << "\"qualityPreset\": \"" << EscapeJson(m_Metadata.QualityPreset) << "\", "
            << "\"commitHash\": \"" << EscapeJson(m_Metadata.CommitHash) << "\""
            << "},\n";
        out << "  \"frameCount\": " << m_CPUSamples.size() << ",\n";
        out << "  \"droppedEvents\": " << droppedEvents << ",\n";
        out << "  \"cpuMs\": {"
            << "\"min\": " << cpuStats.Min
            << ", \"p50\": " << cpuStats.P50
            << ", \"p95\": " << cpuStats.P95
            << ", \"p99\": " << cpuStats.P99
            << ", \"max\": " << cpuStats.Max
            << ", \"avg\": " << cpuStats.Avg
            << ", \"subBudgets\": {"
            << "\"extractionMs\": "; WriteMetricSummaryJson(out, extractionStats);
        out << ", \"commandRecordMs\": "; WriteMetricSummaryJson(out, cmdRecStats);
        out << ", \"workerJobMs\": "; WriteMetricSummaryJson(out, workerStats);
        out << ", \"simulationLodMs\": "; WriteMetricSummaryJson(out, simLodStats);
        out << ", \"physicsStepMs\": "; WriteMetricSummaryJson(out, physStats);
        out << ", \"vfxCpuMs\": "; WriteMetricSummaryJson(out, vfxStats);
        out << "}},\n";
        out << "  \"gpuMs\": {\"validFrameCount\": " << gpuStats.SampleCount
            << ", \"min\": " << gpuStats.Min
            << ", \"p50\": " << gpuStats.P50
            << ", \"p95\": " << gpuStats.P95
            << ", \"p99\": " << gpuStats.P99
            << ", \"max\": " << gpuStats.Max
            << ", \"avg\": " << gpuStats.Avg << "},\n";
        out << "  \"asyncQueueOverlapRatio\": " << GetAverageAsyncQueueOverlapRatio() << ",\n";
        out << "  \"gpuPasses\": [";
        for (size_t i = 0; i < passes.size(); ++i) {
            if (i > 0) out << ", ";
            const auto& p = passes[i];
            out << "{\"name\": \"" << EscapeJson(p.Name)
                << "\", \"group\": \"" << EscapeJson(p.Group)
                << "\", \"queue\": \"" << EscapeJson(p.Queue)
                << "\", \"p50Ms\": " << p.P50Ms
                << ", \"p95Ms\": " << p.P95Ms
                << ", \"maxMs\": " << p.MaxMs
                << ", \"avgMs\": " << p.AvgMs
                << ", \"drawCalls\": " << p.DrawCalls
                << ", \"indirectDraws\": " << p.IndirectDraws
                << ", \"dispatches\": " << p.Dispatches
                << ", \"triangles\": " << p.Triangles
                << ", \"validFrames\": " << p.ValidFrames << "}";
        }
        out << "],\n";
        out << "  \"simulationPhases\": [";
        for (size_t i = 0; i < m_SimPhases.size(); ++i) {
            if (i > 0) out << ", ";
            const auto& sp = m_SimPhases[i];
            const double avgMs = sp.SampleCount > 0 ? (sp.TotalMilliseconds / static_cast<double>(sp.SampleCount)) : 0.0;
            out << "{\"name\": \"" << EscapeJson(sp.Name)
                << "\", \"totalInvocations\": " << sp.TotalInvocations
                << ", \"totalMs\": " << sp.TotalMilliseconds
                << ", \"avgMs\": " << avgMs << "}";
        }
        out << "],\n";
        out << "  \"physicsTelemetry\": {"
            << "\"valid\": " << (m_LastPhysicsTelemetry.Valid ? "true" : "false")
            << ", \"totalSteps\": " << m_LastPhysicsTelemetry.TotalSteps
            << ", \"lastStepTimeMs\": " << m_LastPhysicsTelemetry.LastStepTimeMs
            << ", \"lastActiveBodies\": " << m_LastPhysicsTelemetry.LastActiveBodies
            << ", \"lastTotalBodies\": " << m_LastPhysicsTelemetry.LastTotalBodies
            << ", \"tempAllocatorCurrentBytes\": " << m_LastPhysicsTelemetry.TempAllocatorCurrentBytes
            << ", \"tempAllocatorPeakBytes\": " << m_LastPhysicsTelemetry.TempAllocatorPeakBytes
            << ", \"tempAllocatorMallocFallbackCount\": " << m_LastPhysicsTelemetry.TempAllocatorMallocFallbackCount
            << ", \"manifoldCacheFullCount\": " << m_LastPhysicsTelemetry.ManifoldCacheFullCount
            << ", \"bodyPairCacheFullCount\": " << m_LastPhysicsTelemetry.BodyPairCacheFullCount
            << ", \"contactConstraintsFullCount\": " << m_LastPhysicsTelemetry.ContactConstraintsFullCount
            << "},\n";
        out << "  \"vram\": {\"committedBytes\": " << m_LastVRAMCommitted
            << ", \"budgetBytes\": " << m_LastVRAMBudget
            << ", \"transientUnaliasedBytes\": " << m_LastTransientUnaliased
            << ", \"transientAliasedBytes\": " << m_LastTransientAliased << "},\n";
        out << "  \"transientAliasingRatio\": " << m_LastAliasingRatio << ",\n";
        out << "  \"memory\": {"
            << "\"totalPhysicalBytes\": " << mem->TotalPhysicalBytes
            << ", \"totalPhysicalPeakBytes\": " << mem->TotalPhysicalPeakBytes
            << ", \"totalLogicalBytes\": " << mem->TotalLogicalBytes
            << ", \"vramQueryValid\": " << (mem->VRAMQueryValid ? "true" : "false")
            << ", \"physicalBacking\": [";
        bool firstPhys = true;
        for (const auto& d : mem->Domains) {
            if (d.Kind != MemoryDomainKind::PhysicalBacking) continue;
            if (!firstPhys) out << ", ";
            firstPhys = false;
            out << "{\"name\": \"" << EscapeJson(d.Name)
                << "\", \"currentBytes\": " << d.CurrentBytes
                << ", \"peakBytes\": " << d.PeakBytes
                << ", \"allocs\": " << d.AllocationCount
                << ", \"frees\": " << d.FreeCount << "}";
        }
        out << "], \"logicalBreakdown\": [";
        bool firstLog = true;
        for (const auto& d : mem->Domains) {
            if (d.Kind != MemoryDomainKind::LogicalBreakdown) continue;
            if (!firstLog) out << ", ";
            firstLog = false;
            out << "{\"name\": \"" << EscapeJson(d.Name)
                << "\", \"currentBytes\": " << d.CurrentBytes
                << ", \"peakBytes\": " << d.PeakBytes << "}";
        }
        out << "]}\n";
        out << "}\n";
        out.flush();
        return static_cast<bool>(out);
    }

    ProfilerSession& ProfilerSession::Get() {
        static ProfilerSession s_Instance;
        return s_Instance;
    }

    const std::atomic<bool>& ProfilerSession::EnabledFlag() noexcept {
        return GetProfilerState().Enabled;
    }

    void ProfilerSession::SetEnabled(bool enabled) {
        GetProfilerState().Enabled.store(enabled, std::memory_order_release);
    }

    bool ProfilerSession::IsEnabled() const noexcept {
        return GetProfilerState().Enabled.load(std::memory_order_acquire);
    }

    void ProfilerSession::SetPaused(bool paused) {
        GetProfilerState().Paused.store(paused, std::memory_order_release);
    }

    bool ProfilerSession::IsPaused() const noexcept {
        return GetProfilerState().Paused.load(std::memory_order_acquire);
    }

    const char* ProfilerSession::InternName(std::string_view text) {
        if (text.empty()) {
            text = "<unnamed>";
        }
        auto& state = GetProfilerState();
        {
            std::shared_lock<std::shared_mutex> readLock(state.InternMutex);
            const auto it = state.InternLookup.find(text);
            if (it != state.InternLookup.end()) {
                return it->second;
            }
        }
        std::unique_lock<std::shared_mutex> writeLock(state.InternMutex);
        const auto existing = state.InternLookup.find(text);
        if (existing != state.InternLookup.end()) {
            return existing->second;
        }
        state.InternStorage.emplace_back(text);
        const std::string& stored = state.InternStorage.back();
        const char* ptr = stored.c_str();
        state.InternLookup.emplace(std::string_view(stored), ptr);
        return ptr;
    }

    void ProfilerSession::SetThreadName(std::string_view name) {
        const char* interned = InternName(name);
        if (auto* ring = GetThreadLocalRing()) {
            ProfileEventSlot slot{};
            slot.Type = ProfileEventType::ThreadName;
            slot.Name = interned;
            slot.TimestampNs = NowNs();
            ring->TryPush(slot);
        }
    }

    void ProfilerSession::EmitScopeBegin(const char* internedName, const char* internedCategory) noexcept {
        if (!IsEnabledFast()) {
            return;
        }
        if (auto* ring = GetThreadLocalRing()) {
            ProfileEventSlot slot{};
            slot.Type = ProfileEventType::ScopeBegin;
            slot.Name = internedName ? internedName : "<scope>";
            slot.Category = internedCategory ? internedCategory : "Engine";
            slot.TimestampNs = NowNs();
            ring->TryPush(slot);
        }
    }

    void ProfilerSession::EmitScopeEnd() noexcept {
        if (!IsEnabledFast()) {
            return;
        }
        if (auto* ring = GetThreadLocalRing()) {
            ProfileEventSlot slot{};
            slot.Type = ProfileEventType::ScopeEnd;
            slot.TimestampNs = NowNs();
            ring->TryPush(slot);
        }
    }

    void ProfilerSession::EmitCounter(const char* internedName, double value) noexcept {
        if (!IsEnabledFast()) {
            return;
        }
        if (auto* ring = GetThreadLocalRing()) {
            ProfileEventSlot slot{};
            slot.Type = ProfileEventType::Counter;
            slot.Name = internedName ? internedName : "<counter>";
            slot.TimestampNs = NowNs();
            slot.CounterValue = value;
            ring->TryPush(slot);
        }
    }

    void ProfilerSession::BeginFrame(uint64_t frameIndex) {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        state.CurrentFrameIndex = frameIndex;
        state.CurrentFrameStartNs = NowNs();
        state.FrameActive = true;
    }

    void ProfilerSession::EndFrame() {
        auto& state = GetProfilerState();
        if (state.ShutdownRequested.load(std::memory_order_acquire)) {
            return;
        }

        const int64_t frameEndNs = NowNs();
        const bool paused = state.Paused.load(std::memory_order_acquire);
        const bool enabled = state.Enabled.load(std::memory_order_acquire);

        std::vector<std::shared_ptr<ThreadProfileRing>> ringsSnapshot;
        {
            std::lock_guard<std::mutex> lock(state.RingsMutex);
            ringsSnapshot = state.Rings;
        }

        ProfilerFrameRecord record;
        std::vector<ProfileEventSlot> drained;
        drained.reserve(512);

        uint64_t totalDropped = 0;
        for (const auto& ring : ringsSnapshot) {
            if (!ring) {
                continue;
            }
            drained.clear();
            ring->Drain(drained);
            totalDropped += ring->DroppedEvents.load(std::memory_order_relaxed);

            for (const auto& ev : drained) {
                if (ev.Type == ProfileEventType::ThreadName && ev.Name) {
                    ring->ThreadName = ev.Name;
                    std::lock_guard<std::mutex> lock(state.RingsMutex);
                    state.KnownThreadNames[ring->ThreadId] = ring->ThreadName;
                } else if (ev.Type == ProfileEventType::ScopeBegin) {
                    ring->OpenScopeStack.push_back(ev);
                } else if (ev.Type == ProfileEventType::ScopeEnd) {
                    if (!ring->OpenScopeStack.empty()) {
                        const ProfileEventSlot beginEv = ring->OpenScopeStack.back();
                        ring->OpenScopeStack.pop_back();
                        if (!paused && enabled) {
                            ProfilerScopeSample sample{};
                            sample.Name = beginEv.Name;
                            sample.Category = beginEv.Category;
                            sample.ThreadId = ring->ThreadId;
                            sample.Depth = static_cast<uint16_t>(ring->OpenScopeStack.size());
                            sample.StartNs = beginEv.TimestampNs;
                            sample.DurationNs = std::max<int64_t>(0, ev.TimestampNs - beginEv.TimestampNs);
                            record.Scopes.push_back(sample);
                        }
                    }
                } else if (ev.Type == ProfileEventType::Counter) {
                    if (!paused && enabled) {
                        ProfilerCounterSample c{};
                        c.Name = ev.Name;
                        c.ThreadId = ring->ThreadId;
                        c.TimestampNs = ev.TimestampNs;
                        c.Value = ev.CounterValue;
                        record.Counters.push_back(c);
                    }
                }
            }
        }
        state.TotalDroppedEvents.store(totalDropped, std::memory_order_relaxed);

        // Reclaim retired rings once drained
        {
            std::lock_guard<std::mutex> lock(state.RingsMutex);
            state.Rings.erase(
                std::remove_if(state.Rings.begin(), state.Rings.end(),
                    [](const std::shared_ptr<ThreadProfileRing>& r) {
                        return r && r->Retired.load(std::memory_order_acquire) &&
                               r->ReadIndex.load(std::memory_order_acquire) >=
                                   r->WriteIndex.load(std::memory_order_acquire);
                    }),
                state.Rings.end());
            for (const auto& [tid, tname] : state.KnownThreadNames) {
                record.ThreadNames.emplace_back(tid, tname);
            }
        }

        if (paused) {
            std::lock_guard<std::mutex> lock(state.HistoryMutex);
            state.FrameActive = false;
            return;
        }

        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        record.FrameIndex = state.CurrentFrameIndex;
        record.FrameStartNs = state.FrameActive ? state.CurrentFrameStartNs : frameEndNs;
        record.FrameEndNs = frameEndNs;
        record.TotalCPUMs = static_cast<double>(std::max<int64_t>(0, frameEndNs - record.FrameStartNs)) / 1'000'000.0;
        record.DroppedEvents = totalDropped;
        state.FrameActive = false;

        if (const auto phaseIt = state.PendingPhaseDeltas.find(record.FrameIndex);
            phaseIt != state.PendingPhaseDeltas.end()) {
            record.SimulationPhases = std::move(phaseIt->second);
            state.PendingPhaseDeltas.erase(phaseIt);
        }
        if (const auto physIt = state.PendingPhysicsTelemetry.find(record.FrameIndex);
            physIt != state.PendingPhysicsTelemetry.end()) {
            record.PhysicsTelemetry = physIt->second;
            state.PendingPhysicsTelemetry.erase(physIt);
        }
        if (const auto gpuIt = state.PendingGPUTiming.find(record.FrameIndex);
            gpuIt != state.PendingGPUTiming.end()) {
            record.HasGPUTiming = true;
            record.GPUTiming = std::move(gpuIt->second);
            state.PendingGPUTiming.erase(gpuIt);
        }

        // Prevent unbounded pending map buildup if producer didn't end frames symmetrically
        if (state.PendingPhaseDeltas.size() > FrameHistoryCapacity * 2) {
            state.PendingPhaseDeltas.clear();
        }
        if (state.PendingPhysicsTelemetry.size() > FrameHistoryCapacity * 2) {
            state.PendingPhysicsTelemetry.clear();
        }
        if (state.PendingGPUTiming.size() > FrameHistoryCapacity * 2) {
            state.PendingGPUTiming.clear();
        }

        if (state.BenchmarkCaptureActive) {
            state.BenchmarkAccumulator.RecordFrame(record);
        }
        state.LastEndedFrameIndex = std::max(state.LastEndedFrameIndex, record.FrameIndex);

        state.FrameHistory.push_back(std::move(record));
        while (state.FrameHistory.size() > FrameHistoryCapacity) {
            state.FrameHistory.pop_front();
        }
    }

    bool ProfilerSession::AttachGPUTimingFrame(const ProfilerGPUTimingFrame& gpuFrame) {
        if (gpuFrame.FrameIndex == 0) {
            return false;
        }
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        for (auto it = state.FrameHistory.rbegin(); it != state.FrameHistory.rend(); ++it) {
            if (it->FrameIndex == gpuFrame.FrameIndex) {
                it->HasGPUTiming = true;
                it->GPUTiming = gpuFrame;
                if (state.BenchmarkCaptureActive) {
                    state.BenchmarkAccumulator.RecordGPUTiming(gpuFrame);
                }
                return true;
            }
        }
        if (state.BenchmarkCaptureActive && gpuFrame.FrameIndex <= state.LastEndedFrameIndex) {
            state.BenchmarkAccumulator.RecordGPUTiming(gpuFrame);
            return true;
        }
        state.PendingGPUTiming[gpuFrame.FrameIndex] = gpuFrame;
        return true;
    }

    void ProfilerSession::IngestSimulationPhases(uint64_t frameIndex,
                                                 const ProfilerSimulationPhaseCumulative* phases,
                                                 size_t count) {
        if (!phases || count == 0) {
            return;
        }
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);

        std::vector<ProfilerSimulationPhaseDelta> deltas;
        deltas.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            const auto& cur = phases[i];
            const std::string key(cur.Name);
            uint64_t& prevInv = state.SimBaseline.LastInvocations[key];
            uint64_t& prevNs = state.SimBaseline.LastTotalNs[key];

            // Handle counter reset on scene stop/restart cleanly
            const uint64_t deltaInv = (cur.Invocations >= prevInv) ? (cur.Invocations - prevInv) : cur.Invocations;
            const uint64_t deltaNs = (cur.TotalNanoseconds >= prevNs) ? (cur.TotalNanoseconds - prevNs) : cur.TotalNanoseconds;
            prevInv = cur.Invocations;
            prevNs = cur.TotalNanoseconds;

            deltas.push_back({ key, deltaInv, static_cast<double>(deltaNs) / 1'000'000.0 });
        }

        for (auto it = state.FrameHistory.rbegin(); it != state.FrameHistory.rend(); ++it) {
            if (it->FrameIndex == frameIndex) {
                it->SimulationPhases = std::move(deltas);
                return;
            }
        }
        state.PendingPhaseDeltas[frameIndex] = std::move(deltas);
    }

    void ProfilerSession::AttachPhysicsTelemetry(uint64_t frameIndex,
                                                 const ProfilerPhysicsTelemetrySnapshot& telemetry) {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        for (auto it = state.FrameHistory.rbegin(); it != state.FrameHistory.rend(); ++it) {
            if (it->FrameIndex == frameIndex) {
                it->PhysicsTelemetry = telemetry;
                return;
            }
        }
        state.PendingPhysicsTelemetry[frameIndex] = telemetry;
    }

    uint64_t ProfilerSession::GetCurrentFrameIndex() const noexcept {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        return state.CurrentFrameIndex;
    }

    uint64_t ProfilerSession::GetTotalDroppedEvents() const noexcept {
        return GetProfilerState().TotalDroppedEvents.load(std::memory_order_relaxed);
    }

    bool ProfilerSession::GetFrameByIndex(uint64_t frameIndex, ProfilerFrameRecord& outRecord) const {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        for (auto it = state.FrameHistory.rbegin(); it != state.FrameHistory.rend(); ++it) {
            if (it->FrameIndex == frameIndex) {
                outRecord = *it;
                return true;
            }
        }
        return false;
    }

    std::vector<ProfilerFrameRecord> ProfilerSession::GetRecentFrames(size_t maxCount) const {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        const size_t n = std::min(maxCount, state.FrameHistory.size());
        std::vector<ProfilerFrameRecord> out;
        out.reserve(n);
        const size_t start = state.FrameHistory.size() - n;
        for (size_t i = start; i < state.FrameHistory.size(); ++i) {
            out.push_back(state.FrameHistory[i]);
        }
        return out;
    }

    void ProfilerSession::ClearHistory() {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        state.FrameHistory.clear();
        state.PendingPhaseDeltas.clear();
        state.PendingPhysicsTelemetry.clear();
        state.PendingGPUTiming.clear();
        state.SimBaseline = {};
        state.LastEndedFrameIndex = 0;
        if (!state.BenchmarkCaptureActive) {
            state.BenchmarkAccumulator.Reset(state.BenchmarkAccumulator.GetMetadata());
        }
    }

    void ProfilerSession::SetBenchmarkMetadata(const BenchmarkMetadata& metadata) {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        state.BenchmarkAccumulator.SetMetadata(metadata);
    }

    void ProfilerSession::BeginBenchmarkCapture(const BenchmarkMetadata& metadata) {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        state.BenchmarkAccumulator.Reset(metadata);
        state.BenchmarkCaptureActive = true;
    }

    void ProfilerSession::EndBenchmarkCapture() {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        state.BenchmarkCaptureActive = false;
    }

    bool ProfilerSession::IsBenchmarkCaptureActive() const noexcept {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        return state.BenchmarkCaptureActive;
    }

    uint64_t ProfilerSession::GetBenchmarkFrameCount() const noexcept {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        return state.BenchmarkAccumulator.GetFrameCount();
    }

    BenchmarkMetricSummary ProfilerSession::GetBenchmarkCPUSummary() const {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        return state.BenchmarkAccumulator.GetCPUSummary();
    }

    BenchmarkMetricSummary ProfilerSession::GetBenchmarkGPUSummary() const {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        return state.BenchmarkAccumulator.GetGPUSummary();
    }

    BenchmarkMetricSummary ProfilerSession::GetBenchmarkCommandRecordSummary() const {
        auto& state = GetProfilerState();
        std::lock_guard<std::mutex> lock(state.HistoryMutex);
        return state.BenchmarkAccumulator.GetCommandRecordSummary();
    }

    void ProfilerSession::Shutdown() {
        auto& state = GetProfilerState();
        state.ShutdownRequested.store(true, std::memory_order_release);
        state.Enabled.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(state.RingsMutex);
            state.Rings.clear();
            state.KnownThreadNames.clear();
        }
        ClearHistory();
    }

    bool ProfilerSession::ExportChromeTraceJson(const std::filesystem::path& outputPath) const {
        const auto frames = GetRecentFrames(FrameHistoryCapacity);
        std::error_code ec;
        if (outputPath.has_parent_path()) {
            std::filesystem::create_directories(outputPath.parent_path(), ec);
        }
        std::ofstream out(outputPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            return false;
        }

        int64_t originNs = 0;
        if (!frames.empty()) {
            originNs = frames.front().FrameStartNs;
            for (const auto& f : frames) {
                originNs = std::min(originNs, f.FrameStartNs);
                for (const auto& s : f.Scopes) {
                    originNs = std::min(originNs, s.StartNs);
                }
            }
        }

        out << std::fixed << std::setprecision(3);
        out << "{\"displayTimeUnit\":\"ms\",\"traceEvents\":[\n";
        bool first = true;
        auto emitComma = [&]() {
            if (!first) out << ",\n";
            first = false;
        };

        std::unordered_map<uint32_t, std::string> allThreads;
        for (const auto& f : frames) {
            for (const auto& [tid, name] : f.ThreadNames) {
                allThreads[tid] = name;
            }
        }
        for (const auto& [tid, name] : allThreads) {
            emitComma();
            out << "{\"name\":\"thread_name\",\"ph\":\"M\",\"pid\":1,\"tid\":" << tid
                << ",\"args\":{\"name\":\"" << EscapeJson(name) << "\"}}";
        }
        emitComma();
        out << "{\"name\":\"process_name\",\"ph\":\"M\",\"pid\":1,\"args\":{\"name\":\"CPU\"}}";
        emitComma();
        out << "{\"name\":\"process_name\",\"ph\":\"M\",\"pid\":2,\"args\":{\"name\":\"GPU\"}}";

        for (const auto& frame : frames) {
            for (const auto& scope : frame.Scopes) {
                const double tsUs = static_cast<double>(std::max<int64_t>(0, scope.StartNs - originNs)) / 1000.0;
                const double durUs = static_cast<double>(std::max<int64_t>(0, scope.DurationNs)) / 1000.0;
                emitComma();
                out << "{\"name\":\"" << EscapeJson(scope.Name ? scope.Name : "<scope>")
                    << "\",\"cat\":\"" << EscapeJson(scope.Category ? scope.Category : "Engine")
                    << "\",\"ph\":\"X\",\"pid\":1,\"tid\":" << scope.ThreadId
                    << ",\"ts\":" << tsUs << ",\"dur\":" << durUs
                    << ",\"args\":{\"frame\":" << frame.FrameIndex << ",\"depth\":" << scope.Depth << "}}";
            }
            for (const auto& counter : frame.Counters) {
                const double tsUs = static_cast<double>(std::max<int64_t>(0, counter.TimestampNs - originNs)) / 1000.0;
                emitComma();
                out << "{\"name\":\"" << EscapeJson(counter.Name ? counter.Name : "<counter>")
                    << "\",\"ph\":\"C\",\"pid\":1,\"tid\":" << counter.ThreadId
                    << ",\"ts\":" << tsUs << ",\"args\":{\"value\":" << counter.Value << "}}";
            }
            if (frame.HasGPUTiming && frame.GPUTiming.Valid) {
                double passCursorUs = static_cast<double>(std::max<int64_t>(0, frame.FrameStartNs - originNs)) / 1000.0;
                for (const auto& pass : frame.GPUTiming.Passes) {
                    const double durUs = std::max(0.0, pass.GPUTimeMs * 1000.0);
                    emitComma();
                    out << "{\"name\":\"" << EscapeJson(pass.Name)
                        << "\",\"cat\":\"" << EscapeJson(pass.Group.empty() ? "GPU" : pass.Group)
                        << "\",\"ph\":\"X\",\"pid\":2,\"tid\":0"
                        << ",\"ts\":" << passCursorUs << ",\"dur\":" << durUs
                        << ",\"args\":{\"frame\":" << frame.FrameIndex
                        << ",\"draws\":" << pass.DrawCalls
                        << ",\"indirect\":" << pass.IndirectDrawCalls
                        << ",\"dispatches\":" << pass.Dispatches << "}}";
                    passCursorUs += durUs;
                }
            }
        }

        out << "\n]}\n";
        out.flush();
        return static_cast<bool>(out);
    }

    bool ProfilerSession::ExportSummaryJson(const std::filesystem::path& outputPath) const {
        const MemoryTelemetrySnapshot memSnap = MemoryTelemetryRegistry::Get().GetSnapshot();
        const uint64_t dropped = GetTotalDroppedEvents();

        auto& state = GetProfilerState();
        {
            std::lock_guard<std::mutex> lock(state.HistoryMutex);
            if (state.BenchmarkAccumulator.GetFrameCount() > 0) {
                return state.BenchmarkAccumulator.ExportSummaryJson(outputPath, &memSnap, dropped);
            }
        }

        const auto frames = GetRecentFrames(FrameHistoryCapacity);
        BenchmarkTelemetryAccumulator temp;
        {
            std::lock_guard<std::mutex> lock(state.HistoryMutex);
            temp.Reset(state.BenchmarkAccumulator.GetMetadata());
        }
        for (const auto& f : frames) {
            temp.RecordFrame(f);
        }
        return temp.ExportSummaryJson(outputPath, &memSnap, dropped);
    }

} // namespace Kite

#endif
