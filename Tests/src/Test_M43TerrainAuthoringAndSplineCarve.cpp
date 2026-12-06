#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainSplineCarver.hpp>
#include <KiteFoliage/NativeFoliage.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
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

    static inline FnDescriptor s_Desc[8]{};
    static inline FnStart s_Start[8]{};
    static inline FnStop s_Stop[8]{};

    template <std::size_t Slot>
    bool Load(const char* utf8Path,
              const char* pluginId,
              const char* moduleName,
              const char* sdkFp,
              Kite::PluginServiceSession& session,
              Kite::PluginRuntime::RegistrationRegistry& registry,
              Kite::Plugin::ModuleKind kind = Kite::Plugin::ModuleKind::Runtime,
              Kite::Plugin::ProductKind product = Kite::Plugin::ProductKind::Runtime,
              const char* toolchainFp = nullptr) {
        const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
        if (wideLen <= 0) return false;
        std::wstring widePath(static_cast<std::size_t>(wideLen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, widePath.data(), wideLen);
        Handle = LoadLibraryExW(widePath.c_str(), nullptr,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!Handle) return false;
        s_Desc[Slot] = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
        s_Start[Slot] = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
        s_Stop[Slot] = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
        if (!s_Desc[Slot] || !s_Start[Slot] || !s_Stop[Slot]) return false;

        Kite::PluginRuntime::StaticModule mod{};
        mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* { return s_Desc[Slot](); };
        mod.Start = [](const Kite::PluginRuntime::PluginHostApi* h) noexcept -> bool { return s_Start[Slot](h); };
        mod.Stop = []() noexcept { s_Stop[Slot](); };

        Kite::PluginRuntime::LoadRequest req{};
        req.Expected.PluginId = pluginId;
        req.Expected.ModuleName = moduleName;
        req.Expected.Kind = kind;
        req.Expected.Product = product;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = sdkFp;
        req.Expected.ToolchainFingerprint = toolchainFp ? toolchainFp : KiteRuntimeHost_ToolchainFingerprint();
        session.Attach(req);

        std::string diag;
        if (!Plugin.LoadStatic(req, mod, registry, diag)) {
            std::cerr << "[FAIL] LoadStatic(" << moduleName << "): " << diag << "\n";
            return false;
        }
        return true;
    }

    template <typename Fn>
    Fn Resolve(const char* name) const noexcept {
        return Handle ? reinterpret_cast<Fn>(GetProcAddress(Handle, name)) : nullptr;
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

Kite::SDK::EditorServices MakeDummyEditorServices() {
    Kite::SDK::EditorServices ed{};
    ed.StructSize = sizeof(ed);
    ed.Version = Kite::SDK::Version;
    ed.User = &ed;
    ed.Context = [](void* u) -> const void* { return u; };
    ed.RegisterInspector = [](void*, std::uint64_t, const char* typeId,
                              Kite::SDK::InspectorDraw draw, void*) noexcept -> bool {
        return typeId && draw;
    };
    ed.Text = [](void*, const char*) noexcept {};
    ed.DragFloat = [](void*, const char*, float*, float) noexcept -> bool { return false; };
    ed.Button = [](void*, const char*) noexcept -> bool { return false; };
    return ed;
}

std::string BuildSplinePayload(const std::vector<std::array<float, 3>>& pts, float width = 6.0f) {
    std::ostringstream out;
    out << "spline-native-v2 " << width << " 1.0 0 0 1 0 0.05 4.0 - 0 0 - 0.0 0 " << pts.size() << " 0";
    for (const auto& p : pts) {
        out << ' ' << p[0] << ' ' << p[1] << ' ' << p[2] << " 0 0 0 0 0 0 " << width << " 0.0 0 0";
    }
    return out.str();
}

bool Test_ReactivePropertiesAndBrushes(LoadedTestDll& terrainRt, LoadedTestDll& terrainEd,
                                       Kite::PluginServiceSession& session) {
    bool ok = true;
    auto fnGetDim = terrainRt.Resolve<bool (*)(const void*, std::uint32_t*, std::uint32_t*, std::uint32_t*,
                                               std::uint32_t*, std::uint32_t*, float*, float*) noexcept>("kite_terrain_get_dimensions");
    auto fnGetH = terrainRt.Resolve<bool (*)(const void*, std::uint32_t, std::uint32_t, float*) noexcept>("kite_terrain_get_height");
    auto fnSetH = terrainRt.Resolve<bool (*)(void*, std::uint32_t, std::uint32_t, float) noexcept>("kite_terrain_set_height");
    auto fnRaycast = terrainRt.Resolve<bool (*)(const void*, const float*, const float*, float, float*, float*) noexcept>("kite_terrain_raycast_local");
    auto fnOverlays = terrainRt.Resolve<std::uint32_t (*)(const void*, const float*, std::uint32_t,
                                                          Kite::SDK::DebugLineDesc*, std::uint32_t) noexcept>("kite_terrain_build_debug_overlay_lines");

    auto fnEdElev = terrainEd.Resolve<bool (*)(std::uint64_t, std::uint64_t, float) noexcept>("kite_terrain_editor_set_elevation");
    auto fnEdSpace = terrainEd.Resolve<bool (*)(std::uint64_t, std::uint64_t, float) noexcept>("kite_terrain_editor_set_spacing");
    auto fnEdMode = terrainEd.Resolve<void (*)(std::int32_t) noexcept>("kite_terrain_editor_set_brush_mode");
    auto fnEdParams = terrainEd.Resolve<void (*)(float, float, float, float, std::int32_t, float, float) noexcept>("kite_terrain_editor_set_brush_params");
    auto fnEdParamsEx = terrainEd.Resolve<void (*)(float, float, float, float) noexcept>("kite_terrain_editor_set_brush_params_ex");
    auto fnEdDab = terrainEd.Resolve<bool (*)(std::uint64_t, std::uint64_t, float, float, float, bool) noexcept>("kite_terrain_editor_apply_dab_local");
    auto fnEdSeg = terrainEd.Resolve<bool (*)(std::uint64_t, std::uint64_t, float, float, float, float, float, bool) noexcept>("kite_terrain_editor_apply_stroke_segment_local");
    auto fnEdEnd = terrainEd.Resolve<std::uint32_t (*)(std::uint64_t, std::uint64_t) noexcept>("kite_terrain_editor_end_stroke");
    auto fnEdDrop = terrainEd.Resolve<bool (*)(std::uint64_t, std::uint64_t, float, float, float*) noexcept>("kite_terrain_editor_sample_eyedropper");

    ok &= Check(fnGetDim && fnGetH && fnSetH && fnRaycast && fnOverlays &&
                fnEdElev && fnEdSpace && fnEdMode && fnEdParams && fnEdParamsEx &&
                fnEdDab && fnEdSeg && fnEdEnd && fnEdDrop, "Resolve Wave 2 Brush/Authoring exports");
    if (!ok) return false;

    Kite::PhysicsScene phys{};
    Kite::Scene scene;
    Kite::SceneTransactionHistory history;
    session.SetSceneTransactionHistory(scene.GetInstanceId(), &history);

    Kite::Entity ent = scene.CreateEntity("AuthorTerrain");
    ent.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
    KiteTerrain::NativeTerrain initT{};
    initT.Width = 65u; initT.Depth = 65u; initT.ChunkSize = 33u; initT.Spacing = 2.0f; initT.Elevation = 0.0f;
    initT.EnsureRuntimeStorage(true);
    ok &= Check(scene.DeserializeExtension(ent, MakePluginSectionName("kite.terrain/Terrain"),
                                           MakePluginSectionLines(2u, true, false, initT.Write())),
                "Create 65x65 AuthorTerrain");
    const std::uint64_t tUuid = static_cast<std::uint64_t>(ent.GetUUID());
    const std::uint64_t tOwner = terrainRt.Plugin.GetHostApi()->owner_id;
    void* comp = KiteRuntimeHost_GetV1()->GetComponent(
        KiteRuntimeHost_GetV1()->User, tOwner, {scene.GetInstanceId(), tUuid}, "kite.terrain/Terrain");
    ok &= Check(comp != nullptr, "Resolve AuthorTerrain component");
    if (!comp) return false;

    scene.OnRuntimeStart(&phys);

    // 1. Reactive Elevation & Spacing + Undo/Redo
    ok &= Check(fnEdElev(scene.GetInstanceId(), tUuid, 15.0f), "Set reactive elevation=15");
    ok &= Check(fnEdSpace(scene.GetInstanceId(), tUuid, 4.0f), "Set reactive spacing=4");
    Kite::RayCastHit hit{};
    ok &= Check(phys.CastRay({16.0f, 50.0f, 16.0f}, {0.0f, -1.0f, 0.0f}, 100.0f, hit) &&
                std::abs(hit.Position.y - 15.0f) < 0.25f,
                "Jolt heightfield must immediately reflect reactive Elevation=15");
    float spCheck = 0.0f, elCheck = 0.0f;
    (void)fnGetDim(comp, nullptr, nullptr, nullptr, nullptr, nullptr, &spCheck, &elCheck);
    ok &= Check(std::abs(spCheck - 4.0f) < 1e-4f && std::abs(elCheck - 15.0f) < 1e-4f,
                "Verify Spacing=4 and Elevation=15");

    ok &= Check(history.Undo(scene), "Undo Spacing change");
    ok &= Check(history.Undo(scene), "Undo Elevation change");
    ok &= Check(phys.CastRay({16.0f, 50.0f, 16.0f}, {0.0f, -1.0f, 0.0f}, 100.0f, hit) &&
                std::abs(hit.Position.y - 0.0f) < 0.25f,
                "Undo Elevation restores Jolt collider to 0m");
    ok &= Check(history.Redo(scene), "Redo Elevation=15");
    ok &= Check(fnEdSpace(scene.GetInstanceId(), tUuid, 2.0f), "Reset spacing=2.0f");
    (void)fnEdElev(scene.GetInstanceId(), tUuid, 0.0f);
    scene.OnRuntimeStop();

    // 2. Raymarch & Edit-Mode Debug Overlays with Running == false (LOD distance variation)
    float rayOrig[3]{32.0f, 40.0f, 32.0f};
    float rayDir[3]{0.0f, -1.0f, 0.0f};
    float localHit[3]{}, localNorm[3]{};
    ok &= Check(fnRaycast(comp, rayOrig, rayDir, 200.0f, localHit, localNorm) &&
                std::abs(localHit[1] - 0.0f) < 0.1f && localNorm[1] > 0.9f,
                "Local heightfield raycast works in Edit Mode");

    const float obsOrigin[3]{0.0f, 20.0f, 0.0f};
    std::vector<Kite::SDK::DebugLineDesc> lodLines(64u);
    const std::uint32_t lodCount = fnOverlays(comp, obsOrigin, 0x02u, lodLines.data(), static_cast<std::uint32_t>(lodLines.size()));
    bool hasNearColor = false, hasFarColor = false;
    for (std::uint32_t i = 0u; i < std::min<std::uint32_t>(lodCount, static_cast<std::uint32_t>(lodLines.size())); ++i) {
        if (lodLines[i].Color[1] > 0.85f && lodLines[i].Color[0] < 0.3f) hasNearColor = true;  // green LOD0
        if (lodLines[i].Color[0] > 0.9f && lodLines[i].Color[1] > 0.7f) hasFarColor = true;   // yellow/orange
    }
    ok &= Check(lodCount > 0u && hasNearColor && hasFarColor,
                "Edit Mode TerrainLODColors reflects real distance-based chunk LODs");

    // 3. Terrace & Erosion Brushes + Eyedropper + Stroke Segment Interpolation
    for (std::uint32_t z = 0u; z < 65u; ++z) {
        for (std::uint32_t x = 0u; x < 65u; ++x) {
            fnSetH(comp, x, z, static_cast<float>(x) * 0.5f); // Linear ramp 0..32m
        }
    }
    fnEdMode(8); // Terrace
    fnEdParams(18.0f, 15.0f, 0.3f, 0.0f, 1, 0.08f, 0.0f);
    fnEdParamsEx(4.0f, 0.9f, 35.0f, 0.25f);
    ok &= Check(fnEdDab(scene.GetInstanceId(), tUuid, 64.0f, 64.0f, 0.1f, false), "Apply Terrace dab");
    ok &= Check(fnEdEnd(scene.GetInstanceId(), tUuid) > 0u, "Commit Terrace stroke");
    float hTerrace = 0.0f;
    (void)fnGetH(comp, 31u, 32u, &hTerrace); // Raw=15.5 -> quantizes close to 16.0m
    ok &= Check(std::abs(hTerrace - 16.0f) < std::abs(15.5f - 16.0f), "Terrace brush pulls heights toward step plateau");

    // Peak for Erosion brush
    for (std::uint32_t z = 0u; z < 65u; ++z) {
        for (std::uint32_t x = 0u; x < 65u; ++x) {
            fnSetH(comp, x, z, (x == 32u && z == 32u) ? 25.0f : 0.0f);
        }
    }
    fnEdMode(9); // Erosion
    fnEdParams(10.0f, 8.0f, 0.3f, 0.0f, 1, 0.08f, 0.0f);
    ok &= Check(fnEdDab(scene.GetInstanceId(), tUuid, 64.0f, 64.0f, 0.1f, false), "Apply Erosion dab");
    ok &= Check(fnEdEnd(scene.GetInstanceId(), tUuid) > 0u, "Commit Erosion stroke");
    float peakAfterErode = 0.0f;
    (void)fnGetH(comp, 32u, 32u, &peakAfterErode);
    ok &= Check(peakAfterErode < 25.0f, "Erosion brush reduces jagged peak via talus/hydraulic relaxation");

    // Stroke Segment Interpolation + Eyedropper
    for (std::uint32_t z = 0u; z < 65u; ++z) {
        for (std::uint32_t x = 0u; x < 65u; ++x) fnSetH(comp, x, z, 0.0f);
    }
    fnEdMode(0); // RaiseLower
    fnEdParams(6.0f, 20.0f, 0.4f, 0.0f, 1, 0.08f, 0.0f);
    ok &= Check(fnEdSeg(scene.GetInstanceId(), tUuid, 16.0f, 64.0f, 96.0f, 64.0f, 0.2f, false),
                "Apply continuous interpolated stroke segment across 80m");
    ok &= Check(fnEdEnd(scene.GetInstanceId(), tUuid) > 0u, "Commit continuous stroke segment");
    float midH = 0.0f;
    (void)fnGetH(comp, 28u, 32u, &midH); // x=56m (middle of segment)
    ok &= Check(midH > 0.05f, "Interpolated stroke segment raises terrain continuously with no gaps");

    float pickedH = -999.0f;
    ok &= Check(fnEdDrop(scene.GetInstanceId(), tUuid, 56.0f, 64.0f, &pickedH) &&
                std::abs(pickedH - midH) < 1e-4f, "Eyedropper samples exact terrain height");

    // Ramp brush state reset check between strokes
    for (std::uint32_t z = 0u; z < 65u; ++z) {
        for (std::uint32_t x = 0u; x < 65u; ++x) fnSetH(comp, x, z, 0.0f);
    }
    fnEdMode(3); // Ramp
    fnEdParams(12.0f, 10.0f, 0.2f, 8.0f, 1, 0.08f, 0.0f);
    (void)fnEdDab(scene.GetInstanceId(), tUuid, 20.0f, 20.0f, 0.1f, false);
    ok &= Check(fnEdDab(scene.GetInstanceId(), tUuid, 36.0f, 20.0f, 0.1f, false), "Ramp stroke 1 end");
    (void)fnEdEnd(scene.GetInstanceId(), tUuid);
    float hStroke1AfterEnd = 0.0f;
    (void)fnGetH(comp, 10u, 10u, &hStroke1AfterEnd);

    fnEdParams(12.0f, 10.0f, 0.2f, 20.0f, 1, 0.08f, 0.0f);
    (void)fnEdDab(scene.GetInstanceId(), tUuid, 90.0f, 90.0f, 0.1f, false);
    ok &= Check(fnEdDab(scene.GetInstanceId(), tUuid, 106.0f, 90.0f, 0.1f, false), "Ramp stroke 2 end");
    (void)fnEdEnd(scene.GetInstanceId(), tUuid);
    float hStroke1After2 = 0.0f, h2Start = 0.0f, h2End = 0.0f;
    (void)fnGetH(comp, 10u, 10u, &hStroke1After2);
    (void)fnGetH(comp, 45u, 45u, &h2Start);
    (void)fnGetH(comp, 53u, 45u, &h2End);
    ok &= Check(std::abs(hStroke1After2 - hStroke1AfterEnd) < 1e-4f && h2End > h2Start + 4.0f,
                "Ending Ramp stroke cleanly resets RampStartLocal before next stroke");

    // Noise brush check: oldBox snapshot prevents directional smearing & supports Undo/Redo
    for (std::uint32_t z = 0u; z < 65u; ++z) {
        for (std::uint32_t x = 0u; x < 65u; ++x) fnSetH(comp, x, z, 0.0f);
    }
    fnEdMode(6); // Noise
    fnEdParams(16.0f, 12.0f, 0.4f, 0.0f, 1, 0.08f, 0.0f);
    ok &= Check(fnEdDab(scene.GetInstanceId(), tUuid, 64.0f, 64.0f, 0.1f, false), "Apply Noise dab");
    ok &= Check(fnEdEnd(scene.GetInstanceId(), tUuid) > 0u, "Commit Noise stroke");
    float maxAbsNoise = 0.0f;
    for (std::uint32_t z = 24u; z <= 40u; ++z) {
        for (std::uint32_t x = 24u; x <= 40u; ++x) {
            float hn = 0.0f;
            (void)fnGetH(comp, x, z, &hn);
            maxAbsNoise = std::max(maxAbsNoise, std::abs(hn));
        }
    }
    ok &= Check(maxAbsNoise > 0.01f && maxAbsNoise < 5.0f,
                "Noise brush produces bounded relief without runaway smearing");
    ok &= Check(history.Undo(scene), "Undo Noise stroke");
    float noiseAfterUndo = 99.0f;
    (void)fnGetH(comp, 32u, 32u, &noiseAfterUndo);
    ok &= Check(std::abs(noiseAfterUndo) < 1e-4f, "Undo Noise stroke restores flat terrain");
    ok &= Check(history.Redo(scene), "Redo Noise stroke");

    session.SetSceneTransactionHistory(scene.GetInstanceId(), nullptr);
    scene.Clear();
    return ok;
}

bool Test_SplineCarverPerfModesRotatedAndFoliage(LoadedTestDll& terrainRt,
                                                 LoadedTestDll& splineRt,
                                                 LoadedTestDll& foliageRt) {
    bool ok = true;
    auto fnGetH = terrainRt.Resolve<bool (*)(const void*, std::uint32_t, std::uint32_t, float*) noexcept>("kite_terrain_get_height");
    auto fnSetH = terrainRt.Resolve<bool (*)(void*, std::uint32_t, std::uint32_t, float) noexcept>("kite_terrain_set_height");
    auto fnGetHole = terrainRt.Resolve<bool (*)(const void*, std::uint32_t, std::uint32_t, bool*) noexcept>("kite_terrain_get_hole");
    auto fnGetSplat = terrainRt.Resolve<bool (*)(const void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint8_t*) noexcept>("kite_terrain_get_splat_pixel");
    auto fnRecreate = terrainRt.Resolve<bool (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
                                                 float, float, bool, bool, std::uint64_t, float, float) noexcept>("kite_terrain_recreate_grid");
    auto fnCarve = terrainRt.Resolve<void* (*)(void*, std::uint64_t, float, std::int32_t, float) noexcept>("kite_terrain_carve_spline");
    auto fnCarveTilesOnly = terrainRt.Resolve<void* (*)(void*, std::uint64_t, float, std::int32_t, float) noexcept>("kite_terrain_carve_spline_tiles_only");
    auto fnCarveEx = terrainRt.Resolve<void* (*)(void*, std::uint64_t, std::uint8_t, float, std::int32_t, std::int32_t,
                                                 float, float, float, float, std::uint8_t) noexcept>("kite_terrain_carve_spline_ex");
    auto fnCarveJuncEx = terrainRt.Resolve<void* (*)(void*, std::uint64_t, std::uint8_t, float, std::int32_t, std::int32_t,
                                                     float, float, float, float) noexcept>("kite_terrain_carve_junction_ex");
    auto fnUndoApply = terrainRt.Resolve<bool (*)(void*, void*, bool) noexcept>("kite_terrain_carve_undo_apply");
    auto fnUndoDestroy = terrainRt.Resolve<void (*)(void*) noexcept>("kite_terrain_carve_undo_destroy");
    auto fnSetDebounce = terrainRt.Resolve<void (*)(float) noexcept>("kite_terrain_set_spline_debounce_sec");
    auto fnFlushDebounce = terrainRt.Resolve<std::uint32_t (*)(std::uint64_t, bool) noexcept>("kite_terrain_flush_pending_spline_refreshes");
    auto fnSyncXf = terrainRt.Resolve<std::uint32_t (*)(void*) noexcept>("kite_terrain_sync_linked_transforms");
    auto fnStats = terrainRt.Resolve<void (*)(std::uint64_t*, std::uint64_t*) noexcept>("kite_terrain_get_spline_refresh_stats");

    auto fnSpSetPt = splineRt.Resolve<bool (*)(void*, std::uint32_t, const float*, const float*, const float*, float, float) noexcept>("kite_spline_set_point");
    auto fnSpNotify = splineRt.Resolve<void (*)(void*) noexcept>("kite_spline_notify_modified");
    auto fnJuncRebuild = splineRt.Resolve<void (*)(void*) noexcept>("kite_junction_rebuild_now");

    auto fnFolFind = foliageRt.Resolve<void* (*)(std::uint64_t, std::uint64_t) noexcept>("kite_foliage_find_volume");
    auto fnFolScatter = foliageRt.Resolve<bool (*)(void*, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::uint32_t) noexcept>("kite_foliage_scatter_region");
    auto fnFolExclCount = foliageRt.Resolve<std::uint32_t (*)(std::uint64_t) noexcept>("kite_foliage_get_exclusion_corridor_count");

    ok &= Check(fnGetH && fnSetH && fnGetHole && fnGetSplat && fnRecreate && fnCarve && fnCarveTilesOnly && fnCarveEx && fnCarveJuncEx &&
                fnUndoApply && fnUndoDestroy && fnSetDebounce && fnFlushDebounce && fnSyncXf && fnStats &&
                fnSpSetPt && fnSpNotify && fnJuncRebuild && fnFolFind && fnFolScatter && fnFolExclCount,
                "Resolve SplineCarver 2.0 & Foliage exports");
    if (!ok) return false;

    const std::uint64_t tOwner = terrainRt.Plugin.GetHostApi()->owner_id;
    const std::uint64_t sOwner = splineRt.Plugin.GetHostApi()->owner_id;

    // A. Benchmark 257x257 curved spline carve (>= 20x faster than O(Verts * Samples) scan)
    {
        Kite::Scene benchScene;
        Kite::Entity tEnt = benchScene.CreateEntity("BenchTerrain");
        tEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        KiteTerrain::NativeTerrain tInit{};
        tInit.Width = 257u; tInit.Depth = 257u; tInit.ChunkSize = 33u; tInit.Spacing = 2.0f;
        tInit.Layers.resize(3u);
        tInit.EnsureRuntimeStorage(true);
        benchScene.DeserializeExtension(tEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                        MakePluginSectionLines(2u, true, false, tInit.Write()));
        Kite::Entity spEnt = benchScene.CreateEntity("BenchSpline");
        spEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::vector<std::array<float, 3>> curvePts{{60.f, 10.f, 60.f}, {160.f, 12.f, 180.f}, {320.f, 8.f, 220.f}, {420.f, 14.f, 400.f}};
        benchScene.DeserializeExtension(spEnt, MakePluginSectionName("kite.spline/Spline"),
                                        MakePluginSectionLines(2u, true, false, BuildSplinePayload(curvePts, 8.0f)));
        void* comp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, tOwner, {benchScene.GetInstanceId(), static_cast<std::uint64_t>(tEnt.GetUUID())}, "kite.terrain/Terrain");

        // Brute-force baseline timing matching pre-M43 PopulateSplineLayerTiles:
        // 257*257 height vertices + 64*32*32 splat pixels scanning 1024 discrete spline samples
        std::vector<std::array<float, 2>> bruteSamples(1024u);
        for (std::size_t i = 0; i < bruteSamples.size(); ++i) {
            const float f = static_cast<float>(i) / 1023.0f;
            bruteSamples[i] = {60.0f + 360.0f * f, 60.0f + 340.0f * f};
        }
        volatile float sink = 0.0f;
        const auto bf0 = std::chrono::steady_clock::now();
        for (std::uint32_t z = 0u; z < 257u; ++z) {
            for (std::uint32_t x = 0u; x < 257u; ++x) {
                const float wx = x * 2.0f, wz = z * 2.0f;
                float bestSq = 1e9f;
                for (const auto& sp : bruteSamples) {
                    const float dx = wx - sp[0], dz = wz - sp[1];
                    const float d2 = dx * dx + dz * dz;
                    if (d2 < bestSq) bestSq = d2;
                }
                sink = bestSq;
            }
        }
        for (std::uint32_t cz = 0u; cz < 8u; ++cz) {
            for (std::uint32_t cx = 0u; cx < 8u; ++cx) {
                for (std::uint32_t py = 0u; py < 32u; ++py) {
                    for (std::uint32_t px = 0u; px < 32u; ++px) {
                        const float wx = (cx * 64.0f) + static_cast<float>(px) * 2.0f;
                        const float wz = (cz * 64.0f) + static_cast<float>(py) * 2.0f;
                        float bestSq = 1e9f;
                        for (const auto& sp : bruteSamples) {
                            const float dx = wx - sp[0], dz = wz - sp[1];
                            const float d2 = dx * dx + dz * dz;
                            if (d2 < bestSq) bestSq = d2;
                        }
                        sink = bestSq;
                    }
                }
            }
        }
        const auto bf1 = std::chrono::steady_clock::now();
        const double bruteUs = static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(bf1 - bf0).count());

        const auto cv0 = std::chrono::steady_clock::now();
        void* snap = fnCarveTilesOnly(comp, static_cast<std::uint64_t>(spEnt.GetUUID()), 4.0f, 1, 0.0f);
        const auto cv1 = std::chrono::steady_clock::now();
        const double fastUs = static_cast<double>(std::max<long long>(1ll, std::chrono::duration_cast<std::chrono::microseconds>(cv1 - cv0).count()));
        const double speedup = bruteUs / fastUs;
        std::cout << "[BENCH] SplineCarve 257x257 bruteUs=" << bruteUs << " spatialGridUs=" << fastUs << " speedup=" << speedup << "x\n";
        ok &= Check(snap != nullptr && speedup >= 20.0,
                    "SplineCarver 2.0 2D spatial grid + continuous projection must be >= 20x faster than brute force");
        if (snap) fnUndoDestroy(snap);
        benchScene.Clear();
    }

    // B. Rotated terrain (45 deg yaw) + 5 carve modes + Junction Roundabout Island + Debounce + Transform Sync + Foliage Exclusion
    {
        Kite::PhysicsScene phys{};
        Kite::Scene scene;
        Kite::Entity tEnt = scene.CreateEntity("RotTerrain");
        auto& tXf = tEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f, 0.0f, 0.0f});
        tXf.Rotation = glm::angleAxis(glm::radians(45.0f), glm::vec3{0.0f, 1.0f, 0.0f});
        KiteTerrain::NativeTerrain tInit{};
        tInit.Width = 65u; tInit.Depth = 65u; tInit.ChunkSize = 33u; tInit.Spacing = 2.0f;
        tInit.Layers.resize(3u);
        tInit.Layers[1].Name = "RiverBed";
        tInit.Layers[2].Name = "ShoreBank";
        tInit.EnsureRuntimeStorage(true);
        scene.DeserializeExtension(tEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                   MakePluginSectionLines(2u, true, false, tInit.Write()));
        const std::uint64_t tUuid = static_cast<std::uint64_t>(tEnt.GetUUID());
        void* comp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, tOwner, {scene.GetInstanceId(), tUuid}, "kite.terrain/Terrain");

        // Spline placed in world space diagonally matching 45-deg rotated terrain center
        // Local (64, 0, 64) rotated +45 deg around Y => world ~(90.5, 0, 0.0)
        Kite::Entity spEnt = scene.CreateEntity("WorldSpline");
        spEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        scene.DeserializeExtension(spEnt, MakePluginSectionName("kite.spline/Spline"),
                                   MakePluginSectionLines(2u, true, false, BuildSplinePayload({{40.f, 10.f, 0.f}, {120.f, 10.f, 0.f}}, 6.0f)));
        const std::uint64_t spUuid = static_cast<std::uint64_t>(spEnt.GetUUID());
        void* sComp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, sOwner, {scene.GetInstanceId(), spUuid}, "kite.spline/Spline");

        scene.OnRuntimeStart(&phys);
        void* rotSnap = fnCarve(comp, spUuid, 4.0f, 1, 0.0f);
        ok &= Check(rotSnap != nullptr, "Carve spline across 45-deg rotated terrain");
        Kite::RayCastHit hit{};
        ok &= Check(phys.CastRay({80.0f, 40.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 80.0f, hit) &&
                    std::abs(hit.Position.y - 10.0f) < 0.35f,
                    "World raycast hits carved road height 10.0m on 45-deg rotated terrain");
        if (rotSnap) {
            (void)fnUndoApply(comp, rotSnap, false);
            fnUndoDestroy(rotSnap);
        }

        // Un-rotate terrain cleanly to test RaiseOnly, LowerOnly, BridgeClearance(+holes), RiverChannel
        tEnt.GetComponent<Kite::TransformComponent>().Rotation = glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
        scene.UpdateWorldTransforms();
        for (std::uint32_t z = 0u; z < 65u; ++z) {
            for (std::uint32_t x = 0u; x < 65u; ++x) {
                fnSetH(comp, x, z, (x < 32u) ? 20.0f : 2.0f);
            }
        }
        const float p0[3]{10.0f, 10.0f, 64.0f}, p1[3]{110.0f, 10.0f, 64.0f};
        fnSpSetPt(sComp, 0u, p0, nullptr, nullptr, 6.0f, 0.0f);
        fnSpSetPt(sComp, 1u, p1, nullptr, nullptr, 6.0f, 0.0f);

        // Mode 1: RaiseOnly (right low side 2->10; left hill 20 stays 20)
        void* sRaise = fnCarveEx(comp, spUuid, 1u, 4.0f, -1, -1, 0.0f, 2.5f, 3.0f, 6.0f, 0u);
        float hHill = 0.0f, hLow = 0.0f;
        (void)fnGetH(comp, 16u, 32u, &hHill);
        (void)fnGetH(comp, 48u, 32u, &hLow);
        ok &= Check(sRaise && std::abs(hHill - 20.0f) < 0.1f && std::abs(hLow - 10.0f) < 0.1f,
                    "RaiseOnly raises valley to 10m and leaves 20m hill untouched");
        if (sRaise) { fnUndoApply(comp, sRaise, false); fnUndoDestroy(sRaise); }

        // Mode 2: LowerOnly (left hill 20->10; right valley 2 stays 2)
        void* sLower = fnCarveEx(comp, spUuid, 2u, 4.0f, -1, -1, 0.0f, 2.5f, 3.0f, 6.0f, 0u);
        (void)fnGetH(comp, 16u, 32u, &hHill);
        (void)fnGetH(comp, 48u, 32u, &hLow);
        ok &= Check(sLower && std::abs(hHill - 10.0f) < 0.1f && std::abs(hLow - 2.0f) < 0.1f,
                    "LowerOnly lowers 20m hill to 10m and leaves 2m valley untouched");
        if (sLower) { fnUndoApply(comp, sLower, false); fnUndoDestroy(sLower); }

        // Mode 3: BridgeClearance + PunchTunnelPortals (clearance 6 -> lowers hill to 4m, valley stays 2m, punches hole on hill)
        void* sBridge = fnCarveEx(comp, spUuid, 3u, 4.0f, -1, -1, 0.0f, 2.5f, 3.0f, 6.0f, 1u);
        bool hillHole = false;
        (void)fnGetH(comp, 16u, 32u, &hHill);
        (void)fnGetH(comp, 48u, 32u, &hLow);
        (void)fnGetHole(comp, 16u, 32u, &hillHole);
        ok &= Check(sBridge && std::abs(hHill - 4.0f) < 0.2f && std::abs(hLow - 2.0f) < 0.1f && hillHole,
                    "BridgeClearance carves 6m clearance under 10m deck and punches tunnel portal hole");
        if (sBridge) {
            ok &= Check(fnUndoApply(comp, sBridge, false), "Undo BridgeClearance");
            (void)fnGetHole(comp, 16u, 32u, &hillHole);
            ok &= Check(!hillHole, "Undo BridgeClearance restores punched tunnel hole quads");
            fnUndoDestroy(sBridge);
        }

        // Flatten base to 10m to test RiverChannel bed/bank heights & dual splats + Foliage Exclusion
        for (std::uint32_t z = 0u; z < 65u; ++z) {
            for (std::uint32_t x = 0u; x < 65u; ++x) fnSetH(comp, x, z, 10.0f);
        }

        // Foliage Volume covering cell (0,1) [0..64] x [64..128] and (1,1)
        Kite::Entity folEnt = scene.CreateEntity("CorridorFoliage");
        const std::string fPayload = "Visible=1\nEnableStreaming=0\nCellSizeMeters=64.000\nTrunkCollisionRadiusMeters=30.000\nDataPath=\n";
        scene.DeserializeExtension(folEnt, MakePluginSectionName("kite.foliage/FoliageVolume"),
                                   MakePluginSectionLines(1u, false, false, fPayload));
        void* fVolPtr = fnFolFind(scene.GetInstanceId(), static_cast<std::uint64_t>(folEnt.GetUUID()));
        if (fVolPtr) {
            auto* vol = static_cast<KiteFoliage::NativeFoliageVolume*>(fVolPtr);
            KiteFoliage::FoliageSpeciesRuntimeDesc sp{};
            sp.SpeciesId = "Pine"; sp.MinSpacingMeters = 2.0f; sp.DensityPerSqM = 0.25f;
            vol->SpeciesPalette = {sp};
        }

        void* sRiver = fnCarveEx(comp, spUuid, 4u, 4.0f, 1, 2, 0.0f, 3.0f, 4.0f, 6.0f, 0u);
        float riverCenterH = 0.0f;
        (void)fnGetH(comp, 32u, 32u, &riverCenterH); // Local z=32 -> 64m (river centerline)
        ok &= Check(sRiver && std::abs(riverCenterH - 7.0f) < 0.2f,
                    "RiverChannel carves recessed bed 3m below spline (10 - 3 = 7m)");
        std::uint8_t bedSplat[8]{};
        // Local (64, 64) is interior vertex boundary between chunk 0..3; chunkIdx 3 starts at x=64,z=64 -> px=0,py=0
        (void)fnGetSplat(comp, 3u, 0u, 0u, bedSplat);
        ok &= Check(bedSplat[1] >= 200u, "RiverChannel paints RiverBed layer in channel center");

        ok &= Check(fnFolExclCount(scene.GetInstanceId()) > 0u,
                    "Foliage runtime receives FoliageExclusionCorridorV1 from TerrainSplineCarver");
        if (fVolPtr && fnFolScatter(fVolPtr, 0, 1, 1, 1, 7u)) {
            auto* vol = static_cast<KiteFoliage::NativeFoliageVolume*>(fVolPtr);
            std::uint32_t totalTrees = 0u, corridorViolations = 0u;
            for (const auto& cell : vol->Cells) {
                for (const auto& grp : cell.Species) {
                    for (const auto& inst : grp.Instances) {
                        ++totalTrees;
                        if (inst.TransformRow0[3] >= 12.0f && inst.TransformRow0[3] <= 108.0f &&
                            std::abs(inst.TransformRow2[3] - 64.0f) <= 6.5f) {
                            ++corridorViolations;
                        }
                    }
                }
            }
            ok &= Check(totalTrees > 0u && corridorViolations == 0u,
                        "FoliageExclusionCorridorV1 clears foliage inside carved river + bank corridor while keeping outside trees");
        }

        // Debounced Spline Drag Coalescing (20 rapid events -> coalesced, flushed via FlushPendingSplineRefreshes)
        fnSetDebounce(0.05f);
        std::uint64_t execBefore = 0u, coalBefore = 0u;
        fnStats(&execBefore, &coalBefore);
        for (int k = 0; k < 20; ++k) {
            const float n0[3]{10.0f, 10.0f, 40.0f + static_cast<float>(k) * 0.5f};
            const float n1[3]{110.0f, 10.0f, 40.0f + static_cast<float>(k) * 0.5f};
            fnSpSetPt(sComp, 0u, n0, nullptr, nullptr, 6.0f, 0.0f);
            fnSpSetPt(sComp, 1u, n1, nullptr, nullptr, 6.0f, 0.0f);
            fnSpNotify(sComp);
        }
        std::uint64_t execMid = 0u, coalMid = 0u;
        fnStats(&execMid, &coalMid);
        const std::uint32_t flushed = fnFlushDebounce(scene.GetInstanceId(), true);
        std::uint64_t execAfter = 0u, coalAfter = 0u;
        fnStats(&execAfter, &coalAfter);
        float hNewRiver = 0.0f;
        (void)fnGetH(comp, 32u, 25u, &hNewRiver); // z=25 -> 50m (40 + 19*0.5 = 49.5m)
        ok &= Check((coalMid - coalBefore) >= 15u && flushed >= 1u && std::abs(hNewRiver - 7.0f) < 0.3f,
                    "20 rapid spline drag events coalesce inside debounce window and flush cleanly to final Z=49.5m");

        // Transform tracking on Spline entity
        spEnt.GetComponent<Kite::TransformComponent>().Translation = glm::vec3{0.0f, 0.0f, 20.0f};
        scene.UpdateWorldTransforms();
        ok &= Check(fnSyncXf(comp) >= 1u, "SyncLinkedSplineTransforms detects TransformComponent translation");
        float hMovedByXf = 0.0f;
        (void)fnGetH(comp, 32u, 35u, &hMovedByXf); // z=35 -> 70m (~69.5m)
        ok &= Check(std::abs(hMovedByXf - 7.0f) < 0.35f, "Translating spline entity moves carved corridor cleanly");

        if (sRiver) {
            (void)fnUndoApply(comp, sRiver, false);
            fnUndoDestroy(sRiver);
        }

        // Roundabout Junction Island Preservation (Topology = 3)
        Kite::Entity jEnt = scene.CreateEntity("Roundabout");
        jEnt.AddComponent<Kite::TransformComponent>(glm::vec3{64.0f, 10.0f, 64.0f});
        const std::string jPayload = "junction-native-v1 3 3.0 6.0 14.0 1 1 - - 0";
        ok &= Check(scene.DeserializeExtension(jEnt, MakePluginSectionName("kite.spline/Junction"),
                                               MakePluginSectionLines(1u, true, true, jPayload)),
                    "Deserialize Roundabout Junction");
        scene.UpdateWorldTransforms();
        const std::uint64_t jUuid = static_cast<std::uint64_t>(jEnt.GetUUID());
        void* jComp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, sOwner, {scene.GetInstanceId(), jUuid}, "kite.spline/Junction");
        ok &= Check(jComp != nullptr, "Resolve Roundabout Junction component");
        if (jComp) fnJuncRebuild(jComp);

        for (std::uint32_t z = 0u; z < 65u; ++z) {
            for (std::uint32_t x = 0u; x < 65u; ++x) fnSetH(comp, x, z, 22.0f);
        }
        void* jSnap = fnCarveJuncEx(comp, jUuid, 0u, 3.0f, 1, -1, 0.0f, 2.5f, 3.0f, 6.0f);
        float hIsland = 0.0f, hRing = 0.0f;
        (void)fnGetH(comp, 32u, 32u, &hIsland); // Center (64,64) dist=0 < 6m island
        (void)fnGetH(comp, 37u, 32u, &hRing);   // (74,64) dist=10m inside [6..14m] ring road
        ok &= Check(jSnap && std::abs(hIsland - 22.0f) < 0.1f && std::abs(hRing - 10.0f) < 0.25f,
                    "Roundabout Junction flattens ring road to 10m while preserving 22m central island");
        if (jSnap) {
            (void)fnUndoApply(comp, jSnap, false);
            fnUndoDestroy(jSnap);
        }

        // Sloped Arm Junction height blending test (requires >= 2 arms so SplineJunctionBuilder::Build succeeds)
        Kite::Entity armEnt = scene.CreateEntity("SlopedArmSpline");
        armEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        ok &= Check(scene.DeserializeExtension(armEnt, MakePluginSectionName("kite.spline/Spline"),
                                               MakePluginSectionLines(2u, true, false, BuildSplinePayload({{64.f, 10.f, 64.f}, {94.f, 25.f, 64.f}}, 6.0f))),
                    "Deserialize SlopedArmSpline");
        const std::uint64_t armUuid = static_cast<std::uint64_t>(armEnt.GetUUID());
        Kite::Entity flatArmEnt = scene.CreateEntity("FlatArmSpline");
        flatArmEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        ok &= Check(scene.DeserializeExtension(flatArmEnt, MakePluginSectionName("kite.spline/Spline"),
                                               MakePluginSectionLines(2u, true, false, BuildSplinePayload({{64.f, 10.f, 64.f}, {34.f, 10.f, 64.f}}, 6.0f))),
                    "Deserialize FlatArmSpline");
        const std::uint64_t flatArmUuid = static_cast<std::uint64_t>(flatArmEnt.GetUUID());
        Kite::Entity slopedJEnt = scene.CreateEntity("SlopedJunction");
        slopedJEnt.AddComponent<Kite::TransformComponent>(glm::vec3{64.0f, 10.0f, 64.0f});
        std::ostringstream sjOut;
        sjOut << "junction-native-v1 0 3.0 0.0 14.0 1 1 - - 2 "
              << armUuid << " 0 6.0 0.0 0 1 "
              << flatArmUuid << " 0 6.0 180.0 0 1";
        ok &= Check(scene.DeserializeExtension(slopedJEnt, MakePluginSectionName("kite.spline/Junction"),
                                               MakePluginSectionLines(1u, true, true, sjOut.str())),
                    "Deserialize SlopedJunction");
        scene.UpdateWorldTransforms();
        const std::uint64_t sjUuid = static_cast<std::uint64_t>(slopedJEnt.GetUUID());
        void* sjComp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, sOwner, {scene.GetInstanceId(), sjUuid}, "kite.spline/Junction");
        ok &= Check(sjComp != nullptr, "Resolve SlopedJunction component");
        if (sjComp) fnJuncRebuild(sjComp);
        for (std::uint32_t z = 0u; z < 65u; ++z) {
            for (std::uint32_t x = 0u; x < 65u; ++x) fnSetH(comp, x, z, 0.0f);
        }
        void* sjSnap = fnCarveJuncEx(comp, sjUuid, 0u, 3.0f, 1, -1, 0.0f, 2.5f, 3.0f, 6.0f);
        float hHub = 0.0f, hArm = 0.0f, hFlatArm = 0.0f;
        (void)fnGetH(comp, 32u, 32u, &hHub);     // x=64m hub -> ~10.0m
        (void)fnGetH(comp, 39u, 32u, &hArm);     // x=78m along sloped +X arm -> higher than hub
        (void)fnGetH(comp, 25u, 32u, &hFlatArm); // x=50m along flat -X arm -> ~10.0m
        ok &= Check(sjSnap && std::abs(hHub - 10.0f) < 0.25f && hArm > hHub + 1.0f && std::abs(hFlatArm - 10.0f) < 0.35f,
                    "Junction with sloped arm blends elevation smoothly along the arm");
        if (sjSnap) fnUndoDestroy(sjSnap);

        scene.OnRuntimeStop();
        scene.Clear();
    }
    return ok;
}

bool Test_CreationWizardMaterialAndIO(LoadedTestDll& terrainRt, LoadedTestDll& terrainEd,
                                      Kite::PluginServiceSession& session) {
    bool ok = true;
    auto fnGetDim = terrainRt.Resolve<bool (*)(const void*, std::uint32_t*, std::uint32_t*, std::uint32_t*,
                                               std::uint32_t*, std::uint32_t*, float*, float*) noexcept>("kite_terrain_get_dimensions");
    auto fnSetMat = terrainRt.Resolve<bool (*)(void*, std::uint32_t, const char*, const char*, const char*,
                                               const char*, const char*, const float*, float, float, float) noexcept>("kite_terrain_set_layer_material");
    auto fnGetMat = terrainRt.Resolve<bool (*)(const void*, std::uint32_t, char*, std::uint32_t, char*, std::uint32_t,
                                               char*, std::uint32_t, char*, std::uint32_t, char*, std::uint32_t,
                                               float*, float*, float*, float*) noexcept>("kite_terrain_get_layer_material");
    auto fnExpPng = terrainRt.Resolve<bool (*)(const void*, const char*) noexcept>("kite_terrain_export_heightmap_png16");
    auto fnImpPng = terrainRt.Resolve<bool (*)(void*, const char*, float, float) noexcept>("kite_terrain_import_heightmap_png16");
    auto fnSetH = terrainRt.Resolve<bool (*)(void*, std::uint32_t, std::uint32_t, float) noexcept>("kite_terrain_set_height");
    auto fnGetH = terrainRt.Resolve<bool (*)(const void*, std::uint32_t, std::uint32_t, float*) noexcept>("kite_terrain_get_height");
    auto fnWiz = terrainEd.Resolve<bool (*)(std::uint64_t, std::uint64_t, std::uint32_t, std::uint32_t, std::uint32_t,
                                            std::uint32_t, float, float, bool, bool, std::uint64_t, float, float) noexcept>("kite_terrain_editor_recreate_grid");

    ok &= Check(fnGetDim && fnSetMat && fnGetMat && fnExpPng && fnImpPng && fnSetH && fnGetH && fnWiz,
                "Resolve Creation Wizard, Material & Heightmap I/O C-ABI exports");
    if (!ok) return false;

    const auto tempDir = std::filesystem::temp_directory_path() / "kite_m43_wave2_io";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir / "terrain", ec);
    const auto prevAssetDir = Kite::FileSystem::GetAssetDirectory();
    Kite::FileSystem::SetAssetDirectory(tempDir);

    Kite::Scene scene;
    Kite::Entity ent = scene.CreateEntity("WizardTerrain");
    ent.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
    KiteTerrain::NativeTerrain initT{};
    scene.DeserializeExtension(ent, MakePluginSectionName("kite.terrain/Terrain"),
                               MakePluginSectionLines(2u, true, false, initT.Write()));
    const std::uint64_t tUuid = static_cast<std::uint64_t>(ent.GetUUID());
    const std::uint64_t tOwner = terrainRt.Plugin.GetHostApi()->owner_id;
    void* comp = KiteRuntimeHost_GetV1()->GetComponent(
        KiteRuntimeHost_GetV1()->User, tOwner, {scene.GetInstanceId(), tUuid}, "kite.terrain/Terrain");

    // Creation Wizard: recreate 129->257 with procedural heights
    ok &= Check(fnWiz(scene.GetInstanceId(), tUuid, 257u, 257u, 65u, 64u, 2.5f, 5.0f, false, true, 42ull, 60.0f, 0.004f),
                "Creation Wizard recreates 257x257 procedural terrain");
    std::uint32_t w = 0u, d = 0u, cSz = 0u, sRes = 0u, lCnt = 0u;
    float sp = 0.0f, el = 0.0f;
    ok &= Check(fnGetDim(comp, &w, &d, &cSz, &sRes, &lCnt, &sp, &el) &&
                w == 257u && d == 257u && cSz == 65u && sRes == 64u && std::abs(sp - 2.5f) < 1e-4f && std::abs(el - 5.0f) < 1e-4f,
                "Recreate grid dimensions match 257x257 chunk=65 splat=64");

    // 8-Layer PBR Material setter/getter round-trip
    const float cobbleRgb[3]{0.42f, 0.41f, 0.39f};
    ok &= Check(fnSetMat(comp, 3u, "CobbleRoad", "Cobblestone", "textures/cobble_d.png", "textures/cobble_n.png",
                         "textures/cobble_orm.png", cobbleRgb, 0.8f, 0.65f, 0.1f),
                "Set Layer 3 PBR material properties");
    char outName[64]{}, outTag[64]{}, outA[128]{}, outN[128]{}, outO[128]{};
    float outRgb[3]{}, outTil = 0.0f, outRgh = 0.0f, outMet = 0.0f;
    ok &= Check(fnGetMat(comp, 3u, outName, 64u, outTag, 64u, outA, 128u, outN, 128u, outO, 128u,
                         outRgb, &outTil, &outRgh, &outMet) &&
                std::string(outName) == "CobbleRoad" && std::string(outTag) == "Cobblestone" &&
                std::string(outA) == "textures/cobble_d.png" && std::abs(outTil - 0.8f) < 1e-4f && std::abs(outRgh - 0.65f) < 1e-4f,
                "Round-trip 8-Layer PBR material properties");

    // PNG16 heightmap Export -> Import round-trip
    ok &= Check(fnSetH(comp, 10u, 10u, 45.0f), "Set landmark height=45m");
    ok &= Check(fnExpPng(comp, "terrain/wave2_export.png"), "Export PNG16 heightmap");
    ok &= Check(fnSetH(comp, 10u, 10u, 0.0f), "Clear height before re-import");
    ok &= Check(fnImpPng(comp, "terrain/wave2_export.png", -200.0f, 200.0f) || fnImpPng(comp, "terrain/wave2_export.png", 0.0f, 100.0f),
                "Import PNG16 heightmap");
    float hAfterImp = 0.0f;
    (void)fnGetH(comp, 10u, 10u, &hAfterImp);
    ok &= Check(hAfterImp > 5.0f, "PNG16 export/import round-trips height peak");

    scene.Clear();
    Kite::FileSystem::SetAssetDirectory(prevAssetDir);
    std::filesystem::remove_all(tempDir, ec);
    (void)session;
    return ok;
}

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    std::string initErr;
    if (!Kite::EngineSubsystemRegistry::Get().InitAll(&initErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << initErr << "\n";
        return 1;
    }

    bool ok = true;
    auto editorServices = MakeDummyEditorServices();
    {
        Kite::PluginRuntime::RegistrationRegistry registry;
        Kite::PluginServiceSession session(registry);
        std::string bindErr;
        if (!session.Bind(bindErr)) {
            std::cerr << "[FAIL] PluginServiceSession::Bind failed: " << bindErr << "\n";
            Kite::EngineSubsystemRegistry::Get().ShutdownAll();
            return 1;
        }
        KiteEditorHost_BindV1(&editorServices);
        session.SetEditorServices(KiteEditorHost_GetV1(), nullptr);

        LoadedTestDll terrainRt, terrainEd, splineRt, foliageRt;
        ok &= Check(terrainRt.Load<0>(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, "kite.terrain", "TerrainRuntime",
                                      KiteRuntimeHost_SdkFingerprint(), session, registry), "Load TerrainRuntime DLL");
        ok &= Check(splineRt.Load<1>(KITE_TEST_SPLINE_RUNTIME_DLL_PATH, "kite.spline", "SplineRuntime",
                                     KiteRuntimeHost_SdkFingerprint(), session, registry), "Load SplineRuntime DLL");
        ok &= Check(foliageRt.Load<2>(KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH, "kite.foliage", "FoliageRuntime",
                                      KiteRuntimeHost_SdkFingerprint(), session, registry), "Load FoliageRuntime DLL");
        ok &= Check(terrainEd.Load<3>(KITE_TEST_TERRAIN_EDITOR_DLL_PATH, "kite.terrain", "TerrainEditor",
                                      KiteEditorHost_SdkFingerprint(), session, registry,
                                      Kite::Plugin::ModuleKind::Runtime, Kite::Plugin::ProductKind::Runtime),
                    "Load TerrainEditor DLL");

        if (ok) {
            ok &= Test_ReactivePropertiesAndBrushes(terrainRt, terrainEd, session);
            ok &= Test_SplineCarverPerfModesRotatedAndFoliage(terrainRt, splineRt, foliageRt);
            ok &= Test_CreationWizardMaterialAndIO(terrainRt, terrainEd, session);
        }
        session.SetEditorServices(nullptr, nullptr);
        session.Stop();
    }
    KiteEditorHost_UnbindV1(&editorServices);

    Kite::EngineSubsystemRegistry::Get().ShutdownAll();
    if (!ok) {
        std::cerr << "[FAIL] Test_M43TerrainAuthoringAndSplineCarve failed\n";
        return 1;
    }
    std::cout << "[PASS] Test_M43TerrainAuthoringAndSplineCarve passed all M43 Wave 2 checks.\n";
    return 0;
}
