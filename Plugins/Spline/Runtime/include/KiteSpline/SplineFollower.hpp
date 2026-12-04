#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteSpline/SplineCurve.hpp>
#include <cstdint>
#include <string>

namespace KiteSpline {

enum class SplineFollowLoopMode : std::uint32_t {
    Clamp = 0,
    Loop = 1,
    PingPong = 2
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

    // Transient state
    bool Running = false;
    float DirectionSign = 1.0f;

    bool Valid() const;
    bool Read(const std::string& text);
    std::string Write() const;
    void RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count);

    void Step(const SplineArcLengthTable& worldTable, float dt, Kite::SDK::Transform& ioTransform);
};

} // namespace KiteSpline
