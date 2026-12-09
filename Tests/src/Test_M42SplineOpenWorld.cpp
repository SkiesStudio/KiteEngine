#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>

#include <KiteSpline/NativeSpline.hpp>
#include <KiteSpline/SplineCurve.hpp>
#include <KiteSpline/SplineExtruder.hpp>
#include <KiteSpline/SplineFollower.hpp>
#include <KiteSpline/SplineJunction.hpp>
#include <KiteSpline/SplineMeshDeformer.hpp>
#include <KiteSpline/SplineScatter.hpp>
#include <KiteSpline/SplineWaterRibbon.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr float kPi = 3.14159265359f;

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

template <int Tag>
struct LoadedPluginDll {
    HMODULE Handle = nullptr;
    Kite::PluginRuntime::NativePlugin Plugin;

    using FnDescriptor = const Kite::PluginRuntime::PluginDescriptor* (*)() noexcept;
    using FnStart = bool (*)(const Kite::PluginRuntime::PluginHostApi*) noexcept;
    using FnStop = void (*)() noexcept;

    static inline FnDescriptor s_Desc = nullptr;
    static inline FnStart s_Start = nullptr;
    static inline FnStop s_Stop = nullptr;

    bool Load(const char* utf8Path,
              const char* pluginId,
              const char* moduleName,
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
        req.Expected.PluginId = pluginId;
        req.Expected.ModuleName = moduleName;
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

    void Unload() {
        Plugin.Stop();
        if (Handle) {
            FreeLibrary(Handle);
            Handle = nullptr;
        }
    }

    ~LoadedPluginDll() { Unload(); }
};

struct HeadlessEditorStub {
    Kite::SDK::EditorServices Services{};
    std::vector<std::string> InspectorTypeIds;

    HeadlessEditorStub() {
        Services.StructSize = sizeof(Services);
        Services.Version = Kite::SDK::Version;
        Services.User = this;
        Services.Context = [](void* u) noexcept -> const void* { return u; };
        Services.RegisterInspector = [](void* u, std::uint64_t, const char* typeId,
                                        Kite::SDK::InspectorDraw, void*) noexcept -> bool {
            if (!u || !typeId) return false;
            static_cast<HeadlessEditorStub*>(u)->InspectorTypeIds.emplace_back(typeId);
            return true;
        };
        Services.Text = [](void*, const char*) noexcept {};
        Services.DragFloat = [](void*, const char*, float*, float) noexcept -> bool { return false; };
        Services.Button = [](void*, const char*) noexcept -> bool { return false; };
    }
};

struct MockEventListener {
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::PluginBusService* s_Bus = nullptr;
    inline static std::vector<Kite::SDK::Contracts::SplineFollowerEventV1> s_FollowerEvents;

    static bool Start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_Bus = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        if (!s_Bus || !s_Bus->SubscribePluginEvent) return false;
        std::uint64_t subId = 0u;
        return s_Bus->SubscribePluginEvent(
            s_Bus->User, s_Owner, Kite::SDK::Contracts::kSplineFollowerEventTopic,
            [](void*, std::uint64_t, const char*, const void* data, std::uint32_t bytes) {
                if (data && bytes >= sizeof(Kite::SDK::Contracts::SplineFollowerEventV1)) {
                    Kite::SDK::Contracts::SplineFollowerEventV1 ev{};
                    std::memcpy(&ev, data, sizeof(ev));
                    s_FollowerEvents.push_back(ev);
                }
            },
            nullptr, &subId) == Kite::SDK::PluginBusStatus::Ok;
    }

    static void Stop() noexcept {
        s_Bus = nullptr;
        s_Owner = 0u;
    }
};

std::array<float, 3> RotateVecByQuat(const float q[4], const float v[3]) {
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

bool Test_ChunkedMultiMaterialCreasesCapsAndClosedUV() {
    bool ok = true;

    KiteSpline::NativeSpline sp;
    sp.Mode = KiteSpline::SplineInterpolationMode::Linear;
    sp.ProfileKind = KiteSpline::SplineProfileKind::CrownedRoadWithCurbs;
    sp.ChunkLength = 64.0f;
    sp.CreaseAngleDeg = 35.0f;
    sp.StartCap = true;
    sp.EndCap = true;
    sp.UVTileLength = 4.0f;
    sp.Step = 4.0f;
    sp.MaterialSlots = {"road.kmat", "curb.kmat"};
    sp.ControlPoints.clear();
    sp.ControlPoints.push_back({{0.0f, 0.0f, 0.0f}, {-1,0,0}, {1,0,0}, 8.0f, 0.0f, 0u, 0u});
    sp.ControlPoints.push_back({{200.0f, 0.0f, 0.0f}, {-1,0,0}, {1,0,0}, 8.0f, 0.0f, 0u, 0u});

    const KiteSpline::ExtrudedSplineResult withCaps = KiteSpline::SplineExtruder::Build(sp, 3u);
    sp.StartCap = false;
    sp.EndCap = false;
    const KiteSpline::ExtrudedSplineResult noCaps = KiteSpline::SplineExtruder::Build(sp, 3u);

    std::set<std::uint32_t> seenChunks, seenSlots;
    bool allHave3Lods = !withCaps.Chunks.empty();
    bool tightChunkBounds = !withCaps.Chunks.empty();
    for (const auto& ch : withCaps.Chunks) {
        seenChunks.insert(ch.ChunkIndex);
        seenSlots.insert(ch.MaterialSlot);
        allHave3Lods &= (ch.LODs.size() == 3u);
        const float spanX = ch.LocalBoundsMax[0] - ch.LocalBoundsMin[0];
        tightChunkBounds &= (spanX > 5.0f && spanX < 85.0f);
    }
    ok &= Check(withCaps.Chunks.size() >= 8u && seenChunks.size() >= 4u &&
                    seenSlots.count(0u) == 1u && seenSlots.count(1u) == 1u &&
                    allHave3Lods && tightChunkBounds,
                "Test 1: 200m spline must emit >=4 chunks x 2 slots (>=8 chunks) with 3 LODs & tight bounds");

    ok &= Check(withCaps.LODs[0].Indices.size() > noCaps.LODs[0].Indices.size(),
                "Test 1: StartCap/EndCap must add cap triangles vs uncapped extrusion");

    // Verify 90-degree curb corner emits split vertices with distinct normals (dot < 0.2)
    bool sawCreaseSplit = false;
    const auto& verts = noCaps.LODs[0].Vertices;
    for (std::size_t i = 0u; i < verts.size(); ++i) {
        if (std::abs(verts[i].Position[0] - 0.0f) > 0.1f) continue;
        for (std::size_t j = i + 1u; j < verts.size(); ++j) {
            const float dx = verts[i].Position[0] - verts[j].Position[0];
            const float dy = verts[i].Position[1] - verts[j].Position[1];
            const float dz = verts[i].Position[2] - verts[j].Position[2];
            if (dx * dx + dy * dy + dz * dz < 1e-4f) {
                const float dotN = verts[i].Normal[0] * verts[j].Normal[0] +
                                   verts[i].Normal[1] * verts[j].Normal[1] +
                                   verts[i].Normal[2] * verts[j].Normal[2];
                if (dotN < 0.2f) {
                    sawCreaseSplit = true;
                    break;
                }
            }
        }
        if (sawCreaseSplit) break;
    }
    ok &= Check(sawCreaseSplit, "Test 1: Sharp >= 35 deg curb corner must split vertices cleanly");

    // Closed-loop integer UV seam lock
    KiteSpline::NativeSpline loopSp;
    loopSp.Mode = KiteSpline::SplineInterpolationMode::Linear;
    loopSp.ClosedLoop = true;
    loopSp.UVTileLength = 7.0f;
    loopSp.ChunkLength = 0.0f;
    loopSp.ControlPoints.clear();
    loopSp.ControlPoints.push_back({{0,0,0}, {-1,0,0}, {1,0,0}, 6.0f, 0.0f, 0u, 0u});
    loopSp.ControlPoints.push_back({{40,0,0}, {-1,0,0}, {1,0,0}, 6.0f, 0.0f, 0u, 0u});
    loopSp.ControlPoints.push_back({{40,0,40}, {-1,0,0}, {1,0,0}, 6.0f, 0.0f, 0u, 0u});
    loopSp.ControlPoints.push_back({{0,0,40}, {-1,0,0}, {1,0,0}, 6.0f, 0.0f, 0u, 0u});
    const auto loopRes = KiteSpline::SplineExtruder::Build(loopSp, 1u);
    float maxV = 0.0f;
    for (const auto& v : loopRes.LODs[0].Vertices) maxV = std::max(maxV, v.TexCoord[1]);
    ok &= Check(maxV >= 1.0f && std::abs(maxV - std::round(maxV)) < 1e-3f,
                "Test 1: Closed-loop spline UV V must lock onto an exact integer seam");

    return ok;
}

bool Test_Deformer20AxisRangeCapsAndChunks() {
    bool ok = true;

    KiteSpline::NativeSpline sp;
    sp.Mode = KiteSpline::SplineInterpolationMode::Linear;
    sp.ControlPoints.clear();
    sp.ControlPoints.push_back({{0.0f, 0.0f, 0.0f}, {-1,0,0}, {1,0,0}, 8.0f, 0.0f, 0u, 0u});
    sp.ControlPoints.push_back({{40.0f, 0.0f, 0.0f}, {-1,0,0}, {1,0,0}, 8.0f, 0.0f, 0u, 0u});
    KiteSpline::SplineArcLengthTable table;
    table.BuildLocal(sp, 16u);

    auto makeBoxX = [](float lenX, float halfZ, float heightY) {
        std::vector<Kite::SDK::ProceduralVertexPOD> vs(4);
        vs[0] = {{0.0f, 0.0f, -halfZ}, {0,1,0}, {1,0,0,1}, {0,0}, {1,1,1,1}};
        vs[1] = {{lenX, 0.0f, -halfZ}, {0,1,0}, {1,0,0,1}, {1,0}, {1,1,1,1}};
        vs[2] = {{lenX, heightY, halfZ}, {0,1,0}, {1,0,0,1}, {1,1}, {1,1,1,1}};
        vs[3] = {{0.0f, heightY, halfZ}, {0,1,0}, {1,0,0,1}, {0,1}, {1,1,1,1}};
        std::vector<std::uint32_t> ids{0, 2, 1, 0, 3, 2};
        return std::make_pair(std::move(vs), std::move(ids));
    };

    const auto [srcV, srcI] = makeBoxX(4.0f, 0.5f, 1.0f);
    const auto [capV, capI] = makeBoxX(1.0f, 0.5f, 1.0f);
    const float srcMin[3]{0.0f, 0.0f, -0.5f}, srcMax[3]{4.0f, 1.0f, 0.5f};
    const float capMin[3]{0.0f, 0.0f, -0.5f}, capMax[3]{1.0f, 1.0f, 0.5f};

    KiteSpline::SplineMeshDeformOptions opts{};
    opts.DeformAxis = KiteSpline::SplineDeformAxis::PosX;
    opts.ScaleToSplineWidth = true;
    opts.LateralOffset = 2.0f;
    opts.VerticalOffset = 1.0f;
    opts.RangeStart01 = 0.25f;
    opts.RangeEnd01 = 0.75f;
    opts.ChunkLength = 10.0f;
    opts.StartCapVertices = &capV;
    opts.StartCapIndices = &capI;
    opts.StartCapBoundsMin3 = capMin;
    opts.StartCapBoundsMax3 = capMax;
    opts.EndCapVertices = &capV;
    opts.EndCapIndices = &capI;
    opts.EndCapBoundsMin3 = capMin;
    opts.EndCapBoundsMax3 = capMax;

    const auto res = KiteSpline::SplineMeshDeformer::DeformAlongSpline(table, srcV, srcI, srcMin, srcMax, opts);
    ok &= Check(res.Chunks.size() >= 2u, "Test 2: Deformer 2.0 with ChunkLength=10 over 20m span must emit >=2 chunks");
    ok &= Check(res.LocalBoundsMin[0] >= 8.5f && res.LocalBoundsMax[0] <= 31.5f,
                "Test 2: Range [0.25..0.75] + 1m caps along 40m spline must stay within [8.5, 31.5]");
    ok &= Check(std::abs(res.LocalBoundsMin[1] - 1.0f) < 0.05f && res.LocalBoundsMax[1] >= 1.95f,
                "Test 2: VerticalOffset=1.0 must lift deformed mesh above y=1.0");
    ok &= Check(res.LocalBoundsMax[2] - res.LocalBoundsMin[2] >= 7.5f,
                "Test 2: ScaleToSplineWidth=true must expand 1m mesh width to ~8m spline width");

    return ok;
}

bool Test_ScatterAlongAndClosedAreaFill() {
    bool ok = true;

    KiteSpline::NativeSpline openSp;
    openSp.Mode = KiteSpline::SplineInterpolationMode::Linear;
    openSp.ControlPoints.clear();
    openSp.ControlPoints.push_back({{0,0,0}, {-1,0,0}, {1,0,0}, 6.0f, 0.0f, 0u, 0u});
    openSp.ControlPoints.push_back({{40,0,0}, {-1,0,0}, {1,0,0}, 6.0f, 0.0f, 0u, 0u});
    KiteSpline::SplineArcLengthTable openTbl;
    openTbl.BuildLocal(openSp, 16u);

    KiteSpline::NativeSplineScatter along{};
    along.DistributionMode = static_cast<std::uint32_t>(KiteSpline::SplineScatterMode::AlongCurve);
    along.Spacing = 4.0f;
    along.Seed = 2026u;
    along.PositionJitter = 0.0f;
    KiteSpline::BuiltSplineScatterBatch batchA{}, batchB{};
    ok &= Check(KiteSpline::SplineScatterBuilder::Build(along, openTbl, nullptr, 0u, batchA) &&
                    KiteSpline::SplineScatterBuilder::Build(along, openTbl, nullptr, 0u, batchB) &&
                    batchA.Instances.size() == 11u &&
                    std::abs(batchA.Instances[5].TransformRow0[3] - batchB.Instances[5].TransformRow0[3]) < 1e-5f,
                "Test 3: AlongCurve scatter must emit deterministic count=11 matching seed");

    KiteSpline::NativeSpline square;
    square.Mode = KiteSpline::SplineInterpolationMode::Linear;
    square.ClosedLoop = true;
    square.ControlPoints.clear();
    square.ControlPoints.push_back({{0,0,0}, {-1,0,0}, {1,0,0}, 4.0f, 0.0f, 0u, 0u});
    square.ControlPoints.push_back({{20,0,0}, {-1,0,0}, {1,0,0}, 4.0f, 0.0f, 0u, 0u});
    square.ControlPoints.push_back({{20,0,20}, {-1,0,0}, {1,0,0}, 4.0f, 0.0f, 0u, 0u});
    square.ControlPoints.push_back({{0,0,20}, {-1,0,0}, {1,0,0}, 4.0f, 0.0f, 0u, 0u});
    KiteSpline::SplineArcLengthTable sqTbl;
    sqTbl.BuildLocal(square, 16u);

    KiteSpline::NativeSplineScatter fill{};
    fill.DistributionMode = static_cast<std::uint32_t>(KiteSpline::SplineScatterMode::ClosedAreaFill);
    fill.Density = 0.25f;
    fill.PositionJitter = 0.35f;
    KiteSpline::BuiltSplineScatterBatch fillBatch{};
    ok &= Check(KiteSpline::SplineScatterBuilder::Build(fill, sqTbl, nullptr, 0u, fillBatch) &&
                    fillBatch.Instances.size() >= 15u,
                "Test 3: ClosedAreaFill inside 20x20 square must scatter >=15 instances");
    bool allInside = true;
    for (const auto& inst : fillBatch.Instances) {
        if (inst.TransformRow0[3] < -1e-2f || inst.TransformRow0[3] > 20.01f ||
            inst.TransformRow2[3] < -1e-2f || inst.TransformRow2[3] > 20.01f) {
            allInside = false;
            break;
        }
    }
    ok &= Check(allInside, "Test 3: All ClosedAreaFill instances must fall strictly inside [0..20]x[0..20]");
    return ok;
}

bool Test_Follower20AndJunctionStatic() {
    bool ok = true;

    KiteSpline::NativeSplineFollower v1;
    ok &= Check(v1.Read("spline-follower-v1 42 7.5 12.0 2 1 0 1.5 -0.5") &&
                    v1.TargetSplineEntityUUID == 42u && std::abs(v1.Speed - 7.5f) < 1e-4f,
                "Test 4: Lossless Read of spline-follower-v1");
    v1.Duration = 4.0f;
    v1.NormalizedProgress = 0.25f;
    v1.EaseMode = static_cast<std::uint32_t>(KiteSpline::SplineEaseMode::EaseInOut);
    v1.ForwardAxis = static_cast<std::uint32_t>(KiteSpline::SplineForwardAxis::PosZ);
    v1.UseKinematicPhysics = true;
    v1.PreviewInEditMode = true;
    const std::string v2Str = v1.Write();
    KiteSpline::NativeSplineFollower v2;
    ok &= Check(v2.Read(v2Str) && v2.UseKinematicPhysics && v2.PreviewInEditMode &&
                    v2.EaseMode == 3u && v2.ForwardAxis == 1u && std::abs(v2.Duration - 4.0f) < 1e-4f,
                "Test 4: spline-follower-v2 roundtrip");

    KiteSpline::NativeSpline sp;
    sp.Mode = KiteSpline::SplineInterpolationMode::Linear;
    sp.ControlPoints.clear();
    sp.ControlPoints.push_back({{0,0,0}, {-1,0,0}, {1,0,0}, 6.0f, 0.0f, 0u, 0u});
    sp.ControlPoints.push_back({{100,0,0}, {-1,0,0}, {1,0,0}, 6.0f, 0.0f, 0u, 0u});
    KiteSpline::SplineArcLengthTable tbl;
    tbl.BuildLocal(sp, 16u);

    KiteSpline::NativeSplineFollower eased;
    eased.Duration = 2.0f;
    eased.LoopMode = static_cast<std::uint32_t>(KiteSpline::SplineFollowLoopMode::Clamp);
    eased.EaseMode = static_cast<std::uint32_t>(KiteSpline::SplineEaseMode::EaseInOut);
    Kite::SDK::Transform xf{{0,0,0},{1,0,0,0},{1,1,1}};
    eased.Step(tbl, 0.2f, xf); // t=0.1 -> smoothstep(0.1) = 0.028 * 100 = 2.8m (< 10m linear!)
    const float posAt01 = xf.Position[0];
    eased.Step(tbl, 0.7f, xf); // t=0.45
    const float posBeforeMid = xf.Position[0];
    eased.Step(tbl, 0.2f, xf); // t=0.55
    const float deltaMid = xf.Position[0] - posBeforeMid; // linear 0.2s = 10m; smoothstep mid = 14.9m
    ok &= Check(posAt01 < 5.0f && deltaMid > 13.0f,
                "Test 4: EaseInOut Follower must move slower near t=0.1 and faster through t=0.5");

    Kite::SDK::Transform xfNegZ{{0,0,0},{1,0,0,0},{1,1,1}}, xfPosZ{{0,0,0},{1,0,0,0},{1,1,1}};
    KiteSpline::NativeSplineFollower fNegZ, fPosZ;
    fNegZ.ForwardAxis = static_cast<std::uint32_t>(KiteSpline::SplineForwardAxis::NegZ);
    fPosZ.ForwardAxis = static_cast<std::uint32_t>(KiteSpline::SplineForwardAxis::PosZ);
    fNegZ.EvaluateAtNormalizedProgress(tbl, 0.5f, xfNegZ);
    fPosZ.EvaluateAtNormalizedProgress(tbl, 0.5f, xfPosZ);
    const float localNegZ[3]{0.0f, 0.0f, -1.0f}, localPosZ[3]{0.0f, 0.0f, 1.0f};
    const auto worldFwdA = RotateVecByQuat(xfNegZ.Rotation, localNegZ);
    const auto worldFwdB = RotateVecByQuat(xfPosZ.Rotation, localPosZ);
    ok &= Check(std::abs(xfPosZ.Position[0] - 50.0f) < 1e-2f &&
                    worldFwdA[0] > 0.99f && worldFwdB[0] > 0.99f,
                "Test 4: ApplyPreviewTransform & NegZ/PosZ ForwardAxis must orient exact +X tangent");

    // Check Junction zero radial Z-fighting between hub (r <= hubRadius) and arm flares (r >= hubRadius)
    for (int topo = 0; topo < 4; ++topo) {
        KiteSpline::NativeSplineJunction junc;
        junc.Topology = static_cast<KiteSpline::JunctionTopology>(topo);
        junc.DefaultWidth = 8.0f;
        junc.FilletRadius = 3.0f;
        junc.InnerIslandRadius = 3.0f;
        const auto arms = KiteSpline::SplineJunctionBuilder::BuildDefaultOrSortedArms(junc, {});
        KiteSpline::BuiltJunctionMesh built{};
        ok &= Check(KiteSpline::SplineJunctionBuilder::Build(junc, arms, 0u, built),
                    "Test 5: Junction static build must succeed for all 4 topologies");
        const float hubRadius = (topo == 3)
            ? std::max(junc.InnerIslandRadius + junc.DefaultWidth, junc.DefaultWidth * 0.9f + junc.FilletRadius)
            : std::max(junc.DefaultWidth * 0.65f + junc.FilletRadius, 3.0f);
        bool overlapped = false;
        for (std::size_t ti = 0u; ti + 2u < built.Indices.size(); ti += 3u) {
            const float r0 = std::hypot(built.Vertices[built.Indices[ti + 0]].Position[0],
                                        built.Vertices[built.Indices[ti + 0]].Position[2]);
            const float r1 = std::hypot(built.Vertices[built.Indices[ti + 1]].Position[0],
                                        built.Vertices[built.Indices[ti + 1]].Position[2]);
            const float r2 = std::hypot(built.Vertices[built.Indices[ti + 2]].Position[0],
                                        built.Vertices[built.Indices[ti + 2]].Position[2]);
            const float minR = std::min({r0, r1, r2});
            const float maxR = std::max({r0, r1, r2});
            // A connector triangle has vertices starting at hubRadius+ and reaching apronReach+ (> hubRadius+1)
            // No triangle may span across strictly interior (< hubRadius-0.2) AND far exterior (> hubRadius+1.0)
            if (minR < hubRadius - 0.2f && maxR > hubRadius + 1.0f) {
                overlapped = true;
                break;
            }
        }
        ok &= Check(!overlapped, "Test 5: Junction hub and arm aprons must not overlap radially (zero Z-fighting)");
    }

    // WaterRibbon 2.0 ShorelineBlendWidth + ClosedLoop
    KiteSpline::NativeSpline canal;
    canal.Mode = KiteSpline::SplineInterpolationMode::Linear;
    canal.ClosedLoop = true;
    canal.Step = 2.0f;
    canal.ControlPoints.clear();
    canal.ControlPoints.push_back({{0,0,0}, {-1,0,0}, {1,0,0}, 10.0f, 0.0f, 0u, 0u});
    canal.ControlPoints.push_back({{30,0,0}, {-1,0,0}, {1,0,0}, 10.0f, 0.0f, 0u, 0u});
    canal.ControlPoints.push_back({{30,0,30}, {-1,0,0}, {1,0,0}, 10.0f, 0.0f, 0u, 0u});
    canal.ControlPoints.push_back({{0,0,30}, {-1,0,0}, {1,0,0}, 10.0f, 0.0f, 0u, 0u});

    KiteSpline::NativeWaterRibbon ribbon;
    ribbon.Width = 10.0f;
    ribbon.Depth = 2.0f;
    ribbon.ShorelineBlendWidth = 2.0f;
    KiteSpline::BuiltWaterRibbonMesh waterMesh{};
    const Kite::SDK::Transform ident{{0,0,0},{1,0,0,0},{1,1,1}};
    ok &= Check(KiteSpline::SplineWaterRibbonBuilder::Build(ribbon, canal, ident, ident, nullptr, 0u, 0u, waterMesh),
                "Test 6: Build closed-loop WaterRibbon");
    const std::size_t rowCount = waterMesh.Vertices.size() / 5u;
    const auto& bankLeft = waterMesh.Vertices[0];
    const auto& centerVert = waterMesh.Vertices[2];
    const auto& firstVert = waterMesh.Vertices[2];
    const auto& lastVert = waterMesh.Vertices[(rowCount - 1u) * 5u + 2u];
    const float seamDist = std::hypot(firstVert.Position[0] - lastVert.Position[0],
                                      firstVert.Position[2] - lastVert.Position[2]);
    ok &= Check(bankLeft.Color[3] < 0.05f && centerVert.Color[3] > 0.95f &&
                    seamDist < 1e-3f && std::abs(lastVert.TexCoord[1] - std::round(lastVert.TexCoord[1])) < 1e-3f,
                "Test 6: WaterRibbon ShorelineBlendWidth must fade banks and lock closed-loop seam/UV");
    // Closed-loop omits 4 end-cap triangles (only 4 sides per slice)
    const std::size_t expectedClosedSensorIdx = (rowCount - 1u) * 4u * 6u;
    ok &= Check(waterMesh.SensorIndices.size() == expectedClosedSensorIdx,
                "Test 6: Closed-loop WaterRibbon sensor must omit blocking end-cap walls");

    return ok;
}

bool Test_LiveRuntimeWave2() {
    bool ok = true;

    Kite::EngineSubsystemRegistry& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!Check(subsystems.InitAll(&dagErr), "InitAll subsystems")) return false;
    const bool physHere = !Kite::PhysicsEngine::IsInitialized();
    if (physHere) Kite::PhysicsEngine::Init();
    struct PhysGuard {
        bool Owned = false;
        ~PhysGuard() { if (Owned && Kite::PhysicsEngine::IsInitialized()) Kite::PhysicsEngine::Shutdown(); }
    } physGuard{physHere};

    HeadlessEditorStub editorStub;
    Kite::PluginRuntime::RegistrationRegistry registry;
    Kite::PluginServiceSession session(registry);
    std::string bindErr;
    if (!Check(session.Bind(bindErr), "Bind PluginServiceSession")) {
        subsystems.ShutdownAll();
        return false;
    }
    ok &= Check(KiteEditorHost_BindV1(&editorStub.Services), "KiteEditorHost_BindV1");
    session.SetEditorServices(KiteEditorHost_GetV1(), {});

    LoadedPluginDll<0> runtimeDll;
    LoadedPluginDll<1> editorDll;
    ok &= Check(runtimeDll.Load(KITE_TEST_SPLINE_RUNTIME_DLL_PATH, "kite.spline", "SplineRuntime", session, registry),
                "Load KiteTestSplineRuntimeDll");
    ok &= Check(editorDll.Load(KITE_TEST_SPLINE_EDITOR_DLL_PATH, "kite.spline", "SplineEditor", session, registry),
                "Load KiteTestSplineEditorDll");

    // Listener plugin for FollowerEventV1
    Kite::PluginRuntime::NativePlugin listener;
    Kite::PluginRuntime::StaticModule lMod{};
    lMod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
        static const Kite::PluginRuntime::PluginDescriptor d{
            sizeof(Kite::PluginRuntime::PluginDescriptor), Kite::PluginRuntime::kPluginAbiVersion,
            "kite.test.m42_listener", "M42Listener", CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint()
        };
        return &d;
    };
    lMod.Start = &MockEventListener::Start;
    lMod.Stop = &MockEventListener::Stop;
    Kite::PluginRuntime::LoadRequest lReq{};
    lReq.Expected.PluginId = "kite.test.m42_listener";
    lReq.Expected.ModuleName = "M42Listener";
    lReq.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    lReq.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    lReq.Expected.Configuration = CurrentBuildConfig();
    lReq.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    lReq.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(lReq);
    std::string lDiag;
    ok &= Check(listener.LoadStatic(lReq, lMod, registry, lDiag), "Load M42Listener");

    // Check 5th component Editor registration
    std::vector<Kite::RegisteredEntityTemplateInfo> templates;
    session.GetRegisteredEntityTemplates(templates);
    ok &= Check(!editorStub.InspectorTypeIds.empty() &&
                    editorStub.InspectorTypeIds[0] == "kite.spline/Spline" &&
                    std::find(editorStub.InspectorTypeIds.begin(), editorStub.InspectorTypeIds.end(),
                              "kite.spline/SplineScatter") != editorStub.InspectorTypeIds.end() &&
                    std::any_of(templates.begin(), templates.end(),
                                [](const auto& t) { return t.TemplateId == "kite.spline/ScatterTemplate"; }),
                "Test 3: SplineEditor must register SplineScatter Inspector & ScatterTemplate keeping Spline first");

    auto fnProxyCount = runtimeDll.Resolve<std::uint32_t (*)(const void*) noexcept>("kite_spline_get_render_proxy_count");
    auto fnScatterCount = runtimeDll.Resolve<std::uint32_t (*)(const void*) noexcept>("kite_scatter_get_instance_count");
    auto fnScatterBatch = runtimeDll.Resolve<std::uint64_t (*)(const void*) noexcept>("kite_scatter_get_batch_id");
    auto fnScatterRebuild = runtimeDll.Resolve<void (*)(void*) noexcept>("kite_scatter_rebuild_now");
    auto fnJuncSnap = runtimeDll.Resolve<bool (*)(void*) noexcept>("kite_junction_snap_connected_arms");
    auto fnGetPt = runtimeDll.Resolve<bool (*)(void*, std::uint32_t, float*, float*, float*, float*, float*) noexcept>("kite_spline_get_point");
    ok &= Check(fnProxyCount && fnScatterCount && fnScatterBatch && fnScatterRebuild && fnJuncSnap && fnGetPt,
                "Resolve Wave 2 runtime C-ABI exports");

    const std::uint64_t sOwner = runtimeDll.Plugin.GetHostApi()->owner_id;
    const auto* rt = &session.Services();

    if (ok) {
        Kite::Scene scene;
        Kite::PhysicsScene physicsScene{};
        const std::uint64_t sid = scene.GetInstanceId();

        // 1. Live chunked + multi-material spline proxy count check
        KiteSpline::NativeSpline spChunk;
        spChunk.Mode = KiteSpline::SplineInterpolationMode::Linear;
        spChunk.ProfileKind = KiteSpline::SplineProfileKind::CrownedRoadWithCurbs;
        spChunk.ChunkLength = 64.0f;
        spChunk.MaterialSlots = {"road.kmat", "curb.kmat"};
        spChunk.ControlPoints.clear();
        spChunk.ControlPoints.push_back({{0,0,0}, {-1,0,0}, {1,0,0}, 8.0f, 0.0f, 0u, 0u});
        spChunk.ControlPoints.push_back({{200,0,0}, {-1,0,0}, {1,0,0}, 8.0f, 0.0f, 0u, 0u});
        Kite::Entity chunkEnt = scene.CreateEntity("ChunkRoad");
        chunkEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t chunkUuid = static_cast<std::uint64_t>(chunkEnt.GetUUID());
        scene.DeserializeExtension(chunkEnt, MakePluginSectionName("kite.spline/Spline"),
                                   MakePluginSectionLines(2u, true, false, spChunk.Write()));
        void* rawChunk = rt->GetComponent(rt->User, sOwner, {sid, chunkUuid}, "kite.spline/Spline");
        ok &= Check(rawChunk && fnProxyCount(rawChunk) >= 8u,
                    "Test 1 Runtime: Chunked multi-material road must register >=8 render proxies");

        // 2. Live SplineScatter UpsertInstancedBatch check
        KiteSpline::NativeSplineScatter sc{};
        sc.TargetSplineEntityUUID = chunkUuid;
        sc.DistributionMode = static_cast<std::uint32_t>(KiteSpline::SplineScatterMode::AlongCurve);
        sc.Spacing = 10.0f;
        sc.MeshPath = "Meshes/Post.kiteasset";
        Kite::Entity scEnt = scene.CreateEntity("GuardPosts");
        scEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t scUuid = static_cast<std::uint64_t>(scEnt.GetUUID());
        scene.DeserializeExtension(scEnt, MakePluginSectionName("kite.spline/SplineScatter"),
                                   MakePluginSectionLines(1u, true, true, sc.Write()));
        void* rawSc = rt->GetComponent(rt->User, sOwner, {sid, scUuid}, "kite.spline/SplineScatter");
        ok &= Check(rawSc && fnScatterCount(rawSc) == 21u && fnScatterBatch(rawSc) != 0u,
                    "Test 3 Runtime: SplineScatter must allocate GPU InstancedBatchId and 21 instances");

        // 3. Live Follower 2.0 event publication check
        KiteSpline::NativeSplineFollower fol{};
        fol.TargetSplineEntityUUID = chunkUuid;
        fol.Duration = 0.25f;
        fol.LoopMode = static_cast<std::uint32_t>(KiteSpline::SplineFollowLoopMode::Clamp);
        fol.EaseMode = static_cast<std::uint32_t>(KiteSpline::SplineEaseMode::EaseInOut);
        Kite::Entity folEnt = scene.CreateEntity("Cart");
        folEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t folUuid = static_cast<std::uint64_t>(folEnt.GetUUID());
        scene.DeserializeExtension(folEnt, MakePluginSectionName("kite.spline/SplineFollower"),
                                   MakePluginSectionLines(1u, true, true, fol.Write()));

        // 4. Rotated 90 deg Junction + Snap Arms check
        KiteSpline::NativeSpline armSp;
        armSp.Mode = KiteSpline::SplineInterpolationMode::Linear;
        armSp.ControlPoints.clear();
        armSp.ControlPoints.push_back({{0, 0, 20}, {-1,0,0}, {1,0,0}, 6.0f, 0.0f, 0u, 0u});
        armSp.ControlPoints.push_back({{0, 0, 50}, {-1,0,0}, {1,0,0}, 6.0f, 0.0f, 0u, 0u});
        Kite::Entity armEnt = scene.CreateEntity("NorthArm");
        armEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t armUuid = static_cast<std::uint64_t>(armEnt.GetUUID());
        scene.DeserializeExtension(armEnt, MakePluginSectionName("kite.spline/Spline"),
                                   MakePluginSectionLines(2u, true, false, armSp.Write()));

        KiteSpline::NativeSplineJunction rotJunc;
        rotJunc.Topology = KiteSpline::JunctionTopology::T;
        rotJunc.DefaultWidth = 6.0f;
        rotJunc.Arms.push_back({armUuid, 0u, 6.0f, 0.0f, 0.0f, true});
        Kite::Entity jEnt = scene.CreateEntity("RotJunction");
        auto& jXf = jEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        jXf.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3{0.0f, 1.0f, 0.0f});
        const std::uint64_t jUuid = static_cast<std::uint64_t>(jEnt.GetUUID());
        scene.DeserializeExtension(jEnt, MakePluginSectionName("kite.spline/Junction"),
                                   MakePluginSectionLines(1u, true, true, rotJunc.Write()));
        scene.UpdateWorldTransforms();

        void* rawArm = rt->GetComponent(rt->User, sOwner, {sid, armUuid}, "kite.spline/Spline");
        void* rawJ = rt->GetComponent(rt->User, sOwner, {sid, jUuid}, "kite.spline/Junction");
        ok &= Check(rawJ && fnJuncSnap(rawJ), "Test 5 Runtime: kite_junction_snap_connected_arms must succeed");
        float snappedPt[3]{};
        ok &= Check(rawArm && fnGetPt(rawArm, 0u, snappedPt, nullptr, nullptr, nullptr, nullptr) &&
                        std::abs(snappedPt[2]) < 15.0f && snappedPt[2] > 5.0f,
                    "Test 5 Runtime: Snap Arms must move detached endpoint (z=20) closer onto junction apron");

        // 5. Physical WaterRibbon 2.0 volume buoyancy & velocity drag
        KiteSpline::NativeSpline riverSp;
        riverSp.Mode = KiteSpline::SplineInterpolationMode::Linear;
        riverSp.ControlPoints.clear();
        riverSp.ControlPoints.push_back({{0, 2.0f, 200.0f}, {-1,0,0}, {1,0,0}, 12.0f, 0.0f, 0u, 0u});
        riverSp.ControlPoints.push_back({{80, 2.0f, 200.0f}, {-1,0,0}, {1,0,0}, 12.0f, 0.0f, 0u, 0u});
        Kite::Entity riverEnt = scene.CreateEntity("PhysicsRiver");
        riverEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t riverUuid = static_cast<std::uint64_t>(riverEnt.GetUUID());
        scene.DeserializeExtension(riverEnt, MakePluginSectionName("kite.spline/Spline"),
                                   MakePluginSectionLines(2u, true, false, riverSp.Write()));
        KiteSpline::NativeWaterRibbon wr{};
        wr.TargetSplineEntityUUID = riverUuid;
        wr.Width = 12.0f;
        wr.Depth = 4.0f;
        wr.FlowSpeed = 3.0f;
        wr.BuoyancyDensity = 1200.0f;
        wr.DragCoefficient = 3.0f;
        wr.EnableSensor = true;
        scene.DeserializeExtension(riverEnt, MakePluginSectionName("kite.spline/WaterRibbon"),
                                   MakePluginSectionLines(1u, true, true, wr.Write()));

        auto makeBody = [&](const char* name, float x, float y, float scale, float mass) {
            Kite::Entity b = scene.CreateEntity(name);
            auto& xf = b.AddComponent<Kite::TransformComponent>(glm::vec3{x, y, 200.0f});
            xf.Scale = glm::vec3{scale};
            b.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Sphere, 0.5f);
            auto& rb = b.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);
            rb.Mass = mass;
            rb.GravityFactor = 1.0f;
            rb.LinearDamping = 0.05f;
            return b;
        };

        Kite::Entity smallBody = makeBody("SmallBuoy", 15.0f, 0.5f, 1.0f, 40.0f);
        Kite::Entity bigBody = makeBody("BigBuoy", 30.0f, 0.5f, 2.0f, 40.0f);
        Kite::Entity fastBody = makeBody("FastSwimmer", 45.0f, 0.5f, 1.0f, 10.0f);

        scene.UpdateWorldTransforms();
        MockEventListener::s_FollowerEvents.clear();
        scene.OnRuntimeStart(&physicsScene);
        physicsScene.SetLinearVelocity(fastBody.GetComponent<Kite::RigidBody3D>().RuntimeBodyID, {-15.0f, 0.0f, 0.0f});

        for (int step = 0; step < 25; ++step) {
            scene.ExecuteFixedTick(1.0f / 60.0f, &physicsScene);
        }

        const float smallY = smallBody.GetComponent<Kite::TransformComponent>().Translation.y;
        const float bigY = bigBody.GetComponent<Kite::TransformComponent>().Translation.y;
        const float fastVx = physicsScene.GetLinearVelocity(fastBody.GetComponent<Kite::RigidBody3D>().RuntimeBodyID).x;
        const float smallVx = physicsScene.GetLinearVelocity(smallBody.GetComponent<Kite::RigidBody3D>().RuntimeBodyID).x;
        ok &= Check(bigY > smallY + 0.05f,
                    "Test 6 Runtime: 2x volume body must receive stronger Archimedes lift than 1x body at same mass");
        ok &= Check(smallVx > 0.05f && fastVx > -10.0f,
                    "Test 6 Runtime: Stationary body must drift downstream and -15 m/s body must decelerate via drag");

        bool sawReachedEnd = false;
        for (const auto& ev : MockEventListener::s_FollowerEvents) {
            if (ev.FollowerEntityId == folUuid && ev.EventKind == 1u) sawReachedEnd = true;
        }
        ok &= Check(sawReachedEnd &&
                        std::abs(folEnt.GetComponent<Kite::TransformComponent>().Translation.x - 200.0f) < 0.25f,
                    "Test 4 Runtime: Follower must reach end of 200m spline in 0.25s and publish ReachedEnd event");

        scene.OnRuntimeStop(&physicsScene);
        scene.Clear();
    }

    listener.Stop();
    editorDll.Unload();
    runtimeDll.Unload();
    KiteEditorHost_UnbindV1(editorStub.Services.User);
    session.Stop();
    subsystems.ShutdownAll();
    return ok;
}

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    bool ok = true;
    ok &= Test_ChunkedMultiMaterialCreasesCapsAndClosedUV();
    ok &= Test_Deformer20AxisRangeCapsAndChunks();
    ok &= Test_ScatterAlongAndClosedAreaFill();
    ok &= Test_Follower20AndJunctionStatic();
    ok &= Test_LiveRuntimeWave2();

    if (!ok) {
        std::cerr << "KiteM42SplineOpenWorldTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM42SplineOpenWorldTests PASSED\n";
    return 0;
}
