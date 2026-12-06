#include <Kite/Profiler.hpp>

#if KITE_ENABLE_PROFILER

#include "ProfilerInternal.hpp"
#include <Kite/MemoryTelemetry.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>

namespace Kite {

    namespace Detail::Profiler {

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

        BenchmarkMetricSummary ComputeMetricStats(std::vector<double> values) {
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

    } // namespace Detail::Profiler

    namespace {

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
        m_LastNaniteTelemetry = {};
        m_LastDeferredTileBinning = {};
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
        if (frame.NaniteTelemetry.Valid) {
            m_LastNaniteTelemetry = frame.NaniteTelemetry;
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
        if (gpuFrame.DeferredTileBinning.Active || gpuFrame.DeferredTileBinning.Valid) {
            m_LastDeferredTileBinning = gpuFrame.DeferredTileBinning;
        }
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
        return Detail::Profiler::ComputeMetricStats(m_CPUSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetGPUSummary() const {
        return Detail::Profiler::ComputeMetricStats(m_GPUSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetCommandRecordSummary() const {
        return Detail::Profiler::ComputeMetricStats(m_CommandRecordSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetExtractionSummary() const {
        return Detail::Profiler::ComputeMetricStats(m_ExtractionSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetWorkerJobSummary() const {
        return Detail::Profiler::ComputeMetricStats(m_WorkerJobSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetSimulationLodSummary() const {
        return Detail::Profiler::ComputeMetricStats(m_SimulationLodSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetPhysicsStepSummary() const {
        return Detail::Profiler::ComputeMetricStats(m_PhysicsStepSamples);
    }
    BenchmarkMetricSummary BenchmarkTelemetryAccumulator::GetVfxCpuSummary() const {
        return Detail::Profiler::ComputeMetricStats(m_VfxCpuSamples);
    }
    double BenchmarkTelemetryAccumulator::GetAverageAsyncQueueOverlapRatio() const noexcept {
        return m_AsyncOverlapCount > 0 ? (m_AsyncOverlapSum / static_cast<double>(m_AsyncOverlapCount)) : 0.0;
    }

    std::vector<BenchmarkPassSummary> BenchmarkTelemetryAccumulator::GetPassSummaries() const {
        std::vector<BenchmarkPassSummary> out;
        out.reserve(m_PassAccum.size());
        for (const auto& p : m_PassAccum) {
            const auto stats = Detail::Profiler::ComputeMetricStats(p.GpuSamplesMs);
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

        using Detail::Profiler::EscapeJson;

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
        out << "  \"naniteTelemetry\": {"
            << "\"valid\": " << (m_LastNaniteTelemetry.Valid ? "true" : "false")
            << ", \"active\": " << (m_LastNaniteTelemetry.Active ? "true" : "false")
            << ", \"streamingActive\": " << (m_LastNaniteTelemetry.StreamingActive ? "true" : "false")
            << ", \"tessellationActive\": " << (m_LastNaniteTelemetry.TessellationActive ? "true" : "false")
            << ", \"eligibleVisDraws\": " << m_LastNaniteTelemetry.EligibleVisDrawCount
            << ", \"dagCandidateInstances\": " << m_LastNaniteTelemetry.DAGCandidateInstances
            << ", \"pagePoolUsedBytes\": " << m_LastNaniteTelemetry.PagePoolUsedBytes
            << ", \"pagePoolBudgetBytes\": " << m_LastNaniteTelemetry.PagePoolBudgetBytes
            << ", \"residentPages\": " << m_LastNaniteTelemetry.ResidentPages
            << ", \"waitingDependencyPages\": " << m_LastNaniteTelemetry.WaitingDependencyPages
            << ", \"totalPagesRequested\": " << m_LastNaniteTelemetry.TotalPagesRequested
            << ", \"totalPagesUploaded\": " << m_LastNaniteTelemetry.TotalPagesUploaded
            << ", \"totalPagesEvicted\": " << m_LastNaniteTelemetry.TotalPagesEvicted
            << ", \"registeredStreamingAssets\": " << m_LastNaniteTelemetry.RegisteredStreamingAssets
            << ", \"streamingAsyncCopiesCompleted\": " << m_LastNaniteTelemetry.StreamingAsyncCopiesCompleted
            << ", \"virtualSplatResidentPages\": " << m_LastNaniteTelemetry.VirtualSplatResidentPages
            << ", \"virtualSplatCapacityPages\": " << m_LastNaniteTelemetry.VirtualSplatCapacityPages
            << ", \"virtualSplatBytes\": " << m_LastNaniteTelemetry.VirtualSplatBytes
            << ", \"virtualSplatEvictions\": " << m_LastNaniteTelemetry.VirtualSplatEvictions
            << ", \"tessellatedInstanceCount\": " << m_LastNaniteTelemetry.TessellatedInstanceCount
            << ", \"tessellationDiceQueueBytes\": " << m_LastNaniteTelemetry.TessellationDiceQueueBytes
            << "},\n";
        out << "  \"deferredTileBinning\": {"
            << "\"active\": " << (m_LastDeferredTileBinning.Active ? "true" : "false")
            << ", \"valid\": " << (m_LastDeferredTileBinning.Valid ? "true" : "false")
            << ", \"fallbackToFullExtended\": " << (m_LastDeferredTileBinning.FallbackToFullExtended ? "true" : "false")
            << ", \"totalTiles\": " << m_LastDeferredTileBinning.TotalTiles
            << ", \"simpleTiles\": " << m_LastDeferredTileBinning.SimpleTiles
            << ", \"extendedTiles\": " << m_LastDeferredTileBinning.ExtendedTiles
            << ", \"skippedTiles\": " << m_LastDeferredTileBinning.SkippedTiles
            << ", \"overflowTiles\": " << m_LastDeferredTileBinning.OverflowTiles
            << ", \"maxTileCapacity\": " << m_LastDeferredTileBinning.MaxTileCapacity
            << ", \"flags\": " << m_LastDeferredTileBinning.Flags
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

} // namespace Kite

#endif
