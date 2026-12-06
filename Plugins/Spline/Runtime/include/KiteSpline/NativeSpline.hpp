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

enum class SplineKnotTangentMode : std::uint32_t {
    Auto = 0,
    Linear = 1,
    Mirrored = 2,
    Aligned = 3,
    Free = 4
};

enum class SplineForwardAxis : std::uint32_t {
    NegZ = 0,
    PosZ = 1,
    PosX = 2,
    NegX = 3,
    PosY = 4,
    NegY = 5
};

enum class SplineDeformAxis : std::uint32_t {
    AutoLongest = 0,
    PosZ = 1,
    NegZ = 2,
    PosX = 3,
    NegX = 4
};

inline constexpr std::size_t kSplineMaxCustomAttributes = 8u;

struct SplineControlPoint {
    std::array<float, 3> Position{0.0f, 0.0f, 0.0f};
    std::array<float, 3> TangentIn{-2.0f, 0.0f, 0.0f};
    std::array<float, 3> TangentOut{2.0f, 0.0f, 0.0f};
    float Width = 8.0f;
    float RollDeg = 0.0f;
    std::uint32_t MaterialSlot = 0u;
    std::uint32_t SurfaceTagId = 0u;
    SplineKnotTangentMode TangentMode = SplineKnotTangentMode::Auto;
    float HeightScale = 1.0f;
    std::array<float, kSplineMaxCustomAttributes> CustomAttributes{
        0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f
    };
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

    // M42 Wave 0+ authoring / extrusion / deformer fields (spline-native-v3).
    SplineForwardAxis ForwardAxis = SplineForwardAxis::NegZ;
    float Tension = 0.0f;
    float ChunkLength = 64.0f;
    float CreaseAngleDeg = 35.0f;
    bool StartCap = false;
    bool EndCap = false;
    SplineDeformAxis DeformerAxis = SplineDeformAxis::AutoLongest;
    bool DeformerScaleToWidth = false;
    float DeformerLateralOffset = 0.0f;
    float DeformerVerticalOffset = 0.0f;
    float DeformerRangeStart = 0.0f;
    float DeformerRangeEnd = 1.0f;
    std::string DeformerMaterialPath;
    std::string DeformerStartCapMeshPath;
    std::string DeformerEndCapMeshPath;
    std::vector<std::string> MaterialSlots;
    std::array<std::string, kSplineMaxCustomAttributes> AttributeNames{};

    // Transient runtime tracking (never serialized).
    bool Running = false;
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    std::uint64_t RenderProxyId = 0u;
    std::uint64_t DeformerProxyId = 0u;
    std::vector<std::uint64_t> ChunkRenderProxyIds;
    std::vector<std::uint64_t> DeformerChunkProxyIds;
    std::uint64_t PhysicsBodyId = 0u;
    std::uint64_t DeformerPhysicsBodyId = 0u;
    std::uint64_t GeometryRevision = 0u;
    bool GeometryDirty = true;
    std::uint64_t LastWorldTransformHash = 0u;
    bool HasLastWorldTransformHash = false;
    std::array<float, 3> CachedBoundsMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> CachedBoundsMax{0.0f, 0.0f, 0.0f};

    bool Valid() const {
        if (!std::isfinite(Width) || Width <= 0.0f || Width > 100000.0f) return false;
        if (!std::isfinite(Step) || Step < 0.001f || Step > 10000.0f) return false;
        if (!std::isfinite(CurvatureTolerance) || CurvatureTolerance < 0.0001f || CurvatureTolerance > 10.0f) return false;
        if (!std::isfinite(UVTileLength) || UVTileLength < 0.01f || UVTileLength > 100000.0f) return false;
        if (!std::isfinite(DeformerSpacing) || DeformerSpacing < 0.0f || DeformerSpacing > 100000.0f) return false;
        if (static_cast<std::uint32_t>(ForwardAxis) > static_cast<std::uint32_t>(SplineForwardAxis::NegY)) return false;
        if (static_cast<std::uint32_t>(DeformerAxis) > static_cast<std::uint32_t>(SplineDeformAxis::NegX)) return false;
        if (!std::isfinite(Tension) || Tension < 0.0f || Tension > 1.0f) return false;
        if (!std::isfinite(ChunkLength) || ChunkLength < 0.0f || ChunkLength > 100000.0f) return false;
        if (!std::isfinite(CreaseAngleDeg) || CreaseAngleDeg < 0.0f || CreaseAngleDeg > 180.0f) return false;
        if (!std::isfinite(DeformerLateralOffset) || std::abs(DeformerLateralOffset) > 10000.0f) return false;
        if (!std::isfinite(DeformerVerticalOffset) || std::abs(DeformerVerticalOffset) > 10000.0f) return false;
        if (!std::isfinite(DeformerRangeStart) || DeformerRangeStart < 0.0f || DeformerRangeStart > 1.0f) return false;
        if (!std::isfinite(DeformerRangeEnd) || DeformerRangeEnd < 0.0f || DeformerRangeEnd > 1.0f ||
            DeformerRangeStart > DeformerRangeEnd) {
            return false;
        }
        if (MaterialSlots.size() > 32u) return false;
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
            if (static_cast<std::uint32_t>(cp.TangentMode) > static_cast<std::uint32_t>(SplineKnotTangentMode::Free)) {
                return false;
            }
            if (!std::isfinite(cp.HeightScale) || cp.HeightScale <= 0.0f || cp.HeightScale > 1000.0f) return false;
            for (float attrVal : cp.CustomAttributes) {
                if (!std::isfinite(attrVal)) return false;
            }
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
                cp.TangentMode = SplineKnotTangentMode::Auto;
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

            const bool preserveExplicitTangents =
                (parsed.Mode == SplineInterpolationMode::CubicBezier ||
                 parsed.Mode == SplineInterpolationMode::Hermite);
            parsed.ControlPoints.resize(cpCount);
            for (auto& cp : parsed.ControlPoints) {
                if (!(in >> cp.Position[0] >> cp.Position[1] >> cp.Position[2]
                         >> cp.TangentIn[0] >> cp.TangentIn[1] >> cp.TangentIn[2]
                         >> cp.TangentOut[0] >> cp.TangentOut[1] >> cp.TangentOut[2]
                         >> cp.Width >> cp.RollDeg >> cp.MaterialSlot >> cp.SurfaceTagId)) {
                    return false;
                }
                cp.TangentMode = preserveExplicitTangents
                    ? SplineKnotTangentMode::Free
                    : SplineKnotTangentMode::Auto;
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

        if (tag == "spline-native-v3") {
            NativeSpline parsed;
            std::uint32_t modeU32 = 1u;
            std::uint32_t closedU32 = 0u;
            std::uint32_t extrudeU32 = 1u;
            std::uint32_t profileKindU32 = 0u;
            std::uint32_t colliderU32 = 1u;
            std::uint32_t navRoadU32 = 1u;
            std::uint32_t forwardAxisU32 = 0u;
            std::uint32_t startCapU32 = 0u;
            std::uint32_t endCapU32 = 0u;
            std::uint32_t deformAxisU32 = 0u;
            std::uint32_t deformScaleWidthU32 = 0u;
            std::string matTok, deformerTok, defMatTok, defStartCapTok, defEndCapTok;
            std::size_t matSlotCount = 0u;
            std::size_t attrCount = 0u;
            std::size_t cpCount = 0u;
            std::size_t profCount = 0u;

            if (!(in >> parsed.Width >> parsed.Step >> modeU32 >> closedU32 >> extrudeU32 >>
                  profileKindU32 >> parsed.CurvatureTolerance >> parsed.UVTileLength >>
                  matTok >> colliderU32 >> navRoadU32 >> deformerTok >>
                  parsed.DeformerSpacing >> parsed.DefaultSurfaceTagId >>
                  forwardAxisU32 >> parsed.Tension >> parsed.ChunkLength >> parsed.CreaseAngleDeg >>
                  startCapU32 >> endCapU32 >> deformAxisU32 >> deformScaleWidthU32 >>
                  parsed.DeformerLateralOffset >> parsed.DeformerVerticalOffset >>
                  parsed.DeformerRangeStart >> parsed.DeformerRangeEnd >>
                  defMatTok >> defStartCapTok >> defEndCapTok >>
                  matSlotCount >> attrCount >> cpCount >> profCount)) {
                return false;
            }
            if (modeU32 > static_cast<std::uint32_t>(SplineInterpolationMode::Hermite)) return false;
            if (profileKindU32 > static_cast<std::uint32_t>(SplineProfileKind::CustomPolyline)) return false;
            if (forwardAxisU32 > static_cast<std::uint32_t>(SplineForwardAxis::NegY)) return false;
            if (deformAxisU32 > static_cast<std::uint32_t>(SplineDeformAxis::NegX)) return false;
            if (matSlotCount > 32u || attrCount > kSplineMaxCustomAttributes ||
                cpCount < 2u || cpCount > 4096u || profCount > 256u) {
                return false;
            }
            if (!detail::DecodeHexToken(matTok, parsed.MaterialPath) ||
                !detail::DecodeHexToken(deformerTok, parsed.DeformerMeshPath) ||
                !detail::DecodeHexToken(defMatTok, parsed.DeformerMaterialPath) ||
                !detail::DecodeHexToken(defStartCapTok, parsed.DeformerStartCapMeshPath) ||
                !detail::DecodeHexToken(defEndCapTok, parsed.DeformerEndCapMeshPath)) {
                return false;
            }

            parsed.Mode = static_cast<SplineInterpolationMode>(modeU32);
            parsed.ClosedLoop = (closedU32 != 0u);
            parsed.EnableExtrusion = (extrudeU32 != 0u);
            parsed.ProfileKind = static_cast<SplineProfileKind>(profileKindU32);
            parsed.GenerateCollider = (colliderU32 != 0u);
            parsed.ExportNavRoad = (navRoadU32 != 0u);
            parsed.ForwardAxis = static_cast<SplineForwardAxis>(forwardAxisU32);
            parsed.StartCap = (startCapU32 != 0u);
            parsed.EndCap = (endCapU32 != 0u);
            parsed.DeformerAxis = static_cast<SplineDeformAxis>(deformAxisU32);
            parsed.DeformerScaleToWidth = (deformScaleWidthU32 != 0u);

            parsed.MaterialSlots.resize(matSlotCount);
            for (std::size_t m = 0u; m < matSlotCount; ++m) {
                std::string tok;
                if (!(in >> tok) || !detail::DecodeHexToken(tok, parsed.MaterialSlots[m])) return false;
            }
            for (std::size_t a = 0u; a < attrCount; ++a) {
                std::string tok;
                if (!(in >> tok) || !detail::DecodeHexToken(tok, parsed.AttributeNames[a])) return false;
            }

            parsed.ControlPoints.resize(cpCount);
            for (auto& cp : parsed.ControlPoints) {
                std::uint32_t tanModeU32 = 0u;
                if (!(in >> cp.Position[0] >> cp.Position[1] >> cp.Position[2]
                         >> cp.TangentIn[0] >> cp.TangentIn[1] >> cp.TangentIn[2]
                         >> cp.TangentOut[0] >> cp.TangentOut[1] >> cp.TangentOut[2]
                         >> cp.Width >> cp.RollDeg >> cp.MaterialSlot >> cp.SurfaceTagId
                         >> tanModeU32 >> cp.HeightScale)) {
                    return false;
                }
                if (tanModeU32 > static_cast<std::uint32_t>(SplineKnotTangentMode::Free)) return false;
                cp.TangentMode = static_cast<SplineKnotTangentMode>(tanModeU32);
                for (std::size_t a = 0u; a < attrCount; ++a) {
                    if (!(in >> cp.CustomAttributes[a])) return false;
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
        std::size_t activeAttrCount = 0u;
        for (std::size_t a = 0u; a < kSplineMaxCustomAttributes; ++a) {
            bool used = !AttributeNames[a].empty();
            if (!used) {
                for (const auto& cp : ControlPoints) {
                    if (cp.CustomAttributes[a] != 0.0f) {
                        used = true;
                        break;
                    }
                }
            }
            if (used) activeAttrCount = a + 1u;
        }

        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(9)
            << "spline-native-v3 "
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
            << static_cast<std::uint32_t>(ForwardAxis) << ' '
            << Tension << ' '
            << ChunkLength << ' '
            << CreaseAngleDeg << ' '
            << (StartCap ? 1u : 0u) << ' '
            << (EndCap ? 1u : 0u) << ' '
            << static_cast<std::uint32_t>(DeformerAxis) << ' '
            << (DeformerScaleToWidth ? 1u : 0u) << ' '
            << DeformerLateralOffset << ' '
            << DeformerVerticalOffset << ' '
            << DeformerRangeStart << ' '
            << DeformerRangeEnd << ' '
            << detail::EncodeHexToken(DeformerMaterialPath) << ' '
            << detail::EncodeHexToken(DeformerStartCapMeshPath) << ' '
            << detail::EncodeHexToken(DeformerEndCapMeshPath) << ' '
            << MaterialSlots.size() << ' '
            << activeAttrCount << ' '
            << ControlPoints.size() << ' '
            << CustomProfile.size();

        for (const auto& matSlot : MaterialSlots) {
            out << ' ' << detail::EncodeHexToken(matSlot);
        }
        for (std::size_t a = 0u; a < activeAttrCount; ++a) {
            out << ' ' << detail::EncodeHexToken(AttributeNames[a]);
        }
        for (const auto& cp : ControlPoints) {
            out << ' ' << cp.Position[0] << ' ' << cp.Position[1] << ' ' << cp.Position[2]
                << ' ' << cp.TangentIn[0] << ' ' << cp.TangentIn[1] << ' ' << cp.TangentIn[2]
                << ' ' << cp.TangentOut[0] << ' ' << cp.TangentOut[1] << ' ' << cp.TangentOut[2]
                << ' ' << cp.Width << ' ' << cp.RollDeg << ' ' << cp.MaterialSlot << ' ' << cp.SurfaceTagId
                << ' ' << static_cast<std::uint32_t>(cp.TangentMode) << ' ' << cp.HeightScale;
            for (std::size_t a = 0u; a < activeAttrCount; ++a) {
                out << ' ' << cp.CustomAttributes[a];
            }
        }
        for (const auto& pv : CustomProfile) {
            out << ' ' << pv.OffsetX << ' ' << pv.OffsetY << ' ' << pv.U << ' ' << pv.MaterialSlot;
        }
        return out.str();
    }
};

} // namespace KiteSpline
