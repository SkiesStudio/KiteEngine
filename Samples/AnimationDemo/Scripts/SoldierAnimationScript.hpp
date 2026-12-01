#pragma once

#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/ScriptField.hpp>

class SoldierAnimationScript : public Kite::ScriptableEntity {
public:
    float BasePlaybackSpeed = 1.0f;
    float WalkSpeedThreshold = 0.20f;
    float RunSpeedThreshold = 3.80f;

    static void RegisterFields(Kite::ScriptFieldRegistry& reg);

    void OnCreate() override;
    void OnFixedUpdate(Kite::Timestep ts) override;

private:
    enum class LocomotionGait {
        Idle = 0,
        Walk = 1,
        Run = 2
    };

    static const char* GaitToString(LocomotionGait gait);

    LocomotionGait m_CurrentGait = LocomotionGait::Idle;
    bool m_AnimPaused = false;
};

