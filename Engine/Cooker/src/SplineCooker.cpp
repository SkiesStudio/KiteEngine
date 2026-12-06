#include <Kite/SplineCooker.hpp>
#include <Kite/TerrainCooker.hpp>

#include <Kite/DerivedCacheStore.hpp>
#include <Kite/PhysicsShapeSerializer.hpp>

#include <algorithm>
#include <cmath>
#include <locale>
#include <sstream>

namespace Kite {

    namespace {

        constexpr float kPi = 3.14159265358979323846f;
        constexpr float kDegToRad = kPi / 180.0f;

        bool IsFinite3(const std::array<float, 3>& v) noexcept {
            return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) &&
                   std::abs(v[0]) <= 1000000.0f && std::abs(v[1]) <= 1000000.0f && std::abs(v[2]) <= 1000000.0f;
        }

        glm::vec3 ToVec3(const std::array<float, 3>& a) noexcept {
            return glm::vec3{ a[0], a[1], a[2] };
        }

        glm::vec3 SafeNorm(const glm::vec3& v, const glm::vec3& fallback) noexcept {
            const float len = glm::length(v);
            return (std::isfinite(len) && len > 1e-6f) ? (v / len) : fallback;
        }

        glm::vec3 RotateAround(const glm::vec3& v, const glm::vec3& axisUnit, float rad) noexcept {
            if (std::abs(rad) < 1e-7f) return v;
            const float c = std::cos(rad);
            const float s = std::sin(rad);
            return v * c + glm::cross(axisUnit, v) * s + axisUnit * (glm::dot(axisUnit, v) * (1.0f - c));
        }

        glm::vec3 Transport(const glm::vec3& vec, const glm::vec3& fromT, const glm::vec3& toT) noexcept {
            const float cosTheta = std::clamp(glm::dot(fromT, toT), -1.0f, 1.0f);
            if (cosTheta > 0.99999f) {
                return SafeNorm(vec - toT * glm::dot(vec, toT), vec);
            }
            const glm::vec3 axis = glm::cross(fromT, toT);
            const float sinLen = glm::length(axis);
            if (sinLen > 1e-6f) {
                const glm::vec3 rotated = RotateAround(vec, axis / sinLen, std::acos(cosTheta));
                return SafeNorm(rotated - toT * glm::dot(rotated, toT), rotated);
            }
            glm::vec3 ortho = glm::cross(fromT, glm::vec3{ 0.0f, 1.0f, 0.0f });
            if (glm::dot(ortho, ortho) < 1e-6f) ortho = glm::cross(fromT, glm::vec3{ 1.0f, 0.0f, 0.0f });
            return RotateAround(vec, SafeNorm(ortho, glm::vec3{ 1.0f, 0.0f, 0.0f }), kPi);
        }

        const CookedSplineControlPoint& WrappedCP(const std::vector<CookedSplineControlPoint>& pts,
                                                  std::ptrdiff_t idx,
                                                  bool closed) noexcept {
            const std::ptrdiff_t n = static_cast<std::ptrdiff_t>(pts.size());
            if (closed) {
                std::ptrdiff_t m = idx % n;
                if (m < 0) m += n;
                return pts[static_cast<size_t>(m)];
            }
            if (idx < 0) return pts[0];
            if (idx >= n) return pts[static_cast<size_t>(n - 1)];
            return pts[static_cast<size_t>(idx)];
        }

        void EvalSegmentLocal(const ParsedPassiveSpline& spline,
                              size_t segIdx,
                              float u,
                              glm::vec3& outPos,
                              glm::vec3& outDeriv) noexcept {
            const auto& pts = spline.ControlPoints;
            const size_t n = pts.size();
            const size_t i0 = segIdx;
            const size_t i1 = (segIdx + 1u) % n;
            const glm::vec3 p1 = ToVec3(pts[i0].Position);
            const glm::vec3 p2 = ToVec3(pts[i1].Position);

            switch (spline.Mode) {
                case CookedSplineInterpolationMode::Linear: {
                    outPos = p1 * (1.0f - u) + p2 * u;
                    outDeriv = p2 - p1;
                    break;
                }
                case CookedSplineInterpolationMode::CatmullRom: {
                    const glm::vec3 p0 = (!spline.ClosedLoop && segIdx == 0u)
                        ? (p1 * 2.0f - p2)
                        : ToVec3(WrappedCP(pts, static_cast<std::ptrdiff_t>(segIdx) - 1, spline.ClosedLoop).Position);
                    const glm::vec3 p3 = (!spline.ClosedLoop && segIdx + 2u >= n)
                        ? (p2 * 2.0f - p1)
                        : ToVec3(WrappedCP(pts, static_cast<std::ptrdiff_t>(segIdx) + 2, spline.ClosedLoop).Position);
                    const float dt01 = std::max(1e-3f, std::sqrt(std::max(1e-4f, glm::length(p1 - p0))));
                    const float dt12 = std::max(1e-3f, std::sqrt(std::max(1e-4f, glm::length(p2 - p1))));
                    const float dt23 = std::max(1e-3f, std::sqrt(std::max(1e-4f, glm::length(p3 - p2))));
                    const float tScale = std::clamp(1.0f - spline.Tension, 0.0f, 1.0f);
                    const glm::vec3 m0 = ((p1 - p0) / dt01 - (p2 - p0) / (dt01 + dt12) + (p2 - p1) / dt12) * (dt12 * tScale);
                    const glm::vec3 m1 = ((p2 - p1) / dt12 - (p3 - p1) / (dt12 + dt23) + (p3 - p2) / dt23) * (dt12 * tScale);
                    const float u2 = u * u;
                    const float u3 = u2 * u;
                    const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
                    const float h10 = u3 - 2.0f * u2 + u;
                    const float h01 = -2.0f * u3 + 3.0f * u2;
                    const float h11 = u3 - u2;
                    outPos = p1 * h00 + m0 * h10 + p2 * h01 + m1 * h11;
                    outDeriv = p1 * (6.0f * u2 - 6.0f * u) + m0 * (3.0f * u2 - 4.0f * u + 1.0f) +
                               p2 * (-6.0f * u2 + 6.0f * u) + m1 * (3.0f * u2 - 2.0f * u);
                    break;
                }
                case CookedSplineInterpolationMode::CubicBezier: {
                    const glm::vec3 c1 = p1 + ToVec3(pts[i0].TangentOut);
                    const glm::vec3 c2 = p2 + ToVec3(pts[i1].TangentIn);
                    const float omt = 1.0f - u;
                    const float omt2 = omt * omt;
                    const float u2 = u * u;
                    outPos = p1 * (omt2 * omt) + c1 * (3.0f * omt2 * u) + c2 * (3.0f * omt * u2) + p2 * (u2 * u);
                    outDeriv = (c1 - p1) * (3.0f * omt2) + (c2 - c1) * (6.0f * omt * u) + (p2 - c2) * (3.0f * u2);
                    break;
                }
                case CookedSplineInterpolationMode::Hermite: {
                    if (pts[i0].TangentMode == 1u && pts[i1].TangentMode == 1u) {
                        outPos = p1 * (1.0f - u) + p2 * u;
                        outDeriv = p2 - p1;
                        break;
                    }
                    const glm::vec3 m0 = ToVec3(pts[i0].TangentOut);
                    const glm::vec3 m1 = -ToVec3(pts[i1].TangentIn);
                    const float u2 = u * u;
                    const float u3 = u2 * u;
                    const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
                    const float h10 = u3 - 2.0f * u2 + u;
                    const float h01 = -2.0f * u3 + 3.0f * u2;
                    const float h11 = u3 - u2;
                    outPos = p1 * h00 + m0 * h10 + p2 * h01 + m1 * h11;
                    outDeriv = p1 * (6.0f * u2 - 6.0f * u) + m0 * (3.0f * u2 - 4.0f * u + 1.0f) +
                               p2 * (-6.0f * u2 + 6.0f * u) + m1 * (3.0f * u2 - 2.0f * u);
                    break;
                }
            }
        }

        double Cross2XZ(const glm::vec2& a, const glm::vec2& b) noexcept {
            return static_cast<double>(a.x) * b.y - static_cast<double>(a.y) * b.x;
        }

        bool SegmentsIntersectXZ(const glm::vec2& p, const glm::vec2& p2,
                                 const glm::vec2& q, const glm::vec2& q2,
                                 double& outT, double& outU) noexcept {
            const glm::vec2 r = p2 - p;
            const glm::vec2 s = q2 - q;
            const double denom = Cross2XZ(r, s);
            const glm::vec2 qp = q - p;
            if (std::abs(denom) < 1e-8) {
                return false;
            }
            outT = Cross2XZ(qp, s) / denom;
            outU = Cross2XZ(qp, r) / denom;
            return outT > 1e-4 && outT < (1.0 - 1e-4) && outU > 1e-4 && outU < (1.0 - 1e-4);
        }

    } // namespace

    bool SplineCooker::ParsePassiveSplinePayload(std::string_view payloadText, ParsedPassiveSpline& out) {
        out = {};
        std::istringstream in{std::string(payloadText)};
        in.imbue(std::locale::classic());
        std::string tag;
        if (!(in >> tag)) return false;

        if (tag == "spline-native-v1") {
            out.IsLegacyV1 = true;
            out.Mode = CookedSplineInterpolationMode::Linear;
            out.ClosedLoop = false;
            size_t count = 0u;
            if (!(in >> out.Width >> out.Step >> count) || count < 2u || count > 4096u ||
                !std::isfinite(out.Width) || out.Width <= 0.0f) {
                return false;
            }
            out.ControlPoints.resize(count);
            for (size_t i = 0u; i < count; ++i) {
                auto& cp = out.ControlPoints[i];
                if (!(in >> cp.Position[0] >> cp.Position[1] >> cp.Position[2]) || !IsFinite3(cp.Position)) {
                    return false;
                }
                cp.Width = out.Width;
            }
            in >> std::ws;
            return in.eof();
        }

        const bool isV2 = (tag == "spline-native-v2");
        const bool isV3 = (tag == "spline-native-v3");
        if (!isV2 && !isV3) {
            return false;
        }

        uint32_t modeU32 = 1u, closedU32 = 0u, extrudeU32 = 1u, profileKindU32 = 0u;
        uint32_t colliderU32 = 1u, navRoadU32 = 1u;
        uint32_t forwardAxisU32 = 0u, startCapU32 = 0u, endCapU32 = 0u;
        uint32_t deformAxisU32 = 0u, deformScaleWidthU32 = 0u;
        float chunkLen = 64.0f, creaseAngle = 35.0f;
        float defLat = 0.0f, defVert = 0.0f, defR0 = 0.0f, defR1 = 1.0f;
        std::string matTok, defTok, defMatTok, defStartCapTok, defEndCapTok;
        size_t matSlotCount = 0u, attrCount = 0u, cpCount = 0u, profCount = 0u;

        if (isV2) {
            if (!(in >> out.Width >> out.Step >> modeU32 >> closedU32 >> extrudeU32 >>
                  profileKindU32 >> out.CurvatureTolerance >> out.UVTileLength >>
                  matTok >> colliderU32 >> navRoadU32 >> defTok >>
                  out.DeformerSpacing >> out.DefaultSurfaceTagId >> cpCount >> profCount)) {
                return false;
            }
        } else {
            if (!(in >> out.Width >> out.Step >> modeU32 >> closedU32 >> extrudeU32 >>
                  profileKindU32 >> out.CurvatureTolerance >> out.UVTileLength >>
                  matTok >> colliderU32 >> navRoadU32 >> defTok >>
                  out.DeformerSpacing >> out.DefaultSurfaceTagId >>
                  forwardAxisU32 >> out.Tension >> chunkLen >> creaseAngle >>
                  startCapU32 >> endCapU32 >> deformAxisU32 >> deformScaleWidthU32 >>
                  defLat >> defVert >> defR0 >> defR1 >>
                  defMatTok >> defStartCapTok >> defEndCapTok >>
                  matSlotCount >> attrCount >> cpCount >> profCount)) {
                return false;
            }
            if (forwardAxisU32 > 5u || deformAxisU32 > 4u ||
                !std::isfinite(out.Tension) || out.Tension < 0.0f || out.Tension > 1.0f ||
                matSlotCount > 32u || attrCount > 8u) {
                return false;
            }
            if (!TerrainCooker::DecodeHexToken(defMatTok, out.DeformerMaterialPath) ||
                !TerrainCooker::DecodeHexToken(defStartCapTok, out.DeformerStartCapMeshPath) ||
                !TerrainCooker::DecodeHexToken(defEndCapTok, out.DeformerEndCapMeshPath)) {
                return false;
            }
        }

        if (modeU32 > static_cast<uint32_t>(CookedSplineInterpolationMode::Hermite) ||
            profileKindU32 > 3u || cpCount < 2u || cpCount > 4096u || profCount > 256u ||
            !std::isfinite(out.Width) || out.Width <= 0.0f ||
            !std::isfinite(out.Step) || out.Step < 0.001f) {
            return false;
        }
        if (!TerrainCooker::DecodeHexToken(matTok, out.MaterialPath) ||
            !TerrainCooker::DecodeHexToken(defTok, out.DeformerMeshPath)) {
            return false;
        }

        out.Mode = static_cast<CookedSplineInterpolationMode>(modeU32);
        out.ClosedLoop = (closedU32 != 0u);
        out.EnableExtrusion = (extrudeU32 != 0u);
        out.ProfileKind = profileKindU32;
        out.GenerateCollider = (colliderU32 != 0u);
        out.ExportNavRoad = (navRoadU32 != 0u);

        if (isV3) {
            out.MaterialSlots.resize(matSlotCount);
            for (size_t m = 0u; m < matSlotCount; ++m) {
                std::string tok;
                if (!(in >> tok) || !TerrainCooker::DecodeHexToken(tok, out.MaterialSlots[m])) {
                    return false;
                }
            }
            for (size_t a = 0u; a < attrCount; ++a) {
                std::string tok, attrName;
                if (!(in >> tok) || !TerrainCooker::DecodeHexToken(tok, attrName)) {
                    return false;
                }
            }
        }

        out.ControlPoints.resize(cpCount);
        for (auto& cp : out.ControlPoints) {
            if (!(in >> cp.Position[0] >> cp.Position[1] >> cp.Position[2] >>
                  cp.TangentIn[0] >> cp.TangentIn[1] >> cp.TangentIn[2] >>
                  cp.TangentOut[0] >> cp.TangentOut[1] >> cp.TangentOut[2] >>
                  cp.Width >> cp.RollDeg >> cp.MaterialSlot >> cp.SurfaceTagId)) {
                return false;
            }
            if (isV3) {
                if (!(in >> cp.TangentMode >> cp.HeightScale) || cp.TangentMode > 4u ||
                    !std::isfinite(cp.HeightScale) || cp.HeightScale <= 0.0f) {
                    return false;
                }
                for (size_t a = 0u; a < attrCount; ++a) {
                    float attrVal = 0.0f;
                    if (!(in >> attrVal) || !std::isfinite(attrVal)) {
                        return false;
                    }
                }
            } else {
                cp.TangentMode = (out.Mode == CookedSplineInterpolationMode::CubicBezier ||
                                  out.Mode == CookedSplineInterpolationMode::Hermite) ? 4u : 0u;
                cp.HeightScale = 1.0f;
            }
            if (!IsFinite3(cp.Position) || !IsFinite3(cp.TangentIn) || !IsFinite3(cp.TangentOut) ||
                !std::isfinite(cp.Width) || cp.Width <= 0.0f || !std::isfinite(cp.RollDeg)) {
                return false;
            }
        }

        out.CustomProfile.resize(profCount);
        for (auto& pv : out.CustomProfile) {
            if (!(in >> pv.OffsetX >> pv.OffsetY >> pv.U >> pv.MaterialSlot) ||
                !std::isfinite(pv.OffsetX) || !std::isfinite(pv.OffsetY) || !std::isfinite(pv.U)) {
                return false;
            }
        }

        in >> std::ws;
        return in.eof();
    }

    bool SplineCooker::ParsePassiveJunctionPayload(std::string_view payloadText, ParsedPassiveJunction& out) {
        out = {};
        std::istringstream in{std::string(payloadText)};
        in.imbue(std::locale::classic());
        std::string tag;
        if (!(in >> tag) || tag != "junction-native-v1") return false;
        uint32_t topo = 0u, genCol = 1u, navRoad = 1u, armCount = 0u;
        std::string matTok, tagTok;
        if (!(in >> topo >> out.FilletRadius >> out.InnerIslandRadius >> out.DefaultWidth >>
              genCol >> navRoad >> matTok >> tagTok >> armCount) ||
            topo > 3u || armCount > 8u ||
            !TerrainCooker::DecodeHexToken(matTok, out.MaterialPath) ||
            !TerrainCooker::DecodeHexToken(tagTok, out.SurfaceTag)) {
            return false;
        }
        out.Topology = static_cast<uint8_t>(topo);
        out.GenerateCollider = (genCol != 0u);
        out.ExportNavRoad = (navRoad != 0u);
        out.ArmFallbackAnglesDeg.resize(armCount);
        out.ArmWidths.resize(armCount);
        for (uint32_t i = 0u; i < armCount; ++i) {
            uint64_t uuidSkip = 0u;
            uint32_t attachSkip = 0u, crossSkip = 0u;
            float rollSkip = 0.0f;
            if (!(in >> uuidSkip >> attachSkip >> out.ArmWidths[i] >> out.ArmFallbackAnglesDeg[i] >> rollSkip >> crossSkip)) {
                return false;
            }
        }
        return true;
    }

    bool SplineCooker::ParsePassiveScatterPayload(std::string_view payloadText, ParsedPassiveScatter& out) {
        out = {};
        std::istringstream in{std::string(payloadText)};
        in.imbue(std::locale::classic());
        std::string tag;
        if (!(in >> tag) || tag != "spline-scatter-v1") return false;
        uint64_t uuidSkip = 0u;
        uint32_t modeSkip = 0u, seedSkip = 0u, maxSkip = 0u, alignSkip = 0u, snapSkip = 0u, visU32 = 1u;
        float fSkip = 0.0f;
        std::string meshTok, matTok;
        if (!(in >> uuidSkip >> modeSkip >> fSkip >> fSkip >> seedSkip >> maxSkip >>
              fSkip >> fSkip >> fSkip >> fSkip >> fSkip >> fSkip >> fSkip >>
              alignSkip >> snapSkip >> visU32 >> fSkip >> meshTok >> matTok) ||
            !TerrainCooker::DecodeHexToken(meshTok, out.MeshPath) ||
            !TerrainCooker::DecodeHexToken(matTok, out.MaterialPath)) {
            return false;
        }
        out.Visible = (visU32 != 0u);
        return true;
    }

    void SplineCooker::BuildJunctionNavTriangles(const ParsedPassiveJunction& junction,
                                                 std::vector<glm::vec3>& outVertices,
                                                 std::vector<uint32_t>& outIndices) {
        outVertices.clear();
        outIndices.clear();
        float maxW = std::max(0.5f, junction.DefaultWidth);
        for (float aw : junction.ArmWidths) maxW = std::max(maxW, aw);
        const float outerR = (junction.Topology == 3u)
            ? std::max(junction.InnerIslandRadius + maxW, maxW * 0.9f + junction.FilletRadius) + maxW * 0.45f
            : std::max(maxW * 0.65f + junction.FilletRadius, 3.0f) + maxW * 0.45f;
        const float innerR = (junction.Topology == 3u)
            ? std::clamp(junction.InnerIslandRadius, 0.5f, outerR - 1.0f)
            : 0.0f;

        constexpr uint32_t kSectors = 24u;
        if (innerR > 0.2f) {
            for (uint32_t i = 0u; i <= kSectors; ++i) {
                const float theta = (static_cast<float>(i) / static_cast<float>(kSectors)) * 2.0f * kPi;
                const float cx = std::cos(theta), sz = std::sin(theta);
                outVertices.push_back({cx * innerR, 0.02f, sz * innerR});
                outVertices.push_back({cx * outerR, 0.02f, sz * outerR});
            }
            for (uint32_t i = 0u; i < kSectors; ++i) {
                const uint32_t a = i * 2u, b = a + 1u, c = a + 2u, d = a + 3u;
                outIndices.push_back(a); outIndices.push_back(b); outIndices.push_back(c);
                outIndices.push_back(b); outIndices.push_back(d); outIndices.push_back(c);
            }
        } else {
            outVertices.push_back({0.0f, 0.02f, 0.0f});
            for (uint32_t i = 0u; i <= kSectors; ++i) {
                const float theta = (static_cast<float>(i) / static_cast<float>(kSectors)) * 2.0f * kPi;
                outVertices.push_back({std::cos(theta) * outerR, 0.02f, std::sin(theta) * outerR});
            }
            for (uint32_t i = 0u; i < kSectors; ++i) {
                outIndices.push_back(0u);
                outIndices.push_back(i + 2u);
                outIndices.push_back(i + 1u);
            }
        }
    }

    void SplineCooker::BuildExtrudedRoadTriangles(const ParsedPassiveSpline& spline,
                                                  std::vector<glm::vec3>& outVertices,
                                                  std::vector<uint32_t>& outIndices) {
        outVertices.clear();
        outIndices.clear();
        if (spline.ControlPoints.size() < 2u || !spline.EnableExtrusion) {
            return;
        }

        const float refHalfW = std::max(0.1f, spline.Width * 0.5f);
        std::vector<glm::vec2> profilePts;
        if (spline.ProfileKind == 1u) { // CrownedRoadWithCurbs
            const float curbW = std::min(0.45f, refHalfW * 0.15f);
            const float curbH = 0.16f;
            const float crownH = 0.08f;
            profilePts = {
                {-refHalfW - curbW, 0.0f}, {-refHalfW - curbW, curbH}, {-refHalfW, curbH},
                {-refHalfW, 0.0f}, {0.0f, crownH}, {refHalfW, 0.0f},
                {refHalfW, curbH}, {refHalfW + curbW, curbH}, {refHalfW + curbW, 0.0f}
            };
        } else if (spline.ProfileKind == 2u) { // TrenchChannel
            const float innerW = refHalfW * 0.65f;
            const float depth = std::max(0.5f, refHalfW * 0.35f);
            profilePts = { {-refHalfW, 0.0f}, {-innerW, -depth}, {innerW, -depth}, {refHalfW, 0.0f} };
        } else if (spline.ProfileKind == 3u && spline.CustomProfile.size() >= 2u) {
            profilePts.reserve(spline.CustomProfile.size());
            for (const auto& pv : spline.CustomProfile) profilePts.push_back({pv.OffsetX, pv.OffsetY});
        } else {
            profilePts = { {-refHalfW, 0.0f}, {0.0f, 0.0f}, {refHalfW, 0.0f} };
        }

        const size_t n = spline.ControlPoints.size();
        const size_t segCount = spline.ClosedLoop ? n : (n - 1u);
        const uint32_t subSteps = 8u;

        struct FramePt {
            glm::vec3 Pos{ 0.0f };
            glm::vec3 Right{ 1.0f, 0.0f, 0.0f };
            glm::vec3 Up{ 0.0f, 1.0f, 0.0f };
            float Width = 8.0f;
            float HeightScale = 1.0f;
        };
        std::vector<FramePt> ring;
        ring.reserve(segCount * subSteps + 1u);

        glm::vec3 prevT{ 0.0f, 0.0f, 1.0f };
        glm::vec3 prevUp{ 0.0f, 1.0f, 0.0f };

        for (size_t seg = 0u; seg < segCount; ++seg) {
            const auto& cp0 = spline.ControlPoints[seg];
            const auto& cp1 = spline.ControlPoints[(seg + 1u) % n];
            const uint32_t kEnd = (seg + 1u == segCount) ? subSteps : (subSteps - 1u);
            for (uint32_t s = 0u; s <= kEnd; ++s) {
                const float u = static_cast<float>(s) / static_cast<float>(subSteps);
                glm::vec3 pos{}, deriv{};
                EvalSegmentLocal(spline, seg, u, pos, deriv);
                const glm::vec3 t = SafeNorm(deriv, prevT);
                glm::vec3 up = (ring.empty())
                    ? SafeNorm(glm::vec3{ 0.0f, 1.0f, 0.0f } - t * t.y, glm::vec3{ 0.0f, 1.0f, 0.0f })
                    : Transport(prevUp, prevT, t);
                if (glm::dot(up, up) < 1e-6f) {
                    up = SafeNorm(glm::cross(t, glm::vec3{ 1.0f, 0.0f, 0.0f }), glm::vec3{ 0.0f, 1.0f, 0.0f });
                }
                const float roll = cp0.RollDeg + (cp1.RollDeg - cp0.RollDeg) * u;
                const glm::vec3 bankedUp = RotateAround(up, t, roll * kDegToRad);
                const glm::vec3 right = SafeNorm(glm::cross(t, bankedUp), glm::vec3{ 1.0f, 0.0f, 0.0f });
                const float w = (cp0.Width > 0.0f ? cp0.Width : spline.Width) * (1.0f - u) +
                                (cp1.Width > 0.0f ? cp1.Width : spline.Width) * u;
                const float hs = cp0.HeightScale * (1.0f - u) + cp1.HeightScale * u;

                ring.push_back(FramePt{ pos, right, bankedUp, w, std::max(0.01f, hs) });
                prevT = t;
                prevUp = up;
            }
        }

        if (ring.size() < 2u || profilePts.size() < 2u) return;

        const size_t pvCount = profilePts.size();
        outVertices.reserve(ring.size() * pvCount);
        for (const auto& f : ring) {
            const float wScale = std::max(0.01f, f.Width * 0.5f) / refHalfW;
            for (const glm::vec2& pv : profilePts) {
                outVertices.push_back(f.Pos + f.Right * (pv.x * wScale) + f.Up * (pv.y * f.HeightScale));
            }
        }

        const size_t quadsAcross = pvCount - 1u;
        outIndices.reserve((ring.size() - 1u) * quadsAcross * 6u);
        for (size_t i = 0u; i + 1u < ring.size(); ++i) {
            const uint32_t row0 = static_cast<uint32_t>(i * pvCount);
            const uint32_t row1 = static_cast<uint32_t>((i + 1u) * pvCount);
            for (size_t k = 0u; k < quadsAcross; ++k) {
                const uint32_t i00 = row0 + static_cast<uint32_t>(k);
                const uint32_t i01 = i00 + 1u;
                const uint32_t i10 = row1 + static_cast<uint32_t>(k);
                const uint32_t i11 = i10 + 1u;
                outIndices.push_back(i00); outIndices.push_back(i01); outIndices.push_back(i11);
                outIndices.push_back(i00); outIndices.push_back(i11); outIndices.push_back(i10);
            }
        }
    }

    bool SplineCooker::HasDegenerateOrSelfIntersectingSegments(const ParsedPassiveSpline& spline,
                                                               std::string* outReason) {
        if (spline.ControlPoints.size() < 2u) {
            if (outReason) *outReason = "Spline requires at least 2 control points";
            return true;
        }
        if (!std::isfinite(spline.Width) || spline.Width <= 0.0f) {
            if (outReason) *outReason = "Spline width must be positive";
            return true;
        }

        const size_t n = spline.ControlPoints.size();
        const size_t segCount = spline.ClosedLoop ? n : (n - 1u);
        for (size_t i = 0u; i < segCount; ++i) {
            const auto& a = spline.ControlPoints[i];
            const auto& b = spline.ControlPoints[(i + 1u) % n];
            if (a.Width <= 0.0f) {
                if (outReason) *outReason = "Spline control point has non-positive width";
                return true;
            }
            const glm::vec3 d = ToVec3(b.Position) - ToVec3(a.Position);
            if (glm::length(d) < 1e-3f) {
                if (outReason) *outReason = "Spline contains overlapping adjacent control points";
                return true;
            }
        }

        // Check non-adjacent XZ polyline segments for crossing self-intersections with 3D bridge clearance
        if (segCount >= 3u) {
            constexpr float kBridgeVerticalClearanceMeters = 2.0f;
            for (size_t i = 0u; i < segCount; ++i) {
                const glm::vec3 pA0 = ToVec3(spline.ControlPoints[i].Position);
                const glm::vec3 pA1 = ToVec3(spline.ControlPoints[(i + 1u) % n].Position);
                const glm::vec2 a0{ pA0.x, pA0.z };
                const glm::vec2 a1{ pA1.x, pA1.z };
                for (size_t j = i + 2u; j < segCount; ++j) {
                    if (spline.ClosedLoop && i == 0u && j + 1u == segCount) {
                        continue; // adjacent across loop wrap
                    }
                    const glm::vec3 pB0 = ToVec3(spline.ControlPoints[j].Position);
                    const glm::vec3 pB1 = ToVec3(spline.ControlPoints[(j + 1u) % n].Position);
                    const glm::vec2 b0{ pB0.x, pB0.z };
                    const glm::vec2 b1{ pB1.x, pB1.z };
                    double t = 0.0, u = 0.0;
                    if (SegmentsIntersectXZ(a0, a1, b0, b1, t, u)) {
                        const float yA = pA0.y + (pA1.y - pA0.y) * static_cast<float>(t);
                        const float yB = pB0.y + (pB1.y - pB0.y) * static_cast<float>(u);
                        if (std::abs(yA - yB) < kBridgeVerticalClearanceMeters) {
                            if (outReason) *outReason = "Spline segments self-intersect in XZ plane without vertical clearance";
                            return true;
                        }
                    }
                }
            }
        }
        return false;
    }

    SHA256Digest SplineCooker::ComputeSplinePhysicsProductKey(uint64_t sceneUUID,
                                                              uint64_t entityUUID,
                                                              const ParsedPassiveSpline& spline,
                                                              const SHA256Digest& cookProfileHash) {
        SHA256Hasher contentHasher;
        contentHasher.Update("KITE_SPLINE_CONTENT_V1");
        contentHasher.UpdateU32(static_cast<uint32_t>(spline.Mode));
        contentHasher.UpdateU32(spline.ClosedLoop ? 1u : 0u);
        contentHasher.UpdateU32(spline.EnableExtrusion ? 1u : 0u);
        contentHasher.UpdateU32(spline.DefaultSurfaceTagId);
        contentHasher.Update(&spline.Width, sizeof(spline.Width));
        for (const auto& cp : spline.ControlPoints) {
            contentHasher.Update(&cp, sizeof(cp));
        }

        SHA256Hasher depsHasher;
        depsHasher.UpdateU32(PhysicsShapeSerializer::GetExpectedJoltVersion());
        depsHasher.UpdateU32(PhysicsShapeSerializer::GetExpectedJoltFeatures());
        depsHasher.UpdateU32(kPhysicsCookedMetaSchemaVersion);

        DerivedProductKeyInput input;
        input.CanonicalAssetUUID = sceneUUID ^ entityUUID;
        input.NormalizedPath = "spline_entity_" + std::to_string(entityUUID);
        input.SourceContentHash = contentHasher.Finalize();
        input.TransitiveDepsHash = depsHasher.Finalize();
        input.CookProfileHash = cookProfileHash;
        input.ProducerTag = "SplineRoad_PHYS_V1";
        input.ProducerSchemaVersion = ProducerSchemaVersion;
        input.ProducerToolVersion = PhysicsShapeSerializer::GetExpectedJoltVersion();
        return DerivedCacheStore::ComputeProductKey(input);
    }

    bool SplineCooker::CookSplinePhysicsBinary(const ParsedPassiveSpline& spline,
                                               const SHA256Digest& productKey,
                                               SplinePhysicsCookResult& outResult) {
        outResult = {};
        outResult.ProductKey = productKey;
        outResult.DerivedPath = "derived/phys/spline_" + productKey.ToHex().substr(0, 16) + ".kitephys";

        KiteMeshSource meshSrc;
        meshSrc.Name = "SplineRoadCollider";
        BuildExtrudedRoadTriangles(spline, meshSrc.Vertices, meshSrc.Indices);
        if (meshSrc.Vertices.empty() || meshSrc.Indices.size() < 3u) {
            outResult.ErrorMessage = "Spline produced no extruded triangles";
            return false;
        }

        PhysicsShapeCookRequest req;
        req.Kind = PhysicsShapeKind::Mesh;
        req.Scale = glm::vec3(1.0f);
        req.CookMaterialIntoShape = false;

        PhysicsShapeCookResult shapeRes = PhysicsShapeCooker::CookShapeBinary(meshSrc, productKey, req);
        if (!shapeRes.Success) {
            outResult.ErrorMessage = shapeRes.ErrorMessage;
            return false;
        }

        outResult.Success = true;
        outResult.CookedBytes = std::move(shapeRes.CookedBytes);
        outResult.JoltVersion = shapeRes.JoltVersion;
        outResult.JoltFeatures = shapeRes.JoltFeatures;
        outResult.TriangleCount = shapeRes.TriangleOrVertexCount;
        return true;
    }

} // namespace Kite
