#include <KiteSpline/SplineFollower.hpp>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>

namespace KiteSpline {

float NativeSplineFollower::EvaluateEase(float t, SplineEaseMode mode) noexcept {
    const float u = std::clamp(t, 0.0f, 1.0f);
    switch (mode) {
    case SplineEaseMode::EaseIn:
        return u * u;
    case SplineEaseMode::EaseOut: {
        const float inv = 1.0f - u;
        return 1.0f - inv * inv;
    }
    case SplineEaseMode::EaseInOut:
        return u * u * (3.0f - 2.0f * u);
    case SplineEaseMode::Linear:
    default:
        return u;
    }
}

bool NativeSplineFollower::Valid() const {
    return std::isfinite(Speed) && std::isfinite(Distance) &&
           std::isfinite(LateralOffset) && std::isfinite(VerticalOffset) &&
           std::isfinite(NormalizedProgress) &&
           std::isfinite(Duration) && Duration >= 0.0f && Duration <= 100000.0f &&
           EaseMode <= static_cast<std::uint32_t>(SplineEaseMode::EaseInOut) &&
           ForwardAxis <= static_cast<std::uint32_t>(SplineForwardAxis::NegY) &&
           LoopMode <= static_cast<std::uint32_t>(SplineFollowLoopMode::PingPong);
}

bool NativeSplineFollower::Read(const std::string& text) {
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    std::string tag;
    if (!(in >> tag)) return false;

    NativeSplineFollower parsed{};
    std::uint32_t alignU32 = 1u;
    std::uint32_t bankU32 = 1u;

    if (tag == "spline-follower-v1") {
        if (!(in >> parsed.TargetSplineEntityUUID >> parsed.Speed >> parsed.Distance >>
              parsed.LoopMode >> alignU32 >> bankU32 >> parsed.LateralOffset >> parsed.VerticalOffset)) {
            return false;
        }
    } else if (tag == "spline-follower-v2") {
        std::uint32_t kinU32 = 0u;
        std::uint32_t prevU32 = 0u;
        if (!(in >> parsed.TargetSplineEntityUUID >> parsed.Speed >> parsed.Distance >>
              parsed.LoopMode >> alignU32 >> bankU32 >> parsed.LateralOffset >> parsed.VerticalOffset >>
              parsed.NormalizedProgress >> parsed.Duration >> parsed.EaseMode >> parsed.ForwardAxis >>
              kinU32 >> prevU32)) {
            return false;
        }
        parsed.UseKinematicPhysics = (kinU32 != 0u);
        parsed.PreviewInEditMode = (prevU32 != 0u);
    } else {
        return false;
    }

    parsed.AlignToTangent = (alignU32 != 0u);
    parsed.ApplyBanking = (bankU32 != 0u);
    in >> std::ws;
    if (!in.eof() || !parsed.Valid()) return false;
    *this = parsed;
    return true;
}

std::string NativeSplineFollower::Write() const {
    if (!Valid()) return {};
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(9)
        << "spline-follower-v2 "
        << TargetSplineEntityUUID << ' '
        << Speed << ' '
        << Distance << ' '
        << LoopMode << ' '
        << (AlignToTangent ? 1u : 0u) << ' '
        << (ApplyBanking ? 1u : 0u) << ' '
        << LateralOffset << ' '
        << VerticalOffset << ' '
        << NormalizedProgress << ' '
        << Duration << ' '
        << EaseMode << ' '
        << ForwardAxis << ' '
        << (UseKinematicPhysics ? 1u : 0u) << ' '
        << (PreviewInEditMode ? 1u : 0u);
    return out.str();
}

void NativeSplineFollower::RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count) {
    if (!remaps || TargetSplineEntityUUID == 0u) return;
    for (std::uint32_t i = 0u; i < count; ++i) {
        if (remaps[i].Source == TargetSplineEntityUUID) {
            TargetSplineEntityUUID = remaps[i].Destination;
            break;
        }
    }
}

void NativeSplineFollower::EvaluateAtNormalizedProgress(const SplineArcLengthTable& worldTable,
                                                        float progress01,
                                                        Kite::SDK::Transform& ioTransform) const {
    const float totalLen = worldTable.TotalLength();
    if (totalLen <= 1e-5f) return;

    const float clamped = std::clamp(progress01, 0.0f, 1.0f);
    const float dist = clamped * totalLen;
    const SplineFrameSample sample = worldTable.SampleAtDistance(dist);
    ioTransform.Position[0] = sample.Position[0] + sample.Right[0] * LateralOffset + sample.Up[0] * VerticalOffset;
    ioTransform.Position[1] = sample.Position[1] + sample.Right[1] * LateralOffset + sample.Up[1] * VerticalOffset;
    ioTransform.Position[2] = sample.Position[2] + sample.Right[2] * LateralOffset + sample.Up[2] * VerticalOffset;

    if (AlignToTangent) {
        const SplineForwardAxis axis = (ForwardAxis <= static_cast<std::uint32_t>(SplineForwardAxis::NegY))
            ? static_cast<SplineForwardAxis>(ForwardAxis)
            : SplineForwardAxis::NegZ;
        if (ApplyBanking) {
            SplineArcLengthTable::FrameToQuaternionWxyz(
                sample.Right, sample.Up, sample.Tangent, ioTransform.Rotation, axis);
        } else {
            const float tx = sample.Tangent[0], ty = sample.Tangent[1], tz = sample.Tangent[2];
            const float refUp[3] = {0.0f, 1.0f, 0.0f};
            float rx = ty * refUp[2] - tz * refUp[1];
            float ry = tz * refUp[0] - tx * refUp[2];
            float rz = tx * refUp[1] - ty * refUp[0];
            float rLen = std::sqrt(rx * rx + ry * ry + rz * rz);
            if (rLen < 1e-5f) {
                rx = sample.Right[0]; ry = sample.Right[1]; rz = sample.Right[2];
                rLen = std::sqrt(rx * rx + ry * ry + rz * rz);
            }
            if (rLen > 1e-6f) {
                rx /= rLen; ry /= rLen; rz /= rLen;
            }
            const float ux = ry * tz - rz * ty;
            const float uy = rz * tx - rx * tz;
            const float uz = rx * ty - ry * tx;
            const float right[3]{rx, ry, rz};
            const float up[3]{ux, uy, uz};
            SplineArcLengthTable::FrameToQuaternionWxyz(right, up, sample.Tangent, ioTransform.Rotation, axis);
        }
    }
}

FollowerStepResult NativeSplineFollower::Step(const SplineArcLengthTable& worldTable,
                                            float dt,
                                            Kite::SDK::Transform& ioTransform) {
    FollowerStepResult res{};
    const float totalLen = worldTable.TotalLength();
    if (totalLen <= 1e-5f || !std::isfinite(dt)) return res;

    if (Duration > 1e-4f) {
        if (!PhaseInitialized) {
            RawPhase01 = std::clamp(NormalizedProgress > 0.0f ? NormalizedProgress : (Distance / totalLen), 0.0f, 1.0f);
            PhaseInitialized = true;
        }
        RawPhase01 += (dt / Duration) * DirectionSign;

        switch (static_cast<SplineFollowLoopMode>(LoopMode)) {
        case SplineFollowLoopMode::Loop: {
            if (RawPhase01 >= 1.0f) {
                RawPhase01 = std::fmod(RawPhase01, 1.0f);
                res.Looped = true;
            } else if (RawPhase01 < 0.0f) {
                RawPhase01 = std::fmod(RawPhase01, 1.0f) + 1.0f;
                res.Looped = true;
            }
            break;
        }
        case SplineFollowLoopMode::PingPong: {
            if (RawPhase01 >= 1.0f) {
                RawPhase01 = std::max(0.0f, 2.0f - RawPhase01);
                DirectionSign = -1.0f;
                res.PingPongBounced = true;
            } else if (RawPhase01 <= 0.0f) {
                RawPhase01 = std::min(1.0f, -RawPhase01);
                DirectionSign = 1.0f;
                res.PingPongBounced = true;
            }
            break;
        }
        case SplineFollowLoopMode::Clamp:
        default: {
            if (RawPhase01 >= 1.0f) {
                RawPhase01 = 1.0f;
                if (!Completed) {
                    Completed = true;
                    res.ReachedEnd = true;
                }
            } else if (RawPhase01 <= 0.0f) {
                RawPhase01 = 0.0f;
                if (!Completed && DirectionSign < 0.0f) {
                    Completed = true;
                    res.ReachedEnd = true;
                }
            } else {
                Completed = false;
            }
            break;
        }
        }

        NormalizedProgress = EvaluateEase(RawPhase01, static_cast<SplineEaseMode>(EaseMode));
        Distance = NormalizedProgress * totalLen;
    } else {
        Distance += Speed * DirectionSign * dt;

        switch (static_cast<SplineFollowLoopMode>(LoopMode)) {
        case SplineFollowLoopMode::Loop: {
            if (Distance >= totalLen) {
                Distance = std::fmod(Distance, totalLen);
                res.Looped = true;
            } else if (Distance < 0.0f) {
                Distance = std::fmod(Distance, totalLen) + totalLen;
                res.Looped = true;
            }
            break;
        }
        case SplineFollowLoopMode::PingPong: {
            if (Distance >= totalLen) {
                Distance = std::max(0.0f, totalLen - (Distance - totalLen));
                DirectionSign = -1.0f;
                res.PingPongBounced = true;
            } else if (Distance <= 0.0f) {
                Distance = std::min(totalLen, -Distance);
                DirectionSign = 1.0f;
                res.PingPongBounced = true;
            }
            break;
        }
        case SplineFollowLoopMode::Clamp:
        default: {
            if (Distance >= totalLen) {
                Distance = totalLen;
                if (!Completed) {
                    Completed = true;
                    res.ReachedEnd = true;
                }
            } else if (Distance <= 0.0f) {
                Distance = 0.0f;
                if (!Completed && DirectionSign < 0.0f) {
                    Completed = true;
                    res.ReachedEnd = true;
                }
            } else {
                Completed = false;
            }
            break;
        }
        }
        NormalizedProgress = std::clamp(Distance / totalLen, 0.0f, 1.0f);
    }

    res.NormalizedProgress = NormalizedProgress;
    res.Distance = Distance;
    EvaluateAtNormalizedProgress(worldTable, NormalizedProgress, ioTransform);
    return res;
}

} // namespace KiteSpline
