#pragma once

#include <Kite/RenderDiagnostics.hpp>
#include <imgui.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct GpuEngineCounterSample {
        std::string InstanceName;
        double ValuePercent = 0.0;
    };

    struct CpuThreadTimeSample {
        uint64_t IdleTicks = 0ull;
        uint64_t KernelTicks = 0ull; // Includes IdleTicks on Windows.
        uint64_t UserTicks = 0ull;
    };

    struct HardwareTelemetrySnapshot {
        float CpuPercent = 0.0f;
        bool HasCpuPercent = false;
        float CpuTempC = 0.0f;
        bool HasCpuTempC = false;

        float GpuPercent = 0.0f;
        bool HasGpuPercent = false;
        float GpuTempC = 0.0f;
        bool HasGpuTempC = false;

        uint64_t RamUsedBytes = 0ull;
        uint64_t RamTotalBytes = 0ull;
        bool HasRamInfo = false;

        uint64_t VramUsedBytes = 0ull;
        uint64_t VramTotalBytes = 0ull;
        bool HasVramInfo = false;

        std::vector<float> ThreadCpuPercents;
    };

    struct FramePerformanceStats {
        float DisplayFps = 0.0f;
        float DisplayFrameMs = 0.0f;
        float MinFps = 0.0f;
        float MaxFps = 0.0f;
        float FrameCpuMs = 0.0f;
        float FrameGpuMs = 0.0f;
        bool HasFrameGpuMs = false;
        float CpuPercent = 0.0f;
        bool HasCpuPercent = false;
        float CpuTempC = 0.0f;
        bool HasCpuTempC = false;
        float GpuPercent = 0.0f;
        bool HasGpuPercent = false;
        float GpuTempC = 0.0f;
        bool HasGpuTempC = false;
        bool GpuUsesFrameFallback = false;
        uint64_t RamUsedBytes = 0ull;
        uint64_t RamTotalBytes = 0ull;
        bool HasRamInfo = false;
        uint64_t VramUsedBytes = 0ull;
        uint64_t VramTotalBytes = 0ull;
        bool HasVramInfo = false;
        std::vector<float> ThreadCpuPercents;
        bool ThreadsExpanded = false;
        float ScaleMaxFps = 60.0f;
    };

    /**
     * @brief Compact real-time FPS sparkline and hardware telemetry monitor for the Scene Viewport.
     */
    class PerformanceOverlayWidget {
    public:
        static constexpr size_t kHistoryCapacity = 120u;

        PerformanceOverlayWidget();
        ~PerformanceOverlayWidget();

        PerformanceOverlayWidget(const PerformanceOverlayWidget&) = delete;
        PerformanceOverlayWidget& operator=(const PerformanceOverlayWidget&) = delete;

        /**
         * @brief Releases background hardware sampler resources immediately.
         */
        void Shutdown();

        /**
         * @brief Enables or pauses the low-frequency background hardware telemetry sampler.
         */
        void SetHardwarePollingEnabled(bool enabled);

        /**
         * @brief Controls whether the per-logical-thread CPU drawer is expanded.
         */
        void SetThreadsExpanded(bool expanded) { m_ThreadsExpanded = expanded; }
        bool IsThreadsExpanded() const { return m_ThreadsExpanded; }

        /**
         * @brief Appends one frame timing observation and updates smoothed numeric readout.
         */
        void RecordFrame(float deltaTimeSeconds, const RenderFrameDiagnostics& diagnostics);

        /**
         * @brief Renders the compact translucent HUD card anchored directly above the given
         *        bottom-center screen point (e.g. above the status-bar FPS button).
         * @param p_vsync Optional live VSync toggle state bound to an interactive header pill.
         * @return Bounding screen rectangle of the rendered overlay, or zero rect if hidden/clipped.
         */
        ImVec4 DrawAnchoredOverlay(const ImVec2& anchorBottomCenter,
                                   const ImVec2& boundsMin,
                                   const ImVec2& boundsMax,
                                   bool* p_open = nullptr,
                                   bool* p_vsync = nullptr);

        FramePerformanceStats GetStatsSnapshot() const;
        size_t GetHistoryCount() const { return m_HistoryCount; }
        void CopyOrderedHistory(std::vector<float>& outFpsSamples) const;
        void InjectHardwareSnapshotForTest(const HardwareTelemetrySnapshot& snapshot);
        void ClearHardwareSnapshotOverrideForTest();

        // Deterministic telemetry helpers exposed for unit testing.
        static bool ComputeSystemCpuPercent(uint64_t prevIdleTicks,
                                            uint64_t prevKernelTicks,
                                            uint64_t prevUserTicks,
                                            uint64_t currIdleTicks,
                                            uint64_t currKernelTicks,
                                            uint64_t currUserTicks,
                                            float& outPercent);

        static bool ComputePerThreadCpuPercents(const std::vector<CpuThreadTimeSample>& prevSamples,
                                                const std::vector<CpuThreadTimeSample>& currSamples,
                                                std::vector<float>& outPercents);

        static bool ComputeGpuPercentFromPdhSamples(const std::vector<GpuEngineCounterSample>& samples,
                                                    bool hasTargetLuid,
                                                    uint32_t targetLuidHigh,
                                                    uint32_t targetLuidLow,
                                                    uint32_t fallbackPid,
                                                    float& outPercent);

        static bool ComputeFallbackGpuOccupancyPercent(float deltaTimeSeconds,
                                                       double gpuTimeMs,
                                                       DiagnosticValidity gpuValidity,
                                                       float& outPercent);

        static void FormatCompactMemoryPair(uint64_t usedBytes,
                                            uint64_t totalBytes,
                                            char* outBuf,
                                            size_t outBufSize);

        static bool ValidateTemperatureCelsius(double celsius);

    private:
        struct SamplerState;

        std::array<float, kHistoryCapacity> m_FpsHistory{};
        size_t m_HistoryHead = 0u;
        size_t m_HistoryCount = 0u;

        float m_SmoothingAccumSec = 0.0f;
        uint32_t m_SmoothingFrameCount = 0u;
        float m_DisplayFps = 0.0f;
        float m_DisplayFrameMs = 0.0f;
        float m_LastFrameCpuMs = 0.0f;
        double m_LastFrameGpuMs = 0.0;
        DiagnosticValidity m_LastGpuValidity = DiagnosticValidity::Unknown;
        bool m_ThreadsExpanded = false;

        bool m_HasTestHardwareOverride = false;
        HardwareTelemetrySnapshot m_TestHardwareOverride{};

        std::unique_ptr<SamplerState> m_Sampler;
    };

} // namespace Kite
