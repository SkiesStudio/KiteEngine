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
#include <cstdlib>
#include <mutex>
#include <thread>
#include <unordered_map>

#ifdef _WIN32
    #ifndef NOMINMAX
    #define NOMINMAX
    #endif
    #include <windows.h>
    #include <dxgi1_4.h>
    #include <pdh.h>
    #include <pdhmsg.h>
#endif

namespace Kite {

    namespace {

        constexpr float kCardWidth = 264.0f;
        constexpr float kCardPadX = 9.0f;
        constexpr float kCardPadY = 7.0f;
        constexpr float kChartHeight = 36.0f;
        constexpr float kAnchorMargin = 8.0f;
        constexpr float kAnchorGapY = 6.0f;
        constexpr float kReadoutUpdateIntervalSec = 0.25f;
        constexpr float kMaxChartSampleFps = 2000.0f;

        // Semi-transparent frosted glass palette so underlying panels or viewport remain readable.
        inline constexpr ImVec4 kTranslucentCardBg     = ImVec4(0.055f, 0.055f, 0.062f, 0.64f);
        inline constexpr ImVec4 kTranslucentChartBg    = ImVec4(0.025f, 0.025f, 0.030f, 0.45f);
        inline constexpr ImVec4 kTranslucentTrackBg    = ImVec4(0.030f, 0.030f, 0.035f, 0.52f);
        inline constexpr ImVec4 kTranslucentCellBg     = ImVec4(0.080f, 0.082f, 0.092f, 0.52f);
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

        ImVec4 GetTempColor(float celsius) {
            if (celsius >= 85.0f) return EditorTheme::ErrorRed;
            if (celsius >= 72.0f) return EditorTheme::PauseAmber;
            return EditorTheme::TextSecondary;
        }

        ImVec4 GetMemoryColor(float percent) {
            if (percent >= 90.0f) return EditorTheme::ErrorRed;
            if (percent >= 78.0f) return EditorTheme::PauseAmber;
            return EditorTheme::AccentPrimary;
        }

        void DrawComputeMetricColumn(ImDrawList* dl,
                                     const char* label,
                                     bool hasPercent,
                                     float percent,
                                     bool hasTempC,
                                     float tempC,
                                     bool isGpu,
                                     float colWidth,
                                     const char* tooltipLine) {
            ImGui::BeginGroup();
            const ImVec2 colStart = ImGui::GetCursorScreenPos();
            const float textH = ImGui::GetTextLineHeight();

            char pctBuf[16];
            if (hasPercent) {
                std::snprintf(pctBuf, sizeof(pctBuf), "%.0f%%", std::clamp(percent, 0.0f, 100.0f));
            } else {
                std::snprintf(pctBuf, sizeof(pctBuf), "--%%");
            }

            char tempBuf[16];
            if (hasTempC) {
                std::snprintf(tempBuf, sizeof(tempBuf), "%.0fC", tempC);
            } else {
                std::snprintf(tempBuf, sizeof(tempBuf), "--C");
            }

            const ImVec4 pctCol = hasPercent ? GetUsageColor(percent, isGpu) : EditorTheme::TextMuted;
            const ImVec4 tempCol = hasTempC ? GetTempColor(tempC) : EditorTheme::TextMuted;
            const ImVec2 tempSize = ImGui::CalcTextSize(tempBuf);
            const ImVec2 pctSize = ImGui::CalcTextSize(pctBuf);

            dl->AddText(colStart, EditorTheme::ToU32(EditorTheme::TextSecondary), label);

            const float tempX = colStart.x + colWidth - tempSize.x;
            const float pctX = tempX - 6.0f - pctSize.x;
            dl->AddText(ImVec2(pctX, colStart.y), EditorTheme::ToU32(pctCol), pctBuf);
            dl->AddText(ImVec2(tempX, colStart.y), EditorTheme::ToU32(tempCol), tempBuf);

            const float barY0 = colStart.y + textH + 3.0f;
            const float barH = 3.0f;
            const ImVec2 barMin(colStart.x, barY0);
            const ImVec2 barMax(colStart.x + colWidth, barY0 + barH);
            dl->AddRectFilled(barMin, barMax, EditorTheme::ToU32(kTranslucentTrackBg), 1.5f);
            if (hasPercent && percent > 0.5f) {
                const float fillW = std::max(2.0f, colWidth * std::clamp(percent / 100.0f, 0.0f, 1.0f));
                dl->AddRectFilled(barMin, ImVec2(barMin.x + fillW, barMax.y), EditorTheme::ToU32(pctCol), 1.5f);
            }

            ImGui::Dummy(ImVec2(colWidth, textH + 3.0f + barH));
            ImGui::EndGroup();

            if (tooltipLine && *tooltipLine && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", tooltipLine);
            }
        }

        void DrawMemoryMetricColumn(ImDrawList* dl,
                                    const char* label,
                                    bool hasInfo,
                                    uint64_t usedBytes,
                                    uint64_t totalBytes,
                                    float colWidth,
                                    const char* tooltipLine) {
            ImGui::BeginGroup();
            const ImVec2 colStart = ImGui::GetCursorScreenPos();
            const float textH = ImGui::GetTextLineHeight();

            char memBuf[32];
            float ratio = 0.0f;
            if (hasInfo && totalBytes > 0ull) {
                PerformanceOverlayWidget::FormatCompactMemoryPair(usedBytes, totalBytes, memBuf, sizeof(memBuf));
                ratio = std::clamp(static_cast<float>(static_cast<double>(usedBytes) / static_cast<double>(totalBytes)), 0.0f, 1.0f);
            } else {
                std::snprintf(memBuf, sizeof(memBuf), "--/--");
            }

            const float pct = ratio * 100.0f;
            const ImVec4 barCol = hasInfo ? GetMemoryColor(pct) : EditorTheme::TextMuted;
            const ImVec4 valCol = hasInfo ? EditorTheme::TextPrimary : EditorTheme::TextMuted;
            const ImVec2 valSize = ImGui::CalcTextSize(memBuf);

            dl->AddText(colStart, EditorTheme::ToU32(EditorTheme::TextSecondary), label);
            dl->AddText(ImVec2(colStart.x + colWidth - valSize.x, colStart.y), EditorTheme::ToU32(valCol), memBuf);

            const float barY0 = colStart.y + textH + 3.0f;
            const float barH = 3.0f;
            const ImVec2 barMin(colStart.x, barY0);
            const ImVec2 barMax(colStart.x + colWidth, barY0 + barH);
            dl->AddRectFilled(barMin, barMax, EditorTheme::ToU32(kTranslucentTrackBg), 1.5f);
            if (hasInfo && pct > 0.5f) {
                const float fillW = std::max(2.0f, colWidth * ratio);
                dl->AddRectFilled(barMin, ImVec2(barMin.x + fillW, barMax.y), EditorTheme::ToU32(barCol), 1.5f);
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

        uint64_t LargeIntToU64(const LARGE_INTEGER& li) {
            return (li.QuadPart >= 0) ? static_cast<uint64_t>(li.QuadPart) : 0ull;
        }

        std::string WideToUtf8(const wchar_t* wideStr) {
            if (!wideStr || !*wideStr) return {};
            const int needed = WideCharToMultiByte(CP_UTF8, 0, wideStr, -1, nullptr, 0, nullptr, nullptr);
            if (needed <= 1) return {};
            std::string out(static_cast<size_t>(needed - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wideStr, -1, out.data(), needed, nullptr, nullptr);
            return out;
        }

        struct DxgiActiveAdapter {
            std::string CachedAdapterName;
            IDXGIFactory4* Factory = nullptr;
            IDXGIAdapter3* Adapter = nullptr;
            uint32_t LuidHigh = 0u;
            uint32_t LuidLow = 0u;
            uint64_t DedicatedVramBytes = 0ull;
            bool HasLuid = false;

            void Release() {
                if (Adapter) {
                    Adapter->Release();
                    Adapter = nullptr;
                }
                if (Factory) {
                    Factory->Release();
                    Factory = nullptr;
                }
                CachedAdapterName.clear();
                LuidHigh = 0u;
                LuidLow = 0u;
                DedicatedVramBytes = 0ull;
                HasLuid = false;
            }

            bool RefreshIfNeeded() {
                auto& rhi = RHI::RHIDevice::Get();
                if (!rhi.IsNativeReady()) {
                    if (Factory || Adapter) {
                        Release();
                    }
                    return false;
                }
                const auto& caps = rhi.GetCapabilities();
                if (caps.AdapterName.empty()) {
                    return false;
                }
                if (HasLuid && Adapter && CachedAdapterName == caps.AdapterName) {
                    return true;
                }

                Release();
                if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void**>(&Factory))) || !Factory) {
                    Factory = nullptr;
                    return false;
                }

                const std::string targetLower = ToLowerAscii(caps.AdapterName);
                IDXGIAdapter1* enumAdapter = nullptr;
                for (UINT idx = 0u; Factory->EnumAdapters1(idx, &enumAdapter) != DXGI_ERROR_NOT_FOUND; ++idx) {
                    DXGI_ADAPTER_DESC1 desc{};
                    if (SUCCEEDED(enumAdapter->GetDesc1(&desc))) {
                        const bool isSw = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
                        if (isSw == caps.IsSoftwareAdapter) {
                            const std::string descLower = ToLowerAscii(WideToUtf8(desc.Description));
                            if (!descLower.empty() &&
                                (descLower == targetLower ||
                                 descLower.find(targetLower) != std::string::npos ||
                                 targetLower.find(descLower) != std::string::npos)) {
                                LuidHigh = static_cast<uint32_t>(desc.AdapterLuid.HighPart);
                                LuidLow = desc.AdapterLuid.LowPart;
                                DedicatedVramBytes = static_cast<uint64_t>(desc.DedicatedVideoMemory);
                                HasLuid = true;
                                CachedAdapterName = caps.AdapterName;
                                enumAdapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&Adapter));
                                enumAdapter->Release();
                                return true;
                            }
                        }
                    }
                    enumAdapter->Release();
                }

                Release();
                return false;
            }

            bool QueryLocalVram(uint64_t& outUsedBytes, uint64_t& outTotalBytes) {
                if (!RefreshIfNeeded() || !Adapter) {
                    return false;
                }
                DXGI_QUERY_VIDEO_MEMORY_INFO info{};
                if (FAILED(Adapter->QueryVideoMemoryInfo(0u, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
                    return false;
                }
                outUsedBytes = static_cast<uint64_t>(info.CurrentUsage);
                outTotalBytes = (DedicatedVramBytes > 0ull)
                    ? DedicatedVramBytes
                    : static_cast<uint64_t>(info.Budget);
                return outTotalBytes > 0ull;
            }
        };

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

        struct NvmlApi {
            struct Memory {
                unsigned long long Total = 0ull;
                unsigned long long Free = 0ull;
                unsigned long long Used = 0ull;
            };
            struct Utilization {
                unsigned int Gpu = 0u;
                unsigned int Memory = 0u;
            };

            using FnInitV2 = int (*)();
            using FnShutdown = int (*)();
            using FnDeviceGetCountV2 = int (*)(unsigned int*);
            using FnDeviceGetHandleByIndexV2 = int (*)(unsigned int, void**);
            using FnDeviceGetName = int (*)(void*, char*, unsigned int);
            using FnDeviceGetTemperature = int (*)(void*, unsigned int, unsigned int*);
            using FnDeviceGetMemoryInfo = int (*)(void*, Memory*);
            using FnDeviceGetUtilizationRates = int (*)(void*, Utilization*);

            HMODULE Module = nullptr;
            bool Initialized = false;
            void* ActiveDevice = nullptr;
            std::string CachedAdapterName;

            FnInitV2 InitV2 = nullptr;
            FnShutdown ShutdownFn = nullptr;
            FnDeviceGetCountV2 GetCountV2 = nullptr;
            FnDeviceGetHandleByIndexV2 GetHandleByIndexV2 = nullptr;
            FnDeviceGetName GetName = nullptr;
            FnDeviceGetTemperature GetTemperature = nullptr;
            FnDeviceGetMemoryInfo GetMemoryInfo = nullptr;
            FnDeviceGetUtilizationRates GetUtilizationRates = nullptr;

            bool LoadAndInit() {
                if (Initialized) return true;
                Module = LoadLibraryW(L"nvml.dll");
                if (!Module) return false;
                InitV2 = reinterpret_cast<FnInitV2>(GetProcAddress(Module, "nvmlInit_v2"));
                ShutdownFn = reinterpret_cast<FnShutdown>(GetProcAddress(Module, "nvmlShutdown"));
                GetCountV2 = reinterpret_cast<FnDeviceGetCountV2>(GetProcAddress(Module, "nvmlDeviceGetCount_v2"));
                GetHandleByIndexV2 = reinterpret_cast<FnDeviceGetHandleByIndexV2>(GetProcAddress(Module, "nvmlDeviceGetHandleByIndex_v2"));
                GetName = reinterpret_cast<FnDeviceGetName>(GetProcAddress(Module, "nvmlDeviceGetName"));
                GetTemperature = reinterpret_cast<FnDeviceGetTemperature>(GetProcAddress(Module, "nvmlDeviceGetTemperature"));
                GetMemoryInfo = reinterpret_cast<FnDeviceGetMemoryInfo>(GetProcAddress(Module, "nvmlDeviceGetMemoryInfo"));
                GetUtilizationRates = reinterpret_cast<FnDeviceGetUtilizationRates>(GetProcAddress(Module, "nvmlDeviceGetUtilizationRates"));
                if (!InitV2 || !ShutdownFn || !GetCountV2 || !GetHandleByIndexV2 || !GetName ||
                    !GetTemperature || !GetMemoryInfo || !GetUtilizationRates) {
                    FreeLibrary(Module);
                    Module = nullptr;
                    return false;
                }
                if (InitV2() != 0) {
                    FreeLibrary(Module);
                    Module = nullptr;
                    return false;
                }
                Initialized = true;
                return true;
            }

            void Unload() {
                if (Initialized && ShutdownFn) {
                    ShutdownFn();
                }
                Initialized = false;
                ActiveDevice = nullptr;
                CachedAdapterName.clear();
                if (Module) {
                    FreeLibrary(Module);
                    Module = nullptr;
                }
                InitV2 = nullptr;
                ShutdownFn = nullptr;
                GetCountV2 = nullptr;
                GetHandleByIndexV2 = nullptr;
                GetName = nullptr;
                GetTemperature = nullptr;
                GetMemoryInfo = nullptr;
                GetUtilizationRates = nullptr;
            }

            void* ResolveActiveDevice() {
                if (!Initialized) return nullptr;
                auto& rhi = RHI::RHIDevice::Get();
                if (!rhi.IsNativeReady()) {
                    return ActiveDevice;
                }
                const auto& caps = rhi.GetCapabilities();
                if (caps.IsSoftwareAdapter) {
                    return nullptr;
                }
                if (!caps.AdapterName.empty() && CachedAdapterName == caps.AdapterName && ActiveDevice) {
                    return ActiveDevice;
                }

                const std::string targetLower = ToLowerAscii(caps.AdapterName);
                if (!targetLower.empty() && targetLower.find("nvidia") == std::string::npos &&
                    targetLower.find("geforce") == std::string::npos &&
                    targetLower.find("quadro") == std::string::npos &&
                    targetLower.find("rtx") == std::string::npos &&
                    targetLower.find("gtx") == std::string::npos) {
                    ActiveDevice = nullptr;
                    CachedAdapterName = caps.AdapterName;
                    return nullptr;
                }

                unsigned int count = 0u;
                if (GetCountV2(&count) != 0 || count == 0u) {
                    ActiveDevice = nullptr;
                    return nullptr;
                }

                void* firstHandle = nullptr;
                void* matchedHandle = nullptr;
                for (unsigned int i = 0u; i < count; ++i) {
                    void* handle = nullptr;
                    if (GetHandleByIndexV2(i, &handle) != 0 || !handle) continue;
                    if (!firstHandle) firstHandle = handle;
                    char nameBuf[128]{};
                    if (GetName(handle, nameBuf, sizeof(nameBuf)) == 0) {
                        const std::string nvLower = ToLowerAscii(nameBuf);
                        if (!targetLower.empty() &&
                            (nvLower == targetLower ||
                             nvLower.find(targetLower) != std::string::npos ||
                             targetLower.find(nvLower) != std::string::npos)) {
                            matchedHandle = handle;
                            break;
                        }
                    }
                }

                ActiveDevice = matchedHandle ? matchedHandle : ((count == 1u) ? firstHandle : nullptr);
                CachedAdapterName = caps.AdapterName;
                return ActiveDevice;
            }
        };

        struct NtCpuSampler {
            using FnNtQuerySystemInfo = LONG (NTAPI*)(ULONG, PVOID, ULONG, PULONG);
            static constexpr ULONG kSystemProcessorPerformanceInfoClass = 8u;

            struct SpPerfInfo {
                LARGE_INTEGER IdleTime;
                LARGE_INTEGER KernelTime;
                LARGE_INTEGER UserTime;
                LARGE_INTEGER DpcTime;
                LARGE_INTEGER InterruptTime;
                ULONG InterruptCount;
                ULONG ReservedPad;
            };
            static_assert(sizeof(SpPerfInfo) == 48, "Unexpected Win32 SPPI layout size");

            FnNtQuerySystemInfo QuerySystemInfo = nullptr;
            std::vector<SpPerfInfo> Scratch;

            void Init() {
                if (QuerySystemInfo) return;
                if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
                    QuerySystemInfo = reinterpret_cast<FnNtQuerySystemInfo>(
                        GetProcAddress(ntdll, "NtQuerySystemInformation"));
                }
            }

            bool Capture(std::vector<CpuThreadTimeSample>& outSamples) {
                Init();
                if (!QuerySystemInfo) return false;
                if (Scratch.empty()) {
                    DWORD logicalCount = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
                    if (logicalCount == 0u) {
                        SYSTEM_INFO si{};
                        GetSystemInfo(&si);
                        logicalCount = std::max<DWORD>(1u, si.dwNumberOfProcessors);
                    }
                    Scratch.resize(logicalCount);
                }

                ULONG returnedBytes = 0u;
                LONG status = QuerySystemInfo(
                    kSystemProcessorPerformanceInfoClass,
                    Scratch.data(),
                    static_cast<ULONG>(Scratch.size() * sizeof(SpPerfInfo)),
                    &returnedBytes);

                if (status == static_cast<LONG>(0xC0000004L) && returnedBytes > 0u) {
                    const size_t neededCount = (returnedBytes + sizeof(SpPerfInfo) - 1u) / sizeof(SpPerfInfo);
                    Scratch.resize(neededCount);
                    status = QuerySystemInfo(
                        kSystemProcessorPerformanceInfoClass,
                        Scratch.data(),
                        static_cast<ULONG>(Scratch.size() * sizeof(SpPerfInfo)),
                        &returnedBytes);
                }

                if (status != 0L || returnedBytes < sizeof(SpPerfInfo)) {
                    return false;
                }

                const size_t count = returnedBytes / sizeof(SpPerfInfo);
                outSamples.resize(count);
                for (size_t i = 0u; i < count; ++i) {
                    outSamples[i] = CpuThreadTimeSample{
                        .IdleTicks = LargeIntToU64(Scratch[i].IdleTime),
                        .KernelTicks = LargeIntToU64(Scratch[i].KernelTime),
                        .UserTicks = LargeIntToU64(Scratch[i].UserTime),
                    };
                }
                return true;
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

            NtCpuSampler ntCpu{};
            std::vector<CpuThreadTimeSample> prevThreadSamples;
            std::vector<CpuThreadTimeSample> currThreadSamples;
            bool hasPrevThreadSamples = ntCpu.Capture(prevThreadSamples);

            NvmlApi nvml{};
            (void)nvml.LoadAndInit();

            DxgiActiveAdapter dxgiAdapter{};

            PdhApi pdh{};
            PDH_HQUERY gpuQuery = nullptr;
            PDH_HCOUNTER gpuCounter = nullptr;
            bool pdhOpen = false;
            bool skipPdhSampleThisTick = false;
            uint32_t pdhTicksSinceRefresh = 0u;
            const uint32_t currentPid = static_cast<uint32_t>(GetCurrentProcessId());
            std::vector<uint8_t> pdhScratch;
            std::vector<GpuEngineCounterSample> gpuSamples;

            auto resetPdhCounter = [&]() {
                if (!pdhOpen || !gpuQuery) return;
                if (gpuCounter) {
                    pdh.RemoveCounter(gpuCounter);
                    gpuCounter = nullptr;
                }
                if (pdh.AddEnglishCounterW(gpuQuery, L"\\GPU Engine(*)\\Utilization Percentage", 0, &gpuCounter) == ERROR_SUCCESS) {
                    // Prime baseline sample only; querying again immediately yields zero delta for rate counters.
                    pdh.CollectQueryData(gpuQuery);
                    skipPdhSampleThisTick = true;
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

                // 1. System CPU % + Per-Thread CPU %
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

                std::vector<float> threadPercents;
                bool hasThreadPercents = false;
                if (ntCpu.Capture(currThreadSamples)) {
                    if (hasPrevThreadSamples) {
                        hasThreadPercents = ComputePerThreadCpuPercents(prevThreadSamples, currThreadSamples, threadPercents);
                    }
                    prevThreadSamples.swap(currThreadSamples);
                    hasPrevThreadSamples = true;
                }

                // 2. Physical System RAM
                uint64_t ramUsed = 0ull;
                uint64_t ramTotal = 0ull;
                bool hasRam = false;
                MEMORYSTATUSEX memStatus{};
                memStatus.dwLength = sizeof(memStatus);
                if (GlobalMemoryStatusEx(&memStatus) != FALSE && memStatus.ullTotalPhys > 0ull) {
                    ramTotal = static_cast<uint64_t>(memStatus.ullTotalPhys);
                    ramUsed = (memStatus.ullTotalPhys >= memStatus.ullAvailPhys)
                        ? static_cast<uint64_t>(memStatus.ullTotalPhys - memStatus.ullAvailPhys)
                        : 0ull;
                    hasRam = true;
                }

                // 3. GPU Load %, GPU Temp °C, and VRAM (NVML primary on NVIDIA, DXGI + PDH fallback)
                float gpuPct = 0.0f;
                bool hasGpu = false;
                float gpuTempC = 0.0f;
                bool hasGpuTemp = false;
                uint64_t vramUsed = 0ull;
                uint64_t vramTotal = 0ull;
                bool hasVram = false;

                if (void* nvDev = nvml.ResolveActiveDevice()) {
                    NvmlApi::Utilization util{};
                    if (nvml.GetUtilizationRates(nvDev, &util) == 0) {
                        gpuPct = std::clamp(static_cast<float>(util.Gpu), 0.0f, 100.0f);
                        hasGpu = true;
                    }
                    unsigned int tempRaw = 0u;
                    if (nvml.GetTemperature(nvDev, 0u /*NVML_TEMPERATURE_GPU*/, &tempRaw) == 0 &&
                        ValidateTemperatureCelsius(static_cast<double>(tempRaw))) {
                        gpuTempC = static_cast<float>(tempRaw);
                        hasGpuTemp = true;
                    }
                    NvmlApi::Memory nvMem{};
                    if (nvml.GetMemoryInfo(nvDev, &nvMem) == 0 && nvMem.Total > 0ull) {
                        vramUsed = static_cast<uint64_t>(nvMem.Used);
                        vramTotal = static_cast<uint64_t>(nvMem.Total);
                        hasVram = true;
                    }
                }

                if (!hasVram) {
                    hasVram = dxgiAdapter.QueryLocalVram(vramUsed, vramTotal);
                } else {
                    dxgiAdapter.RefreshIfNeeded();
                }

                if (!hasGpu && pdhOpen) {
                    if (++pdhTicksSinceRefresh >= 16u) {
                        pdhTicksSinceRefresh = 0u;
                        resetPdhCounter();
                    }

                    if (skipPdhSampleThisTick) {
                        skipPdhSampleThisTick = false;
                    } else if (gpuCounter && pdh.CollectQueryData(gpuQuery) == ERROR_SUCCESS) {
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
                                    gpuSamples,
                                    dxgiAdapter.HasLuid, dxgiAdapter.LuidHigh, dxgiAdapter.LuidLow,
                                    currentPid, gpuPct);
                            }
                        }
                    }
                }

                // CPU package/core temperatures on Windows require kernel/Admin MSR drivers
                // (standard unprivileged thermal zones only expose static motherboard sensors).
                {
                    std::lock_guard<std::mutex> lock(Mutex);
                    if (hasCpu) {
                        Snapshot.CpuPercent = cpuPct;
                        Snapshot.HasCpuPercent = true;
                    }
                    if (hasThreadPercents) {
                        Snapshot.ThreadCpuPercents = std::move(threadPercents);
                    }
                    if (hasRam) {
                        Snapshot.RamUsedBytes = ramUsed;
                        Snapshot.RamTotalBytes = ramTotal;
                        Snapshot.HasRamInfo = true;
                    }
                    if (hasVram) {
                        Snapshot.VramUsedBytes = vramUsed;
                        Snapshot.VramTotalBytes = vramTotal;
                        Snapshot.HasVramInfo = true;
                    }
                    if (hasGpu) {
                        Snapshot.GpuPercent = gpuPct;
                        Snapshot.HasGpuPercent = true;
                    }
                    if (hasGpuTemp) {
                        Snapshot.GpuTempC = gpuTempC;
                        Snapshot.HasGpuTempC = true;
                    }
                }
            }

            dxgiAdapter.Release();
            nvml.Unload();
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
        if (enabled && !m_HasTestHardwareOverride) {
            m_Sampler->StartIfNeeded();
        } else {
            m_Sampler->Stop();
        }
    }

    void PerformanceOverlayWidget::InjectHardwareSnapshotForTest(const HardwareTelemetrySnapshot& snapshot) {
        m_TestHardwareOverride = snapshot;
        m_HasTestHardwareOverride = true;
        if (m_Sampler) {
            m_Sampler->Stop();
        }
    }

    void PerformanceOverlayWidget::ClearHardwareSnapshotOverrideForTest() {
        m_HasTestHardwareOverride = false;
        m_TestHardwareOverride = {};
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
        stats.ThreadsExpanded = m_ThreadsExpanded;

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

        if (m_HasTestHardwareOverride || m_Sampler) {
            const HardwareTelemetrySnapshot hw = m_HasTestHardwareOverride
                ? m_TestHardwareOverride
                : m_Sampler->GetSnapshot();
            stats.CpuPercent = hw.CpuPercent;
            stats.HasCpuPercent = hw.HasCpuPercent;
            stats.CpuTempC = hw.CpuTempC;
            stats.HasCpuTempC = hw.HasCpuTempC;
            stats.GpuPercent = hw.GpuPercent;
            stats.HasGpuPercent = hw.HasGpuPercent;
            stats.GpuTempC = hw.GpuTempC;
            stats.HasGpuTempC = hw.HasGpuTempC;
            stats.RamUsedBytes = hw.RamUsedBytes;
            stats.RamTotalBytes = hw.RamTotalBytes;
            stats.HasRamInfo = hw.HasRamInfo;
            stats.VramUsedBytes = hw.VramUsedBytes;
            stats.VramTotalBytes = hw.VramTotalBytes;
            stats.HasVramInfo = hw.HasVramInfo;
            stats.ThreadCpuPercents = hw.ThreadCpuPercents;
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
                                                         bool* p_open,
                                                         bool* p_vsync) {
        if (p_open && !*p_open) {
            SetHardwarePollingEnabled(false);
            return ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        }

        const float boundsW = boundsMax.x - boundsMin.x;
        const float boundsH = boundsMax.y - boundsMin.y;
        if (boundsW < kCardWidth + 16.0f || boundsH < 140.0f) {
            return ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        }

        SetHardwarePollingEnabled(true);
        const FramePerformanceStats stats = GetStatsSnapshot();
        const float innerW = kCardWidth - kCardPadX * 2.0f;
        const float textH = ImGui::GetTextLineHeight();
        const float metricRowH = textH + 3.0f + 3.0f;
        const float baseCardH = kCardPadY * 2.0f + textH + 5.0f + kChartHeight + 6.0f + metricRowH + 5.0f + metricRowH;

        const size_t threadCount = stats.ThreadCpuPercents.size();
        const int threadCols = (threadCount <= 2u) ? 2 : 4;
        const int threadRows = m_ThreadsExpanded
            ? std::max(1, static_cast<int>((threadCount + static_cast<size_t>(threadCols) - 1u) / static_cast<size_t>(threadCols)))
            : 0;
        constexpr float threadCellPadY = 2.0f;
        const float threadCellH = textH + 3.0f + threadCellPadY * 2.0f;
        constexpr float threadRowGap = 3.0f;
        const float rawGridH = (threadRows > 0)
            ? (static_cast<float>(threadRows) * threadCellH + static_cast<float>(std::max(0, threadRows - 1)) * threadRowGap)
            : 0.0f;
        const float threadsHeaderH = m_ThreadsExpanded ? (1.0f + 5.0f + textH + 4.0f) : 0.0f;
        const float maxCardH = std::max(baseCardH, boundsH - kAnchorMargin * 2.0f - kAnchorGapY);
        const float maxGridH = std::max(0.0f, maxCardH - baseCardH - threadsHeaderH - 4.0f);
        const bool scrollThreads = m_ThreadsExpanded && rawGridH > maxGridH + 0.5f;
        const float visibleGridH = m_ThreadsExpanded ? std::min(rawGridH, maxGridH) : 0.0f;
        const float cardH = baseCardH + (m_ThreadsExpanded ? (threadsHeaderH + 4.0f + visibleGridH) : 0.0f);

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

            // 1. Compact Header Strip: Live FPS + Frame Time + [VSync/MAX] + Expand Threads + Close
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

            // Right-aligned header controls: [VSync/MAX] [Chevron] [X]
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

            // Expand/Collapse per-thread CPU chevron button
            constexpr float chevW = 16.0f;
            constexpr float chevH = 14.0f;
            const ImVec2 chevMin(closeMin.x - 4.0f - chevW, rowStart.y + (textH - chevH) * 0.5f);
            ImGui::SetCursorScreenPos(chevMin);
            if (ImGui::InvisibleButton("##PerfOverlayThreadsToggle", ImVec2(chevW, chevH))) {
                m_ThreadsExpanded = !m_ThreadsExpanded;
            }
            const bool chevHovered = ImGui::IsItemHovered();
            if (chevHovered || m_ThreadsExpanded) {
                const ImVec4 bgCol = m_ThreadsExpanded
                    ? EditorTheme::WithAlpha(EditorTheme::CompileCyan, chevHovered ? 0.30f : 0.18f)
                    : EditorTheme::WithAlpha(EditorTheme::BgHover, 0.75f);
                dl->AddRectFilled(chevMin, ImVec2(chevMin.x + chevW, chevMin.y + chevH),
                                  EditorTheme::ToU32(bgCol), 3.0f);
            }
            if (chevHovered) {
                ImGui::SetTooltip("%s per-thread CPU utilization (%zu threads)",
                                  m_ThreadsExpanded ? "Hide" : "Expand", stats.ThreadCpuPercents.size());
            }
            const float mx = chevMin.x + chevW * 0.5f;
            const float my = chevMin.y + chevH * 0.5f;
            const ImU32 chevCol = EditorTheme::ToU32(
                m_ThreadsExpanded ? EditorTheme::CompileCyan
                                  : (chevHovered ? EditorTheme::TextPrimary : EditorTheme::TextSecondary));
            if (m_ThreadsExpanded) {
                // Downward chevron when expanded (click collapses downward)
                dl->AddLine(ImVec2(mx - 3.5f, my - 1.5f), ImVec2(mx, my + 2.0f), chevCol, 1.4f);
                dl->AddLine(ImVec2(mx, my + 2.0f), ImVec2(mx + 3.5f, my - 1.5f), chevCol, 1.4f);
            } else {
                // Upward chevron when collapsed (card expands upward above status bar)
                dl->AddLine(ImVec2(mx - 3.5f, my + 1.5f), ImVec2(mx, my - 2.0f), chevCol, 1.4f);
                dl->AddLine(ImVec2(mx, my - 2.0f), ImVec2(mx + 3.5f, my + 1.5f), chevCol, 1.4f);
            }

            // Interactive VSync / MAX pill toggle
            if (p_vsync) {
                const char* pillText = *p_vsync ? "VSync" : "MAX";
                const ImVec2 pillTextSz = ImGui::CalcTextSize(pillText);
                const float pillW = std::max(32.0f, pillTextSz.x + 10.0f);
                constexpr float pillH = 14.0f;
                const ImVec2 pillMin(chevMin.x - 4.0f - pillW, rowStart.y + (textH - pillH) * 0.5f);
                const ImVec2 pillMax(pillMin.x + pillW, pillMin.y + pillH);
                ImGui::SetCursorScreenPos(pillMin);
                if (ImGui::InvisibleButton("##PerfOverlayVSyncToggle", ImVec2(pillW, pillH))) {
                    *p_vsync = !*p_vsync;
                }
                const bool pillHovered = ImGui::IsItemHovered();
                const ImVec4 pillTint = *p_vsync ? EditorTheme::PauseAmber : EditorTheme::PlayGreen;
                dl->AddRectFilled(pillMin, pillMax,
                                  EditorTheme::ToU32(EditorTheme::WithAlpha(pillTint, pillHovered ? 0.28f : 0.16f)), 3.0f);
                dl->AddRect(pillMin, pillMax,
                            EditorTheme::ToU32(EditorTheme::WithAlpha(pillTint, pillHovered ? 0.70f : 0.35f)), 3.0f, 0, 1.0f);
                dl->AddText(ImVec2(pillMin.x + (pillW - pillTextSz.x) * 0.5f,
                                   pillMin.y + (pillH - pillTextSz.y) * 0.5f),
                            EditorTheme::ToU32(pillTint), pillText);
                if (pillHovered) {
                    ImGui::SetTooltip(*p_vsync
                        ? "VSync ON (display refresh capped). Click to uncap FPS."
                        : "VSync OFF (uncapped FPS). Click to enable VSync.");
                }
            }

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
                    const float mxHover = std::clamp(ImGui::GetMousePos().x, points.front().x, points.back().x);
                    size_t nearest = 0u;
                    float bestDist = 1e9f;
                    for (size_t i = 0u; i < n; ++i) {
                        const float d = std::abs(points[i].x - mxHover);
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

            // 3. Row 1: CPU % + Temp | GPU % + Temp
            constexpr float colGap = 12.0f;
            const float colW = (innerW - colGap) * 0.5f;
            const ImVec2 row1Start(rowStart.x, chartMax.y + 6.0f);
            ImGui::SetCursorScreenPos(row1Start);

            char cpuTip[192];
            std::snprintf(cpuTip, sizeof(cpuTip),
                          "System CPU: %s | Temp: %s | Render CPU: %.2f ms\n(Windows locks CPU core MSR temp without Admin/driver)",
                          stats.HasCpuPercent ? "live" : "sampling...",
                          stats.HasCpuTempC ? "live" : "N/A",
                          stats.FrameCpuMs);
            if (stats.HasCpuPercent && stats.HasCpuTempC) {
                std::snprintf(cpuTip, sizeof(cpuTip),
                              "System CPU (%zu threads): %.0f%% | Temp: %.0f C | Render CPU: %.2f ms",
                              stats.ThreadCpuPercents.size(), stats.CpuPercent, stats.CpuTempC, stats.FrameCpuMs);
            } else if (stats.HasCpuPercent) {
                std::snprintf(cpuTip, sizeof(cpuTip),
                              "System CPU (%zu threads): %.0f%% | Temp: N/A (Windows restricts MSR access) | Render CPU: %.2f ms",
                              stats.ThreadCpuPercents.size(), stats.CpuPercent, stats.FrameCpuMs);
            }
            DrawComputeMetricColumn(dl, "CPU", stats.HasCpuPercent, stats.CpuPercent,
                                    stats.HasCpuTempC, stats.CpuTempC, false, colW, cpuTip);

            ImGui::SameLine(0.0f, colGap);
            char gpuTip[160];
            if (stats.HasGpuTempC && stats.HasFrameGpuMs) {
                std::snprintf(gpuTip, sizeof(gpuTip), "%s: %.0f%% | Temp: %.0f C | Frame GPU: %.2f ms",
                              stats.GpuUsesFrameFallback ? "GPU Occupancy" : "GPU Load",
                              stats.HasGpuPercent ? stats.GpuPercent : 0.0f,
                              stats.GpuTempC,
                              stats.FrameGpuMs);
            } else if (stats.HasGpuTempC) {
                std::snprintf(gpuTip, sizeof(gpuTip), "%s: %.0f%% | Temp: %.0f C",
                              stats.GpuUsesFrameFallback ? "GPU Occupancy" : "GPU Load",
                              stats.HasGpuPercent ? stats.GpuPercent : 0.0f,
                              stats.GpuTempC);
            } else if (stats.HasFrameGpuMs) {
                std::snprintf(gpuTip, sizeof(gpuTip), "%s: %.0f%% | Frame GPU: %.2f ms",
                              stats.GpuUsesFrameFallback ? "GPU Occupancy" : "GPU Load",
                              stats.HasGpuPercent ? stats.GpuPercent : 0.0f,
                              stats.FrameGpuMs);
            } else {
                std::snprintf(gpuTip, sizeof(gpuTip), "%s: %.0f%%",
                              stats.GpuUsesFrameFallback ? "GPU Occupancy" : "GPU Load",
                              stats.HasGpuPercent ? stats.GpuPercent : 0.0f);
            }
            DrawComputeMetricColumn(dl, "GPU", stats.HasGpuPercent, stats.GpuPercent,
                                    stats.HasGpuTempC, stats.GpuTempC, true, colW, gpuTip);

            // 4. Row 2: System RAM | Dedicated VRAM
            const ImVec2 row2Start(rowStart.x, row1Start.y + metricRowH + 5.0f);
            ImGui::SetCursorScreenPos(row2Start);

            char ramTip[96];
            if (stats.HasRamInfo && stats.RamTotalBytes > 0ull) {
                const double usedGb = static_cast<double>(stats.RamUsedBytes) / (1024.0 * 1024.0 * 1024.0);
                const double totalGb = static_cast<double>(stats.RamTotalBytes) / (1024.0 * 1024.0 * 1024.0);
                std::snprintf(ramTip, sizeof(ramTip), "Physical RAM: %.2f / %.2f GB", usedGb, totalGb);
            } else {
                std::snprintf(ramTip, sizeof(ramTip), "Physical RAM sampling...");
            }
            DrawMemoryMetricColumn(dl, "RAM", stats.HasRamInfo, stats.RamUsedBytes, stats.RamTotalBytes, colW, ramTip);

            ImGui::SameLine(0.0f, colGap);
            char vramTip[96];
            if (stats.HasVramInfo && stats.VramTotalBytes > 0ull) {
                const double usedGb = static_cast<double>(stats.VramUsedBytes) / (1024.0 * 1024.0 * 1024.0);
                const double totalGb = static_cast<double>(stats.VramTotalBytes) / (1024.0 * 1024.0 * 1024.0);
                std::snprintf(vramTip, sizeof(vramTip), "Dedicated GPU VRAM: %.2f / %.2f GB", usedGb, totalGb);
            } else {
                std::snprintf(vramTip, sizeof(vramTip), "Dedicated GPU VRAM sampling...");
            }
            DrawMemoryMetricColumn(dl, "VRAM", stats.HasVramInfo, stats.VramUsedBytes, stats.VramTotalBytes, colW, vramTip);

            // 5. Expandable Per-Logical-Thread CPU Drawer
            if (m_ThreadsExpanded) {
                const float sepY = row2Start.y + metricRowH + 5.0f;
                dl->AddLine(ImVec2(rowStart.x, sepY), ImVec2(rowStart.x + innerW, sepY),
                            EditorTheme::ToU32(kTranslucentCardBorder), 1.0f);

                const ImVec2 hdrPos(rowStart.x, sepY + 4.0f);
                char hdrBuf[48];
                if (!stats.ThreadCpuPercents.empty()) {
                    std::snprintf(hdrBuf, sizeof(hdrBuf), "Logical Threads (%zu)", stats.ThreadCpuPercents.size());
                } else {
                    std::snprintf(hdrBuf, sizeof(hdrBuf), "Logical Threads");
                }
                dl->AddText(hdrPos, EditorTheme::ToU32(EditorTheme::TextSecondary), hdrBuf);

                const ImVec2 gridPos(rowStart.x, hdrPos.y + textH + 4.0f);
                ImGui::SetCursorScreenPos(gridPos);

                auto drawThreadGrid = [&](ImDrawList* gridDl, const ImVec2& origin, float availW) {
                    if (stats.ThreadCpuPercents.empty()) {
                        gridDl->AddText(origin, EditorTheme::ToU32(EditorTheme::TextMuted), "Sampling per-thread load...");
                        return;
                    }
                    constexpr float cellGap = 4.0f;
                    const float cellW = (availW - cellGap * static_cast<float>(threadCols - 1)) / static_cast<float>(threadCols);
                    for (size_t idx = 0u; idx < stats.ThreadCpuPercents.size(); ++idx) {
                        const int col = static_cast<int>(idx % static_cast<size_t>(threadCols));
                        const int row = static_cast<int>(idx / static_cast<size_t>(threadCols));
                        const ImVec2 cMin(origin.x + static_cast<float>(col) * (cellW + cellGap),
                                          origin.y + static_cast<float>(row) * (threadCellH + threadRowGap));
                        const ImVec2 cMax(cMin.x + cellW, cMin.y + threadCellH);

                        const float thrPct = std::clamp(stats.ThreadCpuPercents[idx], 0.0f, 100.0f);
                        const ImVec4 barCol = GetUsageColor(thrPct, false);

                        gridDl->AddRectFilled(cMin, cMax, EditorTheme::ToU32(kTranslucentCellBg), 3.0f);

                        // Subtle 2px progress fill along the bottom edge of each thread badge
                        const float barY0 = cMax.y - 2.5f;
                        gridDl->AddRectFilled(ImVec2(cMin.x + 2.0f, barY0), ImVec2(cMax.x - 2.0f, cMax.y - 1.0f),
                                              EditorTheme::ToU32(kTranslucentTrackBg), 1.0f);
                        if (thrPct > 0.5f) {
                            const float innerBarW = std::max(0.0f, (cMax.x - cMin.x) - 4.0f);
                            const float fillW = std::max(2.0f, innerBarW * (thrPct / 100.0f));
                            gridDl->AddRectFilled(ImVec2(cMin.x + 2.0f, barY0),
                                                  ImVec2(cMin.x + 2.0f + fillW, cMax.y - 1.0f),
                                                  EditorTheme::ToU32(barCol), 1.0f);
                        }

                        char idBuf[8];
                        char valBuf[8];
                        std::snprintf(idBuf, sizeof(idBuf), "T%zu", idx);
                        std::snprintf(valBuf, sizeof(valBuf), "%.0f%%", thrPct);
                        const ImVec2 valSz = ImGui::CalcTextSize(valBuf);
                        const float textY = cMin.y + 1.0f;
                        gridDl->AddText(ImVec2(cMin.x + 3.0f, textY), EditorTheme::ToU32(EditorTheme::TextMuted), idBuf);
                        gridDl->AddText(ImVec2(cMax.x - 3.0f - valSz.x, textY),
                                        EditorTheme::ToU32(thrPct >= 5.0f ? barCol : EditorTheme::TextSecondary), valBuf);
                    }
                };

                if (scrollThreads) {
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    if (ImGui::BeginChild("##PerfThreadsScroll", ImVec2(innerW, visibleGridH), false)) {
                        const ImVec2 childOrigin = ImGui::GetCursorScreenPos();
                        const float childAvailW = ImGui::GetContentRegionAvail().x;
                        drawThreadGrid(ImGui::GetWindowDrawList(), childOrigin, childAvailW);
                        ImGui::Dummy(ImVec2(childAvailW, rawGridH));
                    }
                    ImGui::EndChild();
                    ImGui::PopStyleColor();
                } else {
                    drawThreadGrid(dl, gridPos, innerW);
                    ImGui::SetCursorScreenPos(gridPos);
                    ImGui::Dummy(ImVec2(innerW, visibleGridH));
                }
            }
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
        // On Windows GetSystemTimes / SystemProcessorPerformanceInformation, kernel time includes idle time.
        const uint64_t totalDelta = kernelDelta + userDelta;
        if (totalDelta == 0ull || idleDelta > totalDelta) {
            return false;
        }
        const uint64_t busyDelta = totalDelta - idleDelta;
        outPercent = static_cast<float>(std::clamp(
            (static_cast<double>(busyDelta) / static_cast<double>(totalDelta)) * 100.0, 0.0, 100.0));
        return true;
    }

    bool PerformanceOverlayWidget::ComputePerThreadCpuPercents(
        const std::vector<CpuThreadTimeSample>& prevSamples,
        const std::vector<CpuThreadTimeSample>& currSamples,
        std::vector<float>& outPercents) {
        if (prevSamples.empty() || prevSamples.size() != currSamples.size()) {
            outPercents.clear();
            return false;
        }
        std::vector<float> result(currSamples.size(), 0.0f);
        for (size_t i = 0u; i < currSamples.size(); ++i) {
            float pct = 0.0f;
            if (!ComputeSystemCpuPercent(
                    prevSamples[i].IdleTicks, prevSamples[i].KernelTicks, prevSamples[i].UserTicks,
                    currSamples[i].IdleTicks, currSamples[i].KernelTicks, currSamples[i].UserTicks,
                    pct)) {
                outPercents.clear();
                return false;
            }
            result[i] = pct;
        }
        outPercents = std::move(result);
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

    void PerformanceOverlayWidget::FormatCompactMemoryPair(uint64_t usedBytes,
                                                          uint64_t totalBytes,
                                                          char* outBuf,
                                                          size_t outBufSize) {
        if (!outBuf || outBufSize == 0u) return;
        if (totalBytes == 0ull) {
            std::snprintf(outBuf, outBufSize, "--/--");
            return;
        }
        constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
        constexpr double kMiB = 1024.0 * 1024.0;
        if (totalBytes >= static_cast<uint64_t>(kGiB)) {
            const double usedG = static_cast<double>(usedBytes) / kGiB;
            const double totalG = static_cast<double>(totalBytes) / kGiB;
            if (totalG >= 10.0) {
                std::snprintf(outBuf, outBufSize, "%.1f/%.0fG", usedG, std::round(totalG));
            } else {
                std::snprintf(outBuf, outBufSize, "%.1f/%.1fG", usedG, totalG);
            }
        } else {
            const double usedM = static_cast<double>(usedBytes) / kMiB;
            const double totalM = static_cast<double>(totalBytes) / kMiB;
            std::snprintf(outBuf, outBufSize, "%.0f/%.0fM", usedM, totalM);
        }
    }

    bool PerformanceOverlayWidget::ValidateTemperatureCelsius(double celsius) {
        return std::isfinite(celsius) && celsius >= 5.0 && celsius <= 130.0;
    }

} // namespace Kite
