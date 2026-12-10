#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainHeightfieldAtlas.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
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

    static inline FnDescriptor s_Desc[4]{};
    static inline FnStart s_Start[4]{};
    static inline FnStop s_Stop[4]{};

    template <std::size_t Slot>
    bool Load(const char* utf8Path,
              const char* pluginId,
              const char* moduleName,
              const char* sdkFp,
              Kite::PluginServiceSession& session,
              Kite::PluginRuntime::RegistrationRegistry& registry) {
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
        req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
        req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = sdkFp;
        req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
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

struct StagingProbePlugin {
    static constexpr const char* kPluginId = "kite.test.m49stagingprobe";
    static constexpr const char* kModuleName = "M49StagingProbe";
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::RuntimeServices* s_Runtime = nullptr;
    inline static const Kite::SDK::ProceduralGeometryService* s_ProcGeo = nullptr;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        if (!host || !host->get_service) return false;
        s_Owner = host->owner_id;
        s_Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        s_ProcGeo = static_cast<const Kite::SDK::ProceduralGeometryService*>(
            host->get_service(host->user_data, Kite::SDK::ProceduralGeometryServiceId,
                              sizeof(Kite::SDK::ProceduralGeometryService)));
        return s_Runtime != nullptr && s_ProcGeo != nullptr;
    }

    static void StopPlugin() noexcept {
        s_Runtime = nullptr;
        s_ProcGeo = nullptr;
        s_Owner = 0u;
    }
};

bool LoadStagingProbePlugin(Kite::PluginServiceSession& session,
                            Kite::PluginRuntime::RegistrationRegistry& registry,
                            Kite::PluginRuntime::NativePlugin& outPlugin) {
    Kite::PluginRuntime::StaticModule mod{};
    mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
        static const Kite::PluginRuntime::PluginDescriptor desc{
            sizeof(Kite::PluginRuntime::PluginDescriptor),
            Kite::PluginRuntime::kPluginAbiVersion,
            StagingProbePlugin::kPluginId,
            StagingProbePlugin::kModuleName,
            CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(),
            KiteRuntimeHost_ToolchainFingerprint()
        };
        return &desc;
    };
    mod.Start = &StagingProbePlugin::StartPlugin;
    mod.Stop = &StagingProbePlugin::StopPlugin;

    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = StagingProbePlugin::kPluginId;
    req.Expected.ModuleName = StagingProbePlugin::kModuleName;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);
    std::string diag;
    return outPlugin.LoadStatic(req, mod, registry, diag);
}

bool Test_NativeTerrainV2SerializationRoundtrip() {
    bool ok = true;

    // 1. Default legacy MeshLODOrNanite format remains byte-identical (no trailing clipmap= token)
    KiteTerrain::NativeTerrain legacy{};
    legacy.Width = 65u;
    legacy.Depth = 65u;
    legacy.ChunkSize = 33u;
    legacy.Spacing = 2.0f;
    legacy.EnsureRuntimeStorage(true);
    const std::string legacyText = legacy.Write();
    ok &= Check(!legacyText.empty(), "Legacy NativeTerrain::Write() succeeds");
    ok &= Check(legacyText.find("clipmap=") == std::string::npos,
                "Legacy MeshLODOrNanite Write() does not emit clipmap= token");

    KiteTerrain::NativeTerrain parsedLegacy{};
    ok &= Check(parsedLegacy.Read(legacyText), "Legacy NativeTerrain::Read() roundtrip succeeds");
    ok &= Check(parsedLegacy.RenderMode == KiteTerrain::TerrainRenderMode::MeshLODOrNanite &&
                    !parsedLegacy.ClipmapConfig.Enabled,
                "Legacy NativeTerrain::Read() keeps MeshLODOrNanite default");

    // 2. Opt-in GPUHeightfieldClipmap roundtrips cleanly
    KiteTerrain::NativeTerrain clip{};
    clip.Width = 129u;
    clip.Depth = 129u;
    clip.ChunkSize = 65u;
    clip.Spacing = 2.0f;
    clip.RenderMode = KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap;
    clip.ClipmapConfig.Enabled = true;
    clip.ClipmapConfig.HeightFormat = KiteTerrain::TerrainAtlasFormat::R32_FLOAT;
    clip.ClipmapConfig.AtlasTileSize = 128u;
    clip.ClipmapConfig.AtlasTilesPerSide = 8u;
    clip.ClipmapConfig.ClipmapRings = 10u;
    clip.ClipmapConfig.BaseCellMeters = 0.5f;
    clip.ClipmapConfig.ClipmapRadiusMeters = 16384.0f;
    clip.ClipmapConfig.DeformResolution = 1024u;
    clip.ClipmapConfig.DeformGridMeters = 256.0f;
    clip.ClipmapConfig.CollisionDeformThreshold = 0.25f;
    clip.ClipmapConfig.MaxPhysicsPatchesPerStep = 6u;
    clip.ClipmapConfig.RTProxyRadiusMeters = 192.0f;
    clip.EnsureRuntimeStorage(true);

    const std::string clipText = clip.Write();
    ok &= Check(clipText.find("clipmap=1") != std::string::npos, "Clipmap Write() emits clipmap=1");
    KiteTerrain::NativeTerrain parsedClip{};
    ok &= Check(parsedClip.Read(clipText), "Clipmap Read() roundtrip succeeds");
    ok &= Check(parsedClip.RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap &&
                    parsedClip.ClipmapConfig.Enabled &&
                    parsedClip.ClipmapConfig.HeightFormat == KiteTerrain::TerrainAtlasFormat::R32_FLOAT &&
                    parsedClip.ClipmapConfig.AtlasTileSize == 128u &&
                    parsedClip.ClipmapConfig.AtlasTilesPerSide == 8u &&
                    parsedClip.ClipmapConfig.ClipmapRings == 10u &&
                    std::abs(parsedClip.ClipmapConfig.BaseCellMeters - 0.5f) < 1e-4f &&
                    std::abs(parsedClip.ClipmapConfig.ClipmapRadiusMeters - 16384.0f) < 1e-2f &&
                    parsedClip.ClipmapConfig.MaxPhysicsPatchesPerStep == 6u,
                "All TerrainClipmapConfig fields roundtrip accurately");
    return ok;
}

bool Test_StagingRingParallelForAndUnloadSafety(Kite::PluginServiceSession& session,
                                               Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    Kite::PluginRuntime::NativePlugin probePlugin;
    ok &= Check(LoadStagingProbePlugin(session, registry, probePlugin), "Load M49 StagingProbe plugin");
    if (!ok) return false;

    const auto* rt = StagingProbePlugin::s_Runtime;
    const auto* pg = StagingProbePlugin::s_ProcGeo;
    const std::uint64_t owner = StagingProbePlugin::s_Owner;
    ok &= Check(rt && rt->SubmitParallelFor != nullptr, "RuntimeServices::SubmitParallelFor exposed to plugin");
    ok &= Check(pg && pg->AcquireTextureStagingSlice && pg->CommitTextureStagingSlice && pg->DiscardTextureStagingSlice,
                "ProceduralGeometryService StagingRing APIs exposed to plugin");

    Kite::Scene scene;
    const std::uint64_t sceneId = scene.GetInstanceId();

    // 1. SubmitParallelFor determinism & multi-thread distribution via enkiTS
    constexpr std::uint32_t kCount = 4096u;
    struct ParallelCheckCtx {
        std::vector<std::uint32_t> OutA;
        std::vector<std::uint32_t> OutB;
        bool WriteSecond = false;
        std::mutex ThreadSetMutex;
        std::unordered_set<std::uint32_t> ObservedThreadIdx;
    } pCtx{};
    pCtx.OutA.assign(kCount, 0u);
    pCtx.OutB.assign(kCount, 0u);

    auto rangeWork = [](std::uint32_t start, std::uint32_t end, std::uint32_t threadIdx, void* userData) noexcept {
        auto* ctx = static_cast<ParallelCheckCtx*>(userData);
        {
            std::lock_guard<std::mutex> lock(ctx->ThreadSetMutex);
            ctx->ObservedThreadIdx.insert(threadIdx);
        }
        auto& dst = ctx->WriteSecond ? ctx->OutB : ctx->OutA;
        for (std::uint32_t i = start; i < end; ++i) {
            std::uint32_t x = i * 747796405u + 2891336453u;
            x = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
            dst[i] = (x >> 22u) ^ x;
        }
    };

    ok &= Check(rt->SubmitParallelFor(rt->User, owner, sceneId, kCount, 64u, rangeWork, &pCtx),
                "SubmitParallelFor run A succeeded");
    pCtx.WriteSecond = true;
    ok &= Check(rt->SubmitParallelFor(rt->User, owner, sceneId, kCount, 64u, rangeWork, &pCtx),
                "SubmitParallelFor run B succeeded");
    ok &= Check(pCtx.OutA == pCtx.OutB && !pCtx.ObservedThreadIdx.empty(),
                "SubmitParallelFor is bit-exact across dispatches");

    // 2. StagingRing Acquire/Commit/Discard in-place patch verification
    std::vector<std::uint16_t> initR16(64u * 64u, 100u);
    Kite::SDK::ProceduralTextureDescPOD texDesc{};
    texDesc.StructSize = sizeof(texDesc);
    texDesc.Version = Kite::SDK::Version;
    texDesc.Width = 64u;
    texDesc.Height = 64u;
    texDesc.ArrayLayers = 1u;
    texDesc.Format = Kite::SDK::ProceduralTextureFormat::R16_UNORM;
    texDesc.PixelData = initR16.data();
    texDesc.ByteSize = initR16.size() * sizeof(std::uint16_t);
    std::uint64_t texId = 0u;
    ok &= Check(pg->UpsertProceduralTexture(pg->User, owner, sceneId, 0u, &texDesc, &texId) ==
                        Kite::SDK::ProceduralGeometryStatus::Ok &&
                    texId != 0u,
                "Create 64x64 R16_UNORM procedural texture for staging slice test");

    Kite::SDK::TextureStagingSlicePOD slice{};
    slice.StructSize = sizeof(slice);
    slice.Version = Kite::SDK::Version;
    ok &= Check(pg->AcquireTextureStagingSlice(pg->User, owner, sceneId, texId, 0u, 8u, 16u, 16u, 8u, &slice) ==
                        Kite::SDK::ProceduralGeometryStatus::Ok &&
                    slice.MappedPtr != nullptr && slice.SliceHandle != 0u && slice.BytesPerPixel == 2u,
                "AcquireTextureStagingSlice returns valid Engine-owned mapped buffer");

    for (std::uint32_t y = 0u; y < slice.Height; ++y) {
        auto* row = reinterpret_cast<std::uint16_t*>(static_cast<std::uint8_t*>(slice.MappedPtr) +
                                                       static_cast<std::size_t>(y) * slice.RowPitchBytes);
        for (std::uint32_t x = 0u; x < slice.Width; ++x) {
            row[x] = static_cast<std::uint16_t>(5000u + y * 100u + x);
        }
    }
    ok &= Check(pg->CommitTextureStagingSlice(pg->User, owner, sceneId, slice.SliceHandle) ==
                    Kite::SDK::ProceduralGeometryStatus::Ok,
                "CommitTextureStagingSlice patches texture subrect");

    // Verify Discard leaves texture unchanged
    Kite::SDK::TextureStagingSlicePOD discardSlice{};
    discardSlice.StructSize = sizeof(discardSlice);
    discardSlice.Version = Kite::SDK::Version;
    ok &= Check(pg->AcquireTextureStagingSlice(pg->User, owner, sceneId, texId, 0u, 0u, 0u, 8u, 8u, &discardSlice) ==
                    Kite::SDK::ProceduralGeometryStatus::Ok,
                "Acquire second slice for Discard check");
    std::memset(discardSlice.MappedPtr, 0xFF, discardSlice.ByteSize);
    ok &= Check(pg->DiscardTextureStagingSlice(pg->User, owner, sceneId, discardSlice.SliceHandle) ==
                    Kite::SDK::ProceduralGeometryStatus::Ok,
                "DiscardTextureStagingSlice succeeds cleanly");

    const auto textures = scene.ExtractExtensionProceduralTextures();
    ok &= Check(textures.size() == 1u && textures[0].Pixels && textures[0].PendingSubrects.size() == 1u,
                "Extracted procedural texture carries updated pixels + single subrect");
    if (textures.size() == 1u && textures[0].Pixels) {
        const auto* px = reinterpret_cast<const std::uint16_t*>(textures[0].Pixels->data());
        const std::uint16_t untouched = px[0];
        const std::uint16_t patched = px[16u * 64u + 8u];
        const std::uint16_t patchedEnd = px[(16u + 7u) * 64u + (8u + 15u)];
        ok &= Check(untouched == 100u && patched == 5000u && patchedEnd == (5000u + 700u + 15u),
                    "Staging slice updated subrect pixels in-place while preserving surrounding texels & discarded region");
    }

    // 3. Hot-unload safety: acquire uncommitted slice, stop plugin, verify abandoned safely without dangling access
    Kite::SDK::TextureStagingSlicePOD danglingSlice{};
    danglingSlice.StructSize = sizeof(danglingSlice);
    danglingSlice.Version = Kite::SDK::Version;
    ok &= Check(pg->AcquireTextureStagingSlice(pg->User, owner, sceneId, texId, 0u, 0u, 0u, 8u, 8u, &danglingSlice) ==
                    Kite::SDK::ProceduralGeometryStatus::Ok,
                "Acquire slice prior to plugin unload");
    const std::uint64_t orphanHandle = danglingSlice.SliceHandle;
    probePlugin.Stop();
    ok &= Check(pg->CommitTextureStagingSlice(pg->User, owner, sceneId, orphanHandle) !=
                    Kite::SDK::ProceduralGeometryStatus::Ok,
                "CommitTextureStagingSlice rejects orphaned slice after plugin Stop()");
    ok &= Check(scene.ExtractExtensionProceduralTextures().empty(),
                "Plugin Stop() cleanly removed owner textures without dangling memory");
    return ok;
}

bool Test_TerrainAtlasClipmapAndCleanFrameFix(LoadedTestDll& terrainRt, Kite::PluginServiceSession&) {
    bool ok = true;
    auto fnSetMode = terrainRt.Resolve<bool (*)(void*, std::uint32_t) noexcept>("kite_terrain_set_render_mode");
    auto fnGetMode = terrainRt.Resolve<std::uint32_t (*)(const void*) noexcept>("kite_terrain_get_render_mode");
    auto fnCfgClip = terrainRt.Resolve<bool (*)(void*, const KiteTerrain::TerrainClipmapConfig*) noexcept>("kite_terrain_configure_clipmap");
    auto fnSyncNow = terrainRt.Resolve<bool (*)(void*, double, double, double) noexcept>("kite_terrain_sync_clipmap_now");
    auto fnMarkDirty = terrainRt.Resolve<bool (*)(void*, double, double, double, double) noexcept>("kite_terrain_mark_clipmap_dirty_rect");
    auto fnGetStats = terrainRt.Resolve<bool (*)(const void*, KiteTerrain::TerrainHeightfieldAtlasStats*) noexcept>("kite_terrain_get_clipmap_atlas_stats");
    auto fnSetLayerMat = terrainRt.Resolve<bool (*)(
        void*, std::uint32_t, const char*, const char*, const char*, const char*, const char*, const float*,
        float, float, float) noexcept>("kite_terrain_set_layer_material");
    auto fnSetLayerCount = terrainRt.Resolve<bool (*)(void*, std::uint32_t) noexcept>("kite_terrain_set_layer_count");
    auto fnSetDbg = terrainRt.Resolve<void (*)(std::uint32_t) noexcept>("kite_terrain_set_debug_overlay_mask");
    auto fnGetDbg = terrainRt.Resolve<std::uint32_t (*)() noexcept>("kite_terrain_get_debug_overlay_mask");
    auto fnSetH = terrainRt.Resolve<bool (*)(void*, std::uint32_t, std::uint32_t, float) noexcept>("kite_terrain_set_height");
    auto fnCommit = terrainRt.Resolve<bool (*)(void*, const float*, const float*, std::uint32_t) noexcept>("kite_terrain_commit_bounds");
    auto fnRecreate = terrainRt.Resolve<bool (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
                                                 float, float, bool, bool, std::uint64_t, float, float) noexcept>("kite_terrain_recreate_grid");

    ok &= Check(fnSetMode && fnGetMode && fnCfgClip && fnSyncNow && fnMarkDirty && fnGetStats &&
                    fnSetLayerMat && fnSetLayerCount &&
                    fnSetDbg && fnGetDbg && fnSetH && fnCommit && fnRecreate,
                "Resolve M49 clipmap & debug-gate exports from KiteTestTerrainRuntimeDll");
    if (!ok) return false;

    ok &= Check(fnGetDbg() == 0u, "Clean-frame debug overlay mask defaults to 0");

    Kite::PhysicsScene phys{};
    Kite::Scene scene;

    // A. Legacy MeshLODOrNanite entity remains intact & emits 0 debug lines on clean frames
    Kite::Entity legacyEnt = scene.CreateEntity("LegacyTerrain");
    legacyEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
    KiteTerrain::NativeTerrain legacyInit{};
    legacyInit.Width = 65u;
    legacyInit.Depth = 65u;
    legacyInit.ChunkSize = 33u;
    legacyInit.Spacing = 2.0f;
    legacyInit.EnsureRuntimeStorage(true);
    ok &= Check(scene.DeserializeExtension(legacyEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                           MakePluginSectionLines(2u, true, false, legacyInit.Write())),
                "Attach legacy MeshLODOrNanite terrain");
    const std::uint64_t legacyUuid = static_cast<std::uint64_t>(legacyEnt.GetUUID());
    const std::uint64_t owner = terrainRt.Plugin.GetHostApi()->owner_id;
    void* legacyComp = KiteRuntimeHost_GetV1()->GetComponent(
        KiteRuntimeHost_GetV1()->User, owner, {scene.GetInstanceId(), legacyUuid}, "kite.terrain/Terrain");
    ok &= Check(legacyComp && fnGetMode(legacyComp) == 0u, "Legacy terrain reports MeshLODOrNanite (0)");

    // B. 32 km x 32 km GPUHeightfieldClipmap entity via TerrainWorldGrid (R16_UNORM, 2 B/sample)
    Kite::Entity clipEnt = scene.CreateEntity("OpenWorld32kmClipmap");
    clipEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
    KiteTerrain::NativeTerrain clipInit{};
    clipInit.Width = 65u;
    clipInit.Depth = 65u;
    clipInit.ChunkSize = 33u;
    clipInit.Spacing = 2.0f;
    clipInit.MinHeight = -20.0f;
    clipInit.MaxHeight = 140.0f;
    clipInit.RenderMode = KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap;
    clipInit.ClipmapConfig.Enabled = true;
    clipInit.ClipmapConfig.HeightFormat = KiteTerrain::TerrainAtlasFormat::R16_UNORM;
    clipInit.ClipmapConfig.AtlasTileSize = 256u;
    clipInit.ClipmapConfig.AtlasTilesPerSide = 8u; // 2048x2048 = 8 MiB @ R16_UNORM
    clipInit.ClipmapConfig.ClipmapRadiusMeters = 16384.0f; // 32.768 km diameter
    clipInit.EnsureRuntimeStorage(true);
    ok &= Check(scene.DeserializeExtension(clipEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                           MakePluginSectionLines(2u, true, false, clipInit.Write())),
                "Attach 32km GPUHeightfieldClipmap terrain");
    const std::uint64_t clipUuid = static_cast<std::uint64_t>(clipEnt.GetUUID());
    void* clipComp = KiteRuntimeHost_GetV1()->GetComponent(
        KiteRuntimeHost_GetV1()->User, owner, {scene.GetInstanceId(), clipUuid}, "kite.terrain/Terrain");
    ok &= Check(clipComp && fnGetMode(clipComp) == 1u, "Clipmap terrain reports GPUHeightfieldClipmap (1)");
    ok &= Check(fnRecreate(clipComp, 65u, 65u, 33u, 16u, 2.0f, 0.0f, false, true, 1337ull, 45.0f, 0.0045f),
                "Enable procedural TerrainWorldGrid backing on 32km clipmap terrain");

    // Verify RenderWorld clipmaps & mesh counts: legacy has meshes (2x2=4 chunks), clipmap emits RenderTerrainClipmap and 0 chunk meshes
    const auto initialMeshes = scene.ExtractExtensionProceduralMeshes();
    ok &= Check(initialMeshes.size() == 4u,
                "Legacy terrain created 4 chunk meshes while GPU clipmap created 0 CPU chunk meshes");
    if (!initialMeshes.empty()) {
        bool hasChecker = false;
        for (const auto& s : initialMeshes[0].ScalarOverrides) {
            if (s.Name == "ProceduralWorldChecker") hasChecker = true;
        }
        ok &= Check(initialMeshes[0].MaterialPath.empty() && hasChecker,
                    "Untextured terrain chunks default to empty MaterialPath + ProceduralWorldChecker");
    }
    const float mossRgb[3]{0.42f, 0.54f, 0.28f};
    ok &= Check(fnSetLayerCount(legacyComp, 2u) &&
                    fnSetLayerMat(legacyComp, 0u, "Mossy_Ground", "Terrain",
                                  "textures/Mossy_Ground/T_umilae2n_2K_B.png", nullptr, nullptr,
                                  mossRgb, 0.35f, 1.0f, 0.0f),
                "Assign textured Layer 0 on MeshLODOrNanite terrain");
    const auto texturedMeshes = scene.ExtractExtensionProceduralMeshes();
    ok &= Check(texturedMeshes.size() == 4u,
                "Textured legacy terrain keeps 4 active chunk proxies");
    for (const auto& m : texturedMeshes) {
        bool hasTiling = false;
        bool hasChecker = false;
        float tilingVal = 0.0f;
        float layerCountVal = 0.0f;
        for (const auto& s : m.ScalarOverrides) {
            if (s.Name == "TilingScale") {
                hasTiling = true;
                tilingVal = s.Value[0];
            } else if (s.Name == "LayerCount") {
                layerCountVal = s.Value[0];
            } else if (s.Name == "ProceduralWorldChecker") {
                hasChecker = true;
            }
        }
        ok &= Check(m.MaterialPath == "builtin://terrain/M_TerrainSplat" &&
                        hasTiling && std::abs(tilingVal - 0.35f) < 1e-4f &&
                        std::abs(layerCountVal - 2.0f) < 1e-4f && !hasChecker,
                    "Textured terrain chunk proxies bind builtin://terrain/M_TerrainSplat and TilingScale");
    }
    ok &= Check(scene.ExtractExtensionTerrainClipmaps().size() == 1u,
                "GPUHeightfieldClipmap published 1 ExtensionTerrainClipmap");

    // Tick Play mode for 5 clean frames -> 0 uploads & 0 debug lines on clean frames
    scene.OnRuntimeStart(&phys);
    KiteTerrain::TerrainHeightfieldAtlasStats st32{};
    ok &= Check(fnGetStats(clipComp, &st32), "Retrieve 32km clipmap atlas stats after Start");
    std::cout << "  [INFO] 32km R16_UNORM Atlas=" << st32.AtlasWidth << "x" << st32.AtlasHeight
              << ", span=" << st32.WorldSpanX << "m, bytes=" << st32.AtlasTextureBytes
              << ", eqCpuMeshBytes=" << st32.EquivalentCpuMeshBytes
              << ", parallelDispatches=" << st32.ParallelForDispatches
              << ", stagingSlices=" << st32.StagingSlicesCommitted << "\n";
    ok &= Check(st32.AtlasWidth == 2048u && st32.AtlasHeight == 2048u && st32.BytesPerSample == 2u,
                "32km Atlas uses 2048x2048 R16_UNORM (2 B/sample)");
    ok &= Check(st32.AtlasTextureBytes == 8388608ull, "32km R16_UNORM atlas is exactly 8 MiB");
    ok &= Check(st32.WorldSpanX >= 32700.0 && st32.WorldSpanZ >= 32700.0,
                "32km Atlas covers >= 32.7 km x 32.7 km");
    ok &= Check(st32.EquivalentCpuMeshBytes > st32.AtlasTextureBytes * 100ull,
                "GPU Heightfield Atlas achieves >100x footprint reduction vs 32km CPU mesh+LODs");
    ok &= Check(st32.ParallelForDispatches >= 64ull && st32.StagingSlicesAcquired == st32.StagingSlicesCommitted &&
                    st32.StagingSlicesDiscarded == 0ull,
                "All 64 atlas tiles generated via SubmitParallelFor directly into StagingRing");

    for (int f = 0; f < 5; ++f) {
        scene.OnUpdateRuntime(0.016f, &phys);
        ok &= Check(scene.ExtractExtensionDebug().empty(),
                    "Clean frame emits 0 debug lines when debug overlay mask == 0");
    }
    KiteTerrain::TerrainHeightfieldAtlasStats stClean{};
    ok &= Check(fnGetStats(clipComp, &stClean) && stClean.LastTickTileUploads == 0u && stClean.CleanFramesZeroUpload >= 5ull,
                "Clean frames perform 0 tile uploads when observer stays within tile quantum");

    // Toggle debug overlay on -> emits lines -> toggle back off -> 0 lines
    fnSetDbg(0x1u);
    scene.OnUpdateRuntime(0.016f, &phys);
    ok &= Check(!scene.ExtractExtensionDebug().empty(), "Enabling debug overlay mask emits chunk debug lines");
    fnSetDbg(0u);
    scene.OnUpdateRuntime(0.016f, &phys);
    ok &= Check(scene.ExtractExtensionDebug().empty(), "Disabling debug overlay mask stops emitting debug lines");

    // Verify RenderWorld LWC ViewOriginD rebase for clipmap at far world origin
    Kite::SceneExtractionOptions extOpts{};
    extOpts.CameraRelativeMode = Kite::CameraRelativeOriginMode::ExactCamera;
    extOpts.ViewOriginOverrideD = glm::dvec3(10240.0, 0.0, -5120.0);
    const Kite::RenderWorld rw = Kite::ExtractRenderWorld(scene, extOpts);
    ok &= Check(rw.TerrainClipmaps.size() == 1u &&
                    std::abs(rw.TerrainClipmaps[0].Position.x - static_cast<float>(rw.TerrainClipmaps[0].AbsOriginD.x - 10240.0)) < 1e-2f,
                "ExtractRenderWorld populates RenderTerrainClipmap with LWC ViewOriginD rebase");

    // Check R32_FLOAT mode & sub-rect dirty tile update (only touched tile re-uploads)
    scene.OnRuntimeStop();
    KiteTerrain::TerrainClipmapConfig r32Cfg = clipInit.ClipmapConfig;
    r32Cfg.HeightFormat = KiteTerrain::TerrainAtlasFormat::R32_FLOAT;
    r32Cfg.AtlasTileSize = 128u;
    r32Cfg.AtlasTilesPerSide = 4u; // 512x512 * 4 B = 1 MiB
    ok &= Check(fnSetMode(legacyComp, 1u) && fnCfgClip(legacyComp, &r32Cfg) && fnSyncNow(legacyComp, 0.0, 0.0, 0.0),
                "Switch finite 65x65 terrain to R32_FLOAT clipmap mode");
    KiteTerrain::TerrainHeightfieldAtlasStats stFin{};
    ok &= Check(fnGetStats(legacyComp, &stFin) && stFin.AtlasWidth == 65u && stFin.BytesPerSample == 4u &&
                    stFin.AtlasTextureBytes == 65ull * 65ull * 4ull,
                "Finite 65x65 R32_FLOAT atlas allocates exact 4 B/sample texture");

    ok &= Check(fnSetH(legacyComp, 10u, 12u, 42.5f), "Modify finite vertex (10,12) height to 42.5m");
    const float dirtyMin[3]{18.0f, -20.0f, 22.0f}, dirtyMax[3]{22.0f, 140.0f, 26.0f};
    ok &= Check(fnMarkDirty(legacyComp, 18.0, 22.0, 22.0, 26.0) && fnCommit(legacyComp, dirtyMin, dirtyMax, 0x1u),
                "Sub-rect dirty commit updates R32_FLOAT heightfield atlas");

    const auto memSnap = Kite::MemoryTelemetryRegistry::Get().GetSnapshot();
    const auto clipDomainIdx = static_cast<std::size_t>(Kite::MemoryDomain::TerrainClipmap);
    bool hasStagingDomain = false;
    bool stagingUsed = false;
    for (const auto& dom : memSnap.Domains) {
        if (dom.Name == "TerrainStagingRing") {
            hasStagingDomain = true;
            stagingUsed = (dom.PeakBytes > 0ull && dom.AllocationCount > 0ull);
            break;
        }
    }
    ok &= Check(clipDomainIdx < memSnap.Domains.size() && memSnap.Domains[clipDomainIdx].CurrentBytes > 0ull,
                "MemoryDomain::TerrainClipmap reports live tracked bytes");
    ok &= Check(hasStagingDomain && stagingUsed,
                "TerrainStagingRing custom domain reports live peak bytes and slice acquisitions");

    scene.Clear();
    ok &= Check(scene.ExtractExtensionTerrainClipmaps().empty(),
                "Scene::Clear destroys clipmaps without leaks");
    const auto memAfterClear = Kite::MemoryTelemetryRegistry::Get().GetSnapshot();
    ok &= Check(clipDomainIdx < memAfterClear.Domains.size() && memAfterClear.Domains[clipDomainIdx].CurrentBytes == 0ull,
                "MemoryDomain::TerrainClipmap returns to 0 after Scene::Clear()");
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

    bool ok = Test_NativeTerrainV2SerializationRoundtrip();
    {
        Kite::PluginRuntime::RegistrationRegistry registry;
        Kite::PluginServiceSession session(registry);
        std::string bindErr;
        if (!session.Bind(bindErr)) {
            std::cerr << "[FAIL] PluginServiceSession::Bind failed: " << bindErr << "\n";
            Kite::EngineSubsystemRegistry::Get().ShutdownAll();
            return 1;
        }

        ok &= Test_StagingRingParallelForAndUnloadSafety(session, registry);

        LoadedTestDll terrainRt;
        ok &= Check(terrainRt.Load<0>(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, "kite.terrain", "TerrainRuntime",
                                      KiteRuntimeHost_SdkFingerprint(), session, registry),
                    "Load KiteTestTerrainRuntimeDll");
        if (ok) {
            ok &= Test_TerrainAtlasClipmapAndCleanFrameFix(terrainRt, session);
        }
        session.Stop();
    }

    Kite::EngineSubsystemRegistry::Get().ShutdownAll();
    if (!ok) {
        std::cerr << "[FAIL] KiteM49TerrainContractsAndStagingTests failed\n";
        return 1;
    }
    std::cout << "[PASS] KiteM49TerrainContractsAndStagingTests passed all Wave 0 checks.\n";
    return 0;
}
