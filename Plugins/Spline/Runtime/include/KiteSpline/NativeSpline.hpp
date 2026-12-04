#pragma once
#include <Kite/PluginSDK.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace KiteSpline {

enum class SplineInterpolationMode : std::uint32_t {
    Linear = 0,
    CatmullRom = 1,
    CubicBezier = 2,
    Hermite = 3
};

enum class SplineProfileKind : std::uint32_t {
    FlatRoad = 0,
    CrownedRoadWithCurbs = 1,
    TrenchChannel = 2,
    CustomPolyline = 3
};

struct SplineControlPoint {
    std::array<float, 3> Position{0.0f, 0.0f, 0.0f};
    std::array<float, 3> TangentIn{-2.0f, 0.0f, 0.0f};
    std::array<float, 3> TangentOut{2.0f, 0.0f, 0.0f};
    float Width = 8.0f;
    float RollDeg = 0.0f;
    std::uint32_t MaterialSlot = 0u;
    std::uint32_t SurfaceTagId = 0u;
};

struct SplineProfileVertex {
    float OffsetX = 0.0f;
    float OffsetY = 0.0f;
    float U = 0.0f;
    std::uint32_t MaterialSlot = 0u;
};

namespace detail {

inline bool IsFinite3(const std::array<float, 3>& v) {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) &&
           std::abs(v[0]) <= 1000000.0f && std::abs(v[1]) <= 1000000.0f && std::abs(v[2]) <= 1000000.0f;
}

inline std::string EncodeHexToken(std::string_view text) {
    if (text.empty()) return "-";
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out = "h:";
    out.reserve(2u + text.size() * 2u);
    for (unsigned char c : text) {
        out.push_back(kHex[(c >> 4u) & 0xFu]);
        out.push_back(kHex[c & 0xFu]);
    }
    return out;
}

inline bool DecodeHexToken(std::string_view token, std::string& outText) {
    outText.clear();
    if (token == "-") return true;
    if (token.size() < 2u || token[0] != 'h' || token[1] != ':' || ((token.size() - 2u) % 2u) != 0u) {
        return false;
    }
    auto nibble = [](char c, std::uint8_t& val) -> bool {
        if (c >= '0' && c <= '9') { val = static_cast<std::uint8_t>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { val = static_cast<std::uint8_t>(10 + c - 'a'); return true; }
        if (c >= 'A' && c <= 'F') { val = static_cast<std::uint8_t>(10 + c - 'A'); return true; }
        return false;
    };
    outText.reserve((token.size() - 2u) / 2u);
    for (std::size_t i = 2u; i < token.size(); i += 2u) {
        std::uint8_t hi = 0u, lo = 0u;
        if (!nibble(token[i], hi) || !nibble(token[i + 1u], lo)) return false;
        outText.push_back(static_cast<char>((hi << 4u) | lo));
    }
    return true;
}

} // namespace detail

// DLL-owned authored state. No Engine/vendor types or runtime handles cross SDK.
struct NativeSpline {
    float Width = 8.0f;
    float Step = 1.0f;
    SplineInterpolationMode Mode = SplineInterpolationMode::CatmullRom;
    bool ClosedLoop = false;
    std::vector<SplineControlPoint> ControlPoints{
        SplineControlPoint{{0.0f, 0.0f, 0.0f}, {-2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u},
        SplineControlPoint{{10.0f, 0.0f, 0.0f}, {-2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 8.0f, 0.0f, 0u, 0u}
    };

    bool EnableExtrusion = true;
    SplineProfileKind ProfileKind = SplineProfileKind::FlatRoad;
    std::vector<SplineProfileVertex> CustomProfile;
    float CurvatureTolerance = 0.05f;
    float UVTileLength = 4.0f;
    std::string MaterialPath;
    bool GenerateCollider = true;
    bool ExportNavRoad = true;
    std::string DeformerMeshPath;
    float DeformerSpacing = 0.0f;
    std::uint32_t DefaultSurfaceTagId = 0u;

    // Transient runtime tracking (never serialized).
    bool Running = false;
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    std::uint64_t RenderProxyId = 0u;
    std::uint64_t DeformerProxyId = 0u;
    std::uint64_t PhysicsBodyId = 0u;
    std::uint64_t DeformerPhysicsBodyId = 0u;
    std::uint64_t GeometryRevision = 0u;
    bool GeometryDirty = true;
    std::array<float, 3> CachedBoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> CachedBoundsMax{0.0f, 0.0f, 0.0f};

    bool Valid() const {
        if (!std::isfinite(Width) || Width <= 0.0f || Width > 100000.0f) return false;
        if (!std::isfinite(Step) || Step < 0.001f || Step > 10000.0f) return false;
        if (!std::isfinite(CurvatureTolerance) || CurvatureTolerance < 0.0001f || CurvatureTolerance > 10.0f) return false;
        if (!std::isfinite(UVTileLength) || UVTileLength < 0.01f || UVTileLength > 100000.0f) return false;
        if (!std::isfinite(DeformerSpacing) || DeformerSpacing < 0.0f || DeformerSpacing > 100000.0f) return false;
        if (ControlPoints.size() < 2u || ControlPoints.size() > 4096u) return false;
        if (CustomProfile.size() > 256u) return false;

        for (const auto& cp : ControlPoints) {
            if (!detail::IsFinite3(cp.Position) ||
                !detail::IsFinite3(cp.TangentIn) ||
                !detail::IsFinite3(cp.TangentOut)) {
                return false;
            }
            if (!std::isfinite(cp.Width) || cp.Width <= 0.0f || cp.Width > 100000.0f) return false;
            if (!std::isfinite(cp.RollDeg) || std::abs(cp.RollDeg) > 3600.0f) return false;
        }
        for (const auto& pv : CustomProfile) {
            if (!std::isfinite(pv.OffsetX) || !std::isfinite(pv.OffsetY) || !std::isfinite(pv.U)) return false;
        }
        return true;
    }

    bool Read(const std::string& text) {
        std::istringstream in(text);
        in.imbue(std::locale::classic());
        std::string tag;
        if (!(in >> tag)) return false;

        if (tag == "spline-native-v1") {
            NativeSpline parsed;
            parsed.Mode = SplineInterpolationMode::Linear;
            parsed.ClosedLoop = false;
            std::size_t count = 0u;
            if (!(in >> parsed.Width >> parsed.Step >> count) || count < 2u || count > 4096u) return false;
            parsed.ControlPoints.resize(count);
            for (std::size_t i = 0; i < count; ++i) {
                auto& cp = parsed.ControlPoints[i];
                if (!(in >> cp.Position[0] >> cp.Position[1] >> cp.Position[2])) return false;
                cp.Width = parsed.Width;
                cp.TangentIn = {-2.0f, 0.0f, 0.0f};
                cp.TangentOut = {2.0f, 0.0f, 0.0f};
            }
            in >> std::ws;
            if (!in.eof() || !parsed.Valid()) return false;
            *this = std::move(parsed);
            GeometryDirty = true;
            return true;
        }

        if (tag == "spline-native-v2") {
            NativeSpline parsed;
            std::uint32_t modeU32 = 1u;
            std::uint32_t closedU32 = 0u;
            std::uint32_t extrudeU32 = 1u;
            std::uint32_t profileKindU32 = 0u;
            std::uint32_t colliderU32 = 1u;
            std::uint32_t navRoadU32 = 1u;
            std::string matTok, deformerTok;
            std::size_t cpCount = 0u;
            std::size_t profCount = 0u;

            if (!(in >> parsed.Width >> parsed.Step >> modeU32 >> closedU32 >> extrudeU32 >>
                  profileKindU32 >> parsed.CurvatureTolerance >> parsed.UVTileLength >>
                  matTok >> colliderU32 >> navRoadU32 >> deformerTok >>
                  parsed.DeformerSpacing >> parsed.DefaultSurfaceTagId >> cpCount >> profCount)) {
                return false;
            }
            if (modeU32 > static_cast<std::uint32_t>(SplineInterpolationMode::Hermite)) return false;
            if (profileKindU32 > static_cast<std::uint32_t>(SplineProfileKind::CustomPolyline)) return false;
            if (cpCount < 2u || cpCount > 4096u || profCount > 256u) return false;
            if (!detail::DecodeHexToken(matTok, parsed.MaterialPath) ||
                !detail::DecodeHexToken(deformerTok, parsed.DeformerMeshPath)) {
                return false;
            }

            parsed.Mode = static_cast<SplineInterpolationMode>(modeU32);
            parsed.ClosedLoop = (closedU32 != 0u);
            parsed.EnableExtrusion = (extrudeU32 != 0u);
            parsed.ProfileKind = static_cast<SplineProfileKind>(profileKindU32);
            parsed.GenerateCollider = (colliderU32 != 0u);
            parsed.ExportNavRoad = (navRoadU32 != 0u);

            parsed.ControlPoints.resize(cpCount);
            for (auto& cp : parsed.ControlPoints) {
                if (!(in >> cp.Position[0] >> cp.Position[1] >> cp.Position[2]
                         >> cp.TangentIn[0] >> cp.TangentIn[1] >> cp.TangentIn[2]
                         >> cp.TangentOut[0] >> cp.TangentOut[1] >> cp.TangentOut[2]
                         >> cp.Width >> cp.RollDeg >> cp.MaterialSlot >> cp.SurfaceTagId)) {
                    return false;
                }
            }

            parsed.CustomProfile.resize(profCount);
            for (auto& pv : parsed.CustomProfile) {
                if (!(in >> pv.OffsetX >> pv.OffsetY >> pv.U >> pv.MaterialSlot)) {
                    return false;
                }
            }

            in >> std::ws;
            if (!in.eof() || !parsed.Valid()) return false;
            *this = std::move(parsed);
            GeometryDirty = true;
            return true;
        }

        return false;
    }

    std::string Write() const {
        if (!Valid()) return {};
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(9)
            << "spline-native-v2 "
            << Width << ' '
            << Step << ' '
            << static_cast<std::uint32_t>(Mode) << ' '
            << (ClosedLoop ? 1u : 0u) << ' '
            << (EnableExtrusion ? 1u : 0u) << ' '
            << static_cast<std::uint32_t>(ProfileKind) << ' '
            << CurvatureTolerance << ' '
            << UVTileLength << ' '
            << detail::EncodeHexToken(MaterialPath) << ' '
            << (GenerateCollider ? 1u : 0u) << ' '
            << (ExportNavRoad ? 1u : 0u) << ' '
            << detail::EncodeHexToken(DeformerMeshPath) << ' '
            << DeformerSpacing << ' '
            << DefaultSurfaceTagId << ' '
            << ControlPoints.size() << ' '
            << CustomProfile.size();

        for (const auto& cp : ControlPoints) {
            out << ' ' << cp.Position[0] << ' ' << cp.Position[1] << ' ' << cp.Position[2]
                << ' ' << cp.TangentIn[0] << ' ' << cp.TangentIn[1] << ' ' << cp.TangentIn[2]
                << ' ' << cp.TangentOut[0] << ' ' << cp.TangentOut[1] << ' ' << cp.TangentOut[2]
                << ' ' << cp.Width << ' ' << cp.RollDeg << ' ' << cp.MaterialSlot << ' ' << cp.SurfaceTagId;
        }
        for (const auto& pv : CustomProfile) {
            out << ' ' << pv.OffsetX << ' ' << pv.OffsetY << ' ' << pv.U << ' ' << pv.MaterialSlot;
        }
        return out.str();
    }
};

} // namespace KiteSpline
