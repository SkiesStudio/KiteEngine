#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/Components.hpp>
#include <Kite/CookManifest.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/NavigationCooker.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/NavigationGeometryAdapter.hpp>
#include <Kite/Package.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/SplineCooker.hpp>
#include <Kite/TerrainAsset.hpp>
#include <Kite/TerrainCooker.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
#include <KiteTerrain/TerrainHeightmapIO.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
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
              const char* expectedSdkFingerprint,
              Kite::PluginServiceSession& session,
              Kite::PluginRuntime::RegistrationRegistry& registry,
              const std::filesystem::path& pluginRoot = {}) {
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
        if (!s_ActiveDesc[Slot] || !s_ActiveStart[Slot] || !s_ActiveStop[Slot]) {
            std::cerr << "[FAIL] Missing plugin exports in " << utf8Path << "\n";
            return false;
        }

        Kite::PluginRuntime::StaticModule mod{};
        mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
            return s_ActiveDesc[Slot]();
        };
        mod.Start = [](const Kite::PluginRuntime::PluginHostApi* host) noexcept -> bool {
            return s_ActiveStart[Slot](host);
        };
        mod.Stop = []() noexcept {
            s_ActiveStop[Slot]();
        };

        Kite::PluginRuntime::LoadRequest req{};
        req.PluginRoot = pluginRoot;
        req.Expected.PluginId = expectedPluginId;
        req.Expected.ModuleName = expectedModuleName;
        req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
        req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = expectedSdkFingerprint;
        req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
        session.Attach(req);

        std::string diag;
        if (!Plugin.LoadStatic(req, mod, registry, diag)) {
            std::cerr << "[FAIL] NativePlugin::LoadStatic(" << expectedModuleName << "): " << diag << "\n";
            return false;
        }
        return true;
    }

    template <typename T>
    T ResolveSymbol(const char* name) const {
        return Handle ? reinterpret_cast<T>(GetProcAddress(Handle, name)) : nullptr;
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

struct MockConsumerPlugin {
    static constexpr const char* kPluginId = "kite.test.terrainconsumer";
    static constexpr const char* kModuleName = "MockTerrainConsumer";
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::PluginBusService* s_Bus = nullptr;
    inline static const Kite::SDK::WorldQueryService* s_WorldQuery = nullptr;
    inline static const Kite::SDK::AssetIOService* s_AssetIO = nullptr;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_Bus = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        s_WorldQuery = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));
        s_AssetIO = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        return s_Bus != nullptr && s_WorldQuery != nullptr && s_AssetIO != nullptr;
    }

    static void StopPlugin() noexcept {
        s_Bus = nullptr;
        s_WorldQuery = nullptr;
        s_AssetIO = nullptr;
        s_Owner = 0u;
    }
};

bool LoadMockConsumer(Kite::PluginServiceSession& session,
                      Kite::PluginRuntime::RegistrationRegistry& registry,
                      Kite::PluginRuntime::NativePlugin& outPlugin) {
    Kite::PluginRuntime::StaticModule mod{};
    mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
        static const Kite::PluginRuntime::PluginDescriptor desc{
            sizeof(Kite::PluginRuntime::PluginDescriptor),
            Kite::PluginRuntime::kPluginAbiVersion,
            MockConsumerPlugin::kPluginId,
            MockConsumerPlugin::kModuleName,
            CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(),
            KiteRuntimeHost_ToolchainFingerprint()
        };
        return &desc;
    };
    mod.Start = &MockConsumerPlugin::StartPlugin;
    mod.Stop = &MockConsumerPlugin::StopPlugin;

    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = MockConsumerPlugin::kPluginId;
    req.Expected.ModuleName = MockConsumerPlugin::kModuleName;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);

    std::string diag;
    return outPlugin.LoadStatic(req, mod, registry, diag);
}

class TerrainProbeScript final : public Kite::ScriptableEntity {
};

bool Test_IndependentManifestAndSerialization(const std::filesystem::path& tempDir) {
    bool ok = true;

    // 1. Verify Terrain.kiteplugin does NOT depend on kite.spline
    const std::filesystem::path manifestPath =
        std::filesystem::path(KITE_SOURCE_DIR) / "Plugins" / "Terrain" / "Terrain.kiteplugin";
    {
        std::ifstream in(manifestPath, std::ios::binary);
        ok &= Check(in.is_open(), "Terrain.kiteplugin must exist");
        std::ostringstream ss;
        ss << in.rdbuf();
        ok &= Check(ss.str().find("kite.spline") == std::string::npos,
                    "Terrain.kiteplugin must have zero hard dependency on kite.spline");
    }

    // 2. TerrainAsset v2 JSON serialization roundtrip
    Kite::TerrainAsset asset{};
    asset.Name = "HighlandTerrain";
    asset.DataPath = "terrain/highland.kiteterrain";
    asset.MaterialPath = "materials/TerrainMat.kiteasset";
    asset.ResolutionX = 65u;
    asset.ResolutionZ = 65u;
    asset.ChunkSize = 33u;
    asset.Spacing = 2.0f;
    asset.MinHeight = -10.0f;
    asset.MaxHeight = 80.0f;
    Kite::TerrainLayerDesc l0{};
    l0.Name = "Grass";
    l0.SurfaceTag = "Grass";
    l0.GroundAlbedoRGB = {0.2f, 0.65f, 0.2f};
    l0.TilingScale = 0.2f;
    asset.LayerDescs = {l0};

    const std::filesystem::path assetFile = tempDir / "highland.terrain.kiteasset";
    ok &= Check(Kite::TerrainAsset::Save(assetFile, asset), "TerrainAsset::Save must succeed");
    Kite::TerrainAsset loaded{};
    ok &= Check(Kite::TerrainAsset::Load(assetFile, loaded), "TerrainAsset::Load must succeed");
    ok &= Check(loaded.DataPath == asset.DataPath &&
                    loaded.MaterialPath == asset.MaterialPath &&
                    loaded.ResolutionX == 65u && loaded.ResolutionZ == 65u &&
                    loaded.ChunkSize == 33u && std::abs(loaded.Spacing - 2.0f) < 1e-4f &&
                    loaded.LayerDescs.size() == 1u &&
                    loaded.LayerDescs[0].SurfaceTag == "Grass",
                "TerrainAsset v2 roundtrip must preserve all M33 metadata fields");

    // 3. terrain-native-v1 -> terrain-native-v2 migration (< 2 KB serialized)
    KiteTerrain::NativeTerrain migrated{};
    const std::string v1Payload =
        "terrain-native-v1 5 5 2.0 1.25 0.85 0.05 0 1 2 3 4 5 6 7 8 9 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 surfaceTag=Ground";
    ok &= Check(migrated.Read(v1Payload), "NativeTerrain::Read must accept terrain-native-v1");
    ok &= Check(migrated.Width == 5u && migrated.Depth == 5u && std::abs(migrated.Spacing - 2.0f) < 1e-4f &&
                    std::abs(migrated.Heights[4] - 4.0f) < 1e-4f,
                "Migrated v1 terrain must preserve dimensions and heights");
    migrated.DataPath = "terrain/migrated.kiteterrain";
    migrated.MaterialPath = "materials/DefaultTerrain.kiteasset";
    const std::string v2Text = migrated.Write();
    ok &= Check(v2Text.rfind("terrain-native-v2", 0) == 0 && v2Text.size() < 2048u,
                "Serialized terrain-native-v2 component payload must stay < 2 KB");

    KiteTerrain::NativeTerrain roundtrip{};
    ok &= Check(roundtrip.Read(v2Text) &&
                    roundtrip.DataPath == migrated.DataPath &&
                    roundtrip.MaterialPath == migrated.MaterialPath &&
                    roundtrip.Width == 5u && roundtrip.Depth == 5u,
                "NativeTerrain::Read must roundtrip terrain-native-v2 metadata");

    return ok;
}

bool Test_FullTerrainDllLifecycle(Kite::PluginServiceSession& session,
                                  Kite::PluginRuntime::RegistrationRegistry& registry,
                                  const std::filesystem::path& tempDir) {
    bool ok = true;

    const bool initPhysHere = !Kite::PhysicsEngine::IsInitialized();
    if (initPhysHere) Kite::PhysicsEngine::Init();
    struct PhysInitGuard {
        bool Owned = false;
        ~PhysInitGuard() { if (Owned && Kite::PhysicsEngine::IsInitialized()) Kite::PhysicsEngine::Shutdown(); }
    } physGuard{initPhysHere};

    Kite::SDK::EditorServices editorServices{};
    editorServices.StructSize = sizeof(editorServices);
    editorServices.Version = Kite::SDK::Version;
    editorServices.User = &editorServices;
    editorServices.Context = [](void* u) -> const void* { return u; };
    editorServices.RegisterInspector = [](void*, std::uint64_t, const char* typeId,
                                          Kite::SDK::InspectorDraw draw, void*) -> bool {
        return typeId && draw;
    };
    editorServices.Text = [](void*, const char*) {};
    editorServices.DragFloat = [](void*, const char*, float*, float) -> bool { return false; };
    editorServices.Button = [](void*, const char*) -> bool { return false; };
    KiteEditorHost_BindV1(&editorServices);
    session.SetEditorServices(KiteEditorHost_GetV1(), nullptr);

    Kite::PluginRuntime::NativePlugin consumerPlugin;
    ok &= Check(LoadMockConsumer(session, registry, consumerPlugin), "Load MockTerrainConsumer");
    if (!ok) return false;

    // Load KiteTestTerrainRuntimeDll + KiteTestTerrainEditorDll with NO kite.spline loaded
    LoadedTestDll runtimeDll;
    LoadedTestDll editorDll;
    const std::filesystem::path terrainPluginRoot = std::filesystem::path(KITE_SOURCE_DIR) / "Plugins" / "Terrain";
    ok &= Check(runtimeDll.Load<0>(
                    KITE_TEST_TERRAIN_RUNTIME_DLL_PATH,
                    "kite.terrain",
                    "TerrainRuntime",
                    KiteRuntimeHost_SdkFingerprint(),
                    session,
                    registry,
                    terrainPluginRoot),
                "Load KiteTestTerrainRuntimeDll independently (without kite.spline)");
    ok &= Check(editorDll.Load<1>(
                    KITE_TEST_TERRAIN_EDITOR_DLL_PATH,
                    "kite.terrain",
                    "TerrainEditor",
                    KiteEditorHost_SdkFingerprint(),
                    session,
                    registry,
                    terrainPluginRoot),
                "Load KiteTestTerrainEditorDll independently");
    if (!ok) return false;

    {
        std::vector<Kite::RegisteredPluginIconInfo> registeredIcons;
        session.GetRegisteredPluginIcons(registeredIcons);
        const char* expectedIconNames[] = {
            "kite.terrain/terrain", "kite.terrain/raise", "kite.terrain/smooth",
            "kite.terrain/flatten", "kite.terrain/ramp",  "kite.terrain/paint",
            "kite.terrain/holes",   "kite.terrain/noise", "kite.terrain/stamp",
            "kite.terrain/layers",
        };
        for (const char* name : expectedIconNames) {
            const auto found = std::find_if(registeredIcons.begin(), registeredIcons.end(),
                                            [name](const Kite::RegisteredPluginIconInfo& info) {
                                                return info.IconName == name && !info.SvgContent.empty();
                                            });
            ok &= Check(found != registeredIcons.end(), name);
        }

        std::vector<Kite::RegisteredEditorPanelInfo> panels;
        session.GetRegisteredEditorPanels(panels);
        const auto modeIt = std::find_if(panels.begin(), panels.end(), [](const Kite::RegisteredEditorPanelInfo& p) {
            return p.PanelId == "kite.terrain/SculptMode";
        });
        ok &= Check(modeIt != panels.end() && modeIt->IconName == "kite.terrain/terrain",
                    "SculptMode panel must reference kite.terrain/terrain icon");

        std::vector<Kite::RegisteredEntityTemplateInfo> templates;
        session.GetRegisteredEntityTemplates(templates);
        const auto tmplIt = std::find_if(templates.begin(), templates.end(), [](const Kite::RegisteredEntityTemplateInfo& t) {
            return t.TemplateId == "kite.terrain/TerrainTemplate";
        });
        ok &= Check(tmplIt != templates.end() && tmplIt->IconName == "kite.terrain/terrain",
                    "TerrainTemplate must reference kite.terrain/terrain icon");
    }

    using FnSetHeight = bool (*)(void*, std::uint32_t, std::uint32_t, float) noexcept;
    using FnSetHole = bool (*)(void*, std::uint32_t, std::uint32_t, bool) noexcept;
    using FnSetSplat = bool (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint8_t) noexcept;
    using FnSetLayer = bool (*)(void*, std::uint32_t, const char*, const char*, float, float, float) noexcept;
    using FnCommit = bool (*)(void*, std::uint32_t) noexcept;
    using FnChunkCount = std::uint32_t (*)(const void*) noexcept;

    auto fnSetHeight = runtimeDll.ResolveSymbol<FnSetHeight>("kite_terrain_set_height");
    auto fnSetHole = runtimeDll.ResolveSymbol<FnSetHole>("kite_terrain_set_hole");
    auto fnSetSplat = runtimeDll.ResolveSymbol<FnSetSplat>("kite_terrain_set_splat_weight");
    auto fnSetLayer = runtimeDll.ResolveSymbol<FnSetLayer>("kite_terrain_set_layer_info");
    auto fnCommit = runtimeDll.ResolveSymbol<FnCommit>("kite_terrain_commit_dirty");
    auto fnChunkCount = runtimeDll.ResolveSymbol<FnChunkCount>("kite_terrain_get_chunk_count");
    ok &= Check(fnSetHeight && fnSetHole && fnSetSplat && fnSetLayer && fnCommit && fnChunkCount,
                "All TerrainRuntime C-ABI exports must resolve");

    const std::filesystem::path prevAssetDir = Kite::FileSystem::GetAssetDirectory();
    Kite::FileSystem::SetAssetDirectory(tempDir);

    const auto* assetIO = MockConsumerPlugin::s_AssetIO;
    const std::uint64_t consumerOwner = MockConsumerPlugin::s_Owner;

    // 1. KTDC TERR + store-only KTPK v2 + partial chunk range read + 16-bit PNG/RAW/Splat I/O
    {
        KiteTerrain::NativeTerrain src{};
        src.Width = 65u;
        src.Depth = 65u;
        src.ChunkSize = 33u;
        src.SplatResolutionPerChunk = 16u;
        src.Spacing = 2.0f;
        src.Elevation = 1.5f;
        src.MinHeight = -20.0f;
        src.MaxHeight = 80.0f;
        src.MaterialPath = "materials/TerrainTest.kiteasset";

        KiteTerrain::TerrainLayerInfo grass{};
        grass.Name = "Grass";
        grass.SurfaceTag = "Grass";
        grass.GroundAlbedoRGB = {0.20f, 0.70f, 0.20f};
        KiteTerrain::TerrainLayerInfo rock{};
        rock.Name = "Rock";
        rock.SurfaceTag = "Rock";
        rock.GroundAlbedoRGB = {0.50f, 0.50f, 0.55f};
        src.Layers = {grass, rock};
        src.EnsureRuntimeStorage(true);

        for (std::uint32_t z = 0u; z < src.Depth; ++z) {
            for (std::uint32_t x = 0u; x < src.Width; ++x) {
                src.Heights[std::size_t(z) * src.Width + x] =
                    2.0f + 0.05f * static_cast<float>(x) + 0.03f * static_cast<float>(z);
            }
        }
        src.HoleQuads[4u * (src.Width - 1u) + 40u] = 1u; // hole in chunk (1, 0)
        // Paint layer 1 dominant in a 2x2 neighborhood around chunk 0 center (fx=7.5, fz=7.5 -> world 32, 32)
        for (std::size_t p = 0u; p < src.Chunks[0].Splat0RGBA.size(); p += 4u) {
            src.Chunks[0].Splat0RGBA[p + 0u] = 255u;
            src.Chunks[0].Splat0RGBA[p + 1u] = 0u;
        }
        for (std::uint32_t sy : {7u, 8u}) {
            for (std::uint32_t sx : {7u, 8u}) {
                const std::size_t off = (static_cast<std::size_t>(sy) * 16u + sx) * 4u;
                src.Chunks[0].Splat0RGBA[off + 0u] = 0u;
                src.Chunks[0].Splat0RGBA[off + 1u] = 255u;
            }
        }
        const std::size_t centerSplat = (8u * 16u + 8u) * 4u;

        ok &= Check(KiteTerrain::TerrainContainer::SaveToVfsProject(
                        "terrain/test_ground.kiteterrain", src, assetIO, consumerOwner),
                    "TerrainContainer::SaveToVfsProject (KTDC TERR) must succeed");

        std::vector<std::uint8_t> ktdcBytes;
        ok &= Check(KiteTerrain::TerrainContainer::SerializeToBytes(src, assetIO, consumerOwner, ktdcBytes) &&
                        !ktdcBytes.empty(),
                    "TerrainContainer::SerializeToBytes must succeed");

        // Store-only KTPK v2 packaging + partial chunk read
        const std::filesystem::path pkgPath = tempDir / "terrain_test.kitepak";
        {
            Kite::PackageWriter writer;
            writer.SetCompressionEnabled(true);
            ok &= Check(writer.Begin(pkgPath), "PackageWriter::Begin must succeed");
            ok &= Check(writer.AddData("terrain/packed_ground.kiteterrain",
                                       ktdcBytes.data(), ktdcBytes.size(), Kite::UUID(3301ull), 1u, false),
                        "PackageWriter::AddData (store-only TERR) must succeed");
            ok &= Check(writer.Finish(), "PackageWriter::Finish must succeed");
        }
        ok &= Check(Kite::FileSystem::MountPackage(pkgPath), "FileSystem::MountPackage must succeed");
        Kite::FileSystem::SetStrictPackageMode(true);

        KiteTerrain::NativeTerrain loadedPacked{};
        ok &= Check(KiteTerrain::TerrainContainer::LoadFromVfs(
                        "terrain/packed_ground.kiteterrain", assetIO, consumerOwner, loadedPacked),
                    "LoadFromVfs from mounted KTPK v2 must succeed");
        ok &= Check(loadedPacked.Width == 65u && loadedPacked.Depth == 65u &&
                        loadedPacked.HoleQuads[4u * 64u + 40u] == 1u &&
                        std::abs(loadedPacked.Heights[10u * 65u + 15u] - src.Heights[10u * 65u + 15u]) < 1e-3f,
                    "Loaded KTDC TERR from KTPK must match heights and holes");

        std::vector<float> chunk1Heights;
        std::uint32_t chunk1Side = 0u;
        ok &= Check(KiteTerrain::TerrainContainer::LoadChunkHeightsRangeFromVfs(
                        "terrain/packed_ground.kiteterrain", 1u, assetIO, consumerOwner, chunk1Heights, chunk1Side) &&
                        chunk1Side == 33u && chunk1Heights.size() == 33u * 33u &&
                        std::abs(chunk1Heights[0] - src.Heights[32u]) < 1e-3f,
                    "LoadChunkHeightsRangeFromVfs partial ReadVfsBinaryRange must succeed on store-only KTPK");

        Kite::FileSystem::SetStrictPackageMode(false);
        Kite::FileSystem::UnmountPackage();

        // 16-bit PNG, 16-bit RAW LE/BE, RGBA8 splatmap roundtrips via AssetIOServiceId = 11
        ok &= Check(KiteTerrain::TerrainHeightmapIO::ExportHeightmapPng16(
                        assetIO, consumerOwner, "terrain/hm16.png", src),
                    "ExportHeightmapPng16 via AssetIOService::EncodePng16 must succeed");
        KiteTerrain::NativeTerrain hmImport{};
        ok &= Check(KiteTerrain::TerrainHeightmapIO::ImportHeightmapPng16(
                        assetIO, consumerOwner, "terrain/hm16.png", src.MinHeight, src.MaxHeight, hmImport) &&
                        hmImport.Width == 65u && hmImport.Depth == 65u &&
                        std::abs(hmImport.Heights[20u * 65u + 20u] - src.Heights[20u * 65u + 20u]) < 0.05f,
                    "ImportHeightmapPng16 via AssetIOService::DecodeImage16 must roundtrip heights");

        ok &= Check(KiteTerrain::TerrainHeightmapIO::ExportHeightmapRaw16(
                        assetIO, consumerOwner, "terrain/hm16_be.r16", true, src),
                    "ExportHeightmapRaw16 BE must succeed");
        KiteTerrain::NativeTerrain rawImport{};
        ok &= Check(KiteTerrain::TerrainHeightmapIO::ImportHeightmapRaw16(
                        assetIO, consumerOwner, "terrain/hm16_be.r16", 65u, 65u, true,
                        src.MinHeight, src.MaxHeight, rawImport) &&
                        std::abs(rawImport.Heights[20u * 65u + 20u] - src.Heights[20u * 65u + 20u]) < 0.05f,
                    "ImportHeightmapRaw16 BE must roundtrip heights");

        std::uint32_t sw = 0u, sh = 0u;
        ok &= Check(KiteTerrain::TerrainHeightmapIO::ExportSplatmapRGBA8(
                        assetIO, consumerOwner, "terrain/splat0.raw", false, src, sw, sh) &&
                        sw == 32u && sh == 32u,
                    "ExportSplatmapRGBA8 must export stitched RGBA8 chunk splats");
        KiteTerrain::NativeTerrain splatImport = src;
        splatImport.EnsureRuntimeStorage(true);
        ok &= Check(KiteTerrain::TerrainHeightmapIO::ImportSplatmapRGBA8(
                        assetIO, consumerOwner, "terrain/splat0.raw", sw, sh, false, splatImport) &&
                        splatImport.Chunks[0].Splat0RGBA[centerSplat + 1u] == 255u,
                    "ImportSplatmapRGBA8 must restore layer weights");
    }

    // 2. Scene lifecycle + Edit-mode 4-chunk Multi-LOD + WorldQuery + PluginBus + Jolt + M31 Nav + Teardown
    {
        Kite::PhysicsScene physicsScene{};
        Kite::Scene scene;
        Kite::SceneTransactionHistory history;
        const std::uint64_t sceneId = scene.GetInstanceId();
        session.SetSceneTransactionHistory(sceneId, &history);

        Kite::Entity navVolEnt = scene.CreateEntity("TerrainNavVol");
        navVolEnt.AddComponent<Kite::TransformComponent>(glm::vec3{64.0f, 10.0f, 64.0f});
        auto& navVol = navVolEnt.AddComponent<Kite::NavMeshVolumeComponent>();
        navVol.HalfExtents = glm::vec3{80.0f, 50.0f, 80.0f};
        navVol.EnableDynamicObstacles = true;

        Kite::Entity terrainEnt = scene.CreateEntity("Terrain");
        terrainEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t terrainUuid = static_cast<std::uint64_t>(terrainEnt.GetUUID());

        KiteTerrain::NativeTerrain initMeta{};
        initMeta.Width = 65u;
        initMeta.Depth = 65u;
        initMeta.ChunkSize = 33u;
        initMeta.SplatResolutionPerChunk = 16u;
        initMeta.Spacing = 2.0f;
        initMeta.Elevation = 1.5f;
        initMeta.DataPath = "terrain/test_ground.kiteterrain";
        initMeta.MaterialPath = "materials/TerrainTest.kiteasset";
        initMeta.EnsureRuntimeStorage(true);

        ok &= Check(scene.DeserializeExtension(
                        terrainEnt, MakePluginSectionName("kite.terrain/Terrain"),
                        MakePluginSectionLines(2u, true, false, initMeta.Write())),
                    "DeserializeExtension kite.terrain/Terrain must succeed");

        // Edit-mode procedural mesh verification: 4 chunks, 4 LODs, skirts, border normal parity, 5 Texture2DArray slots
        const auto editMeshes = scene.ExtractExtensionProceduralMeshes();
        ok &= Check(editMeshes.size() == 4u,
                    "Edit-mode 65x65 terrain with ChunkSize=33 must extract 4 chunk proxies");

        bool allFourLodsValid = !editMeshes.empty();
        bool allHaveSkirts = !editMeshes.empty();
        bool allHaveFiveArrayBindings = !editMeshes.empty();
        bool allHaveChunkSliceScalar = !editMeshes.empty();
        for (const auto& pm : editMeshes) {
            if (pm.LODCount != 4u ||
                !pm.LODs[0].Indices || !pm.LODs[1].Indices || !pm.LODs[2].Indices || !pm.LODs[3].Indices ||
                !(pm.LODs[0].Indices->size() > pm.LODs[1].Indices->size() &&
                  pm.LODs[1].Indices->size() > pm.LODs[2].Indices->size() &&
                  pm.LODs[2].Indices->size() > pm.LODs[3].Indices->size())) {
                allFourLodsValid = false;
            }
            auto expectedY = [](const auto& v) noexcept -> float {
                return 1.5f + 2.0f + 0.05f * (v.Position[0] * 0.5f) + 0.03f * (v.Position[2] * 0.5f);
            };
            float minSurfaceY = 1e9f;
            bool outerPerimeterClean = !pm.LODs.empty() && pm.LODs[0].Vertices && !pm.LODs[0].Vertices->empty();
            if (!pm.LODs.empty() && pm.LODs[0].Vertices) {
                for (const auto& v : *pm.LODs[0].Vertices) {
                    const float ey = expectedY(v);
                    minSurfaceY = std::min(minSurfaceY, ey);
                    const bool onOuterEdge = (std::abs(v.Position[0]) < 1e-3f) ||
                                             (std::abs(v.Position[0] - 128.0f) < 1e-3f) ||
                                             (std::abs(v.Position[2]) < 1e-3f) ||
                                             (std::abs(v.Position[2] - 128.0f) < 1e-3f);
                    if (onOuterEdge && v.Position[1] < ey - 1e-3f) {
                        outerPerimeterClean = false;
                    }
                }
            }
            if (!(pm.LocalBoundsMin[1] < minSurfaceY - 0.1f)) { // interior seams generate downward crack-free skirts
                allHaveSkirts = false;
            }
            if (!outerPerimeterClean) allHaveSkirts = false;
            int arrayBinds = 0;
            for (const auto& tb : pm.TextureBindings) {
                if (tb.SlotName == "AlbedoArray" || tb.SlotName == "NormalArray" ||
                    tb.SlotName == "ORMArray" || tb.SlotName == "SplatWeightArray0" ||
                    tb.SlotName == "SplatWeightArray1") {
                    ++arrayBinds;
                }
            }
            if (arrayBinds != 5) allHaveFiveArrayBindings = false;
            bool hasSlice = false, hasLayers = false, hasChecker = false;
            for (const auto& sc : pm.ScalarOverrides) {
                if (sc.Name == "ChunkSliceIndex") hasSlice = true;
                if (sc.Name == "LayerCount") hasLayers = true;
                if (sc.Name == "ProceduralWorldChecker") hasChecker = true;
            }
            if (!hasSlice || !hasLayers || hasChecker) allHaveChunkSliceScalar = false;
        }
        ok &= Check(allFourLodsValid, "Every terrain chunk must provide 4 descending-density LODs");
        ok &= Check(allHaveSkirts, "Every terrain chunk must generate interior seam skirts and ZERO outer perimeter walls");
        ok &= Check(allHaveFiveArrayBindings, "Every terrain chunk must bind all 5 Texture2DArray slots");
        ok &= Check(allHaveChunkSliceScalar, "Every materialized terrain chunk must set ChunkSliceIndex/LayerCount and omit ProceduralWorldChecker");

        // Verify default NativeTerrain{} defaults (256x256 m, 4x4 chunks), single-chunk 0-skirt flat sheet, and TerrainDefaultChecker
        {
            KiteTerrain::NativeTerrain defaults{};
            ok &= Check(defaults.Width == 129u && defaults.Depth == 129u &&
                            defaults.ChunkSize == 33u && defaults.ChunkCount() == 16u &&
                            std::abs(defaults.Spacing - 2.0f) < 1e-5f &&
                            defaults.Heights.size() == 129u * 129u &&
                            defaults.HoleQuads.size() == 128u * 128u,
                        "Default NativeTerrain must construct a 129x129 (256x256 m, 16-chunk) flat plane");

            Kite::Entity flatEnt = scene.CreateEntity("SingleChunkFlat");
            flatEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
            KiteTerrain::NativeTerrain singleMeta{};
            singleMeta.Width = 33u;
            singleMeta.Depth = 33u;
            singleMeta.ChunkSize = 33u;
            singleMeta.SplatResolutionPerChunk = 8u;
            singleMeta.Spacing = 2.0f;
            singleMeta.Elevation = 2.0f;
            singleMeta.EnsureRuntimeStorage(true);
            ok &= Check(scene.DeserializeExtension(
                            flatEnt, MakePluginSectionName("kite.terrain/Terrain"),
                            MakePluginSectionLines(2u, true, false, singleMeta.Write())),
                        "Deserialize single-chunk terrain");
            const auto allMeshes = scene.ExtractExtensionProceduralMeshes();
            bool foundSingleFlat = false;
            for (const auto& pm : allMeshes) {
                if (pm.EntityHandle != static_cast<std::uint64_t>(flatEnt.GetUUID())) continue;
                bool noSkirtVerts = pm.LODCount > 0u && pm.LODs[0].Indices && pm.LODs[0].Vertices &&
                                    pm.LODs[0].Indices->size() == 32u * 32u * 6u;
                if (noSkirtVerts) {
                    for (const auto& v : *pm.LODs[0].Vertices) {
                        if (v.Position[1] < 2.0f - 1e-4f) {
                            noSkirtVerts = false;
                            break;
                        }
                    }
                }
                bool hasDefaultChecker = false;
                for (const auto& sc : pm.ScalarOverrides) {
                    if (sc.Name == "ProceduralWorldChecker" && sc.Value[0] > 0.0f) {
                        hasDefaultChecker = true;
                        break;
                    }
                }
                foundSingleFlat = (std::abs(pm.LocalBoundsMin[1] - 2.0f) < 1e-4f) && noSkirtVerts && hasDefaultChecker;
            }
            ok &= Check(foundSingleFlat,
                        "Single-chunk unmaterialized terrain must have zero outer skirts and emit ProceduralWorldChecker");
            scene.DestroyEntity(flatEnt);
        }

        // Verify seamless border normal at shared edge vertex (x=32 -> local x=64, z=32) between chunk (0,0) and (1,0)
        auto findBorderNormalY = [&](const Kite::ExtensionProceduralMesh& pm, float targetX, float targetZ, float& outNx, float& outNy) {
            if (pm.LODs.empty() || !pm.LODs[0].Vertices) return false;
            for (const auto& v : *pm.LODs[0].Vertices) {
                if (std::abs(v.Position[0] - targetX) < 1e-3f && std::abs(v.Position[2] - targetZ) < 1e-3f &&
                    v.Position[1] >= 1.5f) {
                    outNx = v.Normal[0];
                    outNy = v.Normal[1];
                    return true;
                }
            }
            return false;
        };
        float nx0 = 0.f, ny0 = 0.f, nx1 = 0.f, ny1 = 0.f;
        const bool foundBorderNormals = editMeshes.size() >= 2u &&
            findBorderNormalY(editMeshes[0], 64.0f, 32.0f, nx0, ny0) &&
            findBorderNormalY(editMeshes[1], 64.0f, 32.0f, nx1, ny1);
        ok &= Check(foundBorderNormals && std::abs(nx0 - nx1) < 1e-4f && std::abs(ny0 - ny1) < 1e-4f,
                    "Shared chunk border vertex normals must match across adjacent chunks");

        // Resolve C++ component pointer via runtime owner
        const std::uint64_t runtimeOwner = runtimeDll.Plugin.GetHostApi()->owner_id;
        void* compPtr = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, runtimeOwner, {sceneId, terrainUuid}, "kite.terrain/Terrain");
        ok &= Check(compPtr != nullptr && fnChunkCount(compPtr) == 4u,
                    "GetComponent with kite.terrain owner must return valid 4-chunk NativeTerrain");

        // WorldQueryService + ScriptableEntity::SampleTerrainSurface + PluginBus M35 contract
        TerrainProbeScript script;
        script.SetEntity(terrainEnt);
        const auto sGrass = script.SampleTerrainSurface(10.0f, 10.0f);
        ok &= Check(sGrass.Valid && !sGrass.IsHole && sGrass.Normal.y > 0.9f &&
                        std::abs(sGrass.Height - (1.5f + 2.0f + 0.05f * 5.0f + 0.03f * 5.0f)) < 0.05f,
                    "ScriptableEntity::SampleTerrainSurface must return exact bilinear height & normal");

        const auto* busSurf = static_cast<const Kite::SDK::Contracts::TerrainSurfaceInterfaceV1*>(
            MockConsumerPlugin::s_Bus->QueryPluginInterface(
                MockConsumerPlugin::s_Bus->User, consumerOwner,
                Kite::SDK::Contracts::kTerrainSurfaceInterfaceV1,
                sizeof(Kite::SDK::Contracts::TerrainSurfaceInterfaceV1)));
        ok &= Check(busSurf != nullptr && busSurf->SampleSurface != nullptr,
                    "PluginBus must expose kite.terrain.surface/v1");
        Kite::SDK::Contracts::TerrainSurfaceSampleV1 m35Sample{};
        ok &= Check(busSurf && busSurf->SampleSurface(busSurf->User, sceneId, 32.0f, 32.0f, &m35Sample) &&
                        m35Sample.Found && !m35Sample.IsHole &&
                        std::abs(m35Sample.GroundAlbedoRGB[2] - 0.55f) < 0.1f,
                    "kite.terrain.surface/v1 must return painted Rock dominant layer & GroundAlbedoRGB");

        Kite::SDK::Contracts::TerrainSurfaceSampleV1 holeSample{};
        ok &= Check(busSurf && busSurf->SampleSurface(busSurf->User, sceneId, 81.0f, 9.0f, &holeSample) &&
                        holeSample.Found && holeSample.IsHole == 1u,
                    "kite.terrain.surface/v1 must report IsHole=1 over punched quad");

        // Subscribe to world.terrain.modified & bake M31 chunked nav before Play
        int modEventCount = 0;
        std::uint64_t subId = 0u;
        MockConsumerPlugin::s_Bus->SubscribePluginEvent(
            MockConsumerPlugin::s_Bus->User, consumerOwner,
            Kite::SDK::Contracts::kTerrainModifiedEventTopic,
            [](void* u, std::uint64_t, const char*, const void* bytes, std::uint32_t sz) {
                if (bytes && sz == sizeof(Kite::SDK::Contracts::TerrainModifiedEventV1)) {
                    ++(*static_cast<int*>(u));
                }
            },
            &modEventCount, &subId);

        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();

        {
            Kite::Navigation::NavGeometryInput fullNav, partialNav;
            std::string navErr;
            ok &= Check(Kite::SceneNavigationBridge::ExtractVolumeGeometry(
                            scene, static_cast<entt::entity>(navVolEnt), fullNav, &navErr) &&
                            fullNav.GetTriangleCount() > 0u,
                        "ExtractVolumeGeometry full terrain must extract chunked walkable triangles");

            navVolEnt.GetComponent<Kite::TransformComponent>().Translation = glm::vec3{16.0f, 10.0f, 16.0f};
            navVol.HalfExtents = glm::vec3{16.0f, 50.0f, 16.0f};
            scene.UpdateWorldTransforms();
            ok &= Check(Kite::SceneNavigationBridge::ExtractVolumeGeometry(
                            scene, static_cast<entt::entity>(navVolEnt), partialNav, &navErr) &&
                            partialNav.GetTriangleCount() < fullNav.GetTriangleCount(),
                        "Chunked NavWalkableProvider must cull chunks outside clip bounds");
            navVolEnt.GetComponent<Kite::TransformComponent>().Translation = glm::vec3{64.0f, 10.0f, 64.0f};
            navVol.HalfExtents = glm::vec3{80.0f, 50.0f, 80.0f};
            scene.UpdateWorldTransforms();
        }
        std::string bakeErr;
        ok &= Check(Kite::SceneNavigationBridge::BakeVolumeSync(scene, static_cast<entt::entity>(navVolEnt), &bakeErr),
                    "BakeVolumeSync on chunked Terrain must succeed");

        // Play mode: Jolt HeightField + incremental UpdateStaticHeightFieldRegion + hole MeshShape fallback
        scene.OnRuntimeStart(&physicsScene);

        Kite::RayCastHit physHit{};
        const float expectedSolidY = 1.5f + 2.0f + 0.05f * 5.0f + 0.03f * 5.0f;
        ok &= Check(physicsScene.CastRay({10.0f, 30.0f, 10.0f}, {0.0f, -1.0f, 0.0f}, 60.0f, physHit) &&
                        std::abs(physHit.Position.y - expectedSolidY) < 0.1f,
                    "Play-mode Jolt HeightFieldShape raycast must hit solid terrain height");

        // Hole quad in chunk (1,0) at qx=40, qz=4 -> world center x=81, z=9 -> must miss!
        ok &= Check(!physicsScene.CastRay({81.0f, 30.0f, 9.0f}, {0.0f, -1.0f, 0.0f}, 60.0f, physHit),
                    "Play-mode Jolt hole MeshShape fallback must miss inside punched quad");

        // Incremental height sculpt commit in chunk 0 vertex (6, 6) at world (12, 12)
        ok &= Check(fnSetHeight(compPtr, 6u, 6u, 9.0f) && fnCommit(compPtr, 0x1u),
                    "kite_terrain_set_height + kite_terrain_commit_dirty must succeed");
        ok &= Check(modEventCount > 0,
                    "kite_terrain_commit_dirty must publish world.terrain.modified");
        ok &= Check(navVol.HasDirtyBounds,
                    "kite_terrain_commit_dirty must trigger NavMeshVolumeComponent::HasDirtyBounds");
        for (int step = 0; step < 6 && navVol.HasDirtyBounds; ++step) {
            Kite::SceneNavigationBridge::SyncDynamicObstacles(scene, 0.25f);
        }
        ok &= Check(!navVol.HasDirtyBounds && navVol.DirtyRebuildCount > 0u,
                    "Debounced SyncDynamicObstacles must rebuild dirty tiles invalidated by terrain edit");

        ok &= Check(physicsScene.CastRay({12.0f, 30.0f, 12.0f}, {0.0f, -1.0f, 0.0f}, 60.0f, physHit) &&
                        std::abs(physHit.Position.y - 10.5f) < 0.15f,
                    "UpdateStaticHeightFieldRegion must update Jolt HeightField hit height to 10.5m");

        // Punch hole in chunk 0 at qx=6, qz=6 (center world 13, 13) -> swaps to MeshShape hole fallback
        ok &= Check(fnSetHole(compPtr, 6u, 6u, true) && fnCommit(compPtr, 0x2u),
                    "kite_terrain_set_hole + kite_terrain_commit_dirty must succeed");
        ok &= Check(!physicsScene.CastRay({13.0f, 30.0f, 13.0f}, {0.0f, -1.0f, 0.0f}, 60.0f, physHit),
                    "Raycast through newly punched quad in chunk 0 must miss");
        ok &= Check(physicsScene.CastRay({17.0f, 30.0f, 17.0f}, {0.0f, -1.0f, 0.0f}, 60.0f, physHit),
                    "Raycast on solid neighbor quad in chunk 0 must still hit");

        // 3. Wave 3 D1: Viewport Sculpting Brushes, CustomAlphaStamp, Auto-Splat, and Graceful Degrade without kite.spline
        {
            using FnGetHeight = bool (*)(const void*, std::uint32_t, std::uint32_t, float*) noexcept;
            using FnGetHole = bool (*)(const void*, std::uint32_t, std::uint32_t, bool*) noexcept;
            using FnGetSplat = bool (*)(const void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint8_t*) noexcept;
            using FnSetRules = bool (*)(void*, std::uint32_t, float, float, float, float) noexcept;

            using FnSetBrushMode = void (*)(std::int32_t) noexcept;
            using FnSetBrushParams = void (*)(float, float, float, float, std::int32_t, float, float) noexcept;
            using FnApplyDab = bool (*)(std::uint64_t, std::uint64_t, float, float, float, bool) noexcept;
            using FnEndStroke = std::uint32_t (*)(std::uint64_t, std::uint64_t) noexcept;
            using FnLoadStamp = bool (*)(const char*) noexcept;
            using FnAutoSplat = std::uint32_t (*)(std::uint64_t, std::uint64_t) noexcept;
            using FnCarveSpline = std::uint32_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, float, std::int32_t, float) noexcept;

            auto fnGetHeight = runtimeDll.ResolveSymbol<FnGetHeight>("kite_terrain_get_height");
            auto fnGetHole = runtimeDll.ResolveSymbol<FnGetHole>("kite_terrain_get_hole");
            auto fnGetSplat = runtimeDll.ResolveSymbol<FnGetSplat>("kite_terrain_get_splat_pixel");
            auto fnSetRules = runtimeDll.ResolveSymbol<FnSetRules>("kite_terrain_set_layer_rules");

            auto fnSetMode = editorDll.ResolveSymbol<FnSetBrushMode>("kite_terrain_editor_set_brush_mode");
            auto fnSetParams = editorDll.ResolveSymbol<FnSetBrushParams>("kite_terrain_editor_set_brush_params");
            auto fnApplyDab = editorDll.ResolveSymbol<FnApplyDab>("kite_terrain_editor_apply_dab_local");
            auto fnEndStroke = editorDll.ResolveSymbol<FnEndStroke>("kite_terrain_editor_end_stroke");
            auto fnLoadStamp = editorDll.ResolveSymbol<FnLoadStamp>("kite_terrain_editor_load_alpha_stamp");
            auto fnAutoSplat = editorDll.ResolveSymbol<FnAutoSplat>("kite_terrain_editor_run_autosplat");
            auto fnCarveSpline = editorDll.ResolveSymbol<FnCarveSpline>("kite_terrain_editor_carve_spline");

            ok &= Check(fnGetHeight && fnGetHole && fnGetSplat && fnSetRules &&
                            fnSetMode && fnSetParams && fnApplyDab && fnEndStroke &&
                            fnLoadStamp && fnAutoSplat && fnCarveSpline,
                        "All Wave 3 TerrainRuntime/TerrainEditor C-ABI hooks must resolve");

            // Verify Godot-style Create Entity template + ViewportToolbar registration
            {
                std::vector<Kite::RegisteredEntityTemplateInfo> templates;
                session.GetRegisteredEntityTemplates(templates);
                bool foundTemplate = false;
                for (const auto& tmpl : templates) {
                    if (tmpl.TemplateId == "kite.terrain/TerrainTemplate") {
                        foundTemplate = (tmpl.DisplayName == "Terrain" &&
                                         tmpl.ComponentTypeId == "kite.terrain/Terrain" &&
                                         tmpl.ActivatePanelId == "kite.terrain/SculptMode" &&
                                         std::abs(tmpl.DefaultPosition[0] + 128.0f) < 1e-4f &&
                                         std::abs(tmpl.DefaultPosition[1]) < 1e-4f &&
                                         std::abs(tmpl.DefaultPosition[2] + 128.0f) < 1e-4f);
                    }
                }
                ok &= Check(foundTemplate,
                            "TerrainEditor must register kite.terrain/TerrainTemplate centered at (-128, 0, -128)");

                std::vector<Kite::RegisteredEditorPanelInfo> panels;
                session.GetRegisteredEditorPanels(panels);
                bool foundToolbarPanel = false;
                for (const auto& p : panels) {
                    if (p.PanelId == "kite.terrain/SculptMode") {
                        foundToolbarPanel = (p.DefaultSlot == Kite::SDK::EditorPanelSlot::ViewportToolbar &&
                                             p.HasViewportBottomBar);
                    }
                }
                ok &= Check(foundToolbarPanel,
                            "TerrainEditor must register kite.terrain/SculptMode in ViewportToolbar with bottom brush bar");
            }

            // Graceful degrade: carve spline when kite.spline is NOT loaded returns 0 cleanly
            ok &= Check(fnCarveSpline(sceneId, terrainUuid, 0ull, 4.0f, 1, 0.0f) == 0u,
                        "kite_terrain_editor_carve_spline must degrade cleanly when kite.spline is disabled");

            // Mode 0: RaiseLower + < 64 KB sparse delta Undo/Redo + mouse-up Jolt/Nav commit
            float preRaiseH = 0.0f;
            ok &= Check(fnGetHeight(compPtr, 10u, 10u, &preRaiseH), "Read pre-stroke height at (10,10)");
            fnSetMode(0);
            fnSetParams(6.0f, 4.0f, 0.5f, 0.0f, 1, 0.08f, 0.0f);
            ok &= Check(fnApplyDab(sceneId, terrainUuid, 20.0f, 20.0f, 0.5f, false), "Apply RaiseLower dab at (20,20)");
            const std::uint32_t raiseBytes = fnEndStroke(sceneId, terrainUuid);
            ok &= Check(raiseBytes > 0u && raiseBytes < 65536u,
                        "RaiseLower EndStroke delta must be non-empty and < 64 KB");

            float postRaiseH = 0.0f;
            ok &= Check(fnGetHeight(compPtr, 10u, 10u, &postRaiseH) && postRaiseH > preRaiseH + 0.5f,
                        "RaiseLower dab must raise height at vertex (10,10)");
            ok &= Check(physicsScene.CastRay({20.0f, 30.0f, 20.0f}, {0.0f, -1.0f, 0.0f}, 60.0f, physHit) &&
                            std::abs(physHit.Position.y - (1.5f + postRaiseH)) < 0.2f,
                        "Mouse-up commit must sync Jolt HeightField to raised height");

            ok &= Check(history.Undo(scene), "Undo RaiseLower stroke must succeed");
            float undoneH = 0.0f;
            ok &= Check(fnGetHeight(compPtr, 10u, 10u, &undoneH) && std::abs(undoneH - preRaiseH) < 1e-4f,
                        "Undo RaiseLower must restore exact pre-stroke height");
            ok &= Check(history.Redo(scene), "Redo RaiseLower stroke must succeed");
            float redoneH = 0.0f;
            ok &= Check(fnGetHeight(compPtr, 10u, 10u, &redoneH) && std::abs(redoneH - postRaiseH) < 1e-4f,
                        "Redo RaiseLower must re-apply exact post-stroke height");

            // Regression: sculpting RaiseLower while a SceneTransactionHistory transaction is open
            // triggers PushPluginUndoCommand -> NotAvailable; verify no double-free heap corruption occurs.
            ok &= Check(history.BeginTransaction(scene, "Simulated Open Tx"),
                        "BeginTransaction before RaiseLower regression check");
            ok &= Check(fnApplyDab(sceneId, terrainUuid, 20.0f, 20.0f, 0.25f, false),
                        "Apply RaiseLower dab during open transaction");
            ok &= Check(fnEndStroke(sceneId, terrainUuid) > 0u,
                        "EndStroke during open transaction must clean up rejected undo payload without double-free");
            history.CancelTransaction();
            ok &= Check(fnApplyDab(sceneId, terrainUuid, 20.0f, 20.0f, 0.25f, false) &&
                            fnEndStroke(sceneId, terrainUuid) > 0u,
                        "RaiseLower stroke after canceling open transaction must succeed");
            ok &= Check(history.Undo(scene) && history.Redo(scene),
                        "RaiseLower undo/redo must still work cleanly after rejected undo recovery");

            // Mode 1: Smooth & Mode 2: Flatten
            fnSetMode(1);
            fnSetParams(6.0f, 2.0f, 0.5f, 0.0f, 1, 0.08f, 0.0f);
            ok &= Check(fnApplyDab(sceneId, terrainUuid, 20.0f, 20.0f, 0.25f, false) &&
                            fnEndStroke(sceneId, terrainUuid) > 0u,
                        "Smooth brush stroke must succeed");
            fnSetMode(2);
            fnSetParams(4.0f, 8.0f, 0.5f, 4.0f, 1, 0.08f, 0.0f);
            ok &= Check(fnApplyDab(sceneId, terrainUuid, 40.0f, 20.0f, 0.5f, false) &&
                            fnEndStroke(sceneId, terrainUuid) > 0u,
                        "Flatten brush stroke must succeed");

            // Mode 4: PaintLayer exact sum-to-255
            fnSetMode(4);
            fnSetParams(6.0f, 8.0f, 0.5f, 0.0f, 1, 0.08f, 0.0f);
            ok &= Check(fnApplyDab(sceneId, terrainUuid, 20.0f, 20.0f, 0.5f, false) &&
                            fnEndStroke(sceneId, terrainUuid) > 0u,
                        "PaintLayer brush stroke must succeed");
            std::uint8_t paintedWeights[8]{};
            ok &= Check(fnGetSplat(compPtr, 0u, 5u, 5u, paintedWeights) &&
                            (static_cast<int>(paintedWeights[0]) + paintedWeights[1]) == 255 &&
                            paintedWeights[1] > 0u,
                        "PaintLayer must preserve exact sum-to-255 and paint layer 1");

            // Mode 5: PaintHoles + Jolt miss + Undo
            fnSetMode(5);
            fnSetParams(2.0f, 1.0f, 0.5f, 0.0f, 0, 0.08f, 0.0f);
            ok &= Check(fnApplyDab(sceneId, terrainUuid, 25.0f, 25.0f, 0.1f, false) &&
                            fnEndStroke(sceneId, terrainUuid) > 0u,
                        "PaintHoles brush stroke must succeed");
            bool isHoleQuad = false;
            ok &= Check(fnGetHole(compPtr, 12u, 12u, &isHoleQuad) && isHoleQuad,
                        "PaintHoles must mark quad (12,12) as hole");
            ok &= Check(!physicsScene.CastRay({25.0f, 30.0f, 25.0f}, {0.0f, -1.0f, 0.0f}, 60.0f, physHit),
                        "Jolt raycast must miss painted hole quad");
            ok &= Check(history.Undo(scene), "Undo PaintHoles must succeed");
            ok &= Check(fnGetHole(compPtr, 12u, 12u, &isHoleQuad) && !isHoleQuad,
                        "Undo PaintHoles must restore solid quad");

            // Mode 6: Noise
            fnSetMode(6);
            fnSetParams(6.0f, 2.5f, 0.5f, 0.0f, 0, 0.12f, 0.0f);
            ok &= Check(fnApplyDab(sceneId, terrainUuid, 40.0f, 40.0f, 0.25f, false) &&
                            fnEndStroke(sceneId, terrainUuid) > 0u,
                        "Noise brush stroke must perturb vertices cleanly");

            // Mode 7: Rotatable CustomAlphaStamp decoded via AssetIOServiceId = 11
            std::vector<std::uint16_t> stampPixels(16u * 16u, 0u);
            for (std::uint32_t sy = 0u; sy < 16u; ++sy) {
                for (std::uint32_t sx = 0u; sx < 16u; ++sx) {
                    if (sx >= 3u && sx <= 12u && sy >= 6u && sy <= 9u) {
                        stampPixels[sy * 16u + sx] = 65535u;
                    }
                }
            }
            struct EncodedCapture {
                const Kite::SDK::AssetIOService* IO = nullptr;
                std::uint64_t Owner = 0u;
                bool Wrote = false;
            } stampCap{assetIO, consumerOwner, false};
            ok &= Check(assetIO && assetIO->EncodePng16 &&
                            assetIO->EncodePng16(
                                assetIO->User, consumerOwner, 16u, 16u, 1u, stampPixels.data(),
                                [](void* u, const void* bytes, std::uint64_t sz) -> bool {
                                    auto* c = static_cast<EncodedCapture*>(u);
                                    c->Wrote = (c->IO->WriteProjectBinary(
                                                    c->IO->User, c->Owner, "terrain/stamp16.png", bytes, sz) ==
                                                Kite::SDK::AssetIOStatus::Ok);
                                    return c->Wrote;
                                },
                                &stampCap) == Kite::SDK::AssetIOStatus::Ok &&
                            stampCap.Wrote,
                        "EncodePng16 + WriteProjectBinary must create test 16-bit alpha stamp");
            ok &= Check(fnLoadStamp("terrain/stamp16.png"),
                        "CustomAlphaStamp must decode 16-bit PNG via AssetIOServiceId=11");
            fnSetMode(7);
            fnSetParams(6.0f, 3.0f, 0.2f, 0.0f, 0, 0.08f, 45.0f);
            ok &= Check(fnApplyDab(sceneId, terrainUuid, 48.0f, 48.0f, 0.25f, false) &&
                            fnEndStroke(sceneId, terrainUuid) > 0u,
                        "Rotatable CustomAlphaStamp stroke must succeed");

            // Height/Slope Auto-Splat + Undo
            ok &= Check(fnSetRules(compPtr, 0u, 0.0f, 35.0f, -10.0f, 100.0f) &&
                            fnSetRules(compPtr, 1u, 15.0f, 90.0f, 4.0f, 100.0f),
                        "Set layer height/slope rules for Auto-Splat");
            const std::uint32_t autoBytes = fnAutoSplat(sceneId, terrainUuid);
            ok &= Check(autoBytes > 0u, "Auto-Splat must modify terrain splat weights");
            std::uint8_t autoW[8]{};
            ok &= Check(fnGetSplat(compPtr, 0u, 2u, 2u, autoW) &&
                            (static_cast<int>(autoW[0]) + autoW[1]) == 255,
                        "Auto-Splat weights must sum to exact 255");
            ok &= Check(history.Undo(scene) && history.Redo(scene),
                        "Auto-Splat Undo/Redo command must roundtrip cleanly");
        }

        scene.OnRuntimeStop(&physicsScene);
        session.SetSceneTransactionHistory(sceneId, nullptr);

        // Teardown Barriers while scene & physicsScene remain alive
        editorDll.Plugin.Stop();
        runtimeDll.Plugin.Stop();

        ok &= Check(scene.ExtractExtensionProceduralMeshes().empty(),
                    "TerrainRuntime StopOwner must remove all procedural chunk proxies");
        ok &= Check(scene.ExtractExtensionProceduralTextures().empty(),
                    "TerrainRuntime StopOwner must remove all procedural Texture2DArrays");
        ok &= Check(!physicsScene.CastRay({17.0f, 30.0f, 17.0f}, {0.0f, -1.0f, 0.0f}, 60.0f, physHit),
                    "TerrainRuntime StopOwner must destroy all owned Jolt colliders");
        ok &= Check(!script.SampleTerrainSurface(10.0f, 10.0f).Valid,
                    "TerrainRuntime StopOwner must revoke WorldQuery terrain provider");
        ok &= Check(MockConsumerPlugin::s_Bus->QueryPluginInterface(
                        MockConsumerPlugin::s_Bus->User, consumerOwner,
                        Kite::SDK::Contracts::kTerrainSurfaceInterfaceV1,
                        sizeof(Kite::SDK::Contracts::TerrainSurfaceInterfaceV1)) == nullptr,
                    "TerrainRuntime StopOwner must revoke kite.terrain.surface/v1");

        history.Clear();
        scene.Clear();
    }

    Kite::FileSystem::SetAssetDirectory(prevAssetDir);
    editorDll.Unload();
    runtimeDll.Unload();
    consumerPlugin.Stop();
    session.SetEditorServices(nullptr, nullptr);
    KiteEditorHost_UnbindV1(&editorServices);
    return ok;
}

bool Test_SplineToTerrainCarving(Kite::PluginServiceSession& session,
                                 Kite::PluginRuntime::RegistrationRegistry& registry,
                                 const std::filesystem::path& tempDir) {
    bool ok = true;

    const bool initPhysHere = !Kite::PhysicsEngine::IsInitialized();
    if (initPhysHere) Kite::PhysicsEngine::Init();
    struct PhysInitGuard {
        bool Owned = false;
        ~PhysInitGuard() { if (Owned && Kite::PhysicsEngine::IsInitialized()) Kite::PhysicsEngine::Shutdown(); }
    } physGuard{initPhysHere};

    Kite::SDK::EditorServices editorServices{};
    editorServices.StructSize = sizeof(editorServices);
    editorServices.Version = Kite::SDK::Version;
    editorServices.User = &editorServices;
    editorServices.Context = [](void* u) -> const void* { return u; };
    editorServices.RegisterInspector = [](void*, std::uint64_t, const char* typeId,
                                          Kite::SDK::InspectorDraw draw, void*) -> bool {
        return typeId && draw;
    };
    editorServices.Text = [](void*, const char*) {};
    editorServices.DragFloat = [](void*, const char*, float*, float) -> bool { return false; };
    editorServices.Button = [](void*, const char*) -> bool { return false; };
    KiteEditorHost_BindV1(&editorServices);
    session.SetEditorServices(KiteEditorHost_GetV1(), nullptr);

    Kite::PluginRuntime::NativePlugin consumerPlugin;
    ok &= Check(LoadMockConsumer(session, registry, consumerPlugin), "Load MockTerrainConsumer for carve test");

    LoadedTestDll terrainRuntimeDll;
    LoadedTestDll terrainEditorDll;
    LoadedTestDll splineRuntimeDll;
    ok &= Check(terrainRuntimeDll.Load<0>(
                    KITE_TEST_TERRAIN_RUNTIME_DLL_PATH,
                    "kite.terrain",
                    "TerrainRuntime",
                    KiteRuntimeHost_SdkFingerprint(),
                    session,
                    registry),
                "Load KiteTestTerrainRuntimeDll for carve test");
    ok &= Check(terrainEditorDll.Load<1>(
                    KITE_TEST_TERRAIN_EDITOR_DLL_PATH,
                    "kite.terrain",
                    "TerrainEditor",
                    KiteEditorHost_SdkFingerprint(),
                    session,
                    registry),
                "Load KiteTestTerrainEditorDll for carve test");
    ok &= Check(splineRuntimeDll.Load<2>(
                    KITE_TEST_SPLINE_RUNTIME_DLL_PATH,
                    "kite.spline",
                    "SplineRuntime",
                    KiteRuntimeHost_SdkFingerprint(),
                    session,
                    registry),
                "Load KiteTestSplineRuntimeDll for carve test");
    if (!ok) return false;

    using FnGetHeight = bool (*)(const void*, std::uint32_t, std::uint32_t, float*) noexcept;
    using FnGetSplat = bool (*)(const void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint8_t*) noexcept;
    using FnCarveSpline = std::uint32_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, float, std::int32_t, float) noexcept;

    auto fnGetHeight = terrainRuntimeDll.ResolveSymbol<FnGetHeight>("kite_terrain_get_height");
    auto fnGetSplat = terrainRuntimeDll.ResolveSymbol<FnGetSplat>("kite_terrain_get_splat_pixel");
    auto fnCarveSpline = terrainEditorDll.ResolveSymbol<FnCarveSpline>("kite_terrain_editor_carve_spline");
    ok &= Check(fnGetHeight && fnGetSplat && fnCarveSpline, "Resolve carve C-ABI symbols");

    const std::filesystem::path prevAssetDir = Kite::FileSystem::GetAssetDirectory();
    Kite::FileSystem::SetAssetDirectory(tempDir);

    const auto* assetIO = MockConsumerPlugin::s_AssetIO;
    const std::uint64_t consumerOwner = MockConsumerPlugin::s_Owner;

    // Author flat 65x65 KTDC ground at h = 2.0 (world Y = Elevation(1.5) + 2.0 = 3.5) with Grass(0) & Road(1)
    KiteTerrain::NativeTerrain flatTerrain{};
    flatTerrain.Width = 65u;
    flatTerrain.Depth = 65u;
    flatTerrain.ChunkSize = 33u;
    flatTerrain.SplatResolutionPerChunk = 16u;
    flatTerrain.Spacing = 2.0f;
    flatTerrain.Elevation = 1.5f;
    flatTerrain.MinHeight = -20.0f;
    flatTerrain.MaxHeight = 80.0f;
    flatTerrain.MaterialPath = "materials/TerrainCarve.kiteasset";
    flatTerrain.Layers = {
        KiteTerrain::TerrainLayerInfo{"Grass", {}, {}, {}, "Grass", 0.25f, 1.0f, 0.0f, {0.2f, 0.7f, 0.2f}},
        KiteTerrain::TerrainLayerInfo{"Road",  {}, {}, {}, "Road",  0.25f, 0.9f, 0.0f, {0.4f, 0.35f, 0.3f}}
    };
    flatTerrain.EnsureRuntimeStorage(true);
    std::fill(flatTerrain.Heights.begin(), flatTerrain.Heights.end(), 2.0f);
    ok &= Check(KiteTerrain::TerrainContainer::SaveToVfsProject(
                    "terrain/carve_ground.kiteterrain", flatTerrain, assetIO, consumerOwner),
                "Save flat terrain for Spline-to-Terrain carve test");
    flatTerrain.DataPath = "terrain/carve_ground.kiteterrain";

    {
        Kite::PhysicsScene physicsScene{};
        Kite::Scene scene;
        Kite::SceneTransactionHistory history;
        const std::uint64_t sceneId = scene.GetInstanceId();
        session.SetSceneTransactionHistory(sceneId, &history);

        Kite::Entity navVolEnt = scene.CreateEntity("CarveNavVol");
        navVolEnt.AddComponent<Kite::TransformComponent>(glm::vec3{64.0f, 10.0f, 64.0f});
        auto& navVol = navVolEnt.AddComponent<Kite::NavMeshVolumeComponent>();
        navVol.HalfExtents = glm::vec3{80.0f, 50.0f, 80.0f};
        navVol.EnableDynamicObstacles = true;

        Kite::Entity terrainEnt = scene.CreateEntity("CarveTerrain");
        terrainEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t terrainUuid = static_cast<std::uint64_t>(terrainEnt.GetUUID());
        ok &= Check(scene.DeserializeExtension(
                        terrainEnt, MakePluginSectionName("kite.terrain/Terrain"),
                        MakePluginSectionLines(2u, true, false, flatTerrain.Write())),
                    "Deserialize terrain for carve test");

        // Banked Linear spline running along +X at z=32, y=8.0, Width=6.0, RollDeg=15.0 (GenerateCollider=0 so raycasts measure terrain collider directly)
        Kite::Entity splineEnt = scene.CreateEntity("CarveRoadSpline");
        splineEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        const std::uint64_t splineUuid = static_cast<std::uint64_t>(splineEnt.GetUUID());
        const std::string splinePayload =
            "spline-native-v2 6.0 1.0 0 0 1 0 0.05 4.0 - 0 1 - 0.0 0 2 0 "
            "10.0 8.0 32.0 -2.0 0.0 0.0 2.0 0.0 0.0 6.0 15.0 0 0 "
            "54.0 8.0 32.0 -2.0 0.0 0.0 2.0 0.0 0.0 6.0 15.0 0 0";
        ok &= Check(scene.DeserializeExtension(
                        splineEnt, MakePluginSectionName("kite.spline/Spline"),
                        MakePluginSectionLines(2u, true, false, splinePayload)),
                    "Deserialize banked road spline for carve test");

        const std::uint64_t terrainOwner = terrainRuntimeDll.Plugin.GetHostApi()->owner_id;
        void* compPtr = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, terrainOwner, {sceneId, terrainUuid}, "kite.terrain/Terrain");
        ok &= Check(compPtr != nullptr, "Resolve NativeTerrain component pointer for carve test");

        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();
        std::string bakeErr;
        ok &= Check(Kite::SceneNavigationBridge::BakeVolumeSync(scene, static_cast<entt::entity>(navVolEnt), &bakeErr),
                    "Bake NavMeshVolume before Spline-to-Terrain carve");
        navVol.HasDirtyBounds = false;

        int modEventCount = 0;
        std::uint64_t subId = 0u;
        MockConsumerPlugin::s_Bus->SubscribePluginEvent(
            MockConsumerPlugin::s_Bus->User, consumerOwner,
            Kite::SDK::Contracts::kTerrainModifiedEventTopic,
            [](void* u, std::uint64_t, const char*, const void* bytes, std::uint32_t sz) {
                if (bytes && sz == sizeof(Kite::SDK::Contracts::TerrainModifiedEventV1)) {
                    ++(*static_cast<int*>(u));
                }
            },
            &modEventCount, &subId);

        scene.OnRuntimeStart(&physicsScene);

        float preCenter = 0.0f, preLeft = 0.0f, preRight = 0.0f;
        ok &= Check(fnGetHeight(compPtr, 16u, 16u, &preCenter) &&
                        fnGetHeight(compPtr, 16u, 15u, &preLeft) &&
                        fnGetHeight(compPtr, 16u, 17u, &preRight),
                    "Read pre-carve heights at centerline & banking neighbors");
        std::uint8_t preSplat[8]{};
        ok &= Check(fnGetSplat(compPtr, 0u, 8u, 7u, preSplat), "Read pre-carve splat weights");

        const std::uint32_t carveBytes = fnCarveSpline(sceneId, terrainUuid, splineUuid, 4.0f, 1, 0.0f);
        ok &= Check(carveBytes > 0u, "CarveSplineIntoTerrain must return positive Undo snapshot size");

        float carvedCenter = 0.0f, carvedLeft = 0.0f, carvedRight = 0.0f;
        ok &= Check(fnGetHeight(compPtr, 16u, 16u, &carvedCenter) &&
                        fnGetHeight(compPtr, 16u, 15u, &carvedLeft) &&
                        fnGetHeight(compPtr, 16u, 17u, &carvedRight),
                    "Read carved heights");
        ok &= Check(std::abs(carvedCenter - 6.5f) < 0.25f,
                    "Carved spline centerline local height must match world Y=8.0 - Elevation=1.5");
        ok &= Check(std::abs(carvedLeft - carvedRight) > 0.4f,
                    "15-degree spline RollDeg banking must tilt carved terrain sides laterally");

        std::uint8_t carvedSplat[8]{};
        ok &= Check(fnGetSplat(compPtr, 0u, 8u, 7u, carvedSplat) &&
                        (static_cast<int>(carvedSplat[0]) + carvedSplat[1]) == 255 &&
                        carvedSplat[1] >= 200u,
                    "CarveSplineIntoTerrain must paint and normalize Road splat layer along centerline");

        Kite::RayCastHit physHit{};
        ok &= Check(physicsScene.CastRay({32.0f, 30.0f, 32.0f}, {0.0f, -1.0f, 0.0f}, 60.0f, physHit) &&
                        std::abs(physHit.Position.y - 8.0f) < 0.25f,
                    "Jolt raycast must hit carved terrain road height at 8.0m");

        ok &= Check(modEventCount > 0,
                    "CarveSplineIntoTerrain must publish world.terrain.modified");
        ok &= Check(navVol.HasDirtyBounds,
                    "CarveSplineIntoTerrain must trigger M31 InvalidateWalkableBounds");

        // Single atomic Undo/Redo restores/reapplies BOTH heights and splat weights
        ok &= Check(history.Undo(scene), "Atomic Undo after CarveSpline must succeed");
        float undoCenter = 0.0f;
        std::uint8_t undoSplat[8]{};
        ok &= Check(fnGetHeight(compPtr, 16u, 16u, &undoCenter) && std::abs(undoCenter - preCenter) < 1e-4f &&
                        fnGetSplat(compPtr, 0u, 8u, 7u, undoSplat) &&
                        std::memcmp(undoSplat, preSplat, 8u) == 0,
                    "Atomic CarveSpline Undo must restore both heights and splat weights");
        ok &= Check(physicsScene.CastRay({32.0f, 30.0f, 32.0f}, {0.0f, -1.0f, 0.0f}, 60.0f, physHit) &&
                        std::abs(physHit.Position.y - (1.5f + preCenter)) < 0.25f,
                    "Atomic CarveSpline Undo must sync Jolt collider back to pre-carve height");

        ok &= Check(history.Redo(scene), "Atomic Redo after CarveSpline must succeed");
        float redoCenter = 0.0f;
        std::uint8_t redoSplat[8]{};
        ok &= Check(fnGetHeight(compPtr, 16u, 16u, &redoCenter) && std::abs(redoCenter - carvedCenter) < 1e-4f &&
                        fnGetSplat(compPtr, 0u, 8u, 7u, redoSplat) &&
                        std::memcmp(redoSplat, carvedSplat, 8u) == 0,
                    "Atomic CarveSpline Redo must re-apply both heights and splat weights");

        scene.OnRuntimeStop(&physicsScene);
        session.SetSceneTransactionHistory(sceneId, nullptr);

        terrainEditorDll.Plugin.Stop();
        splineRuntimeDll.Plugin.Stop();
        terrainRuntimeDll.Plugin.Stop();
        history.Clear();
        scene.Clear();
    }

    Kite::FileSystem::SetAssetDirectory(prevAssetDir);
    terrainEditorDll.Unload();
    splineRuntimeDll.Unload();
    terrainRuntimeDll.Unload();
    consumerPlugin.Stop();
    session.SetEditorServices(nullptr, nullptr);
    KiteEditorHost_UnbindV1(&editorServices);
    return ok;
}

bool Test_HeadlessCookerLinterAndStrictVfs(Kite::PluginServiceSession& session,
                                           Kite::PluginRuntime::RegistrationRegistry& registry,
                                           const std::filesystem::path& tempDir) {
    bool ok = true;

    const bool initPhysHere = !Kite::PhysicsEngine::IsInitialized();
    if (initPhysHere) Kite::PhysicsEngine::Init();
    struct PhysInitGuard {
        bool Owned = false;
        ~PhysInitGuard() { if (Owned && Kite::PhysicsEngine::IsInitialized()) Kite::PhysicsEngine::Shutdown(); }
    } physGuard{initPhysHere};

    Kite::PluginRuntime::NativePlugin consumerPlugin;
    ok &= Check(LoadMockConsumer(session, registry, consumerPlugin), "Load MockConsumer for D2.1b test");
    if (!ok) return false;

    const auto* assetIO = MockConsumerPlugin::s_AssetIO;
    const std::uint64_t consumerOwner = MockConsumerPlugin::s_Owner;

    const std::filesystem::path projRoot = tempDir / "m33_d2_cook_proj";
    const std::filesystem::path assetsRoot = projRoot / "Assets";
    const std::filesystem::path exportRoot = tempDir / "m33_d2_export";
    const std::filesystem::path emptyLooseDir = tempDir / "m33_d2_empty_loose";
    std::error_code ec;
    std::filesystem::create_directories(assetsRoot / "Scenes", ec);
    std::filesystem::create_directories(assetsRoot / "terrain", ec);
    std::filesystem::create_directories(assetsRoot / "textures", ec);
    std::filesystem::create_directories(assetsRoot / "Nav", ec);
    std::filesystem::create_directories(assetsRoot / "materials", ec);
    std::filesystem::create_directories(exportRoot, ec);
    std::filesystem::create_directories(emptyLooseDir, ec);

    const std::filesystem::path prevAssetDir = Kite::FileSystem::GetAssetDirectory();
    Kite::FileSystem::SetAssetDirectory(assetsRoot);

    auto writePng = [&](const char* relPath, std::uint32_t w, std::uint32_t h) -> bool {
        std::vector<std::uint16_t> px(static_cast<std::size_t>(w) * h * 4u, 32768u);
        struct Cap {
            const Kite::SDK::AssetIOService* IO = nullptr;
            std::uint64_t Owner = 0u;
            const char* Path = nullptr;
            bool Ok = false;
        } cap{assetIO, consumerOwner, relPath, false};
        return assetIO && assetIO->EncodePng16 &&
               assetIO->EncodePng16(
                   assetIO->User, consumerOwner, w, h, 4u, px.data(),
                   [](void* u, const void* bytes, std::uint64_t sz) -> bool {
                       auto* c = static_cast<Cap*>(u);
                       c->Ok = (c->IO->WriteProjectBinary(c->IO->User, c->Owner, c->Path, bytes, sz) ==
                                Kite::SDK::AssetIOStatus::Ok);
                       return c->Ok;
                   },
                   &cap) == Kite::SDK::AssetIOStatus::Ok &&
               cap.Ok;
    };

    ok &= Check(writePng("textures/grass.png", 16u, 16u) &&
                    writePng("textures/rock.png", 16u, 16u) &&
                    writePng("textures/bad_dim.png", 8u, 8u),
                "Create 16x16 & 8x8 PNG textures for D2.1b cooker/linter tests");

    {
        const std::string matSrc =
            "Asset \"Material\" v1 {\n"
            "  name: \"TerrainCookMat\"\n"
            "  albedo: [0.6, 0.6, 0.6]\n"
            "  roughness: 0.85\n"
            "}\n";
        ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(
                        assetsRoot / "materials" / "TerrainCookMat.kiteasset", matSrc.data(), matSrc.size()),
                    "Write valid Material .kiteasset file for T002 check");
    }

    KiteTerrain::NativeTerrain ktdcTerr{};
    ktdcTerr.Width = 65u;
    ktdcTerr.Depth = 65u;
    ktdcTerr.ChunkSize = 33u;
    ktdcTerr.SplatResolutionPerChunk = 16u;
    ktdcTerr.Spacing = 2.0f;
    ktdcTerr.Elevation = 3.0f;
    ktdcTerr.MinHeight = -10.0f;
    ktdcTerr.MaxHeight = 60.0f;
    ktdcTerr.MaterialPath = "materials/TerrainCookMat.kiteasset";
    ktdcTerr.Layers = {
        KiteTerrain::TerrainLayerInfo{"Grass", "textures/grass.png", {}, {}, "Grass"},
        KiteTerrain::TerrainLayerInfo{"Rock",  "textures/rock.png",  {}, {}, "Rock"}
    };
    ktdcTerr.EnsureRuntimeStorage(true);
    for (std::uint32_t z = 0u; z < ktdcTerr.Depth; ++z) {
        for (std::uint32_t x = 0u; x < ktdcTerr.Width; ++x) {
            ktdcTerr.Heights[static_cast<std::size_t>(z) * ktdcTerr.Width + x] =
                4.0f + 0.02f * static_cast<float>(x);
        }
    }
    ktdcTerr.HoleQuads[5u * (ktdcTerr.Width - 1u) + 5u] = 1u;
    ok &= Check(KiteTerrain::TerrainContainer::SaveToVfsProject(
                    "terrain/world.kiteterrain", ktdcTerr, assetIO, consumerOwner),
                "Save Assets/terrain/world.kiteterrain");
    ktdcTerr.DataPath = "terrain/world.kiteterrain";

    // 1. Headless TerrainCooker & SplineCooker unit verification (zero Scene/Terrain/Spline DLLs)
    {
        const auto rawBytes = Kite::FileSystem::ReadBinaryFile(assetsRoot / "terrain" / "world.kiteterrain");
        Kite::ParsedTerrainKtdc parsed{};
        std::string parseErr;
        ok &= Check(Kite::TerrainCooker::ParseKtdcTerrain(rawBytes, parsed, &parseErr) &&
                        parsed.Width == 65u && parsed.HoleQuads[5u * 64u + 5u] == 1u,
                    "Headless TerrainCooker::ParseKtdcTerrain must decode KTDC TERR heights & holes");

        std::vector<glm::vec3> verts;
        std::vector<std::uint32_t> indices;
        std::vector<std::uint32_t> tags;
        Kite::TerrainCooker::BuildWalkableTriangles(parsed, verts, indices, &tags, true);
        const std::uint32_t expectedTriCount = (64u * 64u - 1u) * 2u;
        ok &= Check(indices.size() / 3u == expectedTriCount && tags.size() == expectedTriCount,
                    "Headless BuildWalkableTriangles must omit punched hole quad and emit surface tags");

        const Kite::SHA256Digest physKey = Kite::TerrainCooker::ComputeTerrainPhysicsProductKey(
            12345ull, "terrain/world.kiteterrain", Kite::SHA256Hasher::Compute(rawBytes), Kite::SHA256Digest{});
        Kite::TerrainPhysicsCookResult cookPhysRes{};
        ok &= Check(Kite::TerrainCooker::CookTerrainPhysicsBinary(parsed, physKey, cookPhysRes) &&
                        cookPhysRes.Success && !cookPhysRes.CookedBytes.empty() &&
                        cookPhysRes.TriangleCount == expectedTriCount,
                    "Headless TerrainCooker::CookTerrainPhysicsBinary must emit valid KTDC PHYS blob");
    }

    // Save project config
    const std::filesystem::path projPath = projRoot / "M33CookTest.kiteproj";
    {
        auto proj = std::make_shared<Kite::Project>();
        auto& cfg = proj->GetConfig();
        cfg.Name = "M33CookTest";
        cfg.AssetDirectory = "Assets";
        cfg.StartScene = "Scenes/Main.kitescene";
        cfg.DefaultCookProfile = "Shipping";
        Kite::ProjectCookProfileConfig ship{};
        ship.Name = "Shipping";
        cfg.CookProfiles = {Kite::ProjectCookProfileConfig{"Development"}, ship};
        ok &= Check(Kite::ProjectSerializer(proj).Serialize(projPath),
                    "Serialize test M33CookTest.kiteproj");
    }

    const std::string validSplinePayload =
        "spline-native-v2 6.0 1.0 0 0 1 0 0.05 4.0 - 1 1 - 0.0 0 2 0 "
        "8.0 7.5 32.0 -2.0 0.0 0.0 2.0 0.0 0.0 6.0 0.0 0 0 "
        "56.0 7.5 32.0 -2.0 0.0 0.0 2.0 0.0 0.0 6.0 0.0 0 0";

    const std::filesystem::path scenePath = assetsRoot / "Scenes" / "Main.kitescene";
    auto writeSceneWithPayloads = [&](const std::string& terrainPayload,
                                      const std::string& splinePayload,
                                      const std::string& bakedNavPath) -> bool {
        Kite::Scene s;
        Kite::Entity nv = s.CreateEntity("NavVol");
        nv.AddComponent<Kite::TransformComponent>(glm::vec3{64.0f, 10.0f, 64.0f});
        auto& vol = nv.AddComponent<Kite::NavMeshVolumeComponent>();
        vol.HalfExtents = glm::vec3{80.0f, 50.0f, 80.0f};
        vol.BakedAssetPath = bakedNavPath;

        if (!terrainPayload.empty()) {
            Kite::Entity te = s.CreateEntity("Terrain");
            te.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
            s.StorePassiveSection(te, MakePluginSectionName("kite.terrain/Terrain"),
                                  MakePluginSectionLines(2u, true, false, terrainPayload));
        }
        if (!splinePayload.empty()) {
            Kite::Entity se = s.CreateEntity("RoadSpline");
            se.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
            s.StorePassiveSection(se, MakePluginSectionName("kite.spline/Spline"),
                                  MakePluginSectionLines(2u, true, false, splinePayload));
        }
        return Kite::SceneSerializer(&s).Serialize(scenePath);
    };

    const std::string validTerrainPayload = ktdcTerr.Write();
    ok &= Check(writeSceneWithPayloads(validTerrainPayload, validSplinePayload, "Nav/Main.kitenav"),
                "Write clean Main.kitescene with terrain-native-v2 & spline-native-v2");

    // 2. Headless NavigationGeometryAdapter check (v2 + Road + legacy v1 N001 parity)
    {
        Kite::ExtractedSceneNavigation extNav{};
        ok &= Check(Kite::NavigationGeometryAdapter::ExtractFromSceneFile(scenePath, extNav) &&
                        extNav.HasTerrainPluginComponents &&
                        extNav.Volumes.size() == 1u &&
                        extNav.Volumes[0].Geometry.HasExternalProviders &&
                        extNav.Volumes[0].Geometry.GetTriangleCount() > 0u,
                    "Headless NavigationGeometryAdapter must extract v2 KTDC Terrain & Spline road triangles");

        bool hasRoadArea = false;
        for (std::uint8_t area : extNav.Volumes[0].Geometry.TriangleAreas) {
            if (area == static_cast<std::uint8_t>(Kite::Navigation::NavAreaId::Road)) {
                hasRoadArea = true;
                break;
            }
        }
        ok &= Check(hasRoadArea, "Headless NavigationGeometryAdapter must tag spline-native-v2 triangles as NavAreaId::Road");

        // Bake valid .kitenav so Shipping N001 passes cleanly during AssetLinter checks
        const auto navCooked = Kite::NavigationCooker::CookVolumeToKTDC(extNav.Volumes[0]);
        ok &= Check(navCooked.Succeeded &&
                        Kite::FileSystem::WriteBinaryFileAtomically(
                            assetsRoot / "Nav" / "Main.kitenav", navCooked.CookedBytes.data(), navCooked.CookedBytes.size()),
                    "Bake valid Nav/Main.kitenav for clean AssetLinter baseline");

        // Legacy terrain-native-v1 must preserve HasTerrainPluginComponents=true and HasExternalProviders=false for M31 N001
        const std::string legacyV1Payload =
            "terrain-native-v1 5 5 2.0 0.0 0.85 0.05 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0";
        Kite::Scene v1Scene;
        auto v1Nv = v1Scene.CreateEntity("V1NavVol");
        v1Nv.AddComponent<Kite::TransformComponent>();
        v1Nv.AddComponent<Kite::NavMeshVolumeComponent>().HalfExtents = glm::vec3{32.0f};
        auto v1Te = v1Scene.CreateEntity("V1Terrain");
        v1Te.AddComponent<Kite::TransformComponent>();
        v1Scene.StorePassiveSection(v1Te, MakePluginSectionName("kite.terrain/Terrain"),
                                    MakePluginSectionLines(2u, true, false, legacyV1Payload));
        const std::filesystem::path v1ScenePath = assetsRoot / "Scenes" / "LegacyV1.kitescene";
        ok &= Check(Kite::SceneSerializer(&v1Scene).Serialize(v1ScenePath), "Serialize LegacyV1 scene");
        Kite::ExtractedSceneNavigation extV1{};
        ok &= Check(Kite::NavigationGeometryAdapter::ExtractFromSceneFile(v1ScenePath, extV1) &&
                        extV1.HasTerrainPluginComponents &&
                        extV1.Volumes.size() == 1u &&
                        !extV1.Volumes[0].Geometry.HasExternalProviders,
                    "Legacy terrain-native-v1 must preserve M31 N001 parity (HasExternalProviders == false)");
        std::filesystem::remove(v1ScenePath, ec);
    }

    // 3. AssetLinter T001-T004 verification
    {
        auto hasCode = [](const Kite::AssetLintReport& rep, std::string_view code) {
            for (const auto& d : rep.Diagnostics) {
                if (d.Code == code) return true;
            }
            return false;
        };

        Kite::AssetLintOptions shipOpts{};
        shipOpts.ProfileName = "Shipping";
        shipOpts.ValidateTextures = false;
        shipOpts.ValidateNaniteGeometry = false;
        shipOpts.GraphOptions.ValidateScriptSymbols = false;

        // Clean baseline: zero T001-T004
        const auto cleanRep = Kite::AssetLinter::LintProject(projPath, shipOpts);
        ok &= Check(!hasCode(cleanRep, "T001") && !hasCode(cleanRep, "T002") &&
                        !hasCode(cleanRep, "T003") && !hasCode(cleanRep, "T004"),
                    "Clean terrain + spline project must emit zero T001-T004 diagnostics");

        // T001: missing .kiteterrain
        {
            auto badT = ktdcTerr;
            badT.DataPath = "terrain/nonexistent.kiteterrain";
            ok &= Check(writeSceneWithPayloads(badT.Write(), validSplinePayload, "Nav/Main.kitenav"),
                        "Write T001 test scene");
            const auto rep = Kite::AssetLinter::LintProject(projPath, shipOpts);
            ok &= Check(hasCode(rep, "T001"), "Missing .kiteterrain must emit AssetLinter T001 Error");
        }

        // T002: mismatched layer Texture2DArray dimensions (16x16 vs 8x8)
        {
            auto badLayer = ktdcTerr;
            badLayer.DataPath.clear();
            badLayer.Layers[1].AlbedoPath = "textures/bad_dim.png";
            ok &= Check(writeSceneWithPayloads(badLayer.Write(), validSplinePayload, "Nav/Main.kitenav"),
                        "Write T002 test scene");
            const auto rep = Kite::AssetLinter::LintProject(projPath, shipOpts);
            ok &= Check(hasCode(rep, "T002"), "Mismatched Texture2DArray layer dimensions must emit AssetLinter T002 Error");
        }

        // T003: self-intersecting bowtie X-shaped spline
        {
            const std::string selfIntersectingSpline =
                "spline-native-v2 6.0 1.0 0 0 1 0 0.05 4.0 - 1 1 - 0.0 0 4 0 "
                "0.0 0.0 0.0 -2.0 0.0 0.0 2.0 0.0 0.0 6.0 0.0 0 0 "
                "10.0 0.0 10.0 -2.0 0.0 0.0 2.0 0.0 0.0 6.0 0.0 0 0 "
                "10.0 0.0 0.0 -2.0 0.0 0.0 2.0 0.0 0.0 6.0 0.0 0 0 "
                "0.0 0.0 10.0 -2.0 0.0 0.0 2.0 0.0 0.0 6.0 0.0 0 0";
            ok &= Check(writeSceneWithPayloads(validTerrainPayload, selfIntersectingSpline, "Nav/Main.kitenav"),
                        "Write T003 test scene");
            const auto rep = Kite::AssetLinter::LintProject(projPath, shipOpts);
            ok &= Check(hasCode(rep, "T003"), "Self-intersecting spline must emit AssetLinter T003 Warning");
        }

        // T004: stale sidecar KTDC PHYS
        {
            ok &= Check(writeSceneWithPayloads(validTerrainPayload, validSplinePayload, "Nav/Main.kitenav"),
                        "Restore clean scene for T004 check");
            const std::filesystem::path stalePhysPath = assetsRoot / "terrain" / "world.kitephys";
            std::vector<std::uint8_t> staleBytes;
            Kite::SectionedBinaryWriter::SectionInput sec;
            std::memcpy(sec.FourCC, "META", 4u);
            sec.Data = {1, 2, 3, 4};
            Kite::SectionedBinaryWriter::Serialize("PHYS", Kite::SHA256Digest{}, {sec}, staleBytes);
            ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(stalePhysPath, staleBytes.data(), staleBytes.size()),
                        "Write stale sidecar world.kitephys");
            const auto rep = Kite::AssetLinter::LintProject(projPath, shipOpts);
            ok &= Check(hasCode(rep, "T004"), "Stale sidecar KTDC PHYS must emit AssetLinter T004 Warning");
            std::filesystem::remove(stalePhysPath, ec);
        }
    }

    // 4. End-to-end ProjectCooker -> KTPK v2 store-only TERR + Strict VFS TerrainRuntime load via AssetIOServiceId = 11
    {
        Kite::CookSettings cookCfg{};
        cookCfg.ProjectPath = projPath;
        cookCfg.AssetDirectory = assetsRoot;
        cookCfg.OutputDirectory = exportRoot;
        cookCfg.PackageName = "Data.kitepak";
        cookCfg.CookTextures = true;
        cookCfg.CookPhysicsShapes = true;
        cookCfg.CookNavMeshes = true;
        cookCfg.PrewarmShaders = false;
        cookCfg.IncludeShaders = false;
        cookCfg.CopyExecutables = false;
        cookCfg.VerifyStagedPackageIntegrity = true;
        cookCfg.VerifyStagedRuntimeContent = false;
        cookCfg.Profile = Kite::CookProfile::Shipping;
        cookCfg.ValidatePluginDocument = [](const std::filesystem::path&, std::string&) { return true; };

        const Kite::CookResult cookRes = Kite::ProjectCooker::CookProject(cookCfg);
        if (!cookRes.Success) {
            std::cerr << "[INFO] ProjectCooker error: " << cookRes.ErrorMessage << "\n";
        }
        ok &= Check(cookRes.Success && std::filesystem::is_regular_file(cookRes.PackagePath, ec),
                    "ProjectCooker::CookProject with KTDC Terrain + Spline must succeed");

        // Verify store-only KTPK v2 entry + pre-cooked derived/phys/* + derived/cook_manifest.txt
        {
            Kite::Package pkg;
            std::string pkgErr;
            ok &= Check(pkg.Open(cookRes.PackagePath, &pkgErr), "Open cooked Data.kitepak");
            const Kite::PackageEntry* terrEntry = pkg.GetEntry("terrain/world.kiteterrain");
            ok &= Check(terrEntry != nullptr &&
                            terrEntry->Compression == static_cast<std::uint32_t>(Kite::PackageCompressionCodec::None),
                        "Cooked terrain/world.kiteterrain in KTPK v2 must be store-only (Compression == None)");

            bool hasTerrainPhys = false, hasSplinePhys = false;
            for (const auto& p : pkg.GetSortedPaths()) {
                if (p.rfind("derived/phys/terrain_", 0) == 0) hasTerrainPhys = true;
                if (p.rfind("derived/phys/spline_", 0) == 0) hasSplinePhys = true;
            }
            ok &= Check(hasTerrainPhys && hasSplinePhys,
                        "Cooked Data.kitepak must contain pre-cooked terrain_*.kitephys and spline_*.kitephys");
            pkg.Close();
        }

        // Strict VFS mount with EMPTY loose asset directory to prove zero loose-file fallback
        Kite::FileSystem::SetAssetDirectory(emptyLooseDir);
        ok &= Check(Kite::FileSystem::MountPackage(cookRes.PackagePath), "Mount cooked Data.kitepak in Strict VFS");
        Kite::FileSystem::SetStrictPackageMode(true);

        LoadedTestDll runtimeDll;
        ok &= Check(runtimeDll.Load<0>(
                        KITE_TEST_TERRAIN_RUNTIME_DLL_PATH,
                        "kite.terrain",
                        "TerrainRuntime",
                        KiteRuntimeHost_SdkFingerprint(),
                        session,
                        registry),
                    "Load KiteTestTerrainRuntimeDll under Strict VFS");

        {
            Kite::Scene strictScene;
            Kite::Entity te = strictScene.CreateEntity("StrictTerrain");
            te.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});

            // Thin component metadata referencing only packed DataPath
            KiteTerrain::NativeTerrain thinMeta{};
            thinMeta.Width = 65u;
            thinMeta.Depth = 65u;
            thinMeta.ChunkSize = 33u;
            thinMeta.SplatResolutionPerChunk = 16u;
            thinMeta.Spacing = 2.0f;
            thinMeta.Elevation = 3.0f;
            thinMeta.DataPath = "terrain/world.kiteterrain";
            thinMeta.EnsureRuntimeStorage(true);

            ok &= Check(strictScene.DeserializeExtension(
                            te, MakePluginSectionName("kite.terrain/Terrain"),
                            MakePluginSectionLines(2u, true, false, thinMeta.Write())),
                        "Deserialize strict-VFS terrain entity");

            TerrainProbeScript probe;
            probe.SetEntity(te);
            const auto sample = probe.SampleTerrainSurface(20.0f, 10.0f);
            const float expectedY = 3.0f + 4.0f + 0.02f * 10.0f;
            ok &= Check(sample.Valid && !sample.IsHole && std::abs(sample.Height - expectedY) < 0.05f,
                        "Strict-VFS TerrainRuntime loaded via AssetIOServiceId=11 must match exact packed heights");

            runtimeDll.Plugin.Stop();
            strictScene.Clear();
        }

        runtimeDll.Unload();
        Kite::FileSystem::SetStrictPackageMode(false);
        Kite::FileSystem::UnmountPackage();
    }

    Kite::FileSystem::SetAssetDirectory(prevAssetDir);
    consumerPlugin.Stop();
    return ok;
}

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll: " << dagErr << "\n";
        return 1;
    }

    Kite::PluginRuntime::RegistrationRegistry registry;
    Kite::PluginServiceSession session(registry);
    std::string bindErr;
    if (!session.Bind(bindErr)) {
        std::cerr << "[FAIL] PluginServiceSession::Bind: " << bindErr << "\n";
        subsystems.ShutdownAll();
        return 1;
    }

    const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "kite_m33_terrain_plugin_test";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);

    bool ok = true;
    ok &= Test_IndependentManifestAndSerialization(tempDir);
    ok &= Test_FullTerrainDllLifecycle(session, registry, tempDir);
    ok &= Test_SplineToTerrainCarving(session, registry, tempDir);
    ok &= Test_HeadlessCookerLinterAndStrictVfs(session, registry, tempDir);

    std::filesystem::remove_all(tempDir, ec);
    session.Stop();
    subsystems.ShutdownAll();

    if (!ok) {
        std::cerr << "KiteTerrainPluginTests FAILED\n";
        return 1;
    }
    std::cout << "KiteTerrainPluginTests PASSED\n";
    return 0;
}
