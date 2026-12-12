#include <Kite/MaterialFrameTrace.hpp>
#if KITE_ENABLE_PROFILER
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <fstream>
#include <iomanip>
#include <map>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace Kite {
    namespace {
        uint64_t ResidentBytes() {
#ifdef _WIN32
            PROCESS_MEMORY_COUNTERS info{};
            if (GetProcessMemoryInfo(GetCurrentProcess(), &info, sizeof(info))) return info.WorkingSetSize;
#endif
            return 0; // unavailable
        }
        std::string Escape(std::string value) {
            for (size_t pos = 0; (pos = value.find('"', pos)) != std::string::npos; pos += 2)
                value.insert(pos, 1, '"');
            return '"' + value + '"';
        }
    }

    MaterialFrameTrace::MaterialFrameTrace(uint32_t count, uint32_t width, uint32_t height, bool vsync)
        : m_Count(count), m_Width(width), m_Height(height), m_VSync(vsync),
          m_WasEnabled(ProfilerSession::Get().IsEnabled()),
          m_DroppedBefore(ProfilerSession::Get().GetTotalDroppedEvents()) {
        if (!count || count > 100000) throw std::invalid_argument("Invalid trace length");
        m_Samples.reserve(count);
        ProfilerSession::Get().SetEnabled(true);
    }

    MaterialFrameTrace::~MaterialFrameTrace() {
        ProfilerSession::Get().SetEnabled(m_WasEnabled);
    }

    void MaterialFrameTrace::Record(uint64_t id, const RenderFrameDiagnostics& render, double wallMs) {
        if (Full()) throw std::logic_error("Trace overflow");
        m_Samples.push_back({id, render.FrameIndex, ResidentBytes(), RHI::RHIPipelineCache::Get().GetAsyncStats().InFlight,
                             render.MultiQueueTelemetry.CrossQueueFenceWaits, wallMs, {}});
        // Well inside the 240-frame profiler history, beyond the GPU query ring.
        if (m_Samples.size() > 16) Collect(m_Samples.size() - 16);
    }

    void MaterialFrameTrace::Collect(size_t end) {
        for (; m_Collected < end; ++m_Collected) {
            auto& sample = m_Samples[m_Collected];
            if (ProfilerSession::Get().GetFrameByIndex(sample.Id, sample.Frame)) {
                // The profiler reports lifetime ring overflows, including startup.
                const auto cumulative = sample.Frame.DroppedEvents;
                sample.Frame.DroppedEvents = cumulative >= m_DroppedBefore ? cumulative - m_DroppedBefore : cumulative;
                m_DroppedBefore = cumulative;
            }
        }
    }

    bool MaterialFrameTrace::Save(const std::filesystem::path& folder) {
        Collect(m_Samples.size());
        std::filesystem::create_directories(folder);
        std::ofstream frames(folder / "frames.csv"), passes(folder / "passes.csv"), scopes(folder / "scopes.csv");
        frames << "frame,render_frame,backend,validation,vsync,width,height,hz,wall_ms,cpu_ms,gpu_ms,gpu_valid,"
                  "resident_bytes,vram_committed_bytes,queue_waits,pso_pending,pso_created,dropped,async_overlap\n";
        passes << "frame,name,group,queue,cpu_ms,gpu_ms,gpu_valid\n";
        scopes << "frame,name,cpu_ms,calls\n";
        frames << std::setprecision(12);
        const auto& device = RHI::RHIDevice::Get();
        const auto backend = device.GetBackend();
        const char* api = backend == RHI::RHIType::Direct3D12 ? "dx12" :
                          backend == RHI::RHIType::Vulkan ? "vulkan" : "unknown";
        bool ok = Full() && device.GetCapabilities().TimestampFrequencyHz != 0;
        for (const auto& sample : m_Samples) {
            const auto& f = sample.Frame;
            const auto& gpu = f.GPUTiming;
            const bool valid = f.HasGPUTiming && gpu.Valid && gpu.FrameIndex == sample.Id && gpu.TotalGPUTimeMs > 0;
            ok &= valid && f.FrameIndex == sample.Id && !f.DroppedEvents && !gpu.Passes.empty();
            uint64_t created = 0;
            for (const auto& c : f.Counters) {
                if (c.Name && (std::string_view(c.Name) == "PSO.GraphicsCreated" ||
                               std::string_view(c.Name) == "PSO.ComputeCreated")) ++created;
            }
            frames << sample.Id << ',' << sample.RenderId << ',' << api << ',' << device.IsValidationEnabled()
                   << ',' << m_VSync << ',' << m_Width << ',' << m_Height << ',' << device.GetCapabilities().TimestampFrequencyHz
                   << ',' << (sample.WallMs > 0 ? sample.WallMs : (f.FrameEndNs - f.FrameStartNs) / 1e6)
                   << ',' << f.TotalCPUMs << ',' << gpu.TotalGPUTimeMs << ',' << valid << ',' << sample.Resident
                   << ',' << gpu.VRAMCommittedBytes << ',' << sample.Waits << ',' << sample.Pending << ',' << created
                   << ',' << f.DroppedEvents << ',' << gpu.AsyncQueueOverlapRatio << '\n';
            for (const auto& p : gpu.Passes)
                passes << sample.Id << ',' << Escape(p.Name) << ',' << Escape(p.Group) << ',' << Escape(p.Queue)
                       << ',' << p.CPUTimeMs << ',' << p.GPUTimeMs << ',' << p.GPUValid << '\n';
            std::map<std::string, std::pair<int64_t, unsigned>> totals;
            for (const auto& s : f.Scopes) {
                if (!s.Name) continue;
                auto& [duration, calls] = totals[s.Name];
                duration += s.DurationNs;
                ++calls;
            }
            for (const auto& [name, total] : totals)
                scopes << sample.Id << ',' << Escape(name) << ',' << total.first / 1e6 << ',' << total.second << '\n';
        }
        frames.close();
        scopes.close();
        passes.close();
        return frames && scopes && passes && ok;
    }
}
#endif
