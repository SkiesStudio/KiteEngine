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

    struct HardwareTelemetrySnapshot {
        float CpuPercent = 0.0f;
        bool HasCpuPercent = false;
        float GpuPercent = 0.0f;
        bool HasGpuPercent = false;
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
        float GpuPercent = 0.0f;
        bool HasGpuPercent = false;
        bool GpuUsesFrameFallback = false;
        float ScaleMaxFps = 60.0f;
    };

    /**
     * @brief Compact real-time FPS sparkline and CPU/GPU utilization overlay for the Scene Viewport.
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
         * @brief Enables or pauses the low-frequency background OS CPU/GPU utilization sampler.
         */
        void SetHardwarePollingEnabled(bool enabled);

        /**
         * @brief Appends one frame timing observation and updates smoothed numeric readout.
         */
        void RecordFrame(float deltaTimeSeconds, const RenderFrameDiagnostics& diagnostics);

        /**
         * @brief Renders the compact translucent HUD card anchored directly above the given
         *        bottom-center screen point (e.g. above the status-bar FPS button).
         * @return Bounding screen rectangle of the rendered overlay, or zero rect if hidden/clipped.
         */
        ImVec4 DrawAnchoredOverlay(const ImVec2& anchorBottomCenter,
                                   const ImVec2& boundsMin,
                                   const ImVec2& boundsMax,
                                   bool* p_open = nullptr);

        FramePerformanceStats GetStatsSnapshot() const;
        size_t GetHistoryCount() const { return m_HistoryCount; }
        void CopyOrderedHistory(std::vector<float>& outFpsSamples) const;

        // Deterministic telemetry helpers exposed for unit testing.
        static bool ComputeSystemCpuPercent(uint64_t prevIdleTicks,
                                            uint64_t prevKernelTicks,
                                            uint64_t prevUserTicks,
                                            uint64_t currIdleTicks,
                                            uint64_t currKernelTicks,
                                            uint64_t currUserTicks,
                                            float& outPercent);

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

        std::unique_ptr<SamplerState> m_Sampler;
    };

} // namespace Kite
