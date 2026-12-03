#pragma once
#include <Kite/Export.hpp>

#include <cstdint>
#include <functional>

namespace Kite {

    enum class VFXPlaybackState : uint8_t {
        Stopped = 0,
        Playing = 1,
        Paused = 2,
        Draining = 3
    };

    struct VFXTransportConfig {
        double FixedStepSeconds = 1.0 / 60.0;
        uint32_t MaxTicksPerPump = 120;
        uint32_t MaxImmediateSeekTicks = 300;
        float MaxSeekDurationSeconds = 60.0f;
    };

    struct VFXTransportHooks {
        std::function<void(float dt, bool suppressExternalCallbacks)> StepFixed;
        std::function<void()> Reset;
        std::function<void(bool emitting)> SetEmitting;
        std::function<void()> Prewarm;
    };

    class VFXTransportController {
    public:
        VFXTransportController() = default;
        explicit VFXTransportController(const VFXTransportConfig& config) : m_Config(config) {}

        void SetConfig(const VFXTransportConfig& config) { m_Config = config; }
        const VFXTransportConfig& GetConfig() const { return m_Config; }

        KITE_API void Play(const VFXTransportHooks& hooks);
        KITE_API void Pause();
        KITE_API void Resume(const VFXTransportHooks& hooks);
        KITE_API void StopEmitting(const VFXTransportHooks& hooks);
        KITE_API void StopAndClear(const VFXTransportHooks& hooks);
        KITE_API void Restart(const VFXTransportHooks& hooks);
        KITE_API void Seek(float targetTimeSeconds, const VFXTransportHooks& hooks);

        // Advances either pending seek ticks (up to MaxTicksPerPump) or live Playing/Draining fixed ticks.
        KITE_API uint32_t Pump(float deltaSeconds, const VFXTransportHooks& hooks);
        KITE_API void StepSingleFixedTick(const VFXTransportHooks& hooks, bool suppressExternalCallbacks = false);

        // Syncs tick/state when external code resets pools manually.
        KITE_API void NotifyExternalReset(VFXPlaybackState newState = VFXPlaybackState::Stopped);

        VFXPlaybackState GetState() const { return m_State; }
        bool IsSeekPending() const { return m_IsSeekPending; }
        uint64_t GetCurrentTick() const { return m_CurrentTick; }
        uint64_t GetTargetSeekTick() const { return m_TargetSeekTick; }
        KITE_API float GetCurrentTimeSeconds() const;
        double GetFixedStepSeconds() const { return m_Config.FixedStepSeconds; }

        KITE_API void SetPlaybackSpeed(float speed);
        float GetPlaybackSpeed() const { return m_PlaybackSpeed; }

    private:
        VFXTransportConfig m_Config{};
        VFXPlaybackState m_State = VFXPlaybackState::Stopped;
        uint64_t m_CurrentTick = 0;
        uint64_t m_TargetSeekTick = 0;
        double m_Accumulator = 0.0;
        float m_PlaybackSpeed = 1.0f;
        bool m_IsSeekPending = false;
    };

} // namespace Kite
