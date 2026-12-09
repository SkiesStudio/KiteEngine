#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/Components.hpp>
#include <Kite/CookManifest.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Package.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/SplineCooker.hpp>

#include <KiteSpline/NativeSpline.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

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

    void Unload() {
        Plugin.Stop();
        if (Handle) {
            FreeLibrary(Handle);
            Handle = nullptr;
        }
    }

    ~LoadedPluginDll() { Unload(); }
};

class SplineApiTestScript final : public Kite::ScriptableEntity {
public:
    Kite::Entity TargetSpline{};
    bool Verified = false;
    bool MutatedOk = false;

    void OnUpdate(Kite::Timestep) override {
        if (!TargetSpline || Verified) return;

        const float len0 = GetSplineLength(TargetSpline);
        const std::uint32_t count0 = GetSplinePointCount(TargetSpline);
        const auto midSample = SampleSplineAtParam(TargetSpline, 0.5f);
        const auto pt0 = GetSplineControlPoint(TargetSpline, 0u);
        const float attrMid = SampleSplineAttribute(TargetSpline, 0u, len0 * 0.5f, -1.0f);

        const float det = glm::determinant(glm::mat3_cast(midSample.Orientation));
        const bool readOk =
            std::abs(len0 - 20.0f) < 0.05f &&
            count0 == 2u &&
            midSample.Valid &&
            std::abs(midSample.Position.z - 10.0f) < 0.1f &&
            std::abs(midSample.Param - 0.5f) < 0.02f &&
            det > 0.99f &&
            pt0.Valid &&
            glm::length(pt0.Position - glm::vec3{0.0f, 0.0f, 0.0f}) < 1e-3f &&
            attrMid > 4.5f && attrMid < 5.5f;

        const bool writeOk = ClearSplinePoints(TargetSpline) &&
            AddSplinePoint(TargetSpline, {0.0f, 0.0f, 0.0f}, 6.0f, 0.0f) &&
            AddSplinePoint(TargetSpline, {0.0f, 0.0f, 15.0f}, 6.0f, 0.0f) &&
            AddSplinePoint(TargetSpline, {0.0f, 0.0f, 30.0f}, 6.0f, 0.0f) &&
            SetSplinePoint(TargetSpline, 1u, {5.0f, 0.0f, 15.0f}, 8.0f, 5.0f) &&
            RebuildSpline(TargetSpline);
        bool mutatedCheck = false;
        if (writeOk) {
            const std::uint32_t count1 = GetSplinePointCount(TargetSpline);
            const float len1 = GetSplineLength(TargetSpline);
            const auto pt1 = GetSplineControlPoint(TargetSpline, 1u);
            mutatedCheck = (count1 == 3u) &&
                           (len1 > 30.5f) &&
                           pt1.Valid &&
                           (std::abs(pt1.Position.x - 5.0f) < 1e-3f) &&
                           (std::abs(pt1.Width - 8.0f) < 1e-3f) &&
                           (std::abs(pt1.RollDeg - 5.0f) < 1e-3f);
        }

        MutatedOk = mutatedCheck;
        Verified = readOk && mutatedCheck;
        if (!Verified) {
            std::cerr << "  [DIAG Test1] len0=" << len0 << " count0=" << count0
                      << " midValid=" << midSample.Valid << " midZ=" << midSample.Position.z
                      << " param=" << midSample.Param << " det=" << det
                      << " pt0Valid=" << pt0.Valid << " attrMid=" << attrMid
                      << " readOk=" << readOk << " writeOk=" << writeOk
                      << " mutatedCheck=" << mutatedCheck << "\n";
        }
    }
};

// Test 1: ScriptableEntity ABI v5 Spline read/write API (C42-12)
bool Test_ScriptableEntitySplineReadWriteAPI() {
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] InitAll: " << dagErr << "\n";
        return false;
    }

    Kite::PluginRuntime::RegistrationRegistry registry;
    Kite::PluginServiceSession session(registry);
    std::string bindErr;
    bool ok = Check(session.Bind(bindErr), "Test 1: PluginServiceSession::Bind must succeed");

    LoadedPluginDll<1> runtimeDll;
    ok &= Check(runtimeDll.Load(KITE_TEST_SPLINE_RUNTIME_DLL_PATH,
                                "kite.spline", "SplineRuntime", session, registry),
                "Test 1: Load KiteTestSplineRuntimeDll");

    if (ok) {
        Kite::Scene scene;
        Kite::Entity splineEnt = scene.CreateEntity("GameplaySpline");
        splineEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});

        KiteSpline::NativeSpline sp{};
        sp.Mode = KiteSpline::SplineInterpolationMode::Linear;
        sp.ClosedLoop = false;
        sp.Width = 6.0f;
        sp.ForwardAxis = KiteSpline::SplineForwardAxis::NegZ;
        sp.ControlPoints.clear();
        KiteSpline::SplineControlPoint p0{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}, 6.0f, 0.0f, 0u, 0u};
        p0.CustomAttributes[0] = 1.0f;
        KiteSpline::SplineControlPoint p1{{0.0f, 0.0f, 20.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}, 6.0f, 0.0f, 0u, 0u};
        p1.CustomAttributes[0] = 9.0f;
        sp.ControlPoints.push_back(p0);
        sp.ControlPoints.push_back(p1);

        scene.DeserializeExtension(splineEnt, MakePluginSectionName("kite.spline/Spline"),
                                   MakePluginSectionLines(2u, true, false, sp.Write()));

        Kite::Entity scriptEnt = scene.CreateEntity("SplineScriptActor");
        auto& stack = scriptEnt.AddComponent<Kite::ScriptStackComponent>();
        stack.AddScript<SplineApiTestScript>("SplineApiTestScript");

        scene.UpdateWorldTransforms();
        scene.OnRuntimeStart(nullptr);

        auto* script = scriptEnt.GetComponent<Kite::ScriptStackComponent>().GetScript<SplineApiTestScript>();
        ok &= Check(script != nullptr, "Test 1: ScriptStackComponent must instantiate SplineApiTestScript");
        if (script) {
            script->TargetSpline = splineEnt;
            scene.ExecuteFrameScriptPhase(Kite::Timestep(0.016f));
            ok &= Check(script->Verified && script->MutatedOk,
                        "Test 1: ScriptableEntity ABI v5 spline read/write API (sample/attr/clear/add/set/rebuild) must pass");
        }

        scene.OnRuntimeStop(nullptr);
        scene.Clear();
    }

    runtimeDll.Unload();
    session.Stop();
    subsystems.ShutdownAll();
    return ok;
}

// Test 2: SplineCooker 3D bridge clearance (T003), crowned profile parity & passive Junction/Scatter parse
bool Test_SplineCookerParityBridgeAndPassivePayloads() {
    bool ok = true;

    auto makeCrossingSpline = [](float yBridge) {
        Kite::ParsedPassiveSpline sp{};
        sp.Mode = Kite::CookedSplineInterpolationMode::CatmullRom;
        sp.ClosedLoop = false;
        sp.Width = 4.0f;
        sp.Step = 2.0f;
        sp.ProfileKind = 0u;
        sp.Tension = 0.0f;
        sp.ControlPoints = {
            {{-10.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 4.0f},
            {{10.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 4.0f},
            {{10.0f, yBridge * 0.5f, 10.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 4.0f},
            {{0.0f, yBridge, -10.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 4.0f},
            {{0.0f, yBridge, 10.0f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 4.0f}
        };
        return sp;
    };

    const Kite::ParsedPassiveSpline overpass = makeCrossingSpline(6.0f);
    std::string reasonOverpass;
    ok &= Check(!Kite::SplineCooker::HasDegenerateOrSelfIntersectingSegments(overpass, &reasonOverpass),
                "Test 2: 3D overpass spline with >= 6m vertical clearance must NOT trigger 2D false self-intersection");

    const Kite::ParsedPassiveSpline flatCross = makeCrossingSpline(0.2f);
    std::string reasonFlat;
    ok &= Check(Kite::SplineCooker::HasDegenerateOrSelfIntersectingSegments(flatCross, &reasonFlat),
                "Test 2: Flat intersecting spline (< 2m vertical clearance) must be flagged as self-intersecting");

    // CrownedRoadWithCurbs parity (9 vertices per ring matching SplineExtruder)
    Kite::ParsedPassiveSpline crowned{};
    crowned.Mode = Kite::CookedSplineInterpolationMode::CatmullRom;
    crowned.Width = 8.0f;
    crowned.Step = 2.0f;
    crowned.ProfileKind = 1u; // CrownedRoadWithCurbs
    crowned.ControlPoints = {
        {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}, 8.0f},
        {{0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}, 8.0f},
        {{0.0f, 0.0f, 20.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}, 8.0f}
    };
    std::vector<glm::vec3> verts;
    std::vector<uint32_t> indices;
    Kite::SplineCooker::BuildExtrudedRoadTriangles(crowned, verts, indices);
    ok &= Check(!verts.empty() && !indices.empty() &&
                    (verts.size() % 9u) == 0u &&
                    (indices.size() % 3u) == 0u,
                "Test 2: CrownedRoadWithCurbs cooker mesh must match 9-vertex ring topology");

    // Passive Junction & Scatter parsing + Junction nav triangles
    const std::string juncPayload =
        "junction-native-v1 1 3.5 4.0 9.0 1 1 h:" + HexEncode("Materials/Asphalt.kmat") +
        " h:" + HexEncode("Asphalt") + " 3 "
        "123 0 9.0 0.0 0.0 1 "
        "456 0 8.0 120.0 0.0 1 "
        "789 0 8.0 240.0 0.0 1";
    Kite::ParsedPassiveJunction parsedJunc{};
    ok &= Check(Kite::SplineCooker::ParsePassiveJunctionPayload(juncPayload, parsedJunc) &&
                    parsedJunc.Topology == 1u &&
                    parsedJunc.MaterialPath == "Materials/Asphalt.kmat" &&
                    parsedJunc.ArmFallbackAnglesDeg.size() == 3u &&
                    parsedJunc.ArmWidths.size() == 3u,
                "Test 2: ParsePassiveJunctionPayload must extract material and arm topology");

    std::vector<glm::vec3> jVerts;
    std::vector<uint32_t> jIndices;
    Kite::SplineCooker::BuildJunctionNavTriangles(parsedJunc, jVerts, jIndices);
    ok &= Check(!jVerts.empty() && !jIndices.empty() && (jIndices.size() % 3u) == 0u,
                "Test 2: BuildJunctionNavTriangles must emit valid triangle soup");

    const std::string scatterPayload =
        "spline-scatter-v1 42 0 10.0 0.0 1 100 1.0 1.0 0.0 0.0 0.0 0.0 0.0 1 0 1 2.0 h:" +
        HexEncode("Meshes/GuardPost.kiteasset") + " h:" + HexEncode("Materials/Steel.kiteasset");
    Kite::ParsedPassiveScatter parsedScatter{};
    ok &= Check(Kite::SplineCooker::ParsePassiveScatterPayload(scatterPayload, parsedScatter) &&
                    parsedScatter.MeshPath == "Meshes/GuardPost.kiteasset" &&
                    parsedScatter.MaterialPath == "Materials/Steel.kiteasset" &&
                    parsedScatter.Visible,
                "Test 2: ParsePassiveScatterPayload must extract MeshPath and MaterialPath");

    return ok;
}

// Test 3: Pre-cooked .kitephys restore fast-path on Play start (C42-13)
bool Test_PreCookedSplinePhysicsRestoreFastPath() {
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] InitAll: " << dagErr << "\n";
        return false;
    }

    bool ok = true;
    const std::filesystem::path tempDir =
        std::filesystem::temp_directory_path() / "kite_m42_wave3_cookphys_test";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);
    const std::filesystem::path pkgPath = tempDir / "m42_test.kitepak";

    const std::uint64_t sceneUuid = 771122ull;
    const std::uint64_t splineUuid = 883344ull;

    // Build identical spline in ParsedPassiveSpline + NativeSpline
    Kite::ParsedPassiveSpline parsed{};
    parsed.Mode = Kite::CookedSplineInterpolationMode::Linear;
    parsed.ClosedLoop = false;
    parsed.Width = 6.0f;
    parsed.Step = 1.0f;
    parsed.ProfileKind = 0u;
    parsed.GenerateCollider = true;
    parsed.ControlPoints = {
        {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}, 6.0f},
        {{0.0f, 0.0f, 20.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}, 6.0f}
    };

    Kite::SplinePhysicsCookResult cookRes{};
    const auto key = Kite::SplineCooker::ComputeSplinePhysicsProductKey(
        sceneUuid, splineUuid, parsed, Kite::SHA256Digest{});
    ok &= Check(Kite::SplineCooker::CookSplinePhysicsBinary(parsed, key, cookRes) &&
                    cookRes.Success && !cookRes.CookedBytes.empty() && !cookRes.DerivedPath.empty(),
                "Test 3: SplineCooker::CookSplinePhysicsBinary must produce .kitephys bytes");

    if (ok) {
        Kite::CookManifest manifest;
        Kite::CookPhysicsShapeManifestEntry entry{};
        entry.AuthoredMeshRef = "scenes/m42_test.kitescene#" + std::to_string(splineUuid);
        entry.ShapeKindTag = "SplineRoadMesh";
        entry.DerivedPath = cookRes.DerivedPath;
        entry.JoltVersion = cookRes.JoltVersion;
        entry.JoltFeatures = cookRes.JoltFeatures;
        entry.TriangleOrVertexCount = cookRes.TriangleCount;
        entry.SourceRevision = 1u;
        manifest.AddPhysicsShape(entry);

        std::string manifestText;
        manifest.Serialize(manifestText);

        Kite::PackageWriter writer;
        ok &= Check(writer.Begin(pkgPath), "Test 3: PackageWriter::Begin must succeed");
        ok &= Check(writer.AddData(Kite::CookManifest::CanonicalPackagePath,
                                   manifestText.data(), manifestText.size(), Kite::UUID(9101ull), 1u, false),
                    "Test 3: PackageWriter AddData cook_manifest.txt");
        ok &= Check(writer.AddData(cookRes.DerivedPath,
                                   cookRes.CookedBytes.data(), cookRes.CookedBytes.size(),
                                   Kite::UUID(9102ull), 1u, false),
                    "Test 3: PackageWriter AddData .kitephys");
        ok &= Check(writer.Finish(), "Test 3: PackageWriter::Finish must succeed");
    }

    ok &= Check(Kite::FileSystem::MountPackage(pkgPath), "Test 3: FileSystem::MountPackage must succeed");

    Kite::PluginRuntime::RegistrationRegistry registry;
    Kite::PluginServiceSession session(registry);
    std::string bindErr;
    ok &= Check(session.Bind(bindErr), "Test 3: PluginServiceSession::Bind must succeed");

    LoadedPluginDll<2> runtimeDll;
    ok &= Check(runtimeDll.Load(KITE_TEST_SPLINE_RUNTIME_DLL_PATH,
                                "kite.spline", "SplineRuntime", session, registry),
                "Test 3: Load KiteTestSplineRuntimeDll");

    if (ok) {
        Kite::Scene scene;
        Kite::PhysicsScene physicsScene{};

        Kite::Entity roadEnt = scene.CreateEntityWithUUID(Kite::UUID(splineUuid), "CookedRoad");
        roadEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});

        KiteSpline::NativeSpline sp{};
        sp.Mode = KiteSpline::SplineInterpolationMode::Linear;
        sp.ClosedLoop = false;
        sp.Width = 6.0f;
        sp.GenerateCollider = true;
        sp.ControlPoints.clear();
        sp.ControlPoints.push_back({{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}, 6.0f, 0.0f, 0u, 0u});
        sp.ControlPoints.push_back({{0.0f, 0.0f, 20.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}, 6.0f, 0.0f, 0u, 0u});

        scene.DeserializeExtension(roadEnt, MakePluginSectionName("kite.spline/Spline"),
                                   MakePluginSectionLines(2u, true, false, sp.Write()));

        scene.UpdateWorldTransforms();
        scene.OnRuntimeStart(&physicsScene);

        ok &= Check(physicsScene.GetCookedShapeRestoreCount() >= 1u,
                    "Test 3: Play start must restore pre-cooked .kitephys SplineRoadMesh without runtime cooking");

        Kite::RayCastHit hit{};
        const bool rayHit = physicsScene.CastRay({0.0f, 10.0f, 10.0f}, {0.0f, -1.0f, 0.0f}, 30.0f, hit);
        ok &= Check(rayHit && std::abs(hit.Position.y) < 0.25f,
                    "Test 3: Restored .kitephys spline road collider must answer physics raycast");

        scene.OnRuntimeStop(&physicsScene);
        scene.Clear();
    }

    runtimeDll.Unload();
    session.Stop();
    Kite::FileSystem::UnmountPackage();
    std::filesystem::remove_all(tempDir, ec);
    subsystems.ShutdownAll();
    return ok;
}

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    bool ok = true;
    ok &= Test_ScriptableEntitySplineReadWriteAPI();
    ok &= Test_SplineCookerParityBridgeAndPassivePayloads();
    ok &= Test_PreCookedSplinePhysicsRestoreFastPath();

    if (!ok) {
        std::cerr << "KiteM42SplineGameplayAndCookerTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM42SplineGameplayAndCookerTests PASSED\n";
    return 0;
}
