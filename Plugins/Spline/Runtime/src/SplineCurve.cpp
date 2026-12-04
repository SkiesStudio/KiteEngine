#include <KiteSpline/SplineCurve.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace KiteSpline {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

Vec3 MakeVec3(const float* p) { return {p[0], p[1], p[2]}; }
Vec3 MakeVec3(const std::array<float, 3>& p) { return {p[0], p[1], p[2]}; }
Vec3 Add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 Sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 Mul(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 Cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
float LengthSq(Vec3 a) { return Dot(a, a); }
float Length(Vec3 a) { return std::sqrt(LengthSq(a)); }

Vec3 SafeNormalize(Vec3 a, Vec3 fallback) {
    const float len = Length(a);
    return (std::isfinite(len) && len > 1e-6f) ? Mul(a, 1.0f / len) : fallback;
}

Vec3 RotateAroundAxis(Vec3 v, Vec3 axisUnit, float radians) {
    if (std::abs(radians) < 1e-7f) return v;
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    const Vec3 kCrossV = Cross(axisUnit, v);
    const float kDotV = Dot(axisUnit, v);
    return Add(Add(Mul(v, c), Mul(kCrossV, s)), Mul(axisUnit, kDotV * (1.0f - c)));
}

Vec3 TransportVector(Vec3 vec, Vec3 fromT, Vec3 toT) {
    const float cosTheta = std::clamp(Dot(fromT, toT), -1.0f, 1.0f);
    if (cosTheta > 0.99999f) {
        return SafeNormalize(Sub(vec, Mul(toT, Dot(vec, toT))), vec);
    }
    const Vec3 rotAxis = Cross(fromT, toT);
    const float sinLen = Length(rotAxis);
    if (sinLen > 1e-6f) {
        const Vec3 axisUnit = Mul(rotAxis, 1.0f / sinLen);
        const float angle = std::acos(cosTheta);
        const Vec3 rotated = RotateAroundAxis(vec, axisUnit, angle);
        return SafeNormalize(Sub(rotated, Mul(toT, Dot(rotated, toT))), rotated);
    }
    // 180-degree reversal fallback
    Vec3 ortho = Cross(fromT, Vec3{0.0f, 1.0f, 0.0f});
    if (LengthSq(ortho) < 1e-6f) ortho = Cross(fromT, Vec3{1.0f, 0.0f, 0.0f});
    return RotateAroundAxis(vec, SafeNormalize(ortho, Vec3{1.0f, 0.0f, 0.0f}), kPi);
}

Vec3 TransformPoint(const Kite::SDK::Transform& t, Vec3 local) {
    const Vec3 scaled{local.x * t.Scale[0], local.y * t.Scale[1], local.z * t.Scale[2]};
    const float qw = t.Rotation[0], qx = t.Rotation[1], qy = t.Rotation[2], qz = t.Rotation[3];
    const float cx = 2.0f * (qy * scaled.z - qz * scaled.y);
    const float cy = 2.0f * (qz * scaled.x - qx * scaled.z);
    const float cz = 2.0f * (qx * scaled.y - qy * scaled.x);
    return {
        t.Position[0] + scaled.x + qw * cx + qy * cz - qz * cy,
        t.Position[1] + scaled.y + qw * cy + qz * cx - qx * cz,
        t.Position[2] + scaled.z + qw * cz + qx * cy - qy * cx
    };
}

Vec3 TransformVector(const Kite::SDK::Transform& t, Vec3 local) {
    const Vec3 scaled{local.x * t.Scale[0], local.y * t.Scale[1], local.z * t.Scale[2]};
    const float qw = t.Rotation[0], qx = t.Rotation[1], qy = t.Rotation[2], qz = t.Rotation[3];
    const float cx = 2.0f * (qy * scaled.z - qz * scaled.y);
    const float cy = 2.0f * (qz * scaled.x - qx * scaled.z);
    const float cz = 2.0f * (qx * scaled.y - qy * scaled.x);
    return {
        scaled.x + qw * cx + qy * cz - qz * cy,
        scaled.y + qw * cy + qz * cx - qx * cz,
        scaled.z + qw * cz + qx * cy - qy * cx
    };
}

const SplineControlPoint& GetWrappedPoint(const std::vector<SplineControlPoint>& pts, std::ptrdiff_t idx, bool closed) {
    const std::ptrdiff_t n = static_cast<std::ptrdiff_t>(pts.size());
    if (closed) {
        std::ptrdiff_t m = idx % n;
        if (m < 0) m += n;
        return pts[static_cast<std::size_t>(m)];
    }
    if (idx < 0) return pts[0];
    if (idx >= n) return pts[static_cast<std::size_t>(n - 1)];
    return pts[static_cast<std::size_t>(idx)];
}

void EvaluateSegment(const NativeSpline& spline,
                     const Kite::SDK::Transform& xf,
                     std::size_t segIdx,
                     float u,
                     Vec3& outPos,
                     Vec3& outDeriv) {
    const auto& pts = spline.ControlPoints;
    const std::size_t n = pts.size();
    const std::size_t i0 = segIdx;
    const std::size_t i1 = (segIdx + 1u) % n;

    const Vec3 p1 = TransformPoint(xf, MakeVec3(pts[i0].Position));
    const Vec3 p2 = TransformPoint(xf, MakeVec3(pts[i1].Position));

    switch (spline.Mode) {
    case SplineInterpolationMode::Linear: {
        outPos = Add(Mul(p1, 1.0f - u), Mul(p2, u));
        outDeriv = Sub(p2, p1);
        break;
    }
    case SplineInterpolationMode::CatmullRom: {
        Vec3 p0, p3;
        if (!spline.ClosedLoop && segIdx == 0u) {
            p0 = Sub(Mul(p1, 2.0f), p2);
        } else {
            p0 = TransformPoint(xf, MakeVec3(GetWrappedPoint(pts, static_cast<std::ptrdiff_t>(segIdx) - 1, spline.ClosedLoop).Position));
        }
        if (!spline.ClosedLoop && segIdx + 2u >= n) {
            p3 = Sub(Mul(p2, 2.0f), p1);
        } else {
            p3 = TransformPoint(xf, MakeVec3(GetWrappedPoint(pts, static_cast<std::ptrdiff_t>(segIdx) + 2, spline.ClosedLoop).Position));
        }
        const float u2 = u * u;
        const float u3 = u2 * u;
        const Vec3 a = Add(Add(Mul(p0, -0.5f), Mul(p1, 1.5f)), Add(Mul(p2, -1.5f), Mul(p3, 0.5f)));
        const Vec3 b = Add(Add(p0, Mul(p1, -2.5f)), Add(Mul(p2, 2.0f), Mul(p3, -0.5f)));
        const Vec3 c = Add(Mul(p0, -0.5f), Mul(p2, 0.5f));
        const Vec3 d = p1;
        outPos = Add(Add(Mul(a, u3), Mul(b, u2)), Add(Mul(c, u), d));
        outDeriv = Add(Add(Mul(a, 3.0f * u2), Mul(b, 2.0f * u)), c);
        break;
    }
    case SplineInterpolationMode::CubicBezier: {
        const Vec3 c1 = Add(p1, TransformVector(xf, MakeVec3(pts[i0].TangentOut)));
        const Vec3 c2 = Add(p2, TransformVector(xf, MakeVec3(pts[i1].TangentIn)));
        const float omt = 1.0f - u;
        const float omt2 = omt * omt;
        const float u2 = u * u;
        outPos = Add(Add(Mul(p1, omt2 * omt), Mul(c1, 3.0f * omt2 * u)),
                     Add(Mul(c2, 3.0f * omt * u2), Mul(p2, u2 * u)));
        outDeriv = Add(Add(Mul(Sub(c1, p1), 3.0f * omt2), Mul(Sub(c2, c1), 6.0f * omt * u)),
                       Mul(Sub(p2, c2), 3.0f * u2));
        break;
    }
    case SplineInterpolationMode::Hermite: {
        const Vec3 m0 = TransformVector(xf, MakeVec3(pts[i0].TangentOut));
        const Vec3 m1 = TransformVector(xf, MakeVec3(pts[i1].TangentIn));
        const float u2 = u * u;
        const float u3 = u2 * u;
        const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
        const float h10 = u3 - 2.0f * u2 + u;
        const float h01 = -2.0f * u3 + 3.0f * u2;
        const float h11 = u3 - u2;
        outPos = Add(Add(Mul(p1, h00), Mul(m0, h10)), Add(Mul(p2, h01), Mul(m1, h11)));

        const float dh00 = 6.0f * u2 - 6.0f * u;
        const float dh10 = 3.0f * u2 - 4.0f * u + 1.0f;
        const float dh01 = -6.0f * u2 + 6.0f * u;
        const float dh11 = 3.0f * u2 - 2.0f * u;
        outDeriv = Add(Add(Mul(p1, dh00), Mul(m0, dh10)), Add(Mul(p2, dh01), Mul(m1, dh11)));
        break;
    }
    }
}

void StoreVec3(const Vec3& v, float out[3]) {
    out[0] = v.x; out[1] = v.y; out[2] = v.z;
}

} // namespace

void SplineArcLengthTable::BuildLocal(const NativeSpline& spline, std::uint32_t samplesPerSegment) {
    Kite::SDK::Transform identity{};
    identity.Position[0] = identity.Position[1] = identity.Position[2] = 0.0f;
    identity.Rotation[0] = 1.0f;
    identity.Rotation[1] = identity.Rotation[2] = identity.Rotation[3] = 0.0f;
    identity.Scale[0] = identity.Scale[1] = identity.Scale[2] = 1.0f;
    Build(spline, identity, samplesPerSegment);
}

void SplineArcLengthTable::Build(const NativeSpline& spline,
                                 const Kite::SDK::Transform& worldTransform,
                                 std::uint32_t samplesPerSegment) {
    m_Entries.clear();
    m_TotalLength = 0.0f;
    m_ClosedLoop = spline.ClosedLoop;
    if (spline.ControlPoints.size() < 2u || !spline.Valid()) return;

    const std::uint32_t steps = std::max<std::uint32_t>(2u, samplesPerSegment);
    const std::size_t segCount = m_ClosedLoop ? spline.ControlPoints.size() : (spline.ControlPoints.size() - 1u);
    const std::size_t totalSteps = segCount * steps;
    m_Entries.reserve(totalSteps + 1u);

    Vec3 prevPos{};
    Vec3 prevT{0.0f, 0.0f, 1.0f};
    Vec3 baseRight{1.0f, 0.0f, 0.0f};

    for (std::size_t s = 0; s <= totalSteps; ++s) {
        const std::size_t segIdx = (s == totalSteps) ? (segCount - 1u) : (s / steps);
        const float u = (s == totalSteps) ? 1.0f : (static_cast<float>(s % steps) / static_cast<float>(steps));
        const std::size_t i0 = segIdx;
        const std::size_t i1 = (segIdx + 1u) % spline.ControlPoints.size();

        Vec3 pos{};
        Vec3 deriv{};
        EvaluateSegment(spline, worldTransform, segIdx, u, pos, deriv);

        if (s > 0u) {
            m_TotalLength += Length(Sub(pos, prevPos));
        }

        const Vec3 tUnit = SafeNormalize(deriv, prevT);
        if (s == 0u) {
            const Vec3 worldUp{0.0f, 1.0f, 0.0f};
            const Vec3 altUp = (std::abs(Dot(tUnit, worldUp)) > 0.98f) ? Vec3{1.0f, 0.0f, 0.0f} : worldUp;
            baseRight = SafeNormalize(Cross(tUnit, altUp), Vec3{1.0f, 0.0f, 0.0f});
        } else {
            baseRight = SafeNormalize(TransportVector(baseRight, prevT, tUnit), baseRight);
        }
        const Vec3 baseUp = SafeNormalize(Cross(baseRight, tUnit), Vec3{0.0f, 1.0f, 0.0f});

        const auto& cp0 = spline.ControlPoints[i0];
        const auto& cp1 = spline.ControlPoints[i1];
        const float rollDeg = cp0.RollDeg * (1.0f - u) + cp1.RollDeg * u;
        const float width = cp0.Width * (1.0f - u) + cp1.Width * u;
        const std::uint32_t tagId = (u < 0.5f ? cp0.SurfaceTagId : cp1.SurfaceTagId);
        const std::uint32_t resolvedTag = (tagId != 0u) ? tagId : spline.DefaultSurfaceTagId;

        const float rollRad = rollDeg * kDegToRad;
        const Vec3 rolledRight = SafeNormalize(RotateAroundAxis(baseRight, tUnit, rollRad), baseRight);
        const Vec3 rolledUp = SafeNormalize(Cross(rolledRight, tUnit), baseUp);

        SplineLUTEntry entry{};
        StoreVec3(pos, entry.Position);
        StoreVec3(tUnit, entry.Tangent);
        StoreVec3(baseRight, entry.BaseRight);
        StoreVec3(rolledRight, entry.Right);
        StoreVec3(rolledUp, entry.Up);
        entry.Distance = m_TotalLength;
        entry.Param = static_cast<float>(s) / static_cast<float>(totalSteps);
        entry.Width = width;
        entry.RollDeg = rollDeg;
        entry.SurfaceTagId = resolvedTag;
        m_Entries.push_back(entry);

        prevPos = pos;
        prevT = tUnit;
    }
}

SplineFrameSample SplineArcLengthTable::InterpolatePair(std::size_t i0,
                                                      std::size_t i1,
                                                      float alpha,
                                                      float distance) const {
    const auto& a = m_Entries[i0];
    const auto& b = m_Entries[i1];
    const float t = std::clamp(alpha, 0.0f, 1.0f);
    const float omt = 1.0f - t;

    Vec3 pos = Add(Mul(MakeVec3(a.Position), omt), Mul(MakeVec3(b.Position), t));
    Vec3 tan = SafeNormalize(Add(Mul(MakeVec3(a.Tangent), omt), Mul(MakeVec3(b.Tangent), t)), MakeVec3(a.Tangent));
    Vec3 up = SafeNormalize(Add(Mul(MakeVec3(a.Up), omt), Mul(MakeVec3(b.Up), t)), MakeVec3(a.Up));
    Vec3 right = SafeNormalize(Cross(tan, up), MakeVec3(a.Right));
    up = SafeNormalize(Cross(right, tan), up);

    SplineFrameSample out{};
    StoreVec3(pos, out.Position);
    StoreVec3(tan, out.Tangent);
    StoreVec3(up, out.Up);
    StoreVec3(right, out.Right);
    out.Distance = distance;
    out.Param = a.Param * omt + b.Param * t;
    out.Width = a.Width * omt + b.Width * t;
    out.RollDeg = a.RollDeg * omt + b.RollDeg * t;
    out.SurfaceTagId = (t < 0.5f) ? a.SurfaceTagId : b.SurfaceTagId;
    out.ClosedLoop = m_ClosedLoop;
    return out;
}

SplineFrameSample SplineArcLengthTable::SampleAtDistance(float distance) const {
    SplineFrameSample out{};
    if (m_Entries.empty()) return out;
    if (m_Entries.size() == 1u || m_TotalLength <= 1e-6f) {
        return InterpolatePair(0u, 0u, 0.0f, 0.0f);
    }

    float d = distance;
    if (m_ClosedLoop) {
        d = std::fmod(d, m_TotalLength);
        if (d < 0.0f) d += m_TotalLength;
    } else {
        d = std::clamp(d, 0.0f, m_TotalLength);
    }

    auto it = std::lower_bound(m_Entries.begin(), m_Entries.end(), d,
        [](const SplineLUTEntry& e, float val) { return e.Distance < val; });
    if (it == m_Entries.begin()) {
        return InterpolatePair(0u, 0u, 0.0f, d);
    }
    if (it == m_Entries.end()) {
        const std::size_t last = m_Entries.size() - 1u;
        return InterpolatePair(last, last, 0.0f, d);
    }
    const std::size_t i1 = static_cast<std::size_t>(it - m_Entries.begin());
    const std::size_t i0 = i1 - 1u;
    const float span = m_Entries[i1].Distance - m_Entries[i0].Distance;
    const float alpha = (span > 1e-6f) ? ((d - m_Entries[i0].Distance) / span) : 0.0f;
    return InterpolatePair(i0, i1, alpha, d);
}

SplineFrameSample SplineArcLengthTable::SampleAtParam(float t01) const {
    const float clamped = m_ClosedLoop ? (t01 - std::floor(t01)) : std::clamp(t01, 0.0f, 1.0f);
    return SampleAtDistance(clamped * m_TotalLength);
}

SplineFrameSample SplineArcLengthTable::ClosestPoint(const float worldPos3[3]) const {
    SplineFrameSample out{};
    if (m_Entries.empty() || !worldPos3) return out;
    if (m_Entries.size() == 1u) return InterpolatePair(0u, 0u, 0.0f, 0.0f);

    const Vec3 q = MakeVec3(worldPos3);
    float bestDistSq = 1e30f;
    std::size_t bestI0 = 0u;
    std::size_t bestI1 = 1u;
    float bestAlpha = 0.0f;

    for (std::size_t i = 0; i + 1u < m_Entries.size(); ++i) {
        const Vec3 a = MakeVec3(m_Entries[i].Position);
        const Vec3 b = MakeVec3(m_Entries[i + 1u].Position);
        const Vec3 ab = Sub(b, a);
        const float lenSq = LengthSq(ab);
        float alpha = 0.0f;
        if (lenSq > 1e-8f) {
            alpha = std::clamp(Dot(Sub(q, a), ab) / lenSq, 0.0f, 1.0f);
        }
        const Vec3 proj = Add(a, Mul(ab, alpha));
        const float dSq = LengthSq(Sub(q, proj));
        if (dSq < bestDistSq) {
            bestDistSq = dSq;
            bestI0 = i;
            bestI1 = i + 1u;
            bestAlpha = alpha;
        }
    }

    const float dist = m_Entries[bestI0].Distance * (1.0f - bestAlpha) + m_Entries[bestI1].Distance * bestAlpha;
    return InterpolatePair(bestI0, bestI1, bestAlpha, dist);
}

void SplineArcLengthTable::ComputeBounds(float outMin3[3], float outMax3[3]) const {
    if (!outMin3 || !outMax3) return;
    if (m_Entries.empty()) {
        outMin3[0] = outMin3[1] = outMin3[2] = 0.0f;
        outMax3[0] = outMax3[1] = outMax3[2] = 0.0f;
        return;
    }
    outMin3[0] = outMin3[1] = outMin3[2] = 1e20f;
    outMax3[0] = outMax3[1] = outMax3[2] = -1e20f;
    for (const auto& e : m_Entries) {
        const float pad = std::max(0.5f, e.Width * 0.5f + 1.0f);
        for (int k = 0; k < 3; ++k) {
            outMin3[k] = std::min(outMin3[k], e.Position[k] - pad);
            outMax3[k] = std::max(outMax3[k], e.Position[k] + pad);
        }
    }
}

void SplineArcLengthTable::FrameToQuaternionWxyz(const float right3[3],
                                                 const float up3[3],
                                                 const float tangent3[3],
                                                 float outQuatWxyz4[4]) {
    // Orthonormal basis: +X = right, +Y = up, +Z = tangent
    const float m00 = right3[0], m01 = up3[0], m02 = tangent3[0];
    const float m10 = right3[1], m11 = up3[1], m12 = tangent3[1];
    const float m20 = right3[2], m21 = up3[2], m22 = tangent3[2];

    float qw, qx, qy, qz;
    const float trace = m00 + m11 + m22;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        qw = 0.25f * s;
        qx = (m21 - m12) / s;
        qy = (m02 - m20) / s;
        qz = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(std::max(1e-8f, 1.0f + m00 - m11 - m22)) * 2.0f;
        qw = (m21 - m12) / s;
        qx = 0.25f * s;
        qy = (m01 + m10) / s;
        qz = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(std::max(1e-8f, 1.0f + m11 - m00 - m22)) * 2.0f;
        qw = (m02 - m20) / s;
        qx = (m01 + m10) / s;
        qy = 0.25f * s;
        qz = (m12 + m21) / s;
    } else {
        const float s = std::sqrt(std::max(1e-8f, 1.0f + m22 - m00 - m11)) * 2.0f;
        qw = (m10 - m01) / s;
        qx = (m02 + m20) / s;
        qy = (m12 + m21) / s;
        qz = 0.25f * s;
    }

    const float len = std::sqrt(qw * qw + qx * qx + qy * qy + qz * qz);
    if (len > 1e-6f) {
        const float inv = 1.0f / len;
        outQuatWxyz4[0] = qw * inv;
        outQuatWxyz4[1] = qx * inv;
        outQuatWxyz4[2] = qy * inv;
        outQuatWxyz4[3] = qz * inv;
    } else {
        outQuatWxyz4[0] = 1.0f;
        outQuatWxyz4[1] = outQuatWxyz4[2] = outQuatWxyz4[3] = 0.0f;
    }
}

std::vector<Kite::SDK::Transform> SplineArcLengthTable::SampleScatterTransforms(float spacing,
                                                                                 float lateralOffset,
                                                                                 bool alignToTangent) const {
    std::vector<Kite::SDK::Transform> result;
    if (m_Entries.empty() || !std::isfinite(spacing) || spacing <= 1e-3f) return result;
    if (m_TotalLength <= 1e-6f) return result;

    const std::size_t count = static_cast<std::size_t>(std::floor(m_TotalLength / spacing)) + (m_ClosedLoop ? 0u : 1u);
    result.reserve(std::min<std::size_t>(count, 16384u));

    for (std::size_t i = 0; i < count && result.size() < 16384u; ++i) {
        const float d = static_cast<float>(i) * spacing;
        const SplineFrameSample sample = SampleAtDistance(d);
        Kite::SDK::Transform xf{};
        xf.Position[0] = sample.Position[0] + sample.Right[0] * lateralOffset;
        xf.Position[1] = sample.Position[1] + sample.Right[1] * lateralOffset;
        xf.Position[2] = sample.Position[2] + sample.Right[2] * lateralOffset;
        if (alignToTangent) {
            FrameToQuaternionWxyz(sample.Right, sample.Up, sample.Tangent, xf.Rotation);
        } else {
            xf.Rotation[0] = 1.0f;
            xf.Rotation[1] = xf.Rotation[2] = xf.Rotation[3] = 0.0f;
        }
        xf.Scale[0] = xf.Scale[1] = xf.Scale[2] = 1.0f;
        result.push_back(xf);
    }
    return result;
}

} // namespace KiteSpline
