#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/Timestep.hpp>
#include <cstdint>
#include <cmath>
#include <algorithm>

namespace Kite {

    enum class ClockOverloadPolicy : uint8_t {
        Clamp = 0,   // Drop excess whole ticks, retaining the fractional remainder
        Drop = 1     // Discard the overloaded frame's simulation interval
    };

    struct SimulationClockDiagnostics {
        uint64_t TotalTicksExecuted = 0; // Historical admission counter.
        uint64_t TotalFrames = 0;
        uint64_t OverloadDrops = 0;
        uint64_t InvalidDtDrops = 0;
        double TotalSimulationTime = 0.0;
        double TotalRealTime = 0.0;
        double DroppedSimulationTime = 0.0;
        double DroppedWallTime = 0.0;
        uint64_t DroppedTicks = 0;
        uint64_t TotalTicksAdmitted = 0;
    };

    class SimulationClock {
    public:
        KITE_API explicit SimulationClock(float fixedTimestep = 1.0f / 60.0f, float maxAccumulator = 0.25f);

        // Core tick step calculation
        KITE_API uint32_t Advance(float rawDt);
        float GetFrameSimulationDelta() const { return m_FrameSimulationDelta; }
        float GetFrameUnscaledDelta() const { return m_FrameUnscaledDelta; }

        // Control APIs
        KITE_API void Pause();
        KITE_API void Resume();
        KITE_API void SetPaused(bool paused);
        bool IsPaused() const { return m_IsPaused; }

        KITE_API void RequestSingleStep();
        bool IsSingleStepPending() const { return m_SingleStepRequested; }

        KITE_API void Reset();

        // Parameters
        KITE_API void SetFixedTimestep(float fixedDt);
        float GetFixedTimestep() const { return m_FixedTimestep; }
        KITE_API void SetMaxFixedSubsteps(uint32_t maxSubsteps);
        uint32_t GetMaxFixedSubsteps() const { return m_MaxTicksPerFrame; }
        uint64_t GetDiscontinuityEpoch() const { return m_DiscontinuityEpoch; }

        KITE_API void SetSpeed(float speed);
        float GetSpeed() const { return m_Speed; }

        KITE_API void SetMaxAccumulator(float maxAcc);
        float GetMaxAccumulator() const { return m_MaxAccumulator; }

        void SetOverloadPolicy(ClockOverloadPolicy policy) { m_OverloadPolicy = policy; }
        ClockOverloadPolicy GetOverloadPolicy() const { return m_OverloadPolicy; }

        // Fractional remainder for interpolation [0.0, 1.0)
        KITE_API float GetInterpolationAlpha() const;

        float GetAccumulator() const { return static_cast<float>(m_Accumulator); }

        // Telemetry
        const SimulationClockDiagnostics& GetDiagnostics() const { return m_Diagnostics; }
        KITE_API void ResetDiagnostics();

    private:
        float m_FixedTimestep = 1.0f / 60.0f;
        double m_Accumulator = 0.0;
        float m_MaxAccumulator = 0.25f; // Maximum wall interval admitted per frame
        static constexpr uint32_t DefaultMaxTicksPerFrame = 8;
        uint32_t m_MaxTicksPerFrame = DefaultMaxTicksPerFrame;
        float m_FrameSimulationDelta = 0.0f;
        float m_FrameUnscaledDelta = 0.0f;
        float m_Speed = 1.0f;
        bool m_IsPaused = false;
        bool m_SingleStepRequested = false;
        ClockOverloadPolicy m_OverloadPolicy = ClockOverloadPolicy::Clamp;
        SimulationClockDiagnostics m_Diagnostics;
        uint64_t m_DiscontinuityEpoch = 1;
    };

}
