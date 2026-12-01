#include "SoldierAnimationScript.hpp"

#include <Kite/Components.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/Input.hpp>
#include <Kite/KeyCodes.hpp>
#include <Kite/Log.hpp>

#include <algorithm>

const char* SoldierAnimationScript::GaitToString(LocomotionGait gait) {
    switch (gait) {
        case LocomotionGait::Idle: return "Idle";
        case LocomotionGait::Walk: return "Walk";
        case LocomotionGait::Run: return "Run";
    }
    return "Idle";
}

void SoldierAnimationScript::RegisterFields(Kite::ScriptFieldRegistry& reg) {
    reg.AddField("BasePlaybackSpeed", &SoldierAnimationScript::BasePlaybackSpeed, 0.1f, 3.0f, "Base AnimatorComponent playback speed multiplier");
    reg.AddField("WalkSpeedThreshold", &SoldierAnimationScript::WalkSpeedThreshold, 0.05f, 2.0f, "Speed threshold (m/s) entering Walk gait");
    reg.AddField("RunSpeedThreshold", &SoldierAnimationScript::RunSpeedThreshold, 1.5f, 8.0f, "Speed threshold (m/s) entering Run gait");
}

void SoldierAnimationScript::OnCreate() {
    m_CurrentGait = LocomotionGait::Idle;
    m_AnimPaused = false;

    if (HasComponent<Kite::AnimatorComponent>()) {
        auto& anim = GetComponent<Kite::AnimatorComponent>();
        anim.Playing = true;
        anim.PlaybackSpeed = std::clamp(BasePlaybackSpeed, 0.1f, 3.0f);
    }
    KITE_INFO("SoldierAnimationScript initialized on '{}' (O: pause anim, -/=/0: playback speed)", GetName());
}

void SoldierAnimationScript::OnFixedUpdate(Kite::Timestep /*ts*/) {
    if (!HasComponent<Kite::AnimatorComponent>()) {
        return;
    }

    auto& anim = GetComponent<Kite::AnimatorComponent>();

    // Optional runtime animation inspection hotkeys:
    //   O     : pause / resume animation evaluation
    //   - / = : decrease / increase playback speed
    //   0     : reset playback speed to 1.0x
    if (Kite::Input::IsKeyJustPressed(Kite::KeyCode::O)) {
        m_AnimPaused = !m_AnimPaused;
        KITE_INFO("SoldierAnimationScript: animation {}", m_AnimPaused ? "Paused" : "Resumed");
    }
    if (Kite::Input::IsKeyJustPressed(Kite::KeyCode::Minus)) {
        BasePlaybackSpeed = std::clamp(BasePlaybackSpeed - 0.15f, 0.1f, 3.0f);
    }
    if (Kite::Input::IsKeyJustPressed(Kite::KeyCode::Equal)) {
        BasePlaybackSpeed = std::clamp(BasePlaybackSpeed + 0.15f, 0.1f, 3.0f);
    }
    if (Kite::Input::IsKeyJustPressed(Kite::KeyCode::D0)) {
        BasePlaybackSpeed = 1.0f;
    }

    anim.Playing = !m_AnimPaused;
    anim.PlaybackSpeed = std::clamp(BasePlaybackSpeed, 0.1f, 3.0f);

    // Track locomotion gait driven via SceneCharacterBridge::OnPostStepSync (Speed, IsGrounded, VerticalVelocity)
    if (HasComponent<Kite::CharacterControllerComponent>()) {
        const float speed = GetComponent<Kite::CharacterControllerComponent>().CurrentSpeed;
        LocomotionGait nextGait = LocomotionGait::Idle;
        if (speed >= RunSpeedThreshold) {
            nextGait = LocomotionGait::Run;
        } else if (speed >= WalkSpeedThreshold) {
            nextGait = LocomotionGait::Walk;
        }
        if (nextGait != m_CurrentGait) {
            KITE_INFO("SoldierAnimationScript: gait {} -> {} (speed={:.2f} m/s)",
                      GaitToString(m_CurrentGait), GaitToString(nextGait), speed);
            m_CurrentGait = nextGait;
        }
    }
}

KITE_REGISTER_SCRIPT(SoldierAnimationScript)

