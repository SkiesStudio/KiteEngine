#include <KiteSpline/SplineCurve.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>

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

void StoreVec3(const Vec3& v, float out[3]) {
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
}

void StoreVec3Array(const Vec3& v, std::array<float, 3>& out) {
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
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

void EvalHermite(Vec3 p1, Vec3 m0, Vec3 p2, Vec3 m1, float u, Vec3& outPos, Vec3& outDeriv) {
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
    if (LengthSq(outDeriv) < 1e-10f) {
        outDeriv = Sub(p2, p1);
    }
}

void ComputeCentripetalSegmentTangents(Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3, float tension, Vec3& outM1, Vec3& outM2) {
    const float dt0 = std::sqrt(std::max(Length(Sub(p1, p0)), 1e-4f));
    const float dt1 = std::sqrt(std::max(Length(Sub(p2, p1)), 1e-4f));
    const float dt2 = std::sqrt(std::max(Length(Sub(p3, p2)), 1e-4f));
    const float scale = (1.0f - std::clamp(tension, 0.0f, 1.0f)) * dt1;

    const Vec3 t1 = Add(Sub(Mul(Sub(p1, p0), 1.0f / dt0),
                            Mul(Sub(p2, p0), 1.0f / (dt0 + dt1))),
                        Mul(Sub(p2, p1), 1.0f / dt1));
    const Vec3 t2 = Add(Sub(Mul(Sub(p2, p1), 1.0f / dt1),
                            Mul(Sub(p3, p1), 1.0f / (dt1 + dt2))),
                        Mul(Sub(p3, p2), 1.0f / dt2));
    outM1 = Mul(t1, scale);
    outM2 = Mul(t2, scale);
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

    if (spline.Mode == SplineInterpolationMode::Linear ||
        ((spline.Mode == SplineInterpolationMode::CubicBezier || spline.Mode == SplineInterpolationMode::Hermite) &&
         pts[i0].TangentMode == SplineKnotTangentMode::Linear &&
         pts[i1].TangentMode == SplineKnotTangentMode::Linear)) {
        outPos = Add(Mul(p1, 1.0f - u), Mul(p2, u));
        outDeriv = Sub(p2, p1);
        return;
    }

    switch (spline.Mode) {
    case SplineInterpolationMode::CatmullRom: {
        const Vec3 p0 = (!spline.ClosedLoop && segIdx == 0u)
            ? Sub(Mul(p1, 2.0f), p2)
            : TransformPoint(xf, MakeVec3(GetWrappedPoint(pts, static_cast<std::ptrdiff_t>(segIdx) - 1, spline.ClosedLoop).Position));
        const Vec3 p3 = (!spline.ClosedLoop && segIdx + 2u >= n)
            ? Sub(Mul(p2, 2.0f), p1)
            : TransformPoint(xf, MakeVec3(GetWrappedPoint(pts, static_cast<std::ptrdiff_t>(segIdx) + 2, spline.ClosedLoop).Position));
        Vec3 m1{}, m2{};
        ComputeCentripetalSegmentTangents(p0, p1, p2, p3, spline.Tension, m1, m2);
        EvalHermite(p1, m1, p2, m2, u, outPos, outDeriv);
        break;
    }
    case SplineInterpolationMode::CubicBezier: {
        const Vec3 c1 = (pts[i0].TangentMode == SplineKnotTangentMode::Linear)
            ? p1 : Add(p1, TransformVector(xf, MakeVec3(pts[i0].TangentOut)));
        const Vec3 c2 = (pts[i1].TangentMode == SplineKnotTangentMode::Linear)
            ? p2 : Add(p2, TransformVector(xf, MakeVec3(pts[i1].TangentIn)));
        const float omt = 1.0f - u;
        const float omt2 = omt * omt;
        const float u2 = u * u;
        outPos = Add(Add(Mul(p1, omt2 * omt), Mul(c1, 3.0f * omt2 * u)),
                     Add(Mul(c2, 3.0f * omt * u2), Mul(p2, u2 * u)));
        outDeriv = Add(Add(Mul(Sub(c1, p1), 3.0f * omt2), Mul(Sub(c2, c1), 6.0f * omt * u)),
                       Mul(Sub(p2, c2), 3.0f * u2));
        if (LengthSq(outDeriv) < 1e-10f) outDeriv = Sub(p2, p1);
        break;
    }
    case SplineInterpolationMode::Hermite: {
        const Vec3 m0 = (pts[i0].TangentMode == SplineKnotTangentMode::Linear)
            ? Vec3{} : TransformVector(xf, MakeVec3(pts[i0].TangentOut));
        const Vec3 m1 = (pts[i1].TangentMode == SplineKnotTangentMode::Linear)
            ? Vec3{} : Mul(TransformVector(xf, MakeVec3(pts[i1].TangentIn)), -1.0f);
        EvalHermite(p1, m0, p2, m1, u, outPos, outDeriv);
        break;
    }
    default:
        outPos = Add(Mul(p1, 1.0f - u), Mul(p2, u));
        outDeriv = Sub(p2, p1);
        break;
    }
}

float SmoothBlend(float u, bool linear) {
    if (linear) return u;
    const float t = std::clamp(u, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float PointAABBDistSq(Vec3 q, const float mn[3], const float mx[3]) {
    float d2 = 0.0f;
    if (q.x < mn[0]) d2 += (mn[0] - q.x) * (mn[0] - q.x);
    else if (q.x > mx[0]) d2 += (q.x - mx[0]) * (q.x - mx[0]);
    if (q.y < mn[1]) d2 += (mn[1] - q.y) * (mn[1] - q.y);
    else if (q.y > mx[1]) d2 += (q.y - mx[1]) * (q.y - mx[1]);
    if (q.z < mn[2]) d2 += (mn[2] - q.z) * (mn[2] - q.z);
    else if (q.z > mx[2]) d2 += (q.z - mx[2]) * (q.z - mx[2]);
    return d2;
}

float PointSegmentDistSq3D(Vec3 p, Vec3 a, Vec3 b) {
    const Vec3 ab = Sub(b, a);
    const float lenSq = LengthSq(ab);
    if (lenSq <= 1e-8f) return LengthSq(Sub(p, a));
    const float t = std::clamp(Dot(Sub(p, a), ab) / lenSq, 0.0f, 1.0f);
    return LengthSq(Sub(p, Add(a, Mul(ab, t))));
}

void RDPRecurse(const std::vector<SplineControlPoint>& pts,
                std::size_t first,
                std::size_t last,
                float epsSq,
                std::vector<std::uint8_t>& keep) {
    if (last <= first + 1u) return;
    const Vec3 a = MakeVec3(pts[first].Position);
    const Vec3 b = MakeVec3(pts[last].Position);
    float maxD2 = -1.0f;
    std::size_t maxIdx = first;
    for (std::size_t i = first + 1u; i < last; ++i) {
        const float d2 = PointSegmentDistSq3D(MakeVec3(pts[i].Position), a, b);
        if (d2 > maxD2) {
            maxD2 = d2;
            maxIdx = i;
        }
    }
    if (maxD2 > epsSq && maxIdx > first && maxIdx < last) {
        keep[maxIdx] = 1u;
        RDPRecurse(pts, first, maxIdx, epsSq, keep);
        RDPRecurse(pts, maxIdx, last, epsSq, keep);
    }
}

} // namespace

void SplineArcLengthTable::BuildLocal(const NativeSpline& spline, std::uint32_t samplesPerSegment) {
    Kite::SDK::Transform identity{};
    identity.Rotation[0] = 1.0f;
    identity.Scale[0] = identity.Scale[1] = identity.Scale[2] = 1.0f;
    Build(spline, identity, samplesPerSegment);
}

void SplineArcLengthTable::Build(const NativeSpline& spline,
                                 const Kite::SDK::Transform& worldTransform,
                                 std::uint32_t samplesPerSegment) {
    m_Entries.clear();
    m_BVHNodes.clear();
    m_BVHSegIndices.clear();
    m_HasCachedBounds = false;
    m_TotalLength = 0.0f;
    m_ClosedLoop = spline.ClosedLoop;
    if (spline.ControlPoints.size() < 2u || !spline.Valid()) return;

    const std::uint32_t steps = std::max<std::uint32_t>(2u, samplesPerSegment);
    const std::size_t nPts = spline.ControlPoints.size();
    const std::size_t segCount = m_ClosedLoop ? nPts : (nPts - 1u);
    const std::size_t totalSteps = segCount * steps;
    m_Entries.reserve(totalSteps + 1u);

    Vec3 prevPos{};
    Vec3 prevT{0.0f, 0.0f, 1.0f};
    Vec3 baseRight{1.0f, 0.0f, 0.0f};

    for (std::size_t s = 0; s <= totalSteps; ++s) {
        const std::size_t segIdx = (s == totalSteps) ? (segCount - 1u) : (s / steps);
        const float u = (s == totalSteps) ? 1.0f : (static_cast<float>(s % steps) / static_cast<float>(steps));
        const std::size_t i0 = segIdx;
        const std::size_t i1 = (segIdx + 1u) % nPts;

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

        const auto& cp0 = spline.ControlPoints[i0];
        const auto& cp1 = spline.ControlPoints[i1];
        const float alpha = SmoothBlend(u, spline.Mode == SplineInterpolationMode::Linear);
        const float omt = 1.0f - alpha;

        SplineLUTEntry entry{};
        StoreVec3(pos, entry.Position);
        StoreVec3(tUnit, entry.Tangent);
        StoreVec3(baseRight, entry.BaseRight);
        entry.Distance = m_TotalLength;
        entry.Param = static_cast<float>(s) / static_cast<float>(totalSteps);
        entry.Width = cp0.Width * omt + cp1.Width * alpha;
        entry.RollDeg = cp0.RollDeg * omt + cp1.RollDeg * alpha;
        entry.HeightScale = cp0.HeightScale * omt + cp1.HeightScale * alpha;
        for (std::size_t a = 0u; a < kSplineMaxCustomAttributes; ++a) {
            entry.CustomAttributes[a] = cp0.CustomAttributes[a] * omt + cp1.CustomAttributes[a] * alpha;
        }
        const std::uint32_t tagId = (u < 0.5f ? cp0.SurfaceTagId : cp1.SurfaceTagId);
        entry.SurfaceTagId = (tagId != 0u) ? tagId : spline.DefaultSurfaceTagId;
        m_Entries.push_back(entry);

        prevPos = pos;
        prevT = tUnit;
    }

    // Closed-loop holonomy twist closure so end frame BaseRight seamlessly matches start frame.
    if (m_ClosedLoop && m_Entries.size() >= 2u && m_TotalLength > 1e-5f) {
        const Vec3 rStart = MakeVec3(m_Entries.front().BaseRight);
        const Vec3 tStart = MakeVec3(m_Entries.front().Tangent);
        const Vec3 rEndProj = SafeNormalize(TransportVector(MakeVec3(m_Entries.back().BaseRight),
                                                            MakeVec3(m_Entries.back().Tangent),
                                                            tStart),
                                            rStart);
        const float sinTheta = Dot(Cross(rEndProj, rStart), tStart);
        const float cosTheta = std::clamp(Dot(rEndProj, rStart), -1.0f, 1.0f);
        const float deltaTheta = std::atan2(sinTheta, cosTheta);
        if (std::abs(deltaTheta) > 1e-7f) {
            for (auto& e : m_Entries) {
                const Vec3 t = MakeVec3(e.Tangent);
                const Vec3 corrected = SafeNormalize(
                    RotateAroundAxis(MakeVec3(e.BaseRight), t, deltaTheta * (e.Distance / m_TotalLength)),
                    MakeVec3(e.BaseRight));
                StoreVec3(corrected, e.BaseRight);
            }
        }
    }

    for (auto& e : m_Entries) {
        const Vec3 tUnit = MakeVec3(e.Tangent);
        const Vec3 br = MakeVec3(e.BaseRight);
        const Vec3 rolledRight = SafeNormalize(RotateAroundAxis(br, tUnit, e.RollDeg * kDegToRad), br);
        const Vec3 rolledUp = SafeNormalize(Cross(rolledRight, tUnit), Vec3{0.0f, 1.0f, 0.0f});
        StoreVec3(rolledRight, e.Right);
        StoreVec3(rolledUp, e.Up);
    }

    m_CachedBoundsMin[0] = m_CachedBoundsMin[1] = m_CachedBoundsMin[2] = 1e20f;
    m_CachedBoundsMax[0] = m_CachedBoundsMax[1] = m_CachedBoundsMax[2] = -1e20f;
    for (const auto& e : m_Entries) {
        const float pad = std::max(0.5f, e.Width * 0.5f + 1.0f);
        for (int k = 0; k < 3; ++k) {
            m_CachedBoundsMin[k] = std::min(m_CachedBoundsMin[k], e.Position[k] - pad);
            m_CachedBoundsMax[k] = std::max(m_CachedBoundsMax[k], e.Position[k] + pad);
        }
    }
    m_HasCachedBounds = !m_Entries.empty();
    BuildSegmentBVH();
}

void SplineArcLengthTable::BuildSegmentBVH() {
    m_BVHNodes.clear();
    m_BVHSegIndices.clear();
    if (m_Entries.size() < 2u) return;

    const std::size_t segCount = m_Entries.size() - 1u;
    m_BVHSegIndices.resize(segCount);
    std::iota(m_BVHSegIndices.begin(), m_BVHSegIndices.end(), 0u);
    m_BVHNodes.reserve(segCount * 2u);

    auto buildNode = [&](auto& self, std::uint32_t begin, std::uint32_t end) -> std::uint32_t {
        const std::uint32_t nodeIdx = static_cast<std::uint32_t>(m_BVHNodes.size());
        m_BVHNodes.emplace_back();

        float mn[3]{1e20f, 1e20f, 1e20f};
        float mx[3]{-1e20f, -1e20f, -1e20f};
        for (std::uint32_t k = begin; k < end; ++k) {
            const std::uint32_t si = m_BVHSegIndices[k];
            const auto& a = m_Entries[si];
            const auto& b = m_Entries[si + 1u];
            for (int c = 0; c < 3; ++c) {
                mn[c] = std::min({mn[c], a.Position[c], b.Position[c]});
                mx[c] = std::max({mx[c], a.Position[c], b.Position[c]});
            }
        }
        std::copy(mn, mn + 3, m_BVHNodes[nodeIdx].Min);
        std::copy(mx, mx + 3, m_BVHNodes[nodeIdx].Max);

        const std::uint32_t count = end - begin;
        if (count <= 8u) {
            m_BVHNodes[nodeIdx].LeftOrFirst = begin;
            m_BVHNodes[nodeIdx].Count = count;
            return nodeIdx;
        }

        const float dx = mx[0] - mn[0], dy = mx[1] - mn[1], dz = mx[2] - mn[2];
        const int axis = (dy > dx && dy >= dz) ? 1 : ((dz > dx && dz > dy) ? 2 : 0);
        const std::uint32_t mid = begin + (count >> 1u);
        std::nth_element(
            m_BVHSegIndices.begin() + begin,
            m_BVHSegIndices.begin() + mid,
            m_BVHSegIndices.begin() + end,
            [&](std::uint32_t sa, std::uint32_t sb) {
                const float ca = m_Entries[sa].Position[axis] + m_Entries[sa + 1u].Position[axis];
                const float cb = m_Entries[sb].Position[axis] + m_Entries[sb + 1u].Position[axis];
                return ca < cb;
            });

        const std::uint32_t leftIdx = self(self, begin, mid);
        const std::uint32_t rightIdx = self(self, mid, end);
        m_BVHNodes[nodeIdx].LeftOrFirst = leftIdx;
        m_BVHNodes[nodeIdx].RightChild = rightIdx;
        m_BVHNodes[nodeIdx].Count = 0u;
        return nodeIdx;
    };

    (void)buildNode(buildNode, 0u, static_cast<std::uint32_t>(segCount));
}

SplineFrameSample SplineArcLengthTable::InterpolatePair(std::size_t i0,
                                                      std::size_t i1,
                                                      float alpha,
                                                      float distance) const {
    const auto& a = m_Entries[i0];
    const auto& b = m_Entries[i1];
    const float t = std::clamp(alpha, 0.0f, 1.0f);
    const float omt = 1.0f - t;

    const Vec3 pos = Add(Mul(MakeVec3(a.Position), omt), Mul(MakeVec3(b.Position), t));
    const Vec3 tan = SafeNormalize(Add(Mul(MakeVec3(a.Tangent), omt), Mul(MakeVec3(b.Tangent), t)), MakeVec3(a.Tangent));
    Vec3 up = SafeNormalize(Add(Mul(MakeVec3(a.Up), omt), Mul(MakeVec3(b.Up), t)), MakeVec3(a.Up));
    const Vec3 right = SafeNormalize(Cross(tan, up), MakeVec3(a.Right));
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
    out.HeightScale = a.HeightScale * omt + b.HeightScale * t;
    for (std::size_t attr = 0u; attr < kSplineMaxCustomAttributes; ++attr) {
        out.CustomAttributes[attr] = a.CustomAttributes[attr] * omt + b.CustomAttributes[attr] * t;
    }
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

    auto evalSegment = [&](std::size_t i) {
        const Vec3 a = MakeVec3(m_Entries[i].Position);
        const Vec3 b = MakeVec3(m_Entries[i + 1u].Position);
        const Vec3 ab = Sub(b, a);
        const float lenSq = LengthSq(ab);
        const float alpha = (lenSq > 1e-8f) ? std::clamp(Dot(Sub(q, a), ab) / lenSq, 0.0f, 1.0f) : 0.0f;
        const Vec3 proj = Add(a, Mul(ab, alpha));
        const float dSq = LengthSq(Sub(q, proj));
        if (dSq < bestDistSq) {
            bestDistSq = dSq;
            bestI0 = i;
            bestI1 = i + 1u;
            bestAlpha = alpha;
        }
    };

    if (!m_BVHNodes.empty()) {
        std::uint32_t stack[64]{};
        std::uint32_t sp = 0u;
        stack[sp++] = 0u;
        while (sp > 0u) {
            const SegmentBVHNode& node = m_BVHNodes[stack[--sp]];
            if (PointAABBDistSq(q, node.Min, node.Max) >= bestDistSq) continue;
            if (node.Count > 0u) {
                for (std::uint32_t k = 0u; k < node.Count; ++k) {
                    evalSegment(m_BVHSegIndices[node.LeftOrFirst + k]);
                }
            } else if (sp + 2u <= 64u) {
                const std::uint32_t lIdx = node.LeftOrFirst;
                const std::uint32_t rIdx = node.RightChild;
                const float dL = PointAABBDistSq(q, m_BVHNodes[lIdx].Min, m_BVHNodes[lIdx].Max);
                const float dR = PointAABBDistSq(q, m_BVHNodes[rIdx].Min, m_BVHNodes[rIdx].Max);
                if (dL < dR) {
                    if (dR < bestDistSq) stack[sp++] = rIdx;
                    if (dL < bestDistSq) stack[sp++] = lIdx;
                } else {
                    if (dL < bestDistSq) stack[sp++] = lIdx;
                    if (dR < bestDistSq) stack[sp++] = rIdx;
                }
            }
        }
    } else {
        for (std::size_t i = 0; i + 1u < m_Entries.size(); ++i) {
            evalSegment(i);
        }
    }

    const float dist = m_Entries[bestI0].Distance * (1.0f - bestAlpha) + m_Entries[bestI1].Distance * bestAlpha;
    return InterpolatePair(bestI0, bestI1, bestAlpha, dist);
}

void SplineArcLengthTable::ComputeBounds(float outMin3[3], float outMax3[3]) const {
    if (!outMin3 || !outMax3) return;
    if (!m_HasCachedBounds) {
        std::fill(outMin3, outMin3 + 3, 0.0f);
        std::fill(outMax3, outMax3 + 3, 0.0f);
        return;
    }
    std::copy(m_CachedBoundsMin, m_CachedBoundsMin + 3, outMin3);
    std::copy(m_CachedBoundsMax, m_CachedBoundsMax + 3, outMax3);
}

void SplineArcLengthTable::FrameToQuaternionWxyz(const float right3[3],
                                                 const float up3[3],
                                                 const float tangent3[3],
                                                 float outQuatWxyz4[4],
                                                 SplineForwardAxis forwardAxis) {
    // Frame entries satisfy Right x Up = -Tangent, so (Right, Up, -Tangent) is strictly right-handed (det = +1).
    const Vec3 T = SafeNormalize(MakeVec3(tangent3), Vec3{0.0f, 0.0f, -1.0f});
    const Vec3 rawR = MakeVec3(right3);
    const Vec3 R = SafeNormalize(
        Sub(rawR, Mul(T, Dot(rawR, T))),
        SafeNormalize(Cross(T, MakeVec3(up3)), Vec3{1.0f, 0.0f, 0.0f}));
    const Vec3 U = SafeNormalize(Cross(R, T), Vec3{0.0f, 1.0f, 0.0f});
    const Vec3 negT = Mul(T, -1.0f);
    const Vec3 negR = Mul(R, -1.0f);
    const Vec3 negU = Mul(U, -1.0f);

    Vec3 cX = R, cY = U, cZ = negT;
    switch (forwardAxis) {
    case SplineForwardAxis::PosZ: cX = negR; cY = U;    cZ = T;    break;
    case SplineForwardAxis::PosX: cX = T;    cY = U;    cZ = R;    break;
    case SplineForwardAxis::NegX: cX = negT; cY = U;    cZ = negR; break;
    case SplineForwardAxis::PosY: cX = R;    cY = T;    cZ = U;    break;
    case SplineForwardAxis::NegY: cX = R;    cY = negT; cZ = negU; break;
    case SplineForwardAxis::NegZ:
    default:                      cX = R;    cY = U;    cZ = negT; break;
    }

    const float m00 = cX.x, m01 = cY.x, m02 = cZ.x;
    const float m10 = cX.y, m11 = cY.y, m12 = cZ.y;
    const float m20 = cX.z, m21 = cY.z, m22 = cZ.z;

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

std::vector<Kite::SDK::Transform> SplineArcLengthTable::SampleScatterTransforms(
    float spacing,
    float lateralOffset,
    bool alignToTangent,
    SplineForwardAxis forwardAxis) const {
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
            FrameToQuaternionWxyz(sample.Right, sample.Up, sample.Tangent, xf.Rotation, forwardAxis);
        } else {
            xf.Rotation[0] = 1.0f;
        }
        xf.Scale[0] = xf.Scale[1] = xf.Scale[2] = 1.0f;
        result.push_back(xf);
    }
    return result;
}

void AutoComputeKnotTangents(NativeSpline& spline) {
    auto& pts = spline.ControlPoints;
    const std::size_t n = pts.size();
    if (n < 2u) return;

    const bool isBezier = (spline.Mode == SplineInterpolationMode::CubicBezier);
    const float modeScale = isBezier ? (1.0f / 3.0f) : 1.0f;
    const float tensionScale = 1.0f - std::clamp(spline.Tension, 0.0f, 1.0f);

    for (std::size_t i = 0u; i < n; ++i) {
        auto& cp = pts[i];
        if (cp.TangentMode != SplineKnotTangentMode::Auto) continue;

        const Vec3 curr = MakeVec3(cp.Position);
        const Vec3 prev = (!spline.ClosedLoop && i == 0u)
            ? Sub(Mul(curr, 2.0f), MakeVec3(pts[1].Position))
            : MakeVec3(GetWrappedPoint(pts, static_cast<std::ptrdiff_t>(i) - 1, spline.ClosedLoop).Position);
        const Vec3 next = (!spline.ClosedLoop && i + 1u == n)
            ? Sub(Mul(curr, 2.0f), MakeVec3(pts[n - 2u].Position))
            : MakeVec3(GetWrappedPoint(pts, static_cast<std::ptrdiff_t>(i) + 1, spline.ClosedLoop).Position);

        const float dt0 = std::sqrt(std::max(Length(Sub(curr, prev)), 1e-4f));
        const float dt1 = std::sqrt(std::max(Length(Sub(next, curr)), 1e-4f));
        const Vec3 deriv = Add(Sub(Mul(Sub(curr, prev), 1.0f / dt0),
                                   Mul(Sub(next, prev), 1.0f / (dt0 + dt1))),
                               Mul(Sub(next, curr), 1.0f / dt1));

        const Vec3 tanIn = Mul(deriv, -dt0 * tensionScale * modeScale);
        const Vec3 tanOut = Mul(deriv, dt1 * tensionScale * modeScale);
        StoreVec3Array(tanIn, cp.TangentIn);
        StoreVec3Array(tanOut, cp.TangentOut);
    }
}

void EnforceKnotTangentConstraint(SplineControlPoint& cp, bool editedOutTangent) {
    switch (cp.TangentMode) {
    case SplineKnotTangentMode::Linear:
        cp.TangentIn = {0.0f, 0.0f, 0.0f};
        cp.TangentOut = {0.0f, 0.0f, 0.0f};
        break;
    case SplineKnotTangentMode::Mirrored:
        if (editedOutTangent) {
            cp.TangentIn = {-cp.TangentOut[0], -cp.TangentOut[1], -cp.TangentOut[2]};
        } else {
            cp.TangentOut = {-cp.TangentIn[0], -cp.TangentIn[1], -cp.TangentIn[2]};
        }
        break;
    case SplineKnotTangentMode::Aligned: {
        const Vec3 primary = MakeVec3(editedOutTangent ? cp.TangentOut : cp.TangentIn);
        const float pLen = Length(primary);
        if (pLen > 1e-5f) {
            const Vec3 oppDir = Mul(primary, -1.0f / pLen);
            const Vec3 secondary = MakeVec3(editedOutTangent ? cp.TangentIn : cp.TangentOut);
            const float sLen = Length(secondary);
            const Vec3 updated = Mul(oppDir, sLen > 1e-5f ? sLen : pLen);
            if (editedOutTangent) StoreVec3Array(updated, cp.TangentIn);
            else StoreVec3Array(updated, cp.TangentOut);
        }
        break;
    }
    case SplineKnotTangentMode::Auto:
    case SplineKnotTangentMode::Free:
    default:
        break;
    }
}

bool InsertPointOnSegment(NativeSpline& spline, float localDistance, std::uint32_t* outInsertedIndex) {
    if (!spline.Valid() || spline.ControlPoints.size() >= 4096u) return false;

    SplineArcLengthTable table;
    table.BuildLocal(spline, 16u);
    if (table.Entries().size() < 2u || table.TotalLength() <= 1e-5f) return false;

    const float clampedDist = spline.ClosedLoop
        ? std::fmod(std::max(0.0f, localDistance), table.TotalLength())
        : std::clamp(localDistance, 0.0f, table.TotalLength());
    const SplineFrameSample sample = table.SampleAtDistance(clampedDist);

    const std::size_t nPts = spline.ControlPoints.size();
    const std::size_t segCount = spline.ClosedLoop ? nPts : (nPts - 1u);
    const float globalU = sample.Param * static_cast<float>(segCount);
    const std::size_t segIdx = std::min<std::size_t>(
        static_cast<std::size_t>(std::floor(globalU)), segCount - 1u);
    const float u = std::clamp(globalU - static_cast<float>(segIdx), 0.001f, 0.999f);
    const std::size_t nextIdx = (segIdx + 1u) % nPts;

    auto& cp0 = spline.ControlPoints[segIdx];
    auto& cp1 = spline.ControlPoints[nextIdx];

    SplineControlPoint midCp{};
    StoreVec3Array(MakeVec3(sample.Position), midCp.Position);
    midCp.Width = sample.Width;
    midCp.RollDeg = sample.RollDeg;
    midCp.HeightScale = sample.HeightScale;
    midCp.CustomAttributes = sample.CustomAttributes;
    midCp.MaterialSlot = cp0.MaterialSlot;
    midCp.SurfaceTagId = sample.SurfaceTagId;

    const Kite::SDK::Transform idXf{{0,0,0},{1,0,0,0},{1,1,1}};
    if (spline.Mode == SplineInterpolationMode::CubicBezier) {
        const Vec3 p0 = MakeVec3(cp0.Position);
        const Vec3 p1 = MakeVec3(cp1.Position);
        const Vec3 c1 = Add(p0, MakeVec3(cp0.TangentOut));
        const Vec3 c2 = Add(p1, MakeVec3(cp1.TangentIn));
        const Vec3 q0 = Add(Mul(p0, 1.0f - u), Mul(c1, u));
        const Vec3 q1 = Add(Mul(c1, 1.0f - u), Mul(c2, u));
        const Vec3 q2 = Add(Mul(c2, 1.0f - u), Mul(p1, u));
        const Vec3 r0 = Add(Mul(q0, 1.0f - u), Mul(q1, u));
        const Vec3 r1 = Add(Mul(q1, 1.0f - u), Mul(q2, u));
        const Vec3 mid = Add(Mul(r0, 1.0f - u), Mul(r1, u));
        StoreVec3Array(mid, midCp.Position);
        StoreVec3Array(Sub(q0, p0), cp0.TangentOut);
        StoreVec3Array(Sub(q2, p1), cp1.TangentIn);
        StoreVec3Array(Sub(r0, mid), midCp.TangentIn);
        StoreVec3Array(Sub(r1, mid), midCp.TangentOut);
        if (cp0.TangentMode == SplineKnotTangentMode::Mirrored) cp0.TangentMode = SplineKnotTangentMode::Aligned;
        if (cp1.TangentMode == SplineKnotTangentMode::Mirrored) cp1.TangentMode = SplineKnotTangentMode::Aligned;
        midCp.TangentMode = SplineKnotTangentMode::Aligned;
    } else if (spline.Mode == SplineInterpolationMode::Hermite) {
        Vec3 exactPos{}, exactDeriv{};
        EvaluateSegment(spline, idXf, segIdx, u, exactPos, exactDeriv);
        StoreVec3Array(exactPos, midCp.Position);
        StoreVec3Array(Mul(MakeVec3(cp0.TangentOut), u), cp0.TangentOut);
        StoreVec3Array(Mul(MakeVec3(cp1.TangentIn), 1.0f - u), cp1.TangentIn);
        StoreVec3Array(Mul(exactDeriv, -u), midCp.TangentIn);
        StoreVec3Array(Mul(exactDeriv, 1.0f - u), midCp.TangentOut);
        if (cp0.TangentMode == SplineKnotTangentMode::Mirrored) cp0.TangentMode = SplineKnotTangentMode::Aligned;
        if (cp1.TangentMode == SplineKnotTangentMode::Mirrored) cp1.TangentMode = SplineKnotTangentMode::Aligned;
        midCp.TangentMode = SplineKnotTangentMode::Aligned;
    } else {
        midCp.TangentMode = SplineKnotTangentMode::Auto;
    }

    const std::size_t insertPos = segIdx + 1u;
    spline.ControlPoints.insert(spline.ControlPoints.begin() + static_cast<std::ptrdiff_t>(insertPos), midCp);
    if (spline.Mode == SplineInterpolationMode::Linear || spline.Mode == SplineInterpolationMode::CatmullRom) {
        AutoComputeKnotTangents(spline);
    }
    spline.GeometryDirty = true;
    if (outInsertedIndex) *outInsertedIndex = static_cast<std::uint32_t>(insertPos);
    return true;
}

void ReverseSpline(NativeSpline& spline) {
    std::reverse(spline.ControlPoints.begin(), spline.ControlPoints.end());
    for (auto& cp : spline.ControlPoints) {
        std::swap(cp.TangentIn, cp.TangentOut);
        cp.RollDeg = -cp.RollDeg;
    }
    spline.GeometryDirty = true;
}

bool ResampleUniform(NativeSpline& spline, float spacingMeters) {
    if (!spline.Valid() || !std::isfinite(spacingMeters) || spacingMeters < 0.1f) return false;
    SplineArcLengthTable table;
    table.BuildLocal(spline, 16u);
    const float totalLen = table.TotalLength();
    if (totalLen <= 1e-4f) return false;

    const std::size_t minPts = spline.ClosedLoop ? 3u : 2u;
    std::size_t count = static_cast<std::size_t>(std::round(totalLen / spacingMeters)) + (spline.ClosedLoop ? 0u : 1u);
    count = std::clamp<std::size_t>(count, minPts, 4096u);

    std::vector<SplineControlPoint> resampled;
    resampled.reserve(count);
    for (std::size_t i = 0u; i < count; ++i) {
        const float d = spline.ClosedLoop
            ? (static_cast<float>(i) / static_cast<float>(count)) * totalLen
            : (i + 1u == count ? totalLen : (static_cast<float>(i) / static_cast<float>(count - 1u)) * totalLen);
        const SplineFrameSample s = table.SampleAtDistance(d);
        SplineControlPoint cp{};
        StoreVec3Array(MakeVec3(s.Position), cp.Position);
        cp.Width = s.Width;
        cp.RollDeg = s.RollDeg;
        cp.HeightScale = s.HeightScale;
        cp.CustomAttributes = s.CustomAttributes;
        cp.SurfaceTagId = s.SurfaceTagId;
        cp.TangentMode = SplineKnotTangentMode::Auto;
        resampled.push_back(cp);
    }
    spline.ControlPoints = std::move(resampled);
    AutoComputeKnotTangents(spline);
    spline.GeometryDirty = true;
    return true;
}

bool SimplifyRDP(NativeSpline& spline, float epsilonMeters) {
    if (!spline.Valid() || !std::isfinite(epsilonMeters) || epsilonMeters <= 0.0f) return false;
    const std::size_t n = spline.ControlPoints.size();
    const std::size_t minKeep = spline.ClosedLoop ? 3u : 2u;
    if (n <= minKeep) return true;

    std::vector<std::uint8_t> keep(n, 0u);
    keep.front() = 1u;
    keep.back() = 1u;
    const float epsSq = epsilonMeters * epsilonMeters;
    RDPRecurse(spline.ControlPoints, 0u, n - 1u, epsSq, keep);

    std::vector<SplineControlPoint> kept;
    kept.reserve(n);
    for (std::size_t i = 0u; i < n; ++i) {
        if (keep[i]) kept.push_back(spline.ControlPoints[i]);
    }
    if (kept.size() < minKeep) return false;
    spline.ControlPoints = std::move(kept);
    AutoComputeKnotTangents(spline);
    spline.GeometryDirty = true;
    return true;
}

bool SmoothPositions(NativeSpline& spline, std::uint32_t iterations, float factor) {
    if (!spline.Valid() || iterations == 0u || !std::isfinite(factor)) return false;
    const float alpha = std::clamp(factor, 0.0f, 1.0f);
    const std::size_t n = spline.ControlPoints.size();
    if (n < 3u) return true;

    std::vector<std::array<float, 3>> nextPos(n);
    for (std::uint32_t it = 0u; it < iterations; ++it) {
        for (std::size_t i = 0u; i < n; ++i) {
            nextPos[i] = spline.ControlPoints[i].Position;
            if (!spline.ClosedLoop && (i == 0u || i + 1u == n)) continue;
            const Vec3 pPrev = MakeVec3(spline.ControlPoints[(i + n - 1u) % n].Position);
            const Vec3 pCurr = MakeVec3(spline.ControlPoints[i].Position);
            const Vec3 pNext = MakeVec3(spline.ControlPoints[(i + 1u) % n].Position);
            const Vec3 avg = Mul(Add(pPrev, pNext), 0.5f);
            StoreVec3Array(Add(Mul(pCurr, 1.0f - alpha), Mul(avg, alpha)), nextPos[i]);
        }
        for (std::size_t i = 0u; i < n; ++i) {
            spline.ControlPoints[i].Position = nextPos[i];
        }
    }
    AutoComputeKnotTangents(spline);
    spline.GeometryDirty = true;
    return true;
}

} // namespace KiteSpline
