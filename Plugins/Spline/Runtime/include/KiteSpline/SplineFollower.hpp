#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteSpline/NativeSpline.hpp>
#include <KiteSpline/SplineCurve.hpp>
#include <cstdint>
#include <string>

namespace KiteSpline {

enum class SplineFollowLoopMode : std::uint32_t {
    Clamp = 0,
    Loop = 1,
    PingPong = 2
};

enum class SplineEaseMode : std::uint32_t {
    Linear = 0,
    EaseIn = 1,
    EaseOut = 2,
    EaseInOut = 3
};

struct FollowerStepResult {
    bool ReachedEnd = false;
    bool Looped = false;
    bool PingPongBounced = false;
    float NormalizedProgress = 0.0f;
    float Distance = 0.0f;
};

struct NativeSplineFollower {
    std::uint64_t TargetSplineEntityUUID = 0u;
    float Speed = 5.0f;
    float Distance = 0.0f;
    std::uint32_t LoopMode = static_cast<std::uint32_t>(SplineFollowLoopMode::Loop);
    bool AlignToTangent = true;
    bool ApplyBanking = true;
    float LateralOffset = 0.0f;
    float VerticalOffset = 0.0f;

    // M42 Wave 2 Follower 2.0 fields (spline-follower-v2)
    float NormalizedProgress = 0.0f;
    float Duration = 0.0f; // > 0 uses normalized Duration + EaseMode instead of raw Speed
    std::uint32_t EaseMode = static_cast<std::uint32_t>(SplineEaseMode::Linear);
    std::uint32_t ForwardAxis = static_cast<std::uint32_t>(SplineForwardAxis::NegZ);
    bool UseKinematicPhysics = false;
    bool PreviewInEditMode = false;

    // Transient state
    bool Running = false;
    float DirectionSign = 1.0f;
    float RawPhase01 = 0.0f;
    bool PhaseInitialized = false;
    bool Completed = false;

    static float EvaluateEase(float t, SplineEaseMode mode) noexcept;

    bool Valid() const;
    bool Read(const std::string& text);
    std::string Write() const;
    void RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count);

    void EvaluateAtNormalizedProgress(const SplineArcLengthTable& worldTable,
                                      float progress01,
                                      Kite::SDK::Transform& ioTransform) const;

    FollowerStepResult Step(const SplineArcLengthTable& worldTable,
                            float dt,
                            Kite::SDK::Transform& ioTransform);
};

} // namespace KiteSpline
