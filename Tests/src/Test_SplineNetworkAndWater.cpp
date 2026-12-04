#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/ViewportDebugDrawSettings.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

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

std::string HexEncodeToken(std::string_view text) {
    if (text.empty()) return "-";
    return std::string("h:") + HexEncode(text);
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
        if (!Handle) {
            std::cerr << "[FAIL] LoadLibraryExW failed for " << utf8Path << " err=" << GetLastError() << "\n";
            return false;
        }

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
        req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
        req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
        req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
        session.Attach(req);

        std::string err;
        if (!Plugin.LoadStatic(req, mod, registry, err)) {
            std::cerr << "[FAIL] LoadStatic(" << expectedModuleName << ") error: " << err << "\n";
            return false;
        }
        return true;
    }

    template <typename Fn>
    Fn GetExport(const char* name) const noexcept {
        return Handle ? reinterpret_cast<Fn>(GetProcAddress(Handle, name)) : nullptr;
    }

    void Unload() {
        Plugin.Stop();
        if (Handle) {
            FreeLibrary(Handle);
            Handle = nullptr;
        }
    }

    ~LoadedTestDll() {
        Unload();
    }
};

std::string BuildTerrainPayloadV2(std::uint32_t width,
                                  std::uint32_t depth,
                                  float spacing,
                                  float elevation = 0.0f) {
    std::ostringstream out;
    out << "terrain-native-v2 " << width << ' ' << depth << " 33 32 " << spacing << ' ' << elevation
        << " -20 80 0.85 0.05 " << HexEncodeToken("Terrain") << " - - - 1 "
        << HexEncodeToken("Grass") << " - - - " << HexEncodeToken("Terrain")
        << " 0.25 1 0 0.35 0.55 0.25 0 90 -1000 1000";
    return out.str();
}

std::string BuildStraightSplinePayload(float x0, float y0, float z0,
                                       float x1, float y1, float z1,
                                       float width = 6.0f,
                                       const char* surfaceTag = "Asphalt") {
    std::ostringstream out;
    out << "spline-native-v2 " << width << " 1.0 0 0 1 0 0.05 4.0 "
        << HexEncodeToken("") << " 0 0 " << HexEncodeToken(surfaceTag) << " 0.0 0 2 0 "
        << x0 << ' ' << y0 << ' ' << z0 << " 0 0 0 0 0 0 " << width << " 0.0 0 0 "
        << x1 << ' ' << y1 << ' ' << z1 << " 0 0 0 0 0 0 " << width << " 0.0 0 0";
    return out.str();
}

Kite::MaterialGraphDocument BuildWaterRibbonGraph(bool wireIntoWpoInstead = false) {
    using namespace Kite;
    MaterialGraphDocument doc = MaterialGraph::Create("WaterRibbonSurfaceTest");
    doc.SurfaceType = "Transparent";
    uint64_t surfaceId = 0u;
    const auto* surfDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
    const size_t sigIdx = wireIntoWpoInstead ? 9u : 4u;
    for (auto& n : doc.Nodes) {
        if (n.Type == "PBRMasterOutput") {
            surfaceId = n.ID;
            if (surfDef && sigIdx < surfDef->Signatures.size()) {
                n.Inputs.clear();
                for (const auto& pin : surfDef->Signatures[sigIdx].Inputs) {
                    n.Inputs.push_back({pin.Name, *pin.Type, pin.Default, {}});
                }
            }
            break;
        }
    }

    MaterialGraphNode uvNode{};
    uvNode.ID = 200u;
    uvNode.Type = "InputUV";
    uvNode.Outputs = {{"uv", MaterialValueType::Float2}};

    auto fVal = [](float v) {
        return std::optional<MaterialValue>{MaterialValue{MaterialValueType::Float, {v}}};
    };
    auto f3Val = [](float x, float y, float z) {
        return std::optional<MaterialValue>{MaterialValue{MaterialValueType::Float3, {x, y, z}}};
    };

    MaterialGraphNode waterNode{};
    waterNode.ID = 201u;
    waterNode.Type = "WaterRibbonSurface";
    waterNode.Inputs = {
        {"uv", MaterialValueType::Float2, std::nullopt},
        {"flowSpeed", MaterialValueType::Float, fVal(2.0f)},
        {"depth", MaterialValueType::Float, fVal(2.5f)},
        {"shallowColor", MaterialValueType::Float3, f3Val(0.12f, 0.58f, 0.62f)},
        {"deepColor", MaterialValueType::Float3, f3Val(0.02f, 0.14f, 0.28f)},
        {"absorption", MaterialValueType::Float, fVal(0.85f)},
        {"foamThreshold", MaterialValueType::Float, fVal(0.35f)},
        {"rippleStrength", MaterialValueType::Float, fVal(0.35f)},
    };
    waterNode.Outputs = {
        {"baseColor", MaterialValueType::Float3},
        {"normal", MaterialValueType::Float3},
        {"roughness", MaterialValueType::Float},
        {"opacity", MaterialValueType::Float},
        {"foamMask", MaterialValueType::Float},
    };

    doc.Nodes.push_back(uvNode);
    doc.Nodes.push_back(waterNode);
    doc.Connections.push_back({{200u, "uv"}, {201u, "uv"}});
    doc.Connections.push_back({{201u, "baseColor"}, {surfaceId, "BaseColor"}});
    doc.Connections.push_back({{201u, "normal"}, {surfaceId, "Normal"}});
    doc.Connections.push_back({{201u, "roughness"}, {surfaceId, "Roughness"}});
    doc.Connections.push_back({{201u, "opacity"}, {surfaceId, "Opacity"}});
    if (wireIntoWpoInstead) {
        doc.Connections.push_back({{201u, "baseColor"}, {surfaceId, "WorldPositionOffset"}});
    }
    return doc;
}

bool Test_JunctionTopologiesNavAndCarve(LoadedTestDll& terrainDll, LoadedTestDll& splineDll) {
    bool ok = true;
    const auto fnGetHeight = terrainDll.GetExport<bool(*)(const void*, std::uint32_t, std::uint32_t, float*)>("kite_terrain_get_height");
    const auto fnCarveJunc = terrainDll.GetExport<void*(*)(void*, std::uint64_t, float, std::int32_t, float)>("kite_terrain_carve_junction");
    const auto fnUndoApply = terrainDll.GetExport<bool(*)(void*, void*, bool)>("kite_terrain_carve_undo_apply");
    const auto fnUndoDestroy = terrainDll.GetExport<void(*)(void*)>("kite_terrain_carve_undo_destroy");
    const auto fnLayerCount = terrainDll.GetExport<std::uint32_t(*)(const void*)>("kite_terrain_layer_count");

    const auto fnJuncVerts = splineDll.GetExport<std::uint32_t(*)(const void*)>("kite_junction_get_vertex_count");
    const auto fnJuncIdx = splineDll.GetExport<std::uint32_t(*)(const void*)>("kite_junction_get_index_count");
    const auto fnJuncRebuild = splineDll.GetExport<void(*)(void*)>("kite_junction_rebuild_now");

    ok &= Check(fnGetHeight && fnCarveJunc && fnUndoApply && fnUndoDestroy && fnLayerCount &&
                fnJuncVerts && fnJuncIdx && fnJuncRebuild,
                "All terrain junction carve & spline junction C-ABI exports must resolve");
    if (!ok) return false;

    const std::uint64_t tOwner = terrainDll.Plugin.GetHostApi()->owner_id;
    const std::uint64_t sOwner = splineDll.Plugin.GetHostApi()->owner_id;

    Kite::Scene scene;
    Kite::PhysicsScene physicsScene{};

    Kite::Entity terrainEnt = scene.CreateEntity("Terrain");
    terrainEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
    const std::uint64_t terrainUuid = static_cast<std::uint64_t>(terrainEnt.GetUUID());
    ok &= Check(scene.DeserializeExtension(
                    terrainEnt, MakePluginSectionName("kite.terrain/Terrain"),
                    MakePluginSectionLines(2u, true, false, BuildTerrainPayloadV2(33u, 33u, 2.0f, 0.0f))),
                "Deserialize flat 33x33 terrain");

    // 4 connected road splines meeting near (32, 5, 32)
    const std::array<std::array<float, 6>, 4> segs{{
        {32.0f, 5.0f, 32.0f, 52.0f, 5.0f, 32.0f},
        {32.0f, 5.0f, 32.0f, 32.0f, 5.0f, 52.0f},
        {32.0f, 5.0f, 32.0f, 12.0f, 5.0f, 32.0f},
        {32.0f, 5.0f, 32.0f, 32.0f, 5.0f, 12.0f}
    }};
    std::array<std::uint64_t, 4> splineUuids{};
    for (int i = 0; i < 4; ++i) {
        Kite::Entity sp = scene.CreateEntity("RoadArm");
        sp.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        splineUuids[i] = static_cast<std::uint64_t>(sp.GetUUID());
        ok &= Check(scene.DeserializeExtension(
                        sp, MakePluginSectionName("kite.spline/Spline"),
                        MakePluginSectionLines(2u, true, false,
                            BuildStraightSplinePayload(segs[i][0], segs[i][1], segs[i][2],
                                                       segs[i][3], segs[i][4], segs[i][5], 6.0f, "Asphalt"))),
                    "Attach road spline arm");
    }

    auto makeJunctionPayload = [&](std::uint32_t topo, float innerIsland, int armCount) {
        std::ostringstream out;
        out << "junction-native-v1 " << topo << " 3.0 " << innerIsland << " 6.0 1 1 - "
            << HexEncodeToken("Asphalt") << ' ' << armCount;
        for (int i = 0; i < armCount; ++i) {
            out << ' ' << splineUuids[i] << " 0 6.0 " << (i * 90.0f) << " 0 1";
        }
        return out.str();
    };

    const std::array<std::pair<std::uint32_t, int>, 4> topoConfigs{{{0u, 3}, {1u, 4}, {2u, 3}, {3u, 4}}};
    std::uint64_t xJunctionUuid = 0u;
    void* xJunctionPtr = nullptr;

    for (size_t ti = 0; ti < topoConfigs.size(); ++ti) {
        const auto [topo, armCnt] = topoConfigs[ti];
        Kite::Entity jEnt = scene.CreateEntity("Junction_" + std::to_string(topo));
        const float posX = (topo == 1u) ? 32.0f : (16.0f + static_cast<float>(ti) * 10.0f);
        const float posZ = (topo == 1u) ? 32.0f : 48.0f;
        jEnt.AddComponent<Kite::TransformComponent>(glm::vec3{posX, 5.0f, posZ});
        const float islandR = (topo == 3u) ? 2.5f : 0.0f;
        ok &= Check(scene.DeserializeExtension(
                        jEnt, MakePluginSectionName("kite.spline/Junction"),
                        MakePluginSectionLines(1u, true, true, makeJunctionPayload(topo, islandR, armCnt))),
                    "Deserialize kite.spline/Junction topology");

        const std::uint64_t jUuid = static_cast<std::uint64_t>(jEnt.GetUUID());
        void* jPtr = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, sOwner, {scene.GetInstanceId(), jUuid}, "kite.spline/Junction");
        ok &= Check(jPtr != nullptr, "GetComponent for kite.spline/Junction");
        if (jPtr) {
            fnJuncRebuild(jPtr);
            ok &= Check(fnJuncVerts(jPtr) > 0u && fnJuncIdx(jPtr) >= 3u,
                        "Junction topology must generate non-zero vertices and indices");
        }
        if (topo == 1u) {
            xJunctionUuid = jUuid;
            xJunctionPtr = jPtr;
        }
    }

    // M31 NavMesh extraction check for NavAreaId::Road = 2u
    Kite::Entity navEnt = scene.CreateEntity("NavVolume");
    navEnt.AddComponent<Kite::TransformComponent>(glm::vec3{32.0f, 2.0f, 32.0f});
    auto& navVol = navEnt.AddComponent<Kite::NavMeshVolumeComponent>();
    navVol.HalfExtents = {40.0f, 20.0f, 40.0f};
    scene.UpdateWorldTransforms();

    {
        Kite::Navigation::NavGeometryInput navInput{};
        std::string navErr;
        ok &= Check(Kite::SceneNavigationBridge::ExtractVolumeGeometry(
                        scene, static_cast<entt::entity>(navEnt), navInput, &navErr),
                    "ExtractVolumeGeometry must succeed with Junction NavWalkableProvider");
        bool sawRoadArea = false;
        for (const auto area : navInput.TriangleAreas) {
            if (area == static_cast<std::uint8_t>(Kite::Navigation::NavAreaId::Road)) {
                sawRoadArea = true;
                break;
            }
        }
        ok &= Check(sawRoadArea, "Junction NavWalkableProvider must emit NavAreaId::Road (2)");
    }

    // Start runtime + verify Jolt static raycast hits the X junction at (32, 5, 32)
    scene.OnRuntimeStart(&physicsScene);
    Kite::RayCastHit jHit{};
    ok &= Check(physicsScene.CastRay({32.0f, 15.0f, 32.0f}, {0.0f, -1.0f, 0.0f}, 20.0f, jHit) &&
                    std::abs(jHit.Position.y - 5.0f) < 0.35f,
                "Jolt static MeshShape raycast must hit X junction surface at y=5");

    // Non-destructive junction carving + restore on undo
    void* terrPtr = KiteRuntimeHost_GetV1()->GetComponent(
        KiteRuntimeHost_GetV1()->User, tOwner, {scene.GetInstanceId(), terrainUuid}, "kite.terrain/Terrain");
    ok &= Check(terrPtr != nullptr, "GetComponent for kite.terrain/Terrain");
    if (terrPtr && xJunctionPtr) {
        float beforeH = -999.0f;
        ok &= Check(fnGetHeight(terrPtr, 16u, 16u, &beforeH) && std::abs(beforeH) < 0.05f,
                    "Terrain height at (32,32) grid (16,16) starts near 0");
        const std::uint32_t baseLayers = fnLayerCount(terrPtr);
        void* undoSnap = fnCarveJunc(terrPtr, xJunctionUuid, 4.0f, -1, 0.0f);
        ok &= Check(undoSnap != nullptr, "kite_terrain_carve_junction must succeed");
        float afterCarveH = -999.0f;
        ok &= Check(fnGetHeight(terrPtr, 16u, 16u, &afterCarveH) && std::abs(afterCarveH - 5.0f) < 0.35f,
                    "Terrain height at X junction center (16,16) must flatten to junction elevation ~5");
        ok &= Check(fnLayerCount(terrPtr) >= baseLayers + 1u,
                    "Junction carve must record a non-destructive edit layer");
        if (undoSnap) {
            ok &= Check(fnUndoApply(terrPtr, undoSnap, false), "Undo junction carve must succeed");
            float restoredH = -999.0f;
            ok &= Check(fnGetHeight(terrPtr, 16u, 16u, &restoredH) && std::abs(restoredH - beforeH) < 1e-4f,
                        "Undoing non-destructive junction carve must restore exact BaseHeights");
            fnUndoDestroy(undoSnap);
        }
    }

    scene.OnRuntimeStop(&physicsScene);
    scene.Clear();
    return ok;
}

bool Test_WaterRibbonGeometrySensorBuoyancyAndNav(LoadedTestDll& splineDll) {
    bool ok = true;
    const auto fnWaterVerts = splineDll.GetExport<std::uint32_t(*)(const void*)>("kite_water_get_vertex_count");
    const auto fnWaterIdx = splineDll.GetExport<std::uint32_t(*)(const void*)>("kite_water_get_index_count");
    const auto fnWaterRebuild = splineDll.GetExport<void(*)(void*)>("kite_water_rebuild_now");
    ok &= Check(fnWaterVerts && fnWaterIdx && fnWaterRebuild, "WaterRibbon C-ABI exports must resolve");

    const std::uint64_t sOwner = splineDll.Plugin.GetHostApi()->owner_id;

    Kite::ViewportDebugDrawSettings dbgDefaults{};
    auto waterFlowIt = dbgDefaults.CustomChannels.find("WaterFlow");
    ok &= Check(waterFlowIt != dbgDefaults.CustomChannels.end() && !waterFlowIt->second,
                "ViewportDebugDrawSettings must register 'WaterFlow' default-off");

    Kite::Scene scene;
    Kite::PhysicsScene physicsScene{};

    // Flat riverbed terrain at y = -4
    Kite::Entity terrainEnt = scene.CreateEntity("RiverBedTerrain");
    terrainEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
    ok &= Check(scene.DeserializeExtension(
                    terrainEnt, MakePluginSectionName("kite.terrain/Terrain"),
                    MakePluginSectionLines(2u, true, false, BuildTerrainPayloadV2(33u, 33u, 2.0f, -4.0f))),
                "Create riverbed terrain at y=-4");

    // River spline along +X at y=2 (depth 3 -> bottom at y=-1, riverbed below at y=-4)
    Kite::Entity riverEnt = scene.CreateEntity("RiverSpline");
    riverEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
    const std::uint64_t riverUuid = static_cast<std::uint64_t>(riverEnt.GetUUID());
    ok &= Check(scene.DeserializeExtension(
                    riverEnt, MakePluginSectionName("kite.spline/Spline"),
                    MakePluginSectionLines(2u, true, false,
                        BuildStraightSplinePayload(8.0f, 2.0f, 32.0f, 52.0f, 2.0f, 32.0f, 10.0f, "Water"))),
                "Create river spline along +X");

    // WaterRibbon on sibling entity (TargetSplineEntityUUID = 0)
    const std::string waterPayload =
        "waterribbon-native-v1 0 10.0 3.0 2.5 2200.0 2.5 1.0 0.0 - " + HexEncodeToken("Water") + " 1 1";
    ok &= Check(scene.DeserializeExtension(
                    riverEnt, MakePluginSectionName("kite.spline/WaterRibbon"),
                    MakePluginSectionLines(1u, true, true, waterPayload)),
                "Attach kite.spline/WaterRibbon component");

    void* waterPtr = KiteRuntimeHost_GetV1()->GetComponent(
        KiteRuntimeHost_GetV1()->User, sOwner, {scene.GetInstanceId(), riverUuid}, "kite.spline/WaterRibbon");
    ok &= Check(waterPtr != nullptr, "GetComponent for kite.spline/WaterRibbon");
    if (waterPtr) {
        fnWaterRebuild(waterPtr);
        ok &= Check(fnWaterVerts(waterPtr) > 0u && fnWaterIdx(waterPtr) >= 6u,
                    "WaterRibbon must build non-zero vertices and indices");
    }

    // M31 NavAreaId::Water = 5u check
    Kite::Entity navEnt = scene.CreateEntity("WaterNavVol");
    navEnt.AddComponent<Kite::TransformComponent>(glm::vec3{30.0f, 1.0f, 32.0f});
    auto& navVol = navEnt.AddComponent<Kite::NavMeshVolumeComponent>();
    navVol.HalfExtents = {30.0f, 10.0f, 30.0f};

    // Dynamic sphere submerged at (20, 0.8, 32) inside the water sensor [y=2 down to y=-1]
    Kite::Entity floaterEnt = scene.CreateEntity("FloatingSphere");
    floaterEnt.AddComponent<Kite::TransformComponent>(glm::vec3{20.0f, 0.8f, 32.0f});
    auto& col = floaterEnt.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Sphere, 0.5f);
    col.Density = 500.0f;
    auto& rb = floaterEnt.AddComponent<Kite::RigidBody3D>(Kite::PhysicsBodyHandle{}, Kite::BodyMotionType::Dynamic);
    rb.Mass = 5.0f;
    rb.GravityFactor = 1.0f;
    rb.LinearDamping = 0.1f;

    scene.UpdateWorldTransforms();

    {
        Kite::Navigation::NavGeometryInput navInput{};
        std::string navErr;
        ok &= Check(Kite::SceneNavigationBridge::ExtractVolumeGeometry(
                        scene, static_cast<entt::entity>(navEnt), navInput, &navErr),
                    "ExtractVolumeGeometry must succeed with WaterRibbon NavWalkableProvider");
        bool sawWaterArea = false;
        for (const auto area : navInput.TriangleAreas) {
            if (area == static_cast<std::uint8_t>(Kite::Navigation::NavAreaId::Water)) {
                sawWaterArea = true;
                break;
            }
        }
        ok &= Check(sawWaterArea, "WaterRibbon NavWalkableProvider must emit NavAreaId::Water (5)");
    }

    scene.OnRuntimeStart(&physicsScene);

    // Sensor raycast vs non-trigger raycast
    Kite::PhysicsQueryFilter triggerFilter{};
    triggerFilter.TriggerMode = Kite::QueryTriggerMode::Include;
    Kite::RayCastHit sensorHit{};
    ok &= Check(physicsScene.CastRay({30.0f, 6.0f, 32.0f}, {0.0f, -1.0f, 0.0f}, 12.0f, sensorHit, triggerFilter) &&
                    sensorHit.IsTrigger && std::abs(sensorHit.Position.y - 2.0f) < 0.35f,
                "CastRay(QueryTriggerMode::Include) must hit WaterRibbon Jolt trigger sensor at y=2");

    Kite::PhysicsQueryFilter solidOnlyFilter{};
    solidOnlyFilter.TriggerMode = Kite::QueryTriggerMode::Ignore;
    Kite::RayCastHit groundHit{};
    ok &= Check(physicsScene.CastRay({30.0f, 6.0f, 32.0f}, {0.0f, -1.0f, 0.0f}, 20.0f, groundHit, solidOnlyFilter) &&
                    !groundHit.IsTrigger && groundHit.Position.y < -2.5f,
                "CastRay(QueryTriggerMode::Ignore) must pass through WaterRibbon trigger to riverbed y=-4");

    // Step fixed ticks and verify buoyancy keeps floater from falling to riverbed & pushes downstream +X
    const glm::vec3 startPos = floaterEnt.GetComponent<Kite::TransformComponent>().Translation;
    for (int step = 0; step < 30; ++step) {
        scene.ExecuteFixedTick(1.0f / 60.0f, &physicsScene);
    }
    const glm::vec3 endPos = floaterEnt.GetComponent<Kite::TransformComponent>().Translation;
    ok &= Check(endPos.y > -0.5f && endPos.x > startPos.x + 0.01f,
                "Buoyant floater must gain upward lift and downstream +X flow velocity inside WaterRibbon");

    scene.OnRuntimeStop(&physicsScene);
    scene.Clear();
    return ok;
}

bool Test_WaterRibbonMaterialGraphDXILAndSPIRV() {
    using namespace Kite;
    using namespace Kite::RHI;
    bool ok = true;

    if (!RHIShaderCompiler::Get().IsInitialized() && !RHIShaderCompiler::Get().Init()) {
        std::cerr << "[FAIL] RHIShaderCompiler::Init failed\n";
        return false;
    }

    const MaterialGraphDocument doc = BuildWaterRibbonGraph(false);
    MaterialGraphBindlessEligibility elig{};
    MaterialGraphDiagnostic diag{};
    ok &= Check(MaterialGraphHLSL::EvaluateBindlessEligibility(doc, elig, &diag) &&
                    elig.Eligible && elig.TextureCount == 0u,
                "WaterRibbonSurface MaterialGraph must be bindless-eligible with 0 extra textures");

    MaterialHLSLSource hlslOut{};
    ok &= Check(MaterialGraphHLSL::Lower(doc, hlslOut, &diag) &&
                    hlslOut.SurfaceFunction.find("KiteSampleEngineWind") != std::string::npos,
                "WaterRibbonSurface HLSL must invoke M32 KiteSampleEngineWind");

    // WPO subgraph rejection check
    const MaterialGraphDocument badWpoDoc = BuildWaterRibbonGraph(true);
    MaterialHLSLSource badHlsl{};
    MaterialGraphDiagnostic badDiag{};
    ok &= Check(!MaterialGraphHLSL::Lower(badWpoDoc, badHlsl, &badDiag) &&
                    badDiag.Code == "MG_WPO_UNSUPPORTED_NODE",
                "WaterRibbonSurface wired to WorldPositionOffset must be rejected with MG_WPO_UNSUPPORTED_NODE");

    for (const RHIShaderFormat fmt : {RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV}) {
        CompiledMaterialGraphProgram compiled{};
        MaterialGraphDiagnostic cDiag{};
        const bool okCompile = MaterialGraphProgram::Compile(doc, fmt, compiled, &cDiag);
        if (!okCompile) {
            std::cerr << "  [COMPILE_DIAG] " << cDiag.Code << " (" << cDiag.Stage << "): " << cDiag.Message << "\n";
        }
        ok &= Check(okCompile && compiled.Vertex.IsValid() && compiled.Fragment.IsValid(),
                    fmt == RHIShaderFormat::DXIL
                        ? "WaterRibbonSurface MaterialGraphProgram::Compile must succeed for DXIL"
                        : "WaterRibbonSurface MaterialGraphProgram::Compile must succeed for SPIR-V");
    }
    return ok;
}

bool Test_WaterRibbonGPUBackendParity() {
    using namespace Kite;
    using namespace Kite::RHI;
    bool ok = true;

    if (!RHIShaderCompiler::Get().IsInitialized() && !RHIShaderCompiler::Get().Init()) {
        std::cerr << "[FAIL] RHIShaderCompiler::Init failed\n";
        return false;
    }

    const MaterialGraphDocument doc = BuildWaterRibbonGraph(false);
    struct BackendRun {
        RHIType Backend;
        RHIShaderFormat Format;
        const char* Name;
    };
    const std::array<BackendRun, 2> runs{{
        {RHIType::Direct3D12, RHIShaderFormat::DXIL, "Direct3D12"},
        {RHIType::Vulkan, RHIShaderFormat::SPIRV, "Vulkan"}
    }};

    for (const auto& r : runs) {
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = r.Backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = false;

        auto& device = RHIDevice::Get();
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << r.Name << " unavailable; skipping live GPU parity on " << r.Name << "\n";
            continue;
        }

        {
            MaterialGraphTarget target{};
            target.Format = r.Format;
            target.Native = true;
            target.Backend = device.GetBackend();

            MaterialGraphRuntime runtime(doc.Identity, target);
            const bool reloaded = runtime.Reload(doc);
            if (!reloaded) {
                std::cerr << "  [GPU_RELOAD_DIAG " << r.Name << "] " << runtime.Diagnostic().Code
                          << ": " << runtime.Diagnostic().Message << "\n";
            }
            ok &= Check(reloaded && runtime.Ready() != nullptr && runtime.Ready()->Native != nullptr,
                        "MaterialGraphRuntime::Reload(WaterRibbonSurface) must succeed on live GPU backend");
            if (runtime.Ready() && runtime.Ready()->Native) {
                ok &= Check(runtime.Ready()->Native->LayoutDescription.DescriptorSets.size() <= 7u,
                            "WaterRibbonSurface pipeline layout must stay <= 7 descriptor sets");

                ResolvedSurface baseSurface{};
                MaterialGraphInstance inst{};
                const ShaderSurfaceResult resolved = MaterialGraphRuntime::ResolveSurface(
                    *runtime.Ready(), baseSurface, inst, {}, {});
                ok &= Check(std::holds_alternative<ResolvedShaderSurface>(resolved),
                            "MaterialGraphRuntime::ResolveSurface(WaterRibbonSurface) must succeed with 0 extra textures");
            }
            runtime.Clear();
        }

        RHIBindlessRegistry::Get().Shutdown();
        RHIPipelineCache::Get().Clear();
        device.Shutdown();
    }

    return ok;
}

} // namespace

int main(int argc, char** argv) {
    bool gpuMode = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--gpu") gpuMode = true;
    }

    if (gpuMode) {
        const bool ok = Test_WaterRibbonGPUBackendParity();
        if (Kite::RHI::RHIShaderCompiler::Get().IsInitialized()) {
            Kite::RHI::RHIShaderCompiler::Get().Shutdown();
        }
        if (Kite::JobSystem::IsInitialized() && Kite::JobSystem::IsMainThread()) {
            Kite::JobSystem::Shutdown();
        }
        Kite::MemoryTelemetryRegistry::Get().Shutdown();
        Kite::Log::Shutdown();
        if (!ok) {
            std::cerr << "KiteSplineNetworkAndWaterTests (--gpu) FAILED\n";
            return 1;
        }
        std::cout << "KiteSplineNetworkAndWaterTests (--gpu) PASSED\n";
        return 0;
    }

    Kite::RegisterCoreEngineSubsystems();
    std::string initErr;
    if (!Kite::EngineSubsystemRegistry::Get().InitAll(&initErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll: " << initErr << "\n";
        return 1;
    }

    bool ok = true;
    {
        Kite::PluginRuntime::RegistrationRegistry registry;
        Kite::PluginServiceSession session(registry);
        std::string bindErr;
        if (!session.Bind(bindErr)) {
            std::cerr << "[FAIL] PluginServiceSession::Bind: " << bindErr << "\n";
            return 1;
        }

        LoadedTestDll terrainDll{};
        LoadedTestDll splineDll{};
        ok &= Check(terrainDll.Load<0>(
                        KITE_TEST_TERRAIN_RUNTIME_DLL_PATH,
                        "kite.terrain", "TerrainRuntime",
                        session, registry),
                    "Load KiteTestTerrainRuntimeDll");
        ok &= Check(splineDll.Load<1>(
                        KITE_TEST_SPLINE_RUNTIME_DLL_PATH,
                        "kite.spline", "SplineRuntime",
                        session, registry),
                    "Load KiteTestSplineRuntimeDll");

        if (ok) {
            ok &= Test_JunctionTopologiesNavAndCarve(terrainDll, splineDll);
            ok &= Test_WaterRibbonGeometrySensorBuoyancyAndNav(splineDll);
            ok &= Test_WaterRibbonMaterialGraphDXILAndSPIRV();
        }

        splineDll.Unload();
        terrainDll.Unload();
        session.Stop();
    }

    if (Kite::RHI::RHIShaderCompiler::Get().IsInitialized()) {
        Kite::RHI::RHIShaderCompiler::Get().Shutdown();
    }
    Kite::EngineSubsystemRegistry::Get().ShutdownAll();
    if (!ok) {
        std::cerr << "KiteSplineNetworkAndWaterTests FAILED\n";
        return 1;
    }
    std::cout << "KiteSplineNetworkAndWaterTests PASSED\n";
    return 0;
}
