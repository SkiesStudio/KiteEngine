#pragma once

#include <Axle/ScriptableEntity.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <Axle/ScriptField.hpp>

class SoldierAnimationScript : public Axle::ScriptableEntity {
public:
    float BasePlaybackSpeed = 1.0f;
    float WalkSpeedThreshold = 0.20f;
    float RunSpeedThreshold = 3.80f;

    static void RegisterFields(Axle::ScriptFieldRegistry& reg);

    void OnCreate() override;
    void OnFixedUpdate(Axle::Timestep ts) override;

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

