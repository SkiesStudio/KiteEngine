#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/AssetSerializer.hpp>
#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SplineCooker.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>

#include <KiteSpline/NativeSpline.hpp>
#include <KiteSpline/SplineCurve.hpp>
#include <KiteSpline/SplineMeshDeformer.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

constexpr float kPi = 3.14159265358979323846f;

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
        return false;
    }
    return true;
}

const char* CurrentBuildConfig() noexcept {
#ifdef NDEBUG
    return "Release";
#else
    return "Debug";
#endif
}

std::string HexEncode(std::string_view bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2u);
    for (unsigned char b : bytes) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

std::string MakePluginSectionName(const char* typeId) {
    return std::string("KitePlugin_") + HexEncode(typeId ? typeId : "");
}

std::vector<std::string> MakePluginSectionLines(std::uint32_t schema,
                                                bool required,
                                                bool entityRefs,
                                                const std::string& payload) {
    return {
        "      Schema: " + std::to_string(schema),
        std::string("      Required: ") + (required ? "true" : "false"),
        std::string("      EntityReferences: ") + (entityRefs ? "true" : "false"),
        "      Payload: " + HexEncode(payload)
    };
}

struct LoadedRuntimeDll {
    HMODULE Handle = nullptr;
    Kite::PluginRuntime::NativePlugin Plugin;

    using FnDescriptor = const Kite::PluginRuntime::PluginDescriptor* (*)() noexcept;
    using FnStart = bool (*)(const Kite::PluginRuntime::PluginHostApi*) noexcept;
    using FnStop = void (*)() noexcept;

    static inline FnDescriptor s_Desc = nullptr;
    static inline FnStart s_Start = nullptr;
    static inline FnStop s_Stop = nullptr;

    bool Load(const char* utf8Path,
              Kite::PluginServiceSession& session,
              Kite::PluginRuntime::RegistrationRegistry& registry) {
        const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
        if (wideLen <= 0) return false;
        std::wstring widePath(static_cast<std::size_t>(wideLen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, widePath.data(), wideLen);

        Handle = LoadLibraryExW(
            widePath.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!Handle) return false;

        s_Desc = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
        s_Start = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
        s_Stop = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
        if (!s_Desc || !s_Start || !s_Stop) return false;

        Kite::PluginRuntime::StaticModule mod{};
        mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* { return s_Desc(); };
        mod.Start = [](const Kite::PluginRuntime::PluginHostApi* h) noexcept -> bool { return s_Start(h); };
        mod.Stop = []() noexcept { s_Stop(); };

        Kite::PluginRuntime::LoadRequest req{};
        req.Expected.PluginId = "kite.spline";
        req.Expected.ModuleName = "SplineRuntime";
        req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
        req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
        req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
        session.Attach(req);

        std::string diag;
        return Plugin.LoadStatic(req, mod, registry, diag);
    }

    template <typename T>
    T Resolve(const char* name) const noexcept {
        return Handle ? reinterpret_cast<T>(GetProcAddress(Handle, name)) : nullptr;
    }

    ~LoadedRuntimeDll() {
        Plugin.Stop();
        if (Handle) {
            FreeLibrary(Handle);
            Handle = nullptr;
        }
    }
};

struct MockConsumer {
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::RuntimeServices* s_Runtime = nullptr;
    inline static const Kite::SDK::PluginBusService* s_Bus = nullptr;

    static bool Start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, Kite::SDK::kRuntimeServicesV1Size));
        s_Bus = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        return s_Runtime && s_Bus;
    }
    static void Stop() noexcept {
        s_Owner = 0u;
        s_Runtime = nullptr;
        s_Bus = nullptr;
    }
};

std::array<float, 3> RotateVecByQuat(const float q[4], const std::array<float, 3>& v) {
    const float qw = q[0], qx = q[1], qy = q[2], qz = q[3];
    const float cx = 2.0f * (qy * v[2] - qz * v[1]);
    const float cy = 2.0f * (qz * v[0] - qx * v[2]);
    const float cz = 2.0f * (qx * v[1] - qy * v[0]);
    return {
        v[0] + qw * cx + qy * cz - qz * cy,
        v[1] + qw * cy + qz * cx - qx * cz,
        v[2] + qw * cz + qx * cy - qy * cx
    };
}

float Dot3(const std::array<float, 3>& a, const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

float QuatRotationDeterminant(const float q[4]) {
    const auto x = RotateVecByQuat(q, {1.0f, 0.0f, 0.0f});
    const auto y = RotateVecByQuat(q, {0.0f, 1.0f, 0.0f});
    const auto z = RotateVecByQuat(q, {0.0f, 0.0f, 1.0f});
    const float c[3]{
        x[1] * y[2] - x[2] * y[1],
        x[2] * y[0] - x[0] * y[2],
        x[0] * y[1] - x[1] * y[0]
    };
    return c[0] * z[0] + c[1] * z[1] + c[2] * z[2];
}

// 1. Right-handed FrameToQuaternionWxyz across 360 deg & all 6 SplineForwardAxis modes (C42-01)
bool Test_RightHandedFrameQuaternions() {
    bool ok = true;
    const std::array<std::pair<KiteSpline::SplineForwardAxis, std::array<float, 3>>, 6> axes{{
        {KiteSpline::SplineForwardAxis::NegZ, {0.0f, 0.0f, -1.0f}},
        {KiteSpline::SplineForwardAxis::PosZ, {0.0f, 0.0f, 1.0f}},
        {KiteSpline::SplineForwardAxis::PosX, {1.0f, 0.0f, 0.0f}},
        {KiteSpline::SplineForwardAxis::NegX, {-1.0f, 0.0f, 0.0f}},
        {KiteSpline::SplineForwardAxis::PosY, {0.0f, 1.0f, 0.0f}},
        {KiteSpline::SplineForwardAxis::NegY, {0.0f, -1.0f, 0.0f}}
    }};

    for (int deg = 0; deg < 360; deg += 15) {
        const float rad = static_cast<float>(deg) * (kPi / 180.0f);
        const float tangent[3]{std::cos(rad), 0.0f, std::sin(rad)};
        // Matches SplineLUT convention: Right = Cross(Tangent, Up), Right x Up = -Tangent
        const float up[3]{0.0f, 1.0f, 0.0f};
        const float right[3]{-std::sin(rad), 0.0f, std::cos(rad)};

        for (const auto& [axis, localFwd] : axes) {
            float q[4]{};
            KiteSpline::SplineArcLengthTable::FrameToQuaternionWxyz(right, up, tangent, q, axis);
            const float qNorm = std::sqrt(q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]);
            ok &= Check(std::abs(qNorm - 1.0f) < 1e-4f, "Quaternion must be unit length");
            ok &= Check(std::abs(QuatRotationDeterminant(q) - 1.0f) < 1e-4f,
                        "Quaternion rotation basis determinant must be +1");
            const auto worldFwd = RotateVecByQuat(q, localFwd);
            const float cx = worldFwd[1] * tangent[2] - worldFwd[2] * tangent[1];
            const float cy = worldFwd[2] * tangent[0] - worldFwd[0] * tangent[2];
            const float cz = worldFwd[0] * tangent[1] - worldFwd[1] * tangent[0];
            const float sinA = std::sqrt(cx*cx + cy*cy + cz*cz);
            const float cosA = Dot3(worldFwd, tangent);
            const float angErr = std::atan2(sinA, cosA);
            ok &= Check(angErr < 1e-4f, "Rotated local forward axis must match spline Tangent (< 1e-4 rad)");
        }
    }
    return ok;
}

// 2. Hermite -TangentIn monotonicity & Centripetal Catmull-Rom cusp freedom (C42-01)
bool Test_HermiteAndCentripetalCatmullRom() {
    bool ok = true;

    KiteSpline::NativeSpline hermite;
    hermite.Mode = KiteSpline::SplineInterpolationMode::Hermite;
    hermite.ControlPoints = {
        KiteSpline::SplineControlPoint{{0.0f, 0.0f, 0.0f}, {-2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 6.0f, 0.0f, 0u, 0u},
        KiteSpline::SplineControlPoint{{10.0f, 0.0f, 0.0f}, {-2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 6.0f, 0.0f, 0u, 0u}
    };
    KiteSpline::SplineArcLengthTable hTable;
    hTable.BuildLocal(hermite, 32u);
    ok &= Check(std::abs(hTable.TotalLength() - 10.0f) < 1e-3f,
                "Hermite straight line with default TangentIn=(-2,0,0) must have zero overshoot (length == 10.0)");
    float prevX = -1.0f;
    for (int i = 0; i <= 20; ++i) {
        const auto s = hTable.SampleAtParam(static_cast<float>(i) / 20.0f);
        ok &= Check(s.Position[0] >= prevX - 1e-5f, "Hermite position along +X must be monotonic");
        prevX = s.Position[0];
    }

    KiteSpline::NativeSpline centripetal;
    centripetal.Mode = KiteSpline::SplineInterpolationMode::CatmullRom;
    centripetal.Tension = 0.0f;
    centripetal.ControlPoints = {
        KiteSpline::SplineControlPoint{{0.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}},
        KiteSpline::SplineControlPoint{{1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}},
        KiteSpline::SplineControlPoint{{1.02f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}},
        KiteSpline::SplineControlPoint{{20.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}}
    };
    KiteSpline::SplineArcLengthTable cTable;
    cTable.BuildLocal(centripetal, 32u);
    // Samples spanning middle tiny segment [1.0, 1.02] must remain cusp-free (+X forward, no wild loop)
    for (int i = 32; i <= 64; ++i) {
        const auto& e = cTable.Entries()[static_cast<std::size_t>(i)];
        ok &= Check(e.Tangent[0] > 0.5f && e.Position[0] >= 0.99f && e.Position[0] <= 1.03f,
                    "Centripetal Catmull-Rom must stay cusp-free across tiny non-uniform span");
    }
    return ok;
}

// 3. Closed-loop holonomy twist closure (C42-01)
bool Test_ClosedLoopHolonomyClosure() {
    bool ok = true;
    KiteSpline::NativeSpline loop;
    loop.Mode = KiteSpline::SplineInterpolationMode::CatmullRom;
    loop.ClosedLoop = true;
    loop.ControlPoints.clear();
    for (int i = 0; i < 8; ++i) {
        const float a = static_cast<float>(i) * (2.0f * kPi / 8.0f);
        KiteSpline::SplineControlPoint cp{};
        cp.Position = {std::cos(a) * 15.0f, std::sin(a * 2.0f) * 5.0f, std::sin(a) * 15.0f};
        cp.Width = 6.0f;
        loop.ControlPoints.push_back(cp);
    }

    KiteSpline::SplineArcLengthTable table;
    table.BuildLocal(loop, 16u);
    const auto& first = table.Entries().front();
    const auto& last = table.Entries().back();
    const float dotR = std::clamp(
        first.Right[0] * last.Right[0] + first.Right[1] * last.Right[1] + first.Right[2] * last.Right[2],
        -1.0f, 1.0f);
    const float twistDeg = std::acos(dotR) * (180.0f / kPi);
    ok &= Check(twistDeg < 0.01f, "Closed-loop holonomy closure twist error must be < 0.01 deg");
    return ok;
}

// 4. SplineMeshDeformer axis detection & right-handed winding (C42-01)
bool Test_SplineMeshDeformerRightHanded() {
    bool ok = true;
    KiteSpline::NativeSpline curved;
    curved.Mode = KiteSpline::SplineInterpolationMode::CatmullRom;
    curved.ControlPoints = {
        KiteSpline::SplineControlPoint{{0.0f, 0.0f, 0.0f}},
        KiteSpline::SplineControlPoint{{6.0f, 0.0f, 4.0f}},
        KiteSpline::SplineControlPoint{{12.0f, 0.0f, 0.0f}}
    };
    KiteSpline::SplineArcLengthTable table;
    table.BuildLocal(curved, 16u);

    auto makeQuadPatch = [](bool alongX) {
        std::vector<Kite::SDK::ProceduralVertexPOD> verts(4);
        for (auto& v : verts) {
            v.Normal[1] = 1.0f;
            v.Tangent[0] = 1.0f;
            v.Tangent[3] = 1.0f;
        }
        float bmin[3]{}, bmax[3]{};
        if (alongX) {
            // Length 3.0 along +X, width 1.0 along Z (spans [-0.5, 0.5] in Z, [0, 3] in X)
            verts[0].Position[0] = 0.0f; verts[0].Position[2] = -0.5f;
            verts[1].Position[0] = 3.0f; verts[1].Position[2] = -0.5f;
            verts[2].Position[0] = 3.0f; verts[2].Position[2] =  0.5f;
            verts[3].Position[0] = 0.0f; verts[3].Position[2] =  0.5f;
            bmin[0] = 0.0f; bmin[1] = 0.0f; bmin[2] = -0.5f;
            bmax[0] = 3.0f; bmax[1] = 0.0f; bmax[2] =  0.5f;
            // CCW +Y-up: (v1-v0)x(v3-v0) = (+X)x(+Z) = -Y, so CCW +Y-up is {0, 3, 2, 0, 2, 1}
        } else {
            // Length 2.0 along +Z, width 1.0 along X
            verts[0].Position[0] = -0.5f; verts[0].Position[2] = 0.0f;
            verts[1].Position[0] =  0.5f; verts[1].Position[2] = 0.0f;
            verts[2].Position[0] =  0.5f; verts[2].Position[2] = 2.0f;
            verts[3].Position[0] = -0.5f; verts[3].Position[2] = 2.0f;
            bmin[0] = -0.5f; bmin[1] = 0.0f; bmin[2] = 0.0f;
            bmax[0] =  0.5f; bmax[1] = 0.0f; bmax[2] = 2.0f;
        }
        const std::vector<std::uint32_t> inds{0u, 3u, 2u, 0u, 2u, 1u};
        return std::tuple{verts, inds, std::array<float, 3>{bmin[0], bmin[1], bmin[2]},
                          std::array<float, 3>{bmax[0], bmax[1], bmax[2]}};
    };

    auto verifyWindingUp = [&](const KiteSpline::DeformedMeshResult& res, const char* label) {
        if (!Check(!res.Vertices.empty() && res.Indices.size() >= 6u, label)) return false;
        for (std::size_t i = 0u; i + 2u < res.Indices.size(); i += 3u) {
            const auto& p0 = res.Vertices[res.Indices[i + 0u]].Position;
            const auto& p1 = res.Vertices[res.Indices[i + 1u]].Position;
            const auto& p2 = res.Vertices[res.Indices[i + 2u]].Position;
            const float ux = p1[0] - p0[0], uy = p1[1] - p0[1], uz = p1[2] - p0[2];
            const float vx = p2[0] - p0[0], vy = p2[1] - p0[1], vz = p2[2] - p0[2];
            const float nx = uy * vz - uz * vy;
            const float ny = uz * vx - ux * vz;
            const float nz = ux * vy - uy * vx;
            const float nLen = std::sqrt(nx*nx + ny*ny + nz*nz);
            if (!Check(nLen > 1e-6f && (ny / nLen) > 0.7f, label)) return false;
        }
        return true;
    };

    {
        const auto [vZ, iZ, mnZ, mxZ] = makeQuadPatch(false);
        const auto defZ = KiteSpline::SplineMeshDeformer::DeformAlongSpline(table, vZ, iZ, mnZ.data(), mxZ.data());
        ok &= verifyWindingUp(defZ, "+Z-elongated mesh deformation must maintain +Y CCW winding");
    }
    {
        const auto [vX, iX, mnX, mxX] = makeQuadPatch(true);
        const auto defX = KiteSpline::SplineMeshDeformer::DeformAlongSpline(table, vX, iX, mnX.data(), mxX.data());
        ok &= verifyWindingUp(defX, "+X-elongated mesh deformation must auto-select PosX and maintain +Y CCW winding");
        // Approx 14m curved spline tiled by 3m piece -> ~5 pieces (20 verts), NOT 15 pieces along Z width!
        ok &= Check(defX.Vertices.size() <= 32u,
                    "+X-elongated mesh must tile along X length (not falsely along Z thickness)");
    }
    return ok;
}

// 5. spline-native-v3 roundtrip & SplineCooker parity (C42-02)
bool Test_SchemaV3AndCookerParity() {
    bool ok = true;
    KiteSpline::NativeSpline s;
    s.Mode = KiteSpline::SplineInterpolationMode::Hermite;
    s.ForwardAxis = KiteSpline::SplineForwardAxis::PosX;
    s.Tension = 0.35f;
    s.ChunkLength = 96.0f;
    s.CreaseAngleDeg = 42.0f;
    s.StartCap = true;
    s.EndCap = true;
    s.DeformerAxis = KiteSpline::SplineDeformAxis::NegX;
    s.DeformerScaleToWidth = true;
    s.DeformerLateralOffset = 1.25f;
    s.DeformerVerticalOffset = -0.5f;
    s.DeformerRangeStart = 0.1f;
    s.DeformerRangeEnd = 0.9f;
    s.DeformerMaterialPath = "Assets/Mats/Rail.kiteasset";
    s.DeformerStartCapMeshPath = "Assets/Meshes/CapStart.kiteasset";
    s.DeformerEndCapMeshPath = "Assets/Meshes/CapEnd.kiteasset";
    s.MaterialSlots = {"Assets/Mats/Asphalt.kiteasset", "Assets/Mats/Curb.kiteasset"};
    s.AttributeNames[0] = "TrafficSpeed";
    s.AttributeNames[3] = "Wetness";
    s.ControlPoints[0].TangentMode = KiteSpline::SplineKnotTangentMode::Aligned;
    s.ControlPoints[0].HeightScale = 1.75f;
    s.ControlPoints[0].CustomAttributes[0] = 65.0f;
    s.ControlPoints[1].CustomAttributes[3] = 0.8f;

    const std::string text = s.Write();
    KiteSpline::NativeSpline r;
    ok &= Check(text.rfind("spline-native-v3", 0) == 0 && r.Read(text),
                "NativeSpline::Read must parse spline-native-v3");
    ok &= Check(r.ForwardAxis == KiteSpline::SplineForwardAxis::PosX &&
                std::abs(r.Tension - 0.35f) < 1e-4f &&
                std::abs(r.ChunkLength - 96.0f) < 1e-4f &&
                std::abs(r.CreaseAngleDeg - 42.0f) < 1e-4f &&
                r.StartCap && r.EndCap &&
                r.DeformerAxis == KiteSpline::SplineDeformAxis::NegX &&
                r.DeformerScaleToWidth &&
                r.MaterialSlots.size() == 2u && r.MaterialSlots[1] == "Assets/Mats/Curb.kiteasset" &&
                r.AttributeNames[0] == "TrafficSpeed" && r.AttributeNames[3] == "Wetness" &&
                r.ControlPoints[0].TangentMode == KiteSpline::SplineKnotTangentMode::Aligned &&
                std::abs(r.ControlPoints[0].HeightScale - 1.75f) < 1e-4f &&
                std::abs(r.ControlPoints[0].CustomAttributes[0] - 65.0f) < 1e-4f &&
                std::abs(r.ControlPoints[1].CustomAttributes[3] - 0.8f) < 1e-4f,
                "All spline-native-v3 fields and custom attributes must roundtrip accurately");

    Kite::ParsedPassiveSpline cooked{};
    ok &= Check(Kite::SplineCooker::ParsePassiveSplinePayload(text, cooked) &&
                cooked.Mode == Kite::CookedSplineInterpolationMode::Hermite &&
                cooked.MaterialSlots.size() == 2u &&
                cooked.ControlPoints.size() == 2u &&
                cooked.ControlPoints[0].TangentMode == 3u &&
                std::abs(cooked.ControlPoints[0].HeightScale - 1.75f) < 1e-4f,
                "SplineCooker::ParsePassiveSplinePayload must parse spline-native-v3 in parity with runtime");

    return ok;
}

// 6. Curve editing operations (C42-03)
bool Test_CurveEditingOperations() {
    bool ok = true;

    KiteSpline::NativeSpline bez;
    bez.Mode = KiteSpline::SplineInterpolationMode::CubicBezier;
    bez.ControlPoints = {
        KiteSpline::SplineControlPoint{{0.0f, 0.0f, 0.0f}, {-2.0f, 0.0f, -2.0f}, {3.0f, 2.0f, 4.0f}},
        KiteSpline::SplineControlPoint{{12.0f, 1.0f, 0.0f}, {-3.0f, 2.0f, -4.0f}, {3.0f, -2.0f, 4.0f}}
    };
    KiteSpline::SplineArcLengthTable beforeTable;
    beforeTable.BuildLocal(bez, 32u);
    const float lenBefore = beforeTable.TotalLength();

    std::uint32_t insIdx = 0u;
    ok &= Check(KiteSpline::InsertPointOnSegment(bez, lenBefore * 0.45f, &insIdx) && insIdx == 1u &&
                bez.ControlPoints.size() == 3u,
                "InsertPointOnSegment must split Bezier segment at index 1");
    KiteSpline::SplineArcLengthTable afterTable;
    afterTable.BuildLocal(bez, 32u);
    ok &= Check(std::abs(afterTable.TotalLength() - lenBefore) < 5e-3f,
                "De Casteljau Bezier split must preserve arc length");
    for (int i = 0; i <= 20; ++i) {
        const float u = static_cast<float>(i) / 20.0f;
        const auto a = beforeTable.SampleAtParam(u);
        const auto b = afterTable.SampleAtParam(u);
        const float err = std::hypot(a.Position[0] - b.Position[0],
                                     std::hypot(a.Position[1] - b.Position[1], a.Position[2] - b.Position[2]));
        ok &= Check(err < 2e-2f, "De Casteljau split must preserve exact curve shape");
    }

    KiteSpline::NativeSpline reversed = bez;
    KiteSpline::ReverseSpline(reversed);
    ok &= Check(std::abs(reversed.ControlPoints.front().Position[0] - 12.0f) < 1e-4f &&
                std::abs(reversed.ControlPoints.back().Position[0]) < 1e-4f,
                "ReverseSpline must reverse control point order");

    KiteSpline::NativeSpline resampled = bez;
    ok &= Check(KiteSpline::ResampleUniform(resampled, 2.0f) && resampled.ControlPoints.size() >= 5u,
                "ResampleUniform must produce uniformly spaced control points");

    KiteSpline::NativeSpline colinear;
    colinear.Mode = KiteSpline::SplineInterpolationMode::Linear;
    colinear.ControlPoints.clear();
    for (int i = 0; i < 10; ++i) {
        colinear.ControlPoints.push_back(KiteSpline::SplineControlPoint{{static_cast<float>(i) * 2.0f, 0.0f, 0.0f}});
    }
    ok &= Check(KiteSpline::SimplifyRDP(colinear, 0.1f) && colinear.ControlPoints.size() == 2u,
                "SimplifyRDP must collapse collinear interior knots");

    KiteSpline::NativeSpline jagged = bez;
    ok &= Check(KiteSpline::SmoothPositions(jagged, 2u, 0.5f), "SmoothPositions must succeed");

    KiteSpline::SplineControlPoint cp{};
    cp.TangentMode = KiteSpline::SplineKnotTangentMode::Mirrored;
    cp.TangentOut = {4.0f, 1.0f, -2.0f};
    KiteSpline::EnforceKnotTangentConstraint(cp, true);
    ok &= Check(std::abs(cp.TangentIn[0] + 4.0f) < 1e-4f && std::abs(cp.TangentIn[2] - 2.0f) < 1e-4f,
                "Mirrored constraint must mirror TangentIn from TangentOut");

    return ok;
}

// 7. BVH ClosestPoint speedup, WorldLUT/SourceMesh cache & Edit transform propagation (C42-04)
bool Test_BVHAndRuntimeCaches() {
    bool ok = true;

    // BVH ClosestPoint accuracy and >= 20x speedup over uncached Build() + scan
    KiteSpline::NativeSpline winding;
    winding.Mode = KiteSpline::SplineInterpolationMode::CatmullRom;
    winding.ControlPoints.clear();
    for (int i = 0; i < 100; ++i) {
        const float t = static_cast<float>(i) * 0.3f;
        winding.ControlPoints.push_back(KiteSpline::SplineControlPoint{
            {t * 5.0f, std::sin(t) * 2.0f, std::cos(t * 0.7f) * 8.0f}
        });
    }
    KiteSpline::SplineArcLengthTable cachedTable;
    cachedTable.BuildLocal(winding, 16u);

    const auto midSample = cachedTable.SampleAtParam(0.63f);
    const float queryPos[3]{
        midSample.Position[0] + midSample.Right[0] * 1.5f,
        midSample.Position[1] + 0.5f,
        midSample.Position[2] + midSample.Right[2] * 1.5f
    };
    const auto bvhClosest = cachedTable.ClosestPoint(queryPos);
    ok &= Check(std::abs(bvhClosest.Distance - midSample.Distance) < 0.25f,
                "BVH ClosestPoint must accurately locate closest point on 100-knot spline");

    constexpr int kQueries = 250;
    volatile float sink = 0.0f;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kQueries; ++i) {
        KiteSpline::SplineArcLengthTable rebuilt;
        rebuilt.BuildLocal(winding, 16u);
        sink += rebuilt.ClosestPoint(queryPos).Distance;
    }
    const auto t1 = std::chrono::steady_clock::now();
    for (int i = 0; i < kQueries; ++i) {
        sink += cachedTable.ClosestPoint(queryPos).Distance;
    }
    const auto t2 = std::chrono::steady_clock::now();
    (void)sink;

    const double uncachedNs = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    const double cachedNs = std::max(1.0, static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t2 - t1).count()));
    const double speedup = uncachedNs / cachedNs;
    std::cout << "[INFO] Cached BVH ClosestPoint speedup over uncached rebuild: " << speedup << "x\n";
    ok &= Check(speedup >= 20.0, "Cached LUT + BVH ClosestPoint must achieve >= 20x speedup");

    // Live DLL cache & transform propagation check
    Kite::EngineSubsystemRegistry& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!Check(subsystems.InitAll(&dagErr), "InitAll subsystems")) return false;

    Kite::PluginRuntime::RegistrationRegistry registry;
    Kite::PluginServiceSession session(registry);
    std::string bindErr;
    if (!Check(session.Bind(bindErr), "Bind PluginServiceSession")) {
        subsystems.ShutdownAll();
        return false;
    }

    LoadedRuntimeDll runtimeDll;
    ok &= Check(runtimeDll.Load(KITE_TEST_SPLINE_RUNTIME_DLL_PATH, session, registry),
                "Load KiteTestSplineRuntimeDll");

    Kite::PluginRuntime::NativePlugin consumer;
    Kite::PluginRuntime::StaticModule cMod{};
    cMod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
        static const Kite::PluginRuntime::PluginDescriptor d{
            sizeof(Kite::PluginRuntime::PluginDescriptor), Kite::PluginRuntime::kPluginAbiVersion,
            "kite.test.m42_consumer", "M42Consumer", CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint()
        };
        return &d;
    };
    cMod.Start = &MockConsumer::Start;
    cMod.Stop = &MockConsumer::Stop;
    Kite::PluginRuntime::LoadRequest cReq{};
    cReq.Expected.PluginId = "kite.test.m42_consumer";
    cReq.Expected.ModuleName = "M42Consumer";
    cReq.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    cReq.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    cReq.Expected.Configuration = CurrentBuildConfig();
    cReq.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    cReq.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(cReq);
    std::string cErr;
    ok &= Check(consumer.LoadStatic(cReq, cMod, registry, cErr), "Load mock consumer");

    using FnGetStats = void (*)(std::uint64_t*, std::uint64_t*, std::uint64_t*, std::uint64_t*) noexcept;
    using FnRebuildNow = void (*)(void*) noexcept;
    using FnSetDeformer = void (*)(void*, const char*) noexcept;
    using FnPollXf = bool (*)(void*) noexcept;
    auto fnGetStats = runtimeDll.Resolve<FnGetStats>("kite_spline_get_cache_stats");
    auto fnRebuildNow = runtimeDll.Resolve<FnRebuildNow>("kite_spline_rebuild_now");
    auto fnSetDeformer = runtimeDll.Resolve<FnSetDeformer>("kite_spline_set_deformer_mesh");
    auto fnPollXf = runtimeDll.Resolve<FnPollXf>("kite_spline_poll_transform_change");
    ok &= Check(fnGetStats && fnRebuildNow && fnSetDeformer && fnPollXf,
                "Resolve new M42 Wave 0 cache & transform exports");

    const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "kite_m42_cache_test";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir / "Meshes", ec);

    Kite::KiteMeshSource meshSrc;
    meshSrc.Vertices = {{-1,0,0}, {1,0,0}, {1,0,2}, {-1,0,2}};
    meshSrc.Normals = {{0,1,0}, {0,1,0}, {0,1,0}, {0,1,0}};
    meshSrc.UVs = {{0,0}, {1,0}, {1,1}, {0,1}};
    meshSrc.Indices = {0, 3, 2, 0, 2, 1};
    meshSrc.BoundingSize = {2, 0.1f, 2};
    meshSrc.HalfExtent = {1, 0.05f, 1};
    Kite::AssetSerializer::SaveToKiteText(tempDir / "Meshes" / "Guard.kiteasset", meshSrc);
    const std::filesystem::path prevAssetDir = Kite::FileSystem::GetAssetDirectory();
    Kite::FileSystem::SetAssetDirectory(tempDir);

    if (ok && MockConsumer::s_Bus && MockConsumer::s_Runtime) {
        Kite::Scene scene;
        const std::uint64_t sceneId = scene.GetInstanceId();

        int modEvents = 0;
        std::uint64_t subId = 0u;
        MockConsumer::s_Bus->SubscribePluginEvent(
            MockConsumer::s_Bus->User, MockConsumer::s_Owner,
            Kite::SDK::Contracts::kSplineModifiedEventTopic,
            [](void* u, std::uint64_t, const char*, const void*, std::uint32_t) {
                ++(*static_cast<int*>(u));
            },
            &modEvents, &subId);

        Kite::Entity spEnt = scene.CreateEntity("CachedSpline");
        spEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t spUuid = static_cast<std::uint64_t>(spEnt.GetUUID());
        scene.DeserializeExtension(
            spEnt, MakePluginSectionName("kite.spline/Spline"),
            MakePluginSectionLines(2u, true, false, winding.Write()));
        scene.UpdateWorldTransforms();

        void* rawSpline = MockConsumer::s_Runtime->GetComponent(
            MockConsumer::s_Runtime->User, runtimeDll.Plugin.GetHostApi()->owner_id,
            {sceneId, spUuid}, "kite.spline/Spline");
        ok &= Check(rawSpline != nullptr, "Resolve CachedSpline raw pointer");

        // Deformer mesh RAM cache check
        fnSetDeformer(rawSpline, "Meshes/Guard.kiteasset");
        fnRebuildNow(rawSpline);
        fnRebuildNow(rawSpline);
        fnRebuildNow(rawSpline);
        std::uint64_t wBuilds = 0u, wHits = 0u, mReads = 0u, mHits = 0u;
        fnGetStats(&wBuilds, &wHits, &mReads, &mHits);
        ok &= Check(mReads == 1u && mHits >= 2u,
                    "Source mesh RAM cache must limit disk reads to 1 across repeated rebuilds");

        // WorldTable cache check across 200 PluginBus ClosestPoint queries
        const auto* bus = static_cast<const Kite::SDK::Contracts::SplineCurveInterfaceV1*>(
            MockConsumer::s_Bus->QueryPluginInterface(
                MockConsumer::s_Bus->User, MockConsumer::s_Owner,
                Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                sizeof(Kite::SDK::Contracts::SplineCurveInterfaceV1)));
        ok &= Check(bus != nullptr, "Query kSplineCurveInterfaceV1");
        Kite::SDK::Contracts::SplineSampleV1 outSample{};
        for (int q = 0; q < 200; ++q) {
            (void)bus->ClosestPoint(bus->User, sceneId, spUuid, queryPos, &outSample);
        }
        fnGetStats(&wBuilds, &wHits, &mReads, &mHits);
        ok &= Check(wBuilds == 1u && wHits >= 199u,
                    "200 PluginBus queries without transform change must build WorldTable once and hit 199+ times");

        // Edit-mode transform change invalidates cache & publishes SplineModifiedEventV1
        const int beforeEvents = modEvents;
        spEnt.GetComponent<Kite::TransformComponent>().Translation.x = 50.0f;
        scene.UpdateWorldTransforms();
        ok &= Check(fnPollXf(rawSpline) && modEvents > beforeEvents,
                    "Edit-mode TransformComponent move must emit SplineModifiedEventV1");
        const float movedQuery[3]{queryPos[0] + 50.0f, queryPos[1], queryPos[2]};
        ok &= Check(bus->ClosestPoint(bus->User, sceneId, spUuid, movedQuery, &outSample) &&
                        outSample.Position[0] > 40.0f,
                    "WorldTable must rebuild with new TransformComponent position after move");

        fnGetStats(&wBuilds, &wHits, &mReads, &mHits);
        ok &= Check(wBuilds == 2u, "WorldTable build count must increment from 1 to 2 after transform change");

        scene.Clear();
    }

    Kite::FileSystem::SetAssetDirectory(prevAssetDir);
    std::filesystem::remove_all(tempDir, ec);
    consumer.Stop();
    session.Stop();
    subsystems.ShutdownAll();
    return ok;
}

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    bool ok = true;
    ok &= Test_RightHandedFrameQuaternions();
    ok &= Test_HermiteAndCentripetalCatmullRom();
    ok &= Test_ClosedLoopHolonomyClosure();
    ok &= Test_SplineMeshDeformerRightHanded();
    ok &= Test_SchemaV3AndCookerParity();
    ok &= Test_CurveEditingOperations();
    ok &= Test_BVHAndRuntimeCaches();

    if (!ok) {
        std::cerr << "KiteM42SplineMathAndCacheTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM42SplineMathAndCacheTests PASSED\n";
    return 0;
}
