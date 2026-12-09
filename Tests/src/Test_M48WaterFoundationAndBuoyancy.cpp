#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Plugin.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/WindComponents.hpp>
#include <Kite/WorldQueryRegistry.hpp>

#include <KiteWater/NativeWater.hpp>
#include <KiteWater/WaterGeometry.hpp>
#include <KiteWater/WaterWaveSolver.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <new>
#include <string>
#include <vector>

namespace {

thread_local bool g_TrackHeapAllocs = false;
thread_local std::uint64_t g_HeapAllocCount = 0ull;

} // namespace

void* operator new(std::size_t size) {
    if (g_TrackHeapAllocs) {
        ++g_HeapAllocCount;
    }
    if (void* p = std::malloc(size ? size : 1u)) {
        return p;
    }
    throw std::bad_alloc{};
}

void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

namespace {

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

bool AttachPluginComponent(Kite::Scene& scene,
                           Kite::Entity entity,
                           const char* typeId,
                           bool entityRefs,
                           const std::string& payload) {
    return scene.DeserializeExtension(
        entity,
        MakePluginSectionName(typeId),
        MakePluginSectionLines(1u, false, entityRefs, payload));
}

bool Check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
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

struct LoadedTestDll {
    HMODULE Handle = nullptr;
    Kite::PluginRuntime::NativePlugin Plugin;

    using FnDescriptor = const Kite::PluginRuntime::PluginDescriptor* (*)() noexcept;
    using FnStart = bool (*)(const Kite::PluginRuntime::PluginHostApi*) noexcept;
    using FnStop = void (*)() noexcept;

    static inline FnDescriptor s_ActiveDesc[4]{};
    static inline FnStart s_ActiveStart[4]{};
    static inline FnStop s_ActiveStop[4]{};

    template <std::size_t Slot>
    bool Load(const char* utf8Path,
              const char* expectedPluginId,
              const char* expectedModuleName,
              Kite::Plugin::ModuleKind kind,
              Kite::Plugin::ProductKind product,
              const char* sdkFingerprint,
              const char* toolchainFingerprint,
              Kite::PluginServiceSession& session,
              Kite::PluginRuntime::RegistrationRegistry& registry) {
        if (!utf8Path) return false;
        const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
        if (wideLen <= 0) return false;
        std::wstring widePath(static_cast<std::size_t>(wideLen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, widePath.data(), wideLen);

        Handle = LoadLibraryExW(
            widePath.c_str(),
            nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!Handle) return false;

        s_ActiveDesc[Slot] = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
        s_ActiveStart[Slot] = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
        s_ActiveStop[Slot] = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
        if (!s_ActiveDesc[Slot] || !s_ActiveStart[Slot] || !s_ActiveStop[Slot]) return false;

        Kite::PluginRuntime::StaticModule mod{};
        mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* { return s_ActiveDesc[Slot](); };
        mod.Start = [](const Kite::PluginRuntime::PluginHostApi* host) noexcept -> bool { return s_ActiveStart[Slot](host); };
        mod.Stop = []() noexcept { s_ActiveStop[Slot](); };

        Kite::PluginRuntime::LoadRequest req{};
        req.Expected.PluginId = expectedPluginId;
        req.Expected.ModuleName = expectedModuleName;
        req.Expected.Kind = kind;
        req.Expected.Product = product;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = sdkFingerprint;
        req.Expected.ToolchainFingerprint = toolchainFingerprint;
        session.Attach(req);

        std::string err;
        if (!Plugin.LoadStatic(req, mod, registry, err)) {
            std::cerr << "[FAIL] LoadStatic(" << expectedModuleName << "): " << err << "\n";
            return false;
        }
        return true;
    }

    void Unload() {
        Plugin.Stop();
        if (Handle) {
            FreeLibrary(Handle);
            Handle = nullptr;
        }
    }

    ~LoadedTestDll() { Unload(); }
};

bool TestDiscoveryAndCodecs() {
    const std::filesystem::path pluginsRoot = std::filesystem::path(KITE_SOURCE_DIR) / "Plugins";
    Kite::Plugin::DiscoveryOptions disc{};
    disc.Roots = {pluginsRoot};
    const auto catalog = Kite::Plugin::Discover(disc);
    const Kite::Plugin::Manifest* waterManifest = nullptr;
    for (const auto& p : catalog.Plugins) {
        if (p.Id == "kite.water") {
            waterManifest = &p;
            break;
        }
    }
    if (!Check(waterManifest != nullptr, "Plugins/Water/Water.kiteplugin should be discovered")) return false;
    if (!Check(waterManifest->Modules.size() == 2u, "kite.water should declare WaterRuntime and WaterEditor modules")) return false;

    // 1. Ocean round-trip & LWC precision
    KiteWater::NativeOceanWater ocean{};
    ocean.SeaLevelY = 1234.5678901234;
    ocean.SwellAmplitude = 1.45f;
    ocean.MaterialPath = "Assets/Water Materials/DeepOcean.kitemat";
    ocean.Optics.Turbidity = 0.22f;
    const std::string oceanEnc = ocean.Write();
    if (!Check(oceanEnc.rfind("water-native-v1 ocean ", 0u) == 0u, "Ocean codec should use water-native-v1")) return false;
    KiteWater::NativeOceanWater oceanDec{};
    if (!Check(oceanDec.Read(oceanEnc), "Ocean codec Read() should succeed")) return false;
    if (!Check(std::abs(oceanDec.SeaLevelY - ocean.SeaLevelY) < 1e-9, "Ocean LWC SeaLevelY must survive round-trip")) return false;
    if (!Check(oceanDec.MaterialPath == ocean.MaterialPath, "Ocean quoted MaterialPath with spaces should round-trip")) return false;
    if (!Check(!oceanDec.Read(oceanEnc + " trailing"), "Ocean codec must reject trailing tokens")) return false;
    if (!Check(!oceanDec.Read("water-native-v1 ocean NaN 1 10 0.5 0.5 1 0 4 1000 0.2 8 1 1 1 1 1 \"\" 0.3 0.1 0.1 0.1 0.1 0.1 0.2 0.5 1.33 0.3 1 0.04 1 0.5 1 0.5"), "Ocean codec must reject NaN")) return false;

    // 2. Lake round-trip & validation
    KiteWater::NativeLakeWater lake{};
    lake.ElevationY = 482.25;
    lake.BoundaryPoints = {{-40.0f, -20.0f, 3.0f}, {45.0f, -15.0f, 2.5f}, {30.0f, 35.0f, 4.0f}, {-35.0f, 25.0f, 3.0f}};
    lake.SurfaceTag = "Deep Mud Lake";
    const std::string lakeEnc = lake.Write();
    KiteWater::NativeLakeWater lakeDec{};
    if (!Check(lakeDec.Read(lakeEnc) && lakeDec.BoundaryPoints.size() == 4u && lakeDec.SurfaceTag == "Deep Mud Lake", "Lake codec round-trip failed")) return false;

    // 3. WaterVolume round-trip
    KiteWater::NativeWaterVolume vol{};
    vol.HalfExtents = {15.0f, 6.0f, 25.0f};
    vol.FlowVelocity = {2.5f, 0.0f, -1.2f};
    vol.Priority = 7u;
    vol.UnderwaterReverbPreset = "Swamp Reverb Large";
    KiteWater::NativeWaterVolume volDec{};
    if (!Check(volDec.Read(vol.Write()) && volDec.Priority == 7u && volDec.UnderwaterReverbPreset == vol.UnderwaterReverbPreset, "WaterVolume codec round-trip failed")) return false;

    // 4. Buoyancy & WakeEmitter codecs + UUID remap
    KiteWater::NativeBuoyancyComponent buoy{};
    buoy.TargetWaterEntityUUID = 1001ull;
    KiteWater::NativeBuoyancyComponent buoyDec{};
    if (!Check(buoyDec.Read(buoy.Write()) && buoyDec.Pontoons.size() == 4u, "Buoyancy codec round-trip failed")) return false;
    const Kite::SDK::EntityRemap remaps[2]{{1001ull, 7777ull}, {2002ull, 8888ull}};
    buoyDec.RemapEntities(remaps, 2u);
    if (!Check(buoyDec.TargetWaterEntityUUID == 7777ull, "Buoyancy UUID remap failed")) return false;

    KiteWater::NativeWakeEmitterComponent wake{};
    wake.TargetWaterEntityUUID = 2002ull;
    KiteWater::NativeWakeEmitterComponent wakeDec{};
    if (!Check(wakeDec.Read(wake.Write()), "WakeEmitter codec round-trip failed")) return false;
    wakeDec.RemapEntities(remaps, 2u);
    if (!Check(wakeDec.TargetWaterEntityUUID == 8888ull, "WakeEmitter UUID remap failed")) return false;

    // Verify deterministic Gerstner wave solver parity at +/-50 km
    const auto spec = KiteWater::BuildGerstnerSpectrum(0.85f, 36.0f, 0.5f, 0.6f, 1.0f, 30.0f, 6u, 3.0f, 1.0f);
    const auto w0 = KiteWater::EvaluateGerstnerAtWorldXZ(spec, 0.0, 0.0, 5.25, 1.0);
    const auto w50km = KiteWater::EvaluateGerstnerAtWorldXZ(spec, 50000.0, -50000.0, 5.25, 1.0);
    if (!Check(std::isfinite(w0.SurfaceHeightOffset) && std::isfinite(w50km.SurfaceHeightOffset), "Gerstner solver must produce finite heights at +-50 km")) return false;
    if (!Check(w0.Normal[1] > 0.2f && w50km.Normal[1] > 0.2f, "Gerstner surface normal must point +Y")) return false;

    return true;
}

struct WaterProbePlugin {
    static constexpr const char* kId = "kite.test.m48waterprobe";
    inline static const Kite::SDK::WorldQueryService* s_Query = nullptr;
    inline static const Kite::SDK::ProceduralGeometryService* s_ProcGeo = nullptr;
    inline static const Kite::SDK::RuntimeServices* s_Runtime = nullptr;
    inline static std::uint64_t s_Owner = 0ull;

    static bool Start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        s_Query = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));
        s_ProcGeo = static_cast<const Kite::SDK::ProceduralGeometryService*>(
            host->get_service(host->user_data, Kite::SDK::ProceduralGeometryServiceId, sizeof(Kite::SDK::ProceduralGeometryService)));
        return s_Runtime && s_Query && s_Query->StructSize >= Kite::SDK::kWorldQueryServiceV4Size && s_ProcGeo;
    }
    static void Stop() noexcept {
        s_Runtime = nullptr;
        s_Query = nullptr;
        s_ProcGeo = nullptr;
        s_Owner = 0ull;
    }
};

bool TestQueriesLwcPriorityZeroAllocAndBuoyancy() {
    Kite::PluginRuntime::RegistrationRegistry registry;
    Kite::PluginServiceSession session(registry);
    std::string err;
    if (!Check(session.Bind(err), "PluginServiceSession::Bind failed")) return false;

    LoadedTestDll splineRuntime, waterRuntime;
    if (!Check(splineRuntime.Load<0>(
            KITE_TEST_SPLINE_RUNTIME_DLL_PATH,
            "kite.spline", "SplineRuntime",
            Kite::Plugin::ModuleKind::Runtime, Kite::Plugin::ProductKind::Runtime,
            KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint(),
            session, registry), "Failed to load KiteTestSplineRuntimeDll")) return false;

    if (!Check(waterRuntime.Load<1>(
            KITE_TEST_WATER_RUNTIME_DLL_PATH,
            "kite.water", "WaterRuntime",
            Kite::Plugin::ModuleKind::Runtime, Kite::Plugin::ProductKind::Runtime,
            KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint(),
            session, registry), "Failed to load KiteTestWaterRuntimeDll")) return false;

    Kite::PluginRuntime::NativePlugin probePlugin;
    Kite::PluginRuntime::StaticModule probeMod{};
    probeMod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
        static const Kite::PluginRuntime::PluginDescriptor d{
            sizeof(d), Kite::PluginRuntime::kPluginAbiVersion,
            WaterProbePlugin::kId, "WaterProbe", CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint()};
        return &d;
    };
    probeMod.Start = &WaterProbePlugin::Start;
    probeMod.Stop = &WaterProbePlugin::Stop;
    Kite::PluginRuntime::LoadRequest req{};
    req.Expected = {WaterProbePlugin::kId, "WaterProbe", Kite::Plugin::ModuleKind::Runtime,
                    Kite::Plugin::ProductKind::Runtime, CurrentBuildConfig(),
                    KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint()};
    session.Attach(req);
    if (!Check(probePlugin.LoadStatic(req, probeMod, registry, err), "Probe plugin load failed")) return false;

    {
        Kite::PhysicsScene physicsScene{};
        Kite::Scene scene;
        struct SceneCleanupGuard {
            Kite::Scene& SceneRef;
            Kite::PhysicsScene& PhysicsRef;
            bool RuntimeStarted = false;
            ~SceneCleanupGuard() {
                if (RuntimeStarted) {
                    SceneRef.OnRuntimeStop(&PhysicsRef);
                }
                SceneRef.Clear();
            }
        } sceneGuard{scene, physicsScene, false};
        scene.SetWorldOrigin({50000.0, 0.0, -50000.0});
        const std::uint64_t sceneId = scene.GetInstanceId();

    // Add wind component for wind-coupled Gerstner waves
    auto windEnt = scene.CreateEntity("Wind");
    auto& wind = windEnt.AddComponent<Kite::GlobalWindComponent>();
    wind.Direction = {1.0f, 0.0f, 0.0f};
    wind.BaseSpeed = 6.0f;

    // 1. Ocean covering the world around SeaLevelY = 1.5
    auto oceanEnt = scene.CreateEntity("Ocean");
    KiteWater::NativeOceanWater oceanCfg{};
    oceanCfg.SeaLevelY = 1.5;
    oceanCfg.SwellAmplitude = 0.8f;
    oceanCfg.SwellWavelength = 24.0f;
    oceanCfg.WaveOctaves = 4u;
    if (!Check(AttachPluginComponent(scene, oceanEnt, "kite.water/Ocean", false, oceanCfg.Write()),
            "Attach kite.water/Ocean failed")) return false;

    // 2. Lake near local (0, 0) => world (50000, -50000) with ElevationY = 18.0
    auto lakeEnt = scene.CreateEntity("Lake");
    KiteWater::NativeLakeWater lakeCfg{};
    lakeCfg.ElevationY = 18.0;
    lakeCfg.WaveAmplitude = 0.1f;
    lakeCfg.BoundaryPoints = {{-30.0f, -30.0f, 2.0f}, {30.0f, -30.0f, 2.0f}, {30.0f, 30.0f, 2.0f}, {-30.0f, 30.0f, 2.0f}};
    if (!Check(AttachPluginComponent(scene, lakeEnt, "kite.water/Lake", false, lakeCfg.Write()),
            "Attach kite.water/Lake failed")) return false;

    // 3. River spline crossing (x in [-40..40], y = 26.0, z = 0)
    auto riverEnt = scene.CreateEntity("River");
    const std::string splinePayload =
        "spline-native-v2 10.0 1.0 0 0 1 0 0.05 4.0 - 0 0 h:5761746572 0.0 0 2 0 "
        "-40 26 0 0 0 0 0 0 0 10.0 0.0 0 0 "
        "40 26 0 0 0 0 0 0 0 10.0 0.0 0 0";
    if (!Check(scene.DeserializeExtension(
            riverEnt, MakePluginSectionName("kite.spline/Spline"),
            MakePluginSectionLines(2u, true, false, splinePayload)),
            "Attach kite.spline/Spline failed")) return false;
    const std::string ribbonPayload =
        "waterribbon-native-v1 0 10 3 4.5 1000 1.2 1 0 - h:5761746572 1 1";
    if (!Check(scene.DeserializeExtension(
            riverEnt, MakePluginSectionName("kite.spline/WaterRibbon"),
            MakePluginSectionLines(1u, true, true, ribbonPayload)),
            "Attach kite.spline/WaterRibbon failed")) return false;

    // 4. Multi-pontoon boat setup on open Ocean (local x=300, z=-300 -> world 50300, -50300)
    auto boatEnt = scene.CreateEntity("BoatHull");
    auto& boatXf = boatEnt.GetComponent<Kite::TransformComponent>();
    boatXf.Translation = {300.0f, 2.2f, -300.0f};
    auto& rb = boatEnt.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);
    rb.Mass = 450.0f;
    rb.GravityFactor = 1.0f;
    boatEnt.AddComponent<Kite::CollisionShape3D>(
        Kite::CollisionShapeType::Box, glm::vec3{1.2f, 0.4f, 2.2f});

    KiteWater::NativeBuoyancyComponent buoyCfg{};
    buoyCfg.FluidDensity = 1025.0f;
    buoyCfg.BuoyancyMultiplier = 1.0f;
    buoyCfg.LinearDragCoefficient = 2.0f;
    buoyCfg.AngularDragCoefficient = 1.5f;
    buoyCfg.Pontoons = {
        {{-1.1f, -0.25f,  2.0f}, 0.55f, 1.0f, 1.0f},
        {{ 1.1f, -0.25f,  2.0f}, 0.55f, 1.0f, 1.0f},
        {{-1.1f, -0.25f, -2.0f}, 0.55f, 1.0f, 1.0f},
        {{ 1.1f, -0.25f, -2.0f}, 0.55f, 1.0f, 1.0f}
    };
    if (!Check(AttachPluginComponent(scene, boatEnt, "kite.water/Buoyancy", true, buoyCfg.Write()),
            "Attach kite.water/Buoyancy failed")) return false;

    KiteWater::NativeWakeEmitterComponent wakeCfg{};
    wakeCfg.LocalOffset = {0.0f, -0.35f, 0.0f};
    wakeCfg.RadiusMeters = 1.4f;
    wakeCfg.ImpulseStrength = 1.2f;
    wakeCfg.MinSpeedMetersPerSec = 0.0f;
    wakeCfg.EmissionIntervalSeconds = 0.0f;
    if (!Check(AttachPluginComponent(scene, boatEnt, "kite.water/WakeEmitter", true, wakeCfg.Write()),
            "Attach kite.water/WakeEmitter failed")) return false;

    scene.UpdateWorldTransforms();
    scene.OnRuntimeStart(&physicsScene);
    sceneGuard.RuntimeStarted = true;

    // Sync scene transform / spatial indices
    scene.StepSimulation(0.016f, &physicsScene);

    // Verify River > Lake > Ocean priority at +-50 km!
    Kite::SDK::WorldWaterSamplePOD riverSample{};
    riverSample.StructSize = sizeof(riverSample);
    riverSample.Version = Kite::SDK::Version;
    if (!Check(WaterProbePlugin::s_Query->SampleWaterSurfaceD(
            WaterProbePlugin::s_Query->User, WaterProbePlugin::s_Owner, sceneId,
            50000.0, -50000.0, &riverSample) == Kite::SDK::WorldQueryStatus::Ok,
            "SampleWaterSurfaceD over river failed")) return false;
    if (!Check(riverSample.BodyKind == 2u && std::abs(riverSample.SurfaceHeightD - 26.0) < 0.25 && riverSample.FlowVelocity[0] > 3.5f,
            "River must take priority over Lake & Ocean at +-50 km with flow velocity")) return false;

    Kite::SDK::WorldWaterSamplePOD lakeSample{};
    lakeSample.StructSize = sizeof(lakeSample);
    lakeSample.Version = Kite::SDK::Version;
    if (!Check(WaterProbePlugin::s_Query->SampleWaterSurfaceD(
            WaterProbePlugin::s_Query->User, WaterProbePlugin::s_Owner, sceneId,
            50015.0, -49985.0, &lakeSample) == Kite::SDK::WorldQueryStatus::Ok,
            "SampleWaterSurfaceD over lake failed")) return false;
    if (!Check(lakeSample.BodyKind == 1u && std::abs(lakeSample.SurfaceHeightD - 18.0) < 0.35,
            "Lake must take priority over Ocean outside river strip")) return false;

    Kite::SDK::WorldWaterSamplePOD oceanSample{};
    oceanSample.StructSize = sizeof(oceanSample);
    oceanSample.Version = Kite::SDK::Version;
    if (!Check(WaterProbePlugin::s_Query->SampleWaterSurfaceD(
            WaterProbePlugin::s_Query->User, WaterProbePlugin::s_Owner, sceneId,
            50300.0, -50300.0, &oceanSample) == Kite::SDK::WorldQueryStatus::Ok,
            "SampleWaterSurfaceD over open ocean failed")) return false;
    if (!Check(oceanSample.BodyKind == 0u && std::abs(oceanSample.SurfaceHeightD - 1.5) < 3.0,
            "Ocean must resolve globally outside lake/river bounds")) return false;

    // Verify ScriptableEntity ABI v5 WorldQuery water lookup
    const auto scrSample = Kite::WorldQueryRegistry::SampleWaterSurfaceD(sceneId, 50000.0, -50000.0);
    if (!Check(scrSample.Valid && scrSample.BodyKind == 2u, "WorldQueryRegistry::SampleWaterSurfaceD script parity check failed")) return false;

    // Verify ZERO steady-state heap allocations during repeated SampleWaterSurfaceD & BatchSampleWaterSurfaceD calls
    const double batchXZ[8]{
        50000.0, -50000.0,
        50015.0, -49985.0,
        50300.0, -50300.0,
        50400.0, -50100.0
    };
    Kite::SDK::WorldWaterSamplePOD batchOut[4]{};
    for (auto& s : batchOut) { s.StructSize = sizeof(s); s.Version = Kite::SDK::Version; }
    for (int warmup = 0; warmup < 5; ++warmup) {
        (void)WaterProbePlugin::s_Query->SampleWaterSurfaceD(
            WaterProbePlugin::s_Query->User, WaterProbePlugin::s_Owner, sceneId, 50300.0, -50300.0, &oceanSample);
        (void)WaterProbePlugin::s_Query->BatchSampleWaterSurfaceD(
            WaterProbePlugin::s_Query->User, WaterProbePlugin::s_Owner, sceneId, batchXZ, 4u, batchOut);
    }
    g_HeapAllocCount = 0ull;
    g_TrackHeapAllocs = true;
    for (int iter = 0; iter < 100; ++iter) {
        (void)WaterProbePlugin::s_Query->SampleWaterSurfaceD(
            WaterProbePlugin::s_Query->User, WaterProbePlugin::s_Owner, sceneId, 50300.0, -50300.0, &oceanSample);
        (void)WaterProbePlugin::s_Query->BatchSampleWaterSurfaceD(
            WaterProbePlugin::s_Query->User, WaterProbePlugin::s_Owner, sceneId, batchXZ, 4u, batchOut);
    }
    g_TrackHeapAllocs = false;
    if (!Check(g_HeapAllocCount == 0ull, "Water queries must perform 0 steady-state heap allocations")) {
        std::cerr << "  observed steady allocs = " << g_HeapAllocCount << "\n";
        return false;
    }

    float maxAbsTilt = 0.0f;
    for (int step = 0; step < 240; ++step) {
        scene.StepSimulation(1.0f / 60.0f, &physicsScene);
        const glm::vec3 rotEuler = glm::eulerAngles(boatEnt.GetComponent<Kite::TransformComponent>().Rotation);
        maxAbsTilt = std::max(maxAbsTilt, std::max(std::abs(rotEuler.x), std::abs(rotEuler.z)));
    }
    const float finalBoatY = boatEnt.GetComponent<Kite::TransformComponent>().Translation.y;
    if (!Check(finalBoatY > -0.5f && finalBoatY < 4.5f, "Boat with multi-pontoon buoyancy must reach ocean equilibrium height")) return false;
    if (!Check(maxAbsTilt > 0.001f, "Ocean waves + AddForceAtPosition must impart pitch/roll wave torque onto hull")) return false;

    // 5. Verify extraction pipeline for WaterBodies & WaterWakeStamps (LWC rebased)
    {
        Kite::PerspectiveCamera cam(60.0f, 16.0f / 9.0f, 0.1f, 5000.0f);
        cam.SetPosition({300.0f, 35.0f, -260.0f});
        Kite::SceneExtractionOptions extractOpts{};
        extractOpts.CameraOverride = &cam;
        const Kite::RenderWorld world = Kite::ExtractRenderWorld(scene, extractOpts);
        if (!Check(world.WaterBodies.size() >= 3u, "RenderWorld must extract Ocean, Lake, and River water bodies")) return false;
        if (!Check(!world.WaterWakeStamps.empty(), "RenderWorld must extract active WakeEmitter stamps")) return false;

        bool foundRiverBody = false;
        bool foundOceanBody = false;
        bool foundLakeBody = false;
        for (const auto& wb : world.WaterBodies) {
            if (wb.Kind == Kite::RenderWaterBodyKind::River) foundRiverBody = true;
            if (wb.Kind == Kite::RenderWaterBodyKind::Ocean) foundOceanBody = true;
            if (wb.Kind == Kite::RenderWaterBodyKind::Lake) foundLakeBody = true;
        }
        if (!Check(foundOceanBody && foundLakeBody && foundRiverBody, "RenderWorld must extract all three water domain kinds")) return false;
    }

    scene.OnRuntimeStop(&physicsScene);
    sceneGuard.RuntimeStarted = false;
    scene.Clear();
    }
    probePlugin.Stop();
    waterRuntime.Unload();
    splineRuntime.Unload();
    session.Stop();
    return true;
}

bool TestWaterGeometryAndBasinCarve() {
    // 1. LWC Concentric Ocean Clipmap snap & geomorph verification at +-50 km
    KiteWater::NativeOceanWater ocean{};
    ocean.SeaLevelY = 0.0;
    ocean.ClipmapBaseCellMeters = 1.0f;
    ocean.ClipmapRingCount = 5u;
    ocean.ClipmapRadiusMeters = 1024.0f;
    ocean.InfiniteHorizon = true;

    KiteWater::WaterBuiltMesh clipA, clipB;
    if (!Check(KiteWater::BuildOceanClipmapMesh(ocean, 50000.0, -50000.0, clipA),
               "BuildOceanClipmapMesh at +-50 km should succeed")) return false;
    if (!Check(KiteWater::BuildOceanClipmapMesh(ocean, 50000.4, -50000.4, clipB),
               "BuildOceanClipmapMesh shifted sub-quantum should succeed")) return false;
    if (!Check(clipA.Vertices.size() > 2000u && clipA.Indices.size() > 6000u,
               "Ocean clipmap must build multi-ring tessellated mesh")) return false;
    if (!Check(std::abs(clipA.SnappedOriginD[0] - clipB.SnappedOriginD[0]) < 1e-6 &&
               std::abs(clipA.SnappedOriginD[2] - clipB.SnappedOriginD[2]) < 1e-6,
               "Ocean clipmap snapped origin must stay grid-locked for sub-quantum camera offsets")) return false;
    bool hasMaxHorizon = false;
    bool hasMorphRange = false;
    for (const auto& v : clipA.Vertices) {
        const float r = std::hypot(v.Position[0], v.Position[2]);
        if (r > 900.0f) hasMaxHorizon = true;
        if (v.Color[0] > 0.1f && v.Color[0] < 0.9f) hasMorphRange = true;
        if (!Check(std::abs(v.Position[0]) <= 1500.0f && std::abs(v.Position[2]) <= 1500.0f,
                   "Ocean clipmap FP32 vertices must stay rebased around SnappedOriginD")) return false;
    }
    if (!Check(hasMaxHorizon && hasMorphRange,
               "Ocean clipmap must extend to horizon skirt with smooth geomorph weights")) return false;

    // 2. Concave L-shaped Lake triangulation check
    KiteWater::NativeLakeWater concaveLake{};
    concaveLake.ElevationY = 5.0;
    concaveLake.DepthMeters = 8.0f;
    concaveLake.BoundaryPoints = {
        {-20.0f, -20.0f, 2.0f},
        { 20.0f, -20.0f, 2.0f},
        { 20.0f,   0.0f, 2.0f},
        {  0.0f,   0.0f, 2.0f},
        {  0.0f,  20.0f, 2.0f},
        {-20.0f,  20.0f, 2.0f}
    };
    KiteWater::WaterBuiltMesh lakeMesh;
    if (!Check(KiteWater::BuildLakeBasinMesh(concaveLake, nullptr, 0ull, lakeMesh) &&
               lakeMesh.Indices.size() >= 12u,
               "Concave L-shaped lake polygon triangulation must succeed")) return false;
    // Check that no triangle centroid lands inside the concave notch (+10, +10)!
    for (std::size_t t = 0u; t + 2u < lakeMesh.Indices.size(); t += 3u) {
        const auto& a = lakeMesh.Vertices[lakeMesh.Indices[t + 0u]].Position;
        const auto& b = lakeMesh.Vertices[lakeMesh.Indices[t + 1u]].Position;
        const auto& c = lakeMesh.Vertices[lakeMesh.Indices[t + 2u]].Position;
        const float cx = (a[0] + b[0] + c[0]) / 3.0f;
        const float cz = (a[2] + b[2] + c[2]) / 3.0f;
        if (!Check(!(cx > 0.5f && cz > 0.5f),
                   "Concave lake triangles must not bridge across empty outer corner")) return false;
    }

    // 3. Lake Terrain Basin Carving via PluginBus & Curvature-Adaptive River Subdivision
    Kite::PluginRuntime::RegistrationRegistry registry;
    Kite::PluginServiceSession session(registry);
    std::string err;
    if (!Check(session.Bind(err), "M48-B1.1 PluginServiceSession::Bind failed")) return false;

    LoadedTestDll terrainRuntime, splineRuntime, waterRuntime;
    if (!Check(terrainRuntime.Load<0>(
            KITE_TEST_TERRAIN_RUNTIME_DLL_PATH,
            "kite.terrain", "TerrainRuntime",
            Kite::Plugin::ModuleKind::Runtime, Kite::Plugin::ProductKind::Runtime,
            KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint(),
            session, registry), "Failed to load KiteTestTerrainRuntimeDll")) return false;
    if (!Check(splineRuntime.Load<1>(
            KITE_TEST_SPLINE_RUNTIME_DLL_PATH,
            "kite.spline", "SplineRuntime",
            Kite::Plugin::ModuleKind::Runtime, Kite::Plugin::ProductKind::Runtime,
            KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint(),
            session, registry), "Failed to load KiteTestSplineRuntimeDll")) return false;
    if (!Check(waterRuntime.Load<2>(
            KITE_TEST_WATER_RUNTIME_DLL_PATH,
            "kite.water", "WaterRuntime",
            Kite::Plugin::ModuleKind::Runtime, Kite::Plugin::ProductKind::Runtime,
            KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint(),
            session, registry), "Failed to load KiteTestWaterRuntimeDll")) return false;

    using FnWaterVerts = std::uint32_t (*)(const void*) noexcept;
    using FnWaterRebuild = void (*)(void*) noexcept;
    const auto fnWaterVerts = reinterpret_cast<FnWaterVerts>(
        GetProcAddress(splineRuntime.Handle, "kite_water_get_vertex_count"));
    const auto fnWaterRebuild = reinterpret_cast<FnWaterRebuild>(
        GetProcAddress(splineRuntime.Handle, "kite_water_rebuild_now"));
    if (!Check(fnWaterVerts != nullptr && fnWaterRebuild != nullptr,
               "Missing kite_water_get_vertex_count / kite_water_rebuild_now export")) return false;

    {
        Kite::PhysicsScene physicsScene{};
        Kite::Scene scene;
        struct SceneCleanupGuard {
            Kite::Scene& SceneRef;
            Kite::PhysicsScene& PhysicsRef;
            bool RuntimeStarted = false;
            ~SceneCleanupGuard() {
                if (RuntimeStarted) SceneRef.OnRuntimeStop(&PhysicsRef);
                SceneRef.Clear();
            }
        } sceneGuard{scene, physicsScene, false};

        const std::uint64_t sceneId = scene.GetInstanceId();

        // Terrain initially flat at elevation +4.0m over [0..128] x [0..128]
        auto terrainEnt = scene.CreateEntity("BasinTerrain");
        const std::string terrainPayload =
            "terrain-native-v2 65 65 33 32 2.0 4.0 -20 80 0.85 0.05 h:5465727261696e - - - 1 "
            "h:4772617373 - - - h:5465727261696e 0.25 1 0 0.35 0.55 0.25 0 90 -1000 1000";
        if (!Check(scene.DeserializeExtension(
                terrainEnt, MakePluginSectionName("kite.terrain/Terrain"),
                MakePluginSectionLines(2u, true, false, terrainPayload)),
                "Attach kite.terrain/Terrain for basin carve test failed")) return false;

        // Lake at world (64, 64) with surface y = 2.0 and BasinCarveDepth = 6.0 (bed down to y = -4.0)
        auto lakeEnt = scene.CreateEntity("CarvingLake");
        lakeEnt.GetComponent<Kite::TransformComponent>().Translation = {64.0f, 0.0f, 64.0f};
        KiteWater::NativeLakeWater lakeCfg{};
        lakeCfg.ElevationY = 2.0;
        lakeCfg.DepthMeters = 6.0f;
        lakeCfg.BasinCarveDepth = 6.0f;
        lakeCfg.BasinCarveBlendWidth = 6.0f;
        lakeCfg.CarveTerrainBasin = true;
        lakeCfg.BoundaryPoints = {{-18.0f, -18.0f, 3.0f}, {18.0f, -18.0f, 3.0f}, {18.0f, 18.0f, 3.0f}, {-18.0f, 18.0f, 3.0f}};
        if (!Check(AttachPluginComponent(scene, lakeEnt, "kite.water/Lake", false, lakeCfg.Write()),
                "Attach kite.water/Lake for basin carve failed")) return false;

        // Compare straight vs curved river vertex density (curvature-adaptive subdivision)
        auto straightEnt = scene.CreateEntity("StraightRiver");
        const std::string straightSpline =
            "spline-native-v2 8.0 4.0 0 0 1 0 0.05 4.0 - 0 0 h:5761746572 0.0 0 2 0 "
            "0 10 0 0 0 0 0 0 0 8.0 0.0 0 0 "
            "40 10 0 0 0 0 0 0 0 8.0 0.0 0 0";
        const std::string ribbonPayload =
            "waterribbon-native-v1 0 8 2 2.0 1000 1.2 1 0 - h:5761746572 1 1";
        if (!Check(scene.DeserializeExtension(
                straightEnt, MakePluginSectionName("kite.spline/Spline"),
                MakePluginSectionLines(2u, true, false, straightSpline)) &&
                   scene.DeserializeExtension(
                straightEnt, MakePluginSectionName("kite.spline/WaterRibbon"),
                MakePluginSectionLines(1u, true, true, ribbonPayload)),
                "Attach straight river spline failed")) return false;

        auto curvedEnt = scene.CreateEntity("CurvedRiver");
        const std::string curvedSpline =
            "spline-native-v2 8.0 4.0 1 0 1 0 0.05 4.0 - 0 0 h:5761746572 0.0 0 3 0 "
            "0 10 60 0 0 0 0 0 0 8.0 0.0 0 0 "
            "20 10 85 0 0 0 0 0 0 8.0 0.0 0 0 "
            "40 10 60 0 0 0 0 0 0 8.0 0.0 0 0";
        if (!Check(scene.DeserializeExtension(
                curvedEnt, MakePluginSectionName("kite.spline/Spline"),
                MakePluginSectionLines(2u, true, false, curvedSpline)) &&
                   scene.DeserializeExtension(
                curvedEnt, MakePluginSectionName("kite.spline/WaterRibbon"),
                MakePluginSectionLines(1u, true, true, ribbonPayload)),
                "Attach curved river spline failed")) return false;

        scene.UpdateWorldTransforms();
        scene.OnRuntimeStart(&physicsScene);
        sceneGuard.RuntimeStarted = true;
        scene.StepSimulation(0.016f, &physicsScene);

        const auto centerTerrain = Kite::WorldQueryRegistry::SampleTerrainSurfaceD(sceneId, 64.0, 64.0);
        const auto rimTerrain = Kite::WorldQueryRegistry::SampleTerrainSurfaceD(sceneId, 6.0, 6.0);
        if (!Check(centerTerrain.Valid && centerTerrain.Height < 0.0f,
                   "Lake basin carve must depress terrain heightmap below water level at center")) return false;
        if (!Check(rimTerrain.Valid && std::abs(rimTerrain.Height - 4.0f) < 0.25f,
                   "Terrain far outside lake carve margin must remain unharmed")) return false;

        const std::uint64_t sOwner = splineRuntime.Plugin.GetHostApi()->owner_id;
        void* straightPtr = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, sOwner, {sceneId, static_cast<std::uint64_t>(straightEnt.GetUUID())},
            "kite.spline/WaterRibbon");
        void* curvedPtr = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, sOwner, {sceneId, static_cast<std::uint64_t>(curvedEnt.GetUUID())},
            "kite.spline/WaterRibbon");
        if (straightPtr) fnWaterRebuild(straightPtr);
        if (curvedPtr) fnWaterRebuild(curvedPtr);
        const std::uint32_t straightVerts = straightPtr ? fnWaterVerts(straightPtr) : 0u;
        const std::uint32_t curvedVerts = curvedPtr ? fnWaterVerts(curvedPtr) : 0u;
        if (!Check(straightVerts >= 10u && curvedVerts > straightVerts,
                   "Curved Catmull-Rom river ribbon must subdivide bends denser than straight spline")) return false;

        scene.OnRuntimeStop(&physicsScene);
        sceneGuard.RuntimeStarted = false;
        scene.Clear();
    }

    waterRuntime.Unload();
    splineRuntime.Unload();
    terrainRuntime.Unload();
    session.Stop();
    return true;
}

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    std::string initErr;
    if (!Kite::EngineSubsystemRegistry::Get().InitAll(&initErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll: " << initErr << "\n";
        return 1;
    }

    bool ok = TestDiscoveryAndCodecs();
    if (ok) {
        ok = TestQueriesLwcPriorityZeroAllocAndBuoyancy();
    }
    if (ok) {
        ok = TestWaterGeometryAndBasinCarve();
    }

    Kite::EngineSubsystemRegistry::Get().ShutdownAll();
    if (!ok) return 1;
    std::cout << "[PASS] KiteM48WaterFoundationAndBuoyancyTests\n";
    return 0;
}
