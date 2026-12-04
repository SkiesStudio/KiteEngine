#include <KiteSpline/SplineFollower.hpp>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>

namespace KiteSpline {

bool NativeSplineFollower::Valid() const {
    return std::isfinite(Speed) && std::isfinite(Distance) &&
           std::isfinite(LateralOffset) && std::isfinite(VerticalOffset) &&
           LoopMode <= static_cast<std::uint32_t>(SplineFollowLoopMode::PingPong);
}

bool NativeSplineFollower::Read(const std::string& text) {
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    std::string tag;
    NativeSplineFollower parsed{};
    std::uint32_t alignU32 = 1u;
    std::uint32_t bankU32 = 1u;
    if (!(in >> tag >> parsed.TargetSplineEntityUUID >> parsed.Speed >> parsed.Distance >>
          parsed.LoopMode >> alignU32 >> bankU32 >> parsed.LateralOffset >> parsed.VerticalOffset) ||
        tag != "spline-follower-v1") {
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
        << "spline-follower-v1 "
        << TargetSplineEntityUUID << ' '
        << Speed << ' '
        << Distance << ' '
        << LoopMode << ' '
        << (AlignToTangent ? 1u : 0u) << ' '
        << (ApplyBanking ? 1u : 0u) << ' '
        << LateralOffset << ' '
        << VerticalOffset;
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

void NativeSplineFollower::Step(const SplineArcLengthTable& worldTable,
                                float dt,
                                Kite::SDK::Transform& ioTransform) {
    const float totalLen = worldTable.TotalLength();
    if (totalLen <= 1e-5f || !std::isfinite(dt)) return;

    Distance += Speed * DirectionSign * dt;

    switch (static_cast<SplineFollowLoopMode>(LoopMode)) {
    case SplineFollowLoopMode::Loop: {
        Distance = std::fmod(Distance, totalLen);
        if (Distance < 0.0f) Distance += totalLen;
        break;
    }
    case SplineFollowLoopMode::PingPong: {
        if (Distance >= totalLen) {
            Distance = std::max(0.0f, totalLen - (Distance - totalLen));
            DirectionSign = -1.0f;
        } else if (Distance <= 0.0f) {
            Distance = std::min(totalLen, -Distance);
            DirectionSign = 1.0f;
        }
        break;
    }
    case SplineFollowLoopMode::Clamp:
    default: {
        Distance = std::clamp(Distance, 0.0f, totalLen);
        break;
    }
    }

    const SplineFrameSample sample = worldTable.SampleAtDistance(Distance);
    ioTransform.Position[0] = sample.Position[0] + sample.Right[0] * LateralOffset + sample.Up[0] * VerticalOffset;
    ioTransform.Position[1] = sample.Position[1] + sample.Right[1] * LateralOffset + sample.Up[1] * VerticalOffset;
    ioTransform.Position[2] = sample.Position[2] + sample.Right[2] * LateralOffset + sample.Up[2] * VerticalOffset;

    if (AlignToTangent) {
        if (ApplyBanking) {
            SplineArcLengthTable::FrameToQuaternionWxyz(
                sample.Right, sample.Up, sample.Tangent, ioTransform.Rotation);
        } else {
            // Re-derive unbanked level up perpendicular to tangent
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
            SplineArcLengthTable::FrameToQuaternionWxyz(right, up, sample.Tangent, ioTransform.Rotation);
        }
    }
}

} // namespace KiteSpline
