#include <Kite/PerformanceOverlayWidget.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/RHI/RHIDevice.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <unordered_map>

#ifdef _WIN32
    #ifndef NOMINMAX
    #define NOMINMAX
    #endif
    #include <windows.h>
    #include <dxgi.h>
    #include <pdh.h>
    #include <pdhmsg.h>
#endif

namespace Kite {

    namespace {

        constexpr float kCardWidth = 212.0f;
        constexpr float kCardPadX = 8.0f;
        constexpr float kCardPadY = 7.0f;
        constexpr float kChartHeight = 40.0f;
        constexpr float kAnchorMargin = 8.0f;
        constexpr float kAnchorGapY = 6.0f;
        constexpr float kReadoutUpdateIntervalSec = 0.25f;
        constexpr float kMaxChartSampleFps = 1000.0f;

        // Semi-transparent frosted glass palette so underlying panels or viewport remain readable.
        inline constexpr ImVec4 kTranslucentCardBg     = ImVec4(0.055f, 0.055f, 0.062f, 0.62f);
        inline constexpr ImVec4 kTranslucentChartBg    = ImVec4(0.025f, 0.025f, 0.030f, 0.45f);
        inline constexpr ImVec4 kTranslucentTrackBg    = ImVec4(0.030f, 0.030f, 0.035f, 0.50f);
        inline constexpr ImVec4 kTranslucentCardBorder = ImVec4(1.000f, 1.000f, 1.000f, 0.14f);

        std::string ToLowerAscii(std::string_view text) {
            std::string out(text);
            for (char& c : out) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return out;
        }

        bool ParseHexU32(std::string_view token, uint32_t& outVal) {
            if (token.rfind("0x", 0) == 0) {
                token.remove_prefix(2);
            }
            if (token.empty() || token.size() > 8) {
                return false;
            }
            uint32_t acc = 0u;
            for (char ch : token) {
                uint32_t nibble = 0u;
                if (ch >= '0' && ch <= '9') nibble = static_cast<uint32_t>(ch - '0');
                else if (ch >= 'a' && ch <= 'f') nibble = static_cast<uint32_t>(10 + (ch - 'a'));
                else if (ch >= 'A' && ch <= 'F') nibble = static_cast<uint32_t>(10 + (ch - 'A'));
                else return false;
                acc = (acc << 4u) | nibble;
            }
            outVal = acc;
            return true;
        }

        struct ParsedGpuInstance {
            uint32_t Pid = 0u;
            uint32_t LuidHigh = 0u;
            uint32_t LuidLow = 0u;
            bool HasLuid = false;
            bool IsRelevantEngine = false;
            std::string EngineBucketKey;
        };

        bool ParseGpuInstanceName(std::string_view rawInstance, ParsedGpuInstance& out) {
            const std::string lower = ToLowerAscii(rawInstance);

            if (const size_t pidPos = lower.find("pid_"); pidPos != std::string::npos) {
                const size_t numStart = pidPos + 4u;
                size_t numEnd = numStart;
                while (numEnd < lower.size() && std::isdigit(static_cast<unsigned char>(lower[numEnd]))) {
                    ++numEnd;
                }
                if (numEnd > numStart) {
                    out.Pid = static_cast<uint32_t>(std::strtoul(lower.substr(numStart, numEnd - numStart).c_str(), nullptr, 10));
                }
            }

            const size_t luidPos = lower.find("luid_");
            if (luidPos != std::string::npos) {
                const size_t hiStart = luidPos + 5u;
                const size_t sep1 = lower.find('_', hiStart);
                if (sep1 != std::string::npos) {
                    const size_t loStart = sep1 + 1u;
                    const size_t sep2 = lower.find('_', loStart);
                    const std::string_view hiTok(lower.data() + hiStart, sep1 - hiStart);
                    const std::string_view loTok(lower.data() + loStart,
                                                 (sep2 == std::string::npos ? lower.size() : sep2) - loStart);
                    uint32_t hi = 0u;
                    uint32_t lo = 0u;
                    if (ParseHexU32(hiTok, hi) && ParseHexU32(loTok, lo)) {
                        out.LuidHigh = hi;
                        out.LuidLow = lo;
                        out.HasLuid = true;
                    }
                }
                out.EngineBucketKey = lower.substr(luidPos);
            } else {
                out.EngineBucketKey = lower;
            }

            const size_t engTypePos = lower.find("engtype_");
            if (engTypePos != std::string::npos) {
                const std::string_view engType(lower.data() + engTypePos + 8u,
                                                 lower.size() - (engTypePos + 8u));
                out.IsRelevantEngine = (engType == "3d" || engType == "compute" || engType == "graphics");
            } else {
                out.IsRelevantEngine = true;
            }

            return out.HasLuid || out.Pid != 0u;
        }

        ImVec4 GetFpsColor(float fps) {
            if (fps >= 55.0f) return EditorTheme::PlayGreen;
            if (fps >= 30.0f) return EditorTheme::PauseAmber;
            return EditorTheme::ErrorRed;
        }

        ImVec4 GetUsageColor(float percent, bool isGpu) {
            if (percent >= 90.0f) return EditorTheme::ErrorRed;
            if (percent >= 75.0f) return EditorTheme::PauseAmber;
            return isGpu ? EditorTheme::PlayGreen : EditorTheme::CompileCyan;
        }

        void DrawUsageMetricColumn(ImDrawList* dl,
                                   const char* label,
                                   bool hasValue,
                                   float percent,
                                   bool isGpu,
                                   float colWidth,
                                   const char* tooltipLine) {
            ImGui::BeginGroup();
            const ImVec2 colStart = ImGui::GetCursorScreenPos();
            char valBuf[16];
            if (hasValue) {
                std::snprintf(valBuf, sizeof(valBuf), "%.0f%%", std::clamp(percent, 0.0f, 100.0f));
            } else {
                std::snprintf(valBuf, sizeof(valBuf), "--%%");
            }

            const ImVec4 valCol = hasValue ? GetUsageColor(percent, isGpu) : EditorTheme::TextMuted;
            const ImVec2 valSize = ImGui::CalcTextSize(valBuf);
            const float textH = ImGui::GetTextLineHeight();

            dl->AddText(colStart, EditorTheme::ToU32(EditorTheme::TextSecondary), label);
            dl->AddText(ImVec2(colStart.x + colWidth - valSize.x, colStart.y),
                        EditorTheme::ToU32(valCol), valBuf);

            const float barY0 = colStart.y + textH + 3.0f;
            const float barH = 3.0f;
            const ImVec2 barMin(colStart.x, barY0);
            const ImVec2 barMax(colStart.x + colWidth, barY0 + barH);
            dl->AddRectFilled(barMin, barMax, EditorTheme::ToU32(kTranslucentTrackBg), 1.5f);
            if (hasValue && percent > 0.5f) {
                const float fillW = std::max(2.0f, colWidth * std::clamp(percent / 100.0f, 0.0f, 1.0f));
                dl->AddRectFilled(barMin, ImVec2(barMin.x + fillW, barMax.y), EditorTheme::ToU32(valCol), 1.5f);
            }

            ImGui::Dummy(ImVec2(colWidth, textH + 3.0f + barH));
            ImGui::EndGroup();

            if (tooltipLine && *tooltipLine && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", tooltipLine);
            }
        }

#ifdef _WIN32
        uint64_t FileTimeToU64(const FILETIME& ft) {
            ULARGE_INTEGER u{};
            u.LowPart = ft.dwLowDateTime;
            u.HighPart = ft.dwHighDateTime;
            return u.QuadPart;
        }

        std::string WideToUtf8(const wchar_t* wideStr) {
            if (!wideStr || !*wideStr) return {};
            const int needed = WideCharToMultiByte(CP_UTF8, 0, wideStr, -1, nullptr, 0, nullptr, nullptr);
            if (needed <= 1) return {};
            std::string out(static_cast<size_t>(needed - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wideStr, -1, out.data(), needed, nullptr, nullptr);
            return out;
        }

        bool ResolveActiveGpuLuid(std::string& cachedAdapterName,
                                  bool& outHasLuid,
                                  uint32_t& outHigh,
                                  uint32_t& outLow) {
            auto& rhi = RHI::RHIDevice::Get();
            if (!rhi.IsNativeReady()) {
                return false;
            }
            const auto& caps = rhi.GetCapabilities();
            if (caps.AdapterName.empty()) {
                return false;
            }
            if (outHasLuid && cachedAdapterName == caps.AdapterName) {
                return true;
            }

            IDXGIFactory1* factory = nullptr;
            if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || !factory) {
                return false;
            }

            const std::string targetLower = ToLowerAscii(caps.AdapterName);
            bool found = false;
            IDXGIAdapter1* adapter = nullptr;
            for (UINT idx = 0u; factory->EnumAdapters1(idx, &adapter) != DXGI_ERROR_NOT_FOUND; ++idx) {
                DXGI_ADAPTER_DESC1 desc{};
                if (SUCCEEDED(adapter->GetDesc1(&desc))) {
                    const bool isSw = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
                    if (isSw == caps.IsSoftwareAdapter) {
                        const std::string descLower = ToLowerAscii(WideToUtf8(desc.Description));
                        if (!descLower.empty() &&
                            (descLower == targetLower ||
                             descLower.find(targetLower) != std::string::npos ||
                             targetLower.find(descLower) != std::string::npos)) {
                            outHigh = static_cast<uint32_t>(desc.AdapterLuid.HighPart);
                            outLow = desc.AdapterLuid.LowPart;
                            outHasLuid = true;
                            cachedAdapterName = caps.AdapterName;
                            found = true;
                            adapter->Release();
                            break;
                        }
                    }
                }
                adapter->Release();
            }
            factory->Release();
            return found;
        }

        struct PdhApi {
            using FnOpenQueryW = PDH_STATUS (WINAPI*)(LPCWSTR, DWORD_PTR, PDH_HQUERY*);
            using FnCloseQuery = PDH_STATUS (WINAPI*)(PDH_HQUERY);
            using FnAddEnglishCounterW = PDH_STATUS (WINAPI*)(PDH_HQUERY, LPCWSTR, DWORD_PTR, PDH_HCOUNTER*);
            using FnRemoveCounter = PDH_STATUS (WINAPI*)(PDH_HCOUNTER);
            using FnCollectQueryData = PDH_STATUS (WINAPI*)(PDH_HQUERY);
            using FnGetFormattedCounterArrayW = PDH_STATUS (WINAPI*)(PDH_HCOUNTER, DWORD, LPDWORD, LPDWORD, PPDH_FMT_COUNTERVALUE_ITEM_W);

            HMODULE Module = nullptr;
            FnOpenQueryW OpenQueryW = nullptr;
            FnCloseQuery CloseQuery = nullptr;
            FnAddEnglishCounterW AddEnglishCounterW = nullptr;
            FnRemoveCounter RemoveCounter = nullptr;
            FnCollectQueryData CollectQueryData = nullptr;
            FnGetFormattedCounterArrayW GetFormattedCounterArrayW = nullptr;

            bool Load() {
                if (Module) return true;
                Module = LoadLibraryW(L"pdh.dll");
                if (!Module) return false;
                OpenQueryW = reinterpret_cast<FnOpenQueryW>(GetProcAddress(Module, "PdhOpenQueryW"));
                CloseQuery = reinterpret_cast<FnCloseQuery>(GetProcAddress(Module, "PdhCloseQuery"));
                AddEnglishCounterW = reinterpret_cast<FnAddEnglishCounterW>(GetProcAddress(Module, "PdhAddEnglishCounterW"));
                RemoveCounter = reinterpret_cast<FnRemoveCounter>(GetProcAddress(Module, "PdhRemoveCounter"));
                CollectQueryData = reinterpret_cast<FnCollectQueryData>(GetProcAddress(Module, "PdhCollectQueryData"));
                GetFormattedCounterArrayW = reinterpret_cast<FnGetFormattedCounterArrayW>(GetProcAddress(Module, "PdhGetFormattedCounterArrayW"));
                if (!OpenQueryW || !CloseQuery || !AddEnglishCounterW || !RemoveCounter ||
                    !CollectQueryData || !GetFormattedCounterArrayW) {
                    FreeLibrary(Module);
                    Module = nullptr;
                    return false;
                }
                return true;
            }

            void Unload() {
                if (Module) {
                    FreeLibrary(Module);
                    Module = nullptr;
                }
                OpenQueryW = nullptr;
                CloseQuery = nullptr;
                AddEnglishCounterW = nullptr;
                RemoveCounter = nullptr;
                CollectQueryData = nullptr;
                GetFormattedCounterArrayW = nullptr;
            }
        };
#endif

    } // namespace

    struct PerformanceOverlayWidget::SamplerState {
        std::mutex Mutex;
        std::condition_variable WakeCv;
        std::thread Worker;
        bool Running = false;
        bool StopRequested = false;
        HardwareTelemetrySnapshot Snapshot{};

        void StartIfNeeded() {
            std::lock_guard<std::mutex> lock(Mutex);
            if (Running) return;
            StopRequested = false;
            Running = true;
            Worker = std::thread([this]() { ThreadMain(); });
        }

        void Stop() {
            std::thread toJoin;
            {
                std::lock_guard<std::mutex> lock(Mutex);
                if (!Running) return;
                StopRequested = true;
                toJoin = std::move(Worker);
                Running = false;
            }
            WakeCv.notify_all();
            if (toJoin.joinable()) {
                toJoin.join();
            }
        }

        HardwareTelemetrySnapshot GetSnapshot() {
            std::lock_guard<std::mutex> lock(Mutex);
            return Snapshot;
        }

        void ThreadMain() {
#ifdef _WIN32
            FILETIME prevIdle{}, prevKernel{}, prevUser{};
            bool hasPrevCpu = (GetSystemTimes(&prevIdle, &prevKernel, &prevUser) != FALSE);

            PdhApi pdh{};
            PDH_HQUERY gpuQuery = nullptr;
            PDH_HCOUNTER gpuCounter = nullptr;
            bool pdhOpen = false;
            uint32_t pdhTicksSinceRefresh = 0u;
            const uint32_t currentPid = static_cast<uint32_t>(GetCurrentProcessId());
            std::string cachedAdapter;
            bool hasLuid = false;
            uint32_t luidHigh = 0u;
            uint32_t luidLow = 0u;
            std::vector<uint8_t> pdhScratch;
            std::vector<GpuEngineCounterSample> gpuSamples;

            auto resetPdhCounter = [&]() {
                if (!pdhOpen || !gpuQuery) return;
                if (gpuCounter) {
                    pdh.RemoveCounter(gpuCounter);
                    gpuCounter = nullptr;
                }
                if (pdh.AddEnglishCounterW(gpuQuery, L"\\GPU Engine(*)\\Utilization Percentage", 0, &gpuCounter) == ERROR_SUCCESS) {
                    pdh.CollectQueryData(gpuQuery);
                } else {
                    gpuCounter = nullptr;
                }
            };

            if (pdh.Load() && pdh.OpenQueryW(nullptr, 0, &gpuQuery) == ERROR_SUCCESS && gpuQuery) {
                pdhOpen = true;
                resetPdhCounter();
            }

            while (true) {
                {
                    std::unique_lock<std::mutex> lock(Mutex);
                    if (WakeCv.wait_for(lock, std::chrono::milliseconds(500), [this]() { return StopRequested; })) {
                        break;
                    }
                }

                float cpuPct = 0.0f;
                bool hasCpu = false;
                FILETIME currIdle{}, currKernel{}, currUser{};
                if (GetSystemTimes(&currIdle, &currKernel, &currUser) != FALSE) {
                    if (hasPrevCpu) {
                        hasCpu = ComputeSystemCpuPercent(
                            FileTimeToU64(prevIdle), FileTimeToU64(prevKernel), FileTimeToU64(prevUser),
                            FileTimeToU64(currIdle), FileTimeToU64(currKernel), FileTimeToU64(currUser),
                            cpuPct);
                    }
                    prevIdle = currIdle;
                    prevKernel = currKernel;
                    prevUser = currUser;
                    hasPrevCpu = true;
                }

                float gpuPct = 0.0f;
                bool hasGpu = false;
                if (pdhOpen) {
                    // Refresh wildcard instances periodically so new swapchain/process GPU engines are discovered.
                    if (++pdhTicksSinceRefresh >= 8u) {
                        pdhTicksSinceRefresh = 0u;
                        resetPdhCounter();
                    }
                    ResolveActiveGpuLuid(cachedAdapter, hasLuid, luidHigh, luidLow);

                    if (gpuCounter && pdh.CollectQueryData(gpuQuery) == ERROR_SUCCESS) {
                        DWORD bufSize = 0u;
                        DWORD itemCount = 0u;
                        const PDH_STATUS probeStatus = pdh.GetFormattedCounterArrayW(
                            gpuCounter, PDH_FMT_DOUBLE, &bufSize, &itemCount, nullptr);
                        if (probeStatus == PDH_MORE_DATA && bufSize > 0u) {
                            if (pdhScratch.size() < bufSize) {
                                pdhScratch.resize(bufSize);
                            }
                            auto* items = reinterpret_cast<PPDH_FMT_COUNTERVALUE_ITEM_W>(pdhScratch.data());
                            if (pdh.GetFormattedCounterArrayW(
                                    gpuCounter, PDH_FMT_DOUBLE, &bufSize, &itemCount, items) == ERROR_SUCCESS) {
                                gpuSamples.clear();
                                gpuSamples.reserve(itemCount);
                                for (DWORD i = 0u; i < itemCount; ++i) {
                                    if (items[i].FmtValue.CStatus == ERROR_SUCCESS && items[i].szName) {
                                        gpuSamples.push_back(GpuEngineCounterSample{
                                            .InstanceName = WideToUtf8(items[i].szName),
                                            .ValuePercent = items[i].FmtValue.doubleValue,
                                        });
                                    }
                                }
                                hasGpu = ComputeGpuPercentFromPdhSamples(
                                    gpuSamples, hasLuid, luidHigh, luidLow, currentPid, gpuPct);
                            }
                        }
                    }
                }

                {
                    std::lock_guard<std::mutex> lock(Mutex);
                    if (hasCpu) {
                        Snapshot.CpuPercent = cpuPct;
                        Snapshot.HasCpuPercent = true;
                    }
                    if (hasGpu) {
                        Snapshot.GpuPercent = gpuPct;
                        Snapshot.HasGpuPercent = true;
                    }
                }
            }

            if (pdhOpen && gpuQuery) {
                pdh.CloseQuery(gpuQuery);
            }
            pdh.Unload();
#endif
        }
    };

    PerformanceOverlayWidget::PerformanceOverlayWidget()
        : m_Sampler(std::make_unique<SamplerState>()) {}

    PerformanceOverlayWidget::~PerformanceOverlayWidget() {
        Shutdown();
    }

    void PerformanceOverlayWidget::Shutdown() {
        if (m_Sampler) {
            m_Sampler->Stop();
        }
    }

    void PerformanceOverlayWidget::SetHardwarePollingEnabled(bool enabled) {
        if (!m_Sampler) return;
        if (enabled) {
            m_Sampler->StartIfNeeded();
        } else {
            m_Sampler->Stop();
        }
    }

    void PerformanceOverlayWidget::RecordFrame(float deltaTimeSeconds, const RenderFrameDiagnostics& diagnostics) {
        m_LastFrameCpuMs = static_cast<float>(diagnostics.TotalCPUTimeMilliseconds > 0.0
            ? diagnostics.TotalCPUTimeMilliseconds
            : static_cast<double>(std::max(0.0f, deltaTimeSeconds) * 1000.0f));
        m_LastFrameGpuMs = diagnostics.GPUTimeMilliseconds;
        m_LastGpuValidity = diagnostics.GPUValidity;

        if (!(deltaTimeSeconds > 0.0f) || !std::isfinite(deltaTimeSeconds)) {
            return;
        }

        const float instantFps = std::clamp(1.0f / deltaTimeSeconds, 0.0f, kMaxChartSampleFps);
        m_FpsHistory[m_HistoryHead] = instantFps;
        m_HistoryHead = (m_HistoryHead + 1u) % kHistoryCapacity;
        if (m_HistoryCount < kHistoryCapacity) {
            ++m_HistoryCount;
        }

        // Smooth numeric readout over 0.25s intervals so high-FPS digits remain legible while graph tracks every frame.
        m_SmoothingAccumSec += deltaTimeSeconds;
        ++m_SmoothingFrameCount;
        if (m_DisplayFps <= 0.0f || m_SmoothingAccumSec >= kReadoutUpdateIntervalSec) {
            const float avgSec = m_SmoothingAccumSec / static_cast<float>(m_SmoothingFrameCount);
            m_DisplayFrameMs = avgSec * 1000.0f;
            m_DisplayFps = (avgSec > 0.0f) ? std::clamp(1.0f / avgSec, 0.0f, kMaxChartSampleFps) : instantFps;
            m_SmoothingAccumSec = 0.0f;
            m_SmoothingFrameCount = 0u;
        }
    }

    void PerformanceOverlayWidget::CopyOrderedHistory(std::vector<float>& outFpsSamples) const {
        outFpsSamples.clear();
        if (m_HistoryCount == 0u) return;
        outFpsSamples.reserve(m_HistoryCount);
        const size_t start = (m_HistoryCount == kHistoryCapacity) ? m_HistoryHead : 0u;
        for (size_t i = 0u; i < m_HistoryCount; ++i) {
            outFpsSamples.push_back(m_FpsHistory[(start + i) % kHistoryCapacity]);
        }
    }

    FramePerformanceStats PerformanceOverlayWidget::GetStatsSnapshot() const {
        FramePerformanceStats stats{};
        stats.DisplayFps = m_DisplayFps;
        stats.DisplayFrameMs = m_DisplayFrameMs;
        stats.FrameCpuMs = m_LastFrameCpuMs;
        stats.FrameGpuMs = static_cast<float>(m_LastFrameGpuMs);
        stats.HasFrameGpuMs = (m_LastGpuValidity == DiagnosticValidity::Valid);

        if (m_HistoryCount > 0u) {
            float minFps = kMaxChartSampleFps;
            float maxFps = 0.0f;
            const size_t start = (m_HistoryCount == kHistoryCapacity) ? m_HistoryHead : 0u;
            for (size_t i = 0u; i < m_HistoryCount; ++i) {
                const float v = m_FpsHistory[(start + i) % kHistoryCapacity];
                minFps = (std::min)(minFps, v);
                maxFps = (std::max)(maxFps, v);
            }
            stats.MinFps = minFps;
            stats.MaxFps = maxFps;
            stats.ScaleMaxFps = std::max(60.0f, std::ceil(std::max(1.0f, maxFps * 1.1f) / 30.0f) * 30.0f);
        }

        if (m_Sampler) {
            const HardwareTelemetrySnapshot hw = m_Sampler->GetSnapshot();
            stats.CpuPercent = hw.CpuPercent;
            stats.HasCpuPercent = hw.HasCpuPercent;
            stats.GpuPercent = hw.GpuPercent;
            stats.HasGpuPercent = hw.HasGpuPercent;
        }

        if (!stats.HasGpuPercent) {
            float fallbackGpuPct = 0.0f;
            if (ComputeFallbackGpuOccupancyPercent(m_DisplayFrameMs * 0.001f, m_LastFrameGpuMs, m_LastGpuValidity, fallbackGpuPct)) {
                stats.GpuPercent = fallbackGpuPct;
                stats.HasGpuPercent = true;
                stats.GpuUsesFrameFallback = true;
            }
        }
        return stats;
    }

    ImVec4 PerformanceOverlayWidget::DrawAnchoredOverlay(const ImVec2& anchorBottomCenter,
                                                         const ImVec2& boundsMin,
                                                         const ImVec2& boundsMax,
                                                         bool* p_open) {
        if (p_open && !*p_open) {
            SetHardwarePollingEnabled(false);
            return ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        }

        const float boundsW = boundsMax.x - boundsMin.x;
        const float boundsH = boundsMax.y - boundsMin.y;
        if (boundsW < kCardWidth + 16.0f || boundsH < 120.0f) {
            return ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        }

        SetHardwarePollingEnabled(true);
        const FramePerformanceStats stats = GetStatsSnapshot();
        const float innerW = kCardWidth - kCardPadX * 2.0f;
        const float textH = ImGui::GetTextLineHeight();
        const float metricsH = textH + 3.0f + 3.0f;
        const float cardH = kCardPadY * 2.0f + textH + 5.0f + kChartHeight + 6.0f + metricsH;

        const float cardX = std::clamp(anchorBottomCenter.x - kCardWidth * 0.5f,
                                       boundsMin.x + kAnchorMargin,
                                       boundsMax.x - kCardWidth - kAnchorMargin);
        const float cardY = std::clamp(anchorBottomCenter.y - kAnchorGapY - cardH,
                                       boundsMin.y + kAnchorMargin,
                                       boundsMax.y - cardH - kAnchorMargin);

        ImGui::SetNextWindowPos(ImVec2(cardX, cardY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(kCardWidth, cardH), ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kCardPadX, kCardPadY));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 7.0f);

        constexpr ImGuiWindowFlags kOverlayFlags =
            ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing |
            ImGuiWindowFlags_NoNav |
            ImGuiWindowFlags_NoDocking |
            ImGuiWindowFlags_NoBackground;

        ImVec4 outRect(0.0f, 0.0f, 0.0f, 0.0f);
        if (ImGui::Begin("##PerformanceMiniMonitor", nullptr, kOverlayFlags)) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 winMin = ImGui::GetWindowPos();
            const ImVec2 winSize = ImGui::GetWindowSize();
            const ImVec2 winMax(winMin.x + winSize.x, winMin.y + winSize.y);
            outRect = ImVec4(winMin.x, winMin.y, winMax.x, winMax.y);

            // Soft drop shadow + translucent smoked-glass backdrop + hairline rim
            dl->AddRectFilled(ImVec2(winMin.x + 1.0f, winMin.y + 3.0f),
                              ImVec2(winMax.x + 1.0f, winMax.y + 4.0f),
                              IM_COL32(0, 0, 0, 72), 8.0f);
            dl->AddRectFilled(winMin, winMax, EditorTheme::ToU32(kTranslucentCardBg), 7.0f);
            dl->AddRect(winMin, winMax, EditorTheme::ToU32(kTranslucentCardBorder), 7.0f, 0, 1.0f);

            // 1. Compact Header Strip: Live FPS + Frame Time + Close button
            const ImVec2 rowStart = ImGui::GetCursorScreenPos();
            const ImVec4 fpsCol = GetFpsColor(stats.DisplayFps);
            const float dotRadius = 3.5f;
            dl->AddCircleFilled(ImVec2(rowStart.x + dotRadius, rowStart.y + textH * 0.5f),
                                dotRadius, EditorTheme::ToU32(fpsCol));

            char fpsBuf[32];
            std::snprintf(fpsBuf, sizeof(fpsBuf), "%d FPS", static_cast<int>(std::lround(stats.DisplayFps)));
            const float fpsTextX = rowStart.x + dotRadius * 2.0f + 6.0f;
            dl->AddText(ImVec2(fpsTextX, rowStart.y), EditorTheme::ToU32(fpsCol), fpsBuf);

            char msBuf[24];
            std::snprintf(msBuf, sizeof(msBuf), "(%.1f ms)", stats.DisplayFrameMs);
            const ImVec2 fpsSize = ImGui::CalcTextSize(fpsBuf);
            dl->AddText(ImVec2(fpsTextX + fpsSize.x + 5.0f, rowStart.y),
                        EditorTheme::ToU32(EditorTheme::TextSecondary), msBuf);

            constexpr float closeSz = 14.0f;
            const ImVec2 closeMin(rowStart.x + innerW - closeSz, rowStart.y + (textH - closeSz) * 0.5f);
            ImGui::SetCursorScreenPos(closeMin);
            if (ImGui::InvisibleButton("##PerfOverlayClose", ImVec2(closeSz, closeSz)) && p_open) {
                *p_open = false;
            }
            const bool closeHovered = ImGui::IsItemHovered();
            if (closeHovered) {
                dl->AddRectFilled(closeMin, ImVec2(closeMin.x + closeSz, closeMin.y + closeSz),
                                  EditorTheme::ToU32(EditorTheme::WithAlpha(EditorTheme::BgHover, 0.75f)), 3.0f);
                ImGui::SetTooltip("Hide FPS monitor (toggle from Status Bar FPS or View menu)");
            }
            const float cx = closeMin.x + closeSz * 0.5f;
            const float cy = closeMin.y + closeSz * 0.5f;
            const float arm = 3.0f;
            const ImU32 crossCol = EditorTheme::ToU32(closeHovered ? EditorTheme::TextPrimary : EditorTheme::TextMuted);
            dl->AddLine(ImVec2(cx - arm, cy - arm), ImVec2(cx + arm, cy + arm), crossCol, 1.3f);
            dl->AddLine(ImVec2(cx - arm, cy + arm), ImVec2(cx + arm, cy - arm), crossCol, 1.3f);

            // 2. FPS Sparkline + Area Chart
            const ImVec2 chartMin(rowStart.x, rowStart.y + textH + 5.0f);
            const ImVec2 chartMax(chartMin.x + innerW, chartMin.y + kChartHeight);
            ImGui::SetCursorScreenPos(chartMin);
            ImGui::InvisibleButton("##PerfFpsChart", ImVec2(innerW, kChartHeight));
            const bool chartHovered = ImGui::IsItemHovered();

            dl->AddRectFilled(chartMin, chartMax, EditorTheme::ToU32(kTranslucentChartBg), 4.0f);
            dl->AddRect(chartMin, chartMax, EditorTheme::ToU32(EditorTheme::WithAlpha(EditorTheme::BorderSubtle, 0.65f)), 4.0f, 0, 1.0f);

            auto fpsToY = [&](float fps) -> float {
                const float norm = std::clamp(fps / std::max(1.0f, stats.ScaleMaxFps), 0.0f, 1.0f);
                return chartMax.y - 2.0f - norm * (kChartHeight - 5.0f);
            };

            if (stats.ScaleMaxFps > 65.0f) {
                const float y60 = fpsToY(60.0f);
                dl->AddLine(ImVec2(chartMin.x + 2.0f, y60), ImVec2(chartMax.x - 2.0f, y60),
                            IM_COL32(255, 255, 255, 28), 1.0f);
            }

            if (m_HistoryCount >= 2u) {
                std::vector<float> samples;
                CopyOrderedHistory(samples);
                const size_t n = samples.size();
                const float plotLeft = chartMin.x + 2.0f;
                const float plotW = innerW - 4.0f;
                const float plotBottom = chartMax.y - 2.0f;

                std::vector<ImVec2> points(n);
                for (size_t i = 0u; i < n; ++i) {
                    const float t = (n > 1u) ? (static_cast<float>(i) / static_cast<float>(kHistoryCapacity - 1u)) : 0.0f;
                    const float xOffset = (n < kHistoryCapacity)
                        ? plotW * (1.0f - static_cast<float>(n - 1u - i) / static_cast<float>(kHistoryCapacity - 1u))
                        : plotW * t;
                    points[i] = ImVec2(plotLeft + xOffset, fpsToY(samples[i]));
                }

                const ImVec4 lineColVec = GetFpsColor(stats.DisplayFps);
                const ImU32 fillCol = EditorTheme::ToU32(EditorTheme::WithAlpha(lineColVec, 0.22f));
                const ImU32 lineCol = EditorTheme::ToU32(lineColVec);
                for (size_t i = 0u; i + 1u < n; ++i) {
                    dl->AddQuadFilled(points[i],
                                      points[i + 1u],
                                      ImVec2(points[i + 1u].x, plotBottom),
                                      ImVec2(points[i].x, plotBottom),
                                      fillCol);
                }
                dl->AddPolyline(points.data(), static_cast<int>(n), lineCol, 0, 1.5f);

                if (chartHovered) {
                    const float mx = std::clamp(ImGui::GetMousePos().x, points.front().x, points.back().x);
                    size_t nearest = 0u;
                    float bestDist = 1e9f;
                    for (size_t i = 0u; i < n; ++i) {
                        const float d = std::abs(points[i].x - mx);
                        if (d < bestDist) {
                            bestDist = d;
                            nearest = i;
                        }
                    }
                    const ImVec2 hp = points[nearest];
                    dl->AddLine(ImVec2(hp.x, chartMin.y + 2.0f), ImVec2(hp.x, plotBottom),
                                IM_COL32(255, 255, 255, 90), 1.0f);
                    dl->AddCircleFilled(hp, 2.5f, IM_COL32(255, 255, 255, 240));
                    const float sampleFps = samples[nearest];
                    const float sampleMs = (sampleFps > 0.01f) ? (1000.0f / sampleFps) : 0.0f;
                    ImGui::SetTooltip("%.0f FPS (%.1f ms) | Min %.0f | Max %.0f",
                                      sampleFps, sampleMs, stats.MinFps, stats.MaxFps);
                }
            }

            // 3. CPU % & GPU % Compact Strip
            constexpr float colGap = 12.0f;
            const float colW = (innerW - colGap) * 0.5f;
            const ImVec2 metricsStart(rowStart.x, chartMax.y + 6.0f);
            ImGui::SetCursorScreenPos(metricsStart);

            char cpuTip[96];
            if (stats.HasCpuPercent) {
                std::snprintf(cpuTip, sizeof(cpuTip), "System CPU (all cores): %.0f%% (Frame CPU: %.2f ms)",
                              stats.CpuPercent, stats.FrameCpuMs);
            } else {
                std::snprintf(cpuTip, sizeof(cpuTip), "Frame CPU: %.2f ms", stats.FrameCpuMs);
            }
            DrawUsageMetricColumn(dl, "CPU", stats.HasCpuPercent, stats.CpuPercent, false, colW, cpuTip);

            ImGui::SameLine(0.0f, colGap);
            char gpuTip[112];
            if (stats.HasGpuPercent && stats.HasFrameGpuMs) {
                std::snprintf(gpuTip, sizeof(gpuTip),
                              stats.GpuUsesFrameFallback
                                  ? "GPU Occupancy: %.0f%% (Frame GPU: %.2f ms)"
                                  : "GPU Engine Usage: %.0f%% (Frame GPU: %.2f ms)",
                              stats.GpuPercent, stats.FrameGpuMs);
            } else if (stats.HasGpuPercent) {
                std::snprintf(gpuTip, sizeof(gpuTip), "GPU Engine Usage: %.0f%%", stats.GpuPercent);
            } else {
                std::snprintf(gpuTip, sizeof(gpuTip), "GPU usage sampling...");
            }
            DrawUsageMetricColumn(dl, "GPU", stats.HasGpuPercent, stats.GpuPercent, true, colW, gpuTip);
        }
        ImGui::End();
        ImGui::PopStyleVar(3);

        return outRect;
    }

    bool PerformanceOverlayWidget::ComputeSystemCpuPercent(uint64_t prevIdleTicks,
                                                           uint64_t prevKernelTicks,
                                                           uint64_t prevUserTicks,
                                                           uint64_t currIdleTicks,
                                                           uint64_t currKernelTicks,
                                                           uint64_t currUserTicks,
                                                           float& outPercent) {
        if (currIdleTicks < prevIdleTicks || currKernelTicks < prevKernelTicks || currUserTicks < prevUserTicks) {
            return false;
        }
        const uint64_t idleDelta = currIdleTicks - prevIdleTicks;
        const uint64_t kernelDelta = currKernelTicks - prevKernelTicks;
        const uint64_t userDelta = currUserTicks - prevUserTicks;
        // On Windows GetSystemTimes, kernel time includes idle time.
        const uint64_t totalDelta = kernelDelta + userDelta;
        if (totalDelta == 0ull || idleDelta > totalDelta) {
            return false;
        }
        const uint64_t busyDelta = totalDelta - idleDelta;
        outPercent = static_cast<float>(std::clamp(
            (static_cast<double>(busyDelta) / static_cast<double>(totalDelta)) * 100.0, 0.0, 100.0));
        return true;
    }

    bool PerformanceOverlayWidget::ComputeGpuPercentFromPdhSamples(
        const std::vector<GpuEngineCounterSample>& samples,
        bool hasTargetLuid,
        uint32_t targetLuidHigh,
        uint32_t targetLuidLow,
        uint32_t fallbackPid,
        float& outPercent) {
        if (samples.empty()) {
            return false;
        }

        auto aggregate = [&](bool matchByLuid) -> std::pair<bool, float> {
            std::unordered_map<std::string, double> engineTotals;
            for (const auto& sample : samples) {
                if (!std::isfinite(sample.ValuePercent) || sample.ValuePercent < 0.0) {
                    continue;
                }
                ParsedGpuInstance parsed{};
                if (!ParseGpuInstanceName(sample.InstanceName, parsed) || !parsed.IsRelevantEngine) {
                    continue;
                }
                if (matchByLuid) {
                    if (!parsed.HasLuid || parsed.LuidHigh != targetLuidHigh || parsed.LuidLow != targetLuidLow) {
                        continue;
                    }
                } else if (fallbackPid != 0u && parsed.Pid != fallbackPid) {
                    continue;
                }
                engineTotals[parsed.EngineBucketKey] += sample.ValuePercent;
            }
            if (engineTotals.empty()) {
                return { false, 0.0f };
            }
            double maxEngine = 0.0;
            for (const auto& [key, sumVal] : engineTotals) {
                (void)key;
                maxEngine = (std::max)(maxEngine, sumVal);
            }
            return { true, static_cast<float>(std::clamp(maxEngine, 0.0, 100.0)) };
        };

        if (hasTargetLuid) {
            const auto luidResult = aggregate(true);
            if (luidResult.first) {
                outPercent = luidResult.second;
                return true;
            }
        }
        if (fallbackPid != 0u) {
            const auto pidResult = aggregate(false);
            if (pidResult.first) {
                outPercent = pidResult.second;
                return true;
            }
        }
        return false;
    }

    bool PerformanceOverlayWidget::ComputeFallbackGpuOccupancyPercent(float deltaTimeSeconds,
                                                                        double gpuTimeMs,
                                                                        DiagnosticValidity gpuValidity,
                                                                        float& outPercent) {
        if (gpuValidity != DiagnosticValidity::Valid ||
            !(deltaTimeSeconds > 0.0f) ||
            !std::isfinite(deltaTimeSeconds) ||
            !(gpuTimeMs >= 0.0) ||
            !std::isfinite(gpuTimeMs)) {
            return false;
        }
        const double frameMs = static_cast<double>(deltaTimeSeconds) * 1000.0;
        if (!(frameMs > 0.0)) {
            return false;
        }
        outPercent = static_cast<float>(std::clamp((gpuTimeMs / frameMs) * 100.0, 0.0, 100.0));
        return true;
    }

} // namespace Kite
