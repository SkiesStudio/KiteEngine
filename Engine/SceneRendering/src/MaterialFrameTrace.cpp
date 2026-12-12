#include <Kite/MaterialFrameTrace.hpp>
#if KITE_ENABLE_PROFILER
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <atomic>
#include <fstream>
#include <iomanip>
#include <map>
#include <mutex>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace Kite {
    namespace {
        std::mutex s_PreviewMutex;
        std::atomic<MaterialFrameTrace*> s_Trace{nullptr};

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
        std::lock_guard lock(s_PreviewMutex);
        if (s_Trace.load()) throw std::logic_error("Material trace already active");
        s_Trace.store(this);
        ProfilerSession::Get().SetEnabled(true);
    }

    MaterialFrameTrace::~MaterialFrameTrace() {
        std::lock_guard lock(s_PreviewMutex);
        s_Trace.store(nullptr);
        ProfilerSession::Get().SetEnabled(m_WasEnabled);
    }

    bool MaterialFrameTrace::WantsPreview() {
        return s_Trace.load() != nullptr;
    }

    void MaterialFrameTrace::RecordPreview(ProfilerGPUTimingFrame&& timing) {
        std::lock_guard lock(s_PreviewMutex);
        if (auto* trace = s_Trace.load())
            trace->m_Previews[timing.FrameIndex].push_back(std::move(timing));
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
        decltype(m_Previews) previews;
        {
            std::lock_guard lock(s_PreviewMutex);
            previews.swap(m_Previews);
        }
        std::filesystem::create_directories(folder);
        std::ofstream frames(folder / "frames.csv"), passes(folder / "passes.csv"), scopes(folder / "scopes.csv");
        frames << "frame,render_frame,backend,validation,vsync,width,height,hz,wall_ms,cpu_ms,gpu_ms,gpu_valid,"
                  "resident_bytes,vram_committed_bytes,queue_waits,pso_pending,pso_created,dropped,async_overlap\n";
        passes << "frame,name,group,queue,cpu_ms,gpu_ms,gpu_valid,view\n";
        std::ofstream preview(folder / "previews.csv");
        preview << "frame,view,gpu_ms,gpu_valid\n" << std::setprecision(12);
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
            auto writePasses = [&](const ProfilerGPUTimingFrame& view, size_t index) {
                for (const auto& p : view.Passes)
                    passes << sample.Id << ',' << Escape(p.Name) << ',' << Escape(p.Group) << ',' << Escape(p.Queue)
                           << ',' << p.CPUTimeMs << ',' << p.GPUTimeMs << ',' << p.GPUValid << ',' << index << '\n';
            };
            writePasses(gpu, 0);
            size_t index = 0;
            if (const auto it = previews.find(sample.Id); it != previews.end()) {
                for (const auto& view : it->second) {
                    ++index;
                    ok &= view.Valid && view.TotalGPUTimeMs > 0 && !view.Passes.empty();
                    preview << sample.Id << ',' << index << ',' << view.TotalGPUTimeMs << ',' << view.Valid << '\n';
                    writePasses(view, index);
                }
            }
            std::map<std::string, std::pair<int64_t, unsigned>> totals;
            for (const auto& s : f.Scopes) {
                if (!s.Name) continue;
                auto& [duration, calls] = totals[s.Name];
                duration += s.DurationNs;
                ++calls;
            }
            for (const auto& [name, total] : totals)
                scopes << sample.Id << ',' << Escape(name) << ',' << total.first / 1e6 << ',' << total.second << '\n';
            const auto found = totals.find("Editor::AssetPreview");
            ok &= index == (found == totals.end() ? 0u : found->second.second);
        }
        frames.close();
        scopes.close();
        passes.close();
        preview.close();
        return frames && scopes && passes && preview && ok;
    }
}
#endif
