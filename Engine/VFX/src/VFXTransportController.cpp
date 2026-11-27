#include <Axle/VFXTransportController.hpp>
#include <algorithm>
#include <cmath>

namespace Axle {

    void VFXTransportController::SetPlaybackSpeed(float speed) {
        if (std::isfinite(speed) && speed >= 0.0f) {
            m_PlaybackSpeed = speed;
        }
    }

    float VFXTransportController::GetCurrentTimeSeconds() const {
        return static_cast<float>(static_cast<double>(m_CurrentTick) * m_Config.FixedStepSeconds);
    }

    void VFXTransportController::NotifyExternalReset(VFXPlaybackState newState) {
        m_CurrentTick = 0;
        m_TargetSeekTick = 0;
        m_Accumulator = 0.0;
        m_IsSeekPending = false;
        m_State = newState;
    }

    void VFXTransportController::Play(const VFXTransportHooks& hooks) {
        m_State = VFXPlaybackState::Playing;
        if (hooks.SetEmitting) {
            hooks.SetEmitting(true);
        }
    }

    void VFXTransportController::Pause() {
        m_State = VFXPlaybackState::Paused;
    }

    void VFXTransportController::Resume(const VFXTransportHooks& hooks) {
        if (m_State == VFXPlaybackState::Paused || m_State == VFXPlaybackState::Stopped || m_State == VFXPlaybackState::Draining) {
            m_State = VFXPlaybackState::Playing;
            if (hooks.SetEmitting) {
                hooks.SetEmitting(true);
            }
        }
    }

    void VFXTransportController::StopEmitting(const VFXTransportHooks& hooks) {
        m_State = VFXPlaybackState::Draining;
        if (hooks.SetEmitting) {
            hooks.SetEmitting(false);
        }
    }

    void VFXTransportController::StopAndClear(const VFXTransportHooks& hooks) {
        m_State = VFXPlaybackState::Stopped;
        m_CurrentTick = 0;
        m_TargetSeekTick = 0;
        m_Accumulator = 0.0;
        m_IsSeekPending = false;
        if (hooks.SetEmitting) {
            hooks.SetEmitting(false);
        }
        if (hooks.Reset) {
            hooks.Reset();
        }
    }

    void VFXTransportController::Restart(const VFXTransportHooks& hooks) {
        m_CurrentTick = 0;
        m_TargetSeekTick = 0;
        m_Accumulator = 0.0;
        m_IsSeekPending = false;
        m_State = VFXPlaybackState::Playing;
        if (hooks.Reset) {
            hooks.Reset();
        }
        if (hooks.SetEmitting) {
            hooks.SetEmitting(true);
        }
        if (hooks.Prewarm) {
            hooks.Prewarm();
        }
    }

    void VFXTransportController::Seek(float targetTimeSeconds, const VFXTransportHooks& hooks) {
        if (!std::isfinite(targetTimeSeconds)) return;
        targetTimeSeconds = std::clamp(targetTimeSeconds, 0.0f, std::max(0.0f, m_Config.MaxSeekDurationSeconds));

        const double stepSec = std::max(m_Config.FixedStepSeconds, 1e-6);
        const uint64_t targetTick = static_cast<uint64_t>(std::round(static_cast<double>(targetTimeSeconds) / stepSec));

        if (targetTick < m_CurrentTick) {
            if (hooks.Reset) {
                hooks.Reset();
            }
            if (hooks.SetEmitting) {
                hooks.SetEmitting(true);
            }
            if (hooks.Prewarm) {
                hooks.Prewarm();
            }
            m_CurrentTick = 0;
            m_Accumulator = 0.0;
        } else if (targetTick == m_CurrentTick && !m_IsSeekPending) {
            return;
        }

        m_TargetSeekTick = targetTick;
        m_IsSeekPending = (m_CurrentTick < m_TargetSeekTick);
        if (!m_IsSeekPending) {
            return;
        }

        const uint64_t remaining = m_TargetSeekTick - m_CurrentTick;
        const uint64_t immediate = std::min(remaining, static_cast<uint64_t>(std::max(1u, m_Config.MaxImmediateSeekTicks)));
        const float dt = static_cast<float>(stepSec);
        for (uint64_t i = 0; i < immediate; ++i) {
            ++m_CurrentTick;
            if (hooks.StepFixed) {
                hooks.StepFixed(dt, /*suppressExternalCallbacks=*/true);
            }
        }
        m_IsSeekPending = (m_CurrentTick < m_TargetSeekTick);
    }

    uint32_t VFXTransportController::Pump(float deltaSeconds, const VFXTransportHooks& hooks) {
        if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0f) return 0u;

        const double stepSec = std::max(m_Config.FixedStepSeconds, 1e-6);
        const float fixedDt = static_cast<float>(stepSec);
        uint32_t executed = 0u;

        if (m_IsSeekPending) {
            const uint64_t remaining = (m_TargetSeekTick > m_CurrentTick) ? (m_TargetSeekTick - m_CurrentTick) : 0ull;
            const uint64_t ticks = std::min(remaining, static_cast<uint64_t>(std::max(1u, m_Config.MaxTicksPerPump)));
            for (uint64_t i = 0; i < ticks; ++i) {
                ++m_CurrentTick;
                if (hooks.StepFixed) {
                    hooks.StepFixed(fixedDt, /*suppressExternalCallbacks=*/true);
                }
                ++executed;
            }
            m_IsSeekPending = (m_CurrentTick < m_TargetSeekTick);
            return executed;
        }

        if (m_State != VFXPlaybackState::Playing && m_State != VFXPlaybackState::Draining) {
            return 0u;
        }

        m_Accumulator += static_cast<double>(deltaSeconds) * static_cast<double>(m_PlaybackSpeed);
        const uint32_t maxTicks = std::max(1u, m_Config.MaxTicksPerPump);
        while (m_Accumulator >= stepSec && executed < maxTicks) {
            m_Accumulator -= stepSec;
            ++m_CurrentTick;
            if (hooks.StepFixed) {
                hooks.StepFixed(fixedDt, /*suppressExternalCallbacks=*/false);
            }
            ++executed;
        }
        return executed;
    }

    void VFXTransportController::StepSingleFixedTick(const VFXTransportHooks& hooks, bool suppressExternalCallbacks) {
        ++m_CurrentTick;
        if (hooks.StepFixed) {
            hooks.StepFixed(static_cast<float>(std::max(m_Config.FixedStepSeconds, 1e-6)), suppressExternalCallbacks);
        }
    }

} // namespace Axle
