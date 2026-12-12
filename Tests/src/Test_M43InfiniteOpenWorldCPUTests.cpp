#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/AssetLinter.hpp>
#include <Kite/Components.hpp>
#include <Kite/CookManifest.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Navigation/NavGeometryBuilder.hpp>
#include <Kite/Navigation/NavMeshBaker.hpp>
#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/Package.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsShapeSerializer.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/TerrainCooker.hpp>
#include <Kite/WorldPartition.hpp>
#include <Kite/WorldPartitionContainer.hpp>
#include <Kite/WorldPartitionSystem.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
#include <KiteTerrain/TerrainHLOD.hpp>
#include <KiteTerrain/TerrainWorldGrid.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <glm/gtc/matrix_transform.hpp>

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
#include <string_view>
#include <thread>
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

struct StrictModePackageGuard {
    ~StrictModePackageGuard() {
        Kite::FileSystem::SetStrictPackageMode(false);
        Kite::FileSystem::UnmountPackage();
    }
};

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

std::string BuildSplinePayload(const std::vector<std::array<float, 3>>& pts, float width) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "spline-native-v2 " << width << " 1.0 0 0 1 0 0.05 4.0 - 0 0 - 0.0 0 " << pts.size() << " 0";
    for (const auto& p : pts) {
        out << ' ' << p[0] << ' ' << p[1] << ' ' << p[2] << " 0 0 0 0 0 0 " << width << " 0.0 0 0";
    }
    return out.str();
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
        mod.Start = [](const Kite::PluginRuntime::PluginHostApi* host) noexcept -> bool { return s_Start[Slot](host); };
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
        return Plugin.LoadStatic(req, mod, registry, diag);
    }

    template <typename Fn>
    Fn Resolve(const char* name) const noexcept {
        return Handle ? reinterpret_cast<Fn>(GetProcAddress(Handle, name)) : nullptr;
    }

    ~LoadedTestDll() {
        Plugin.Stop();
        if (Handle) FreeLibrary(Handle);
    }
};

struct HelperQueryPlugin {
    static constexpr const char* kPluginId = "kite.test.m43wave3helper";
    static constexpr const char* kModuleName = "M43Wave3Helper";
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::AssetIOService* s_AssetIO = nullptr;
    inline static const Kite::SDK::WorldQueryService* s_WorldQuery = nullptr;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        if (!host || !host->get_service) return false;
        s_Owner = host->owner_id;
        s_AssetIO = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        s_WorldQuery = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));
        return s_AssetIO != nullptr && s_WorldQuery != nullptr;
    }

    static void StopPlugin() noexcept {
        s_AssetIO = nullptr;
        s_WorldQuery = nullptr;
        s_Owner = 0u;
    }
};

bool LoadHelperPlugin(Kite::PluginServiceSession& session,
                      Kite::PluginRuntime::RegistrationRegistry& registry,
                      Kite::PluginRuntime::NativePlugin& outPlugin) {
    Kite::PluginRuntime::StaticModule mod{};
    mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
        static const Kite::PluginRuntime::PluginDescriptor desc{
            sizeof(Kite::PluginRuntime::PluginDescriptor),
            Kite::PluginRuntime::kPluginAbiVersion,
            HelperQueryPlugin::kPluginId,
            HelperQueryPlugin::kModuleName,
            CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(),
            KiteRuntimeHost_ToolchainFingerprint()
        };
        return &desc;
    };
    mod.Start = &HelperQueryPlugin::StartPlugin;
    mod.Stop = &HelperQueryPlugin::StopPlugin;

    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = HelperQueryPlugin::kPluginId;
    req.Expected.ModuleName = HelperQueryPlugin::kModuleName;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);

    std::string diag;
    return outPlugin.LoadStatic(req, mod, registry, diag);
}

std::uint64_t QueryWorldPartitionGauge() {
    const auto snap = Kite::MemoryTelemetryRegistry::Get().GetSnapshot();
    for (const auto& dom : snap.Domains) {
        if (dom.Name == "WorldPartitionCells") {
            return dom.CurrentBytes;
        }
    }
    return 0ull;
}

KiteTerrain::NativeTerrain BuildThreeSurfaceTerrainFixture() {
    KiteTerrain::NativeTerrain t{};
    t.Width = 65u;
    t.Depth = 65u;
    t.ChunkSize = 33u;
    t.SplatResolutionPerChunk = 32u;
    t.Spacing = 2.0f;
    t.Elevation = 0.0f;
    t.MinHeight = -20.0f;
    t.MaxHeight = 80.0f;
    t.SurfaceTag = "Terrain";
    t.Layers.resize(3u);
    t.Layers[0].Name = "Grass"; t.Layers[0].SurfaceTag = "Grass";
    t.Layers[1].Name = "Rock";  t.Layers[1].SurfaceTag = "Rock";
    t.Layers[2].Name = "Mud";   t.Layers[2].SurfaceTag = "Mud";
    t.EnsureRuntimeStorage(true);

    // Non-flat slope so HLOD central-difference normals have non-zero X and Z components
    for (std::uint32_t z = 0u; z < t.Depth; ++z) {
        for (std::uint32_t x = 0u; x < t.Width; ++x) {
            t.Heights[static_cast<std::size_t>(z) * t.Width + x] =
                0.25f * static_cast<float>(x) + 0.15f * static_cast<float>(z);
        }
    }

    // Paint chunk strips: cx==0 Grass (L0) & Rock (L1) split at px=16; cx==1 Mud (L2)
    const std::uint32_t res = t.SplatResolutionPerChunk;
    for (std::uint32_t cz = 0u; cz < t.ChunksZ(); ++cz) {
        for (std::uint32_t cx = 0u; cx < t.ChunksX(); ++cx) {
            auto& ch = t.Chunks[static_cast<std::size_t>(cz) * t.ChunksX() + cx];
            std::fill(ch.Splat0RGBA.begin(), ch.Splat0RGBA.end(), 0u);
            for (std::uint32_t py = 0u; py < res; ++py) {
                for (std::uint32_t px = 0u; px < res; ++px) {
                    const std::size_t off = (static_cast<std::size_t>(py) * res + px) * 4u;
                    if (cx == 0u) {
                        const std::size_t chIdx = (px < res / 2u) ? 0u : 1u;
                        ch.Splat0RGBA[off + chIdx] = 255u;
                    } else {
                        ch.Splat0RGBA[off + 2u] = 255u;
                    }
                }
            }
        }
    }
    t.LayerStack.EnsureBaseCaptured(t);
    return t;
}

bool Test_CookerPerQuadTagsAndShadedHlod(const std::filesystem::path& tempDir,
                                         const Kite::SDK::AssetIOService* assetIO,
                                         std::uint64_t helperOwner,
                                         std::vector<std::uint8_t>& outRawTerrain,
                                         Kite::TerrainPhysicsCookResult& outPhysRes,
                                         Kite::TerrainHlodCookResult& outHlodRes) {
    std::cout << "[Test] M43-D1.1 Cooker Per-Quad SurfaceTagId .kitephys & Shaded .kitehlod...\n";
    bool ok = true;

    const KiteTerrain::NativeTerrain t = BuildThreeSurfaceTerrainFixture();
    ok &= Check(KiteTerrain::TerrainContainer::SerializeToBytes(t, assetIO, helperOwner, outRawTerrain, nullptr),
                "Serialize 65x65 3-layer KTDC TERR without embedded HLOD");

    Kite::ParsedTerrainKtdc parsed{};
    std::string parseErr;
    ok &= Check(Kite::TerrainCooker::ParseKtdcTerrain(outRawTerrain, parsed, &parseErr),
                "TerrainCooker::ParseKtdcTerrain succeeds");
    if (!ok) return false;

    const Kite::SHA256Digest physKey = Kite::TerrainCooker::ComputeTerrainPhysicsProductKey(
        101ull, "terrain/world.kiteterrain", parsed.LayrAndHeightHash, Kite::SHA256Digest{});
    ok &= Check(Kite::TerrainCooker::CookTerrainPhysicsBinary(parsed, physKey, outPhysRes) &&
                outPhysRes.Success && outPhysRes.MaterialSlotCount >= 3u,
                "CookTerrainPhysicsBinary emits multi-material KTDC PHYS (>= 3 surface slots)");

    // Deserialize cooked PHYS blob via PhysicsShapeSerializer and verify Grass/Rock/Mud raycasts
    const std::filesystem::path physDisk = tempDir / "scratch_terrain.kitephys";
    std::filesystem::create_directories(tempDir);
    ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(
                    physDisk, outPhysRes.CookedBytes.data(), outPhysRes.CookedBytes.size()),
                "Write scratch cooked .kitephys");

    const std::uint32_t tagGrass = Kite::SurfaceTagRegistry::ComputeTagId("Grass");
    const std::uint32_t tagRock  = Kite::SurfaceTagRegistry::ComputeTagId("Rock");
    const std::uint32_t tagMud   = Kite::SurfaceTagRegistry::ComputeTagId("Mud");

    {
        Kite::CookedPhysicsShapeMetaV1 meta{};
        std::string deserErr;
        JPH::ShapeRefC shape = Kite::PhysicsShapeSerializer::DeserializeShapeFromKTDC(
            outPhysRes.CookedBytes, &meta, &deserErr);
        ok &= Check(shape != nullptr && meta.MaterialSlotCount >= 3u,
                    "PhysicsShapeSerializer restores per-quad multi-material MeshShape");

        Kite::PhysicsScene phys{};
        Kite::BodyDesc bd{};
        bd.Shape.Kind = Kite::PhysicsShapeKind::Mesh;
        bd.Shape.CookedShapePath = physDisk.string();
        bd.Shape.HasCustomMaterial = false;
        bd.IsDynamic = false;
        const Kite::PhysicsBodyHandle bid = phys.CreateBody(bd);
        ok &= Check(!bid.IsInvalid() && phys.GetCookedShapeRestoreCount() >= 1u,
                    "PhysicsScene mounts cooked .kitephys MeshShape without error");

        Kite::RayCastHit hit{};
        ok &= Check(phys.CastRay({10.0f, 100.0f, 20.0f}, {0.0f, -1.0f, 0.0f}, 200.0f, hit) &&
                    hit.SurfaceTagId == tagGrass,
                    "Cooked .kitephys raycast x=10m reports Grass SurfaceTagId");
        ok &= Check(phys.CastRay({50.0f, 100.0f, 20.0f}, {0.0f, -1.0f, 0.0f}, 200.0f, hit) &&
                    hit.SurfaceTagId == tagRock,
                    "Cooked .kitephys raycast x=50m reports Rock SurfaceTagId");
        ok &= Check(phys.CastRay({90.0f, 100.0f, 20.0f}, {0.0f, -1.0f, 0.0f}, 200.0f, hit) &&
                    hit.SurfaceTagId == tagMud,
                    "Cooked .kitephys raycast x=90m reports Mud SurfaceTagId");
    }

    // Cook HLOD and verify non-flat normals + boundary skirts + runtime TerrainHlodSet decode
    const Kite::SHA256Digest hlodKey = Kite::TerrainCooker::ComputeTerrainHlodProductKey(
        101ull, "terrain/world.kiteterrain", parsed.LayrAndHeightHash, Kite::SHA256Digest{});
    ok &= Check(Kite::TerrainCooker::CookTerrainHlodBinary(parsed, hlodKey, outHlodRes) &&
                outHlodRes.Success && outHlodRes.SuperChunkCount == 1u,
                "CookTerrainHlodBinary emits valid KTDC HLOD blob");

    Kite::SectionedBinaryReader hlodReader;
    std::span<const uint8_t> secHlod;
    ok &= Check(hlodReader.Parse(outHlodRes.CookedBytes, "HLOD") &&
                hlodReader.ReadSection("HLOD", 1u, secHlod) == Kite::SectionedBinaryReader::SectionReadStatus::Ok,
                "Read HLOD section from cooked .kitehlod");

    KiteTerrain::TerrainHlodSet runtimeHlod;
    ok &= Check(runtimeHlod.DeserializeSection(secHlod.data(), secHlod.size()) &&
                !runtimeHlod.GetSuperChunks().empty(),
                "Runtime TerrainHlodSet deserializes cooked HLOD section cleanly");
    if (!runtimeHlod.GetSuperChunks().empty()) {
        const auto& sc = runtimeHlod.GetSuperChunks()[0];
        const auto& v0 = sc.Vertices[0];
        const float horizNrm = std::abs(v0.Normal[0]) + std::abs(v0.Normal[2]);
        ok &= Check(horizNrm > 0.05f && sc.Indices.size() == (16u * 16u * 6u + 16u * 24u),
                    "Cooked .kitehlod carries central-difference slope normals and skirt indices");
    }

    return ok;
}

bool Test_StrictVfsCookedShippingLoad(const std::filesystem::path& tempDir,
                                      LoadedTestDll& terrainRt,
                                      const std::vector<std::uint8_t>& rawTerrain,
                                      const Kite::TerrainPhysicsCookResult& physRes,
                                      const Kite::TerrainHlodCookResult& hlodRes) {
    std::cout << "[Test] M43-D1.2 Strict VFS Cooked .kitephys, .kitehlod & Store-Only .kitecell...\n";
    bool ok = true;
    StrictModePackageGuard guard;

    auto fnHasCookedPhys = terrainRt.Resolve<bool (*)(const void*) noexcept>("kite_terrain_has_cooked_physics");
    auto fnHasHlod = terrainRt.Resolve<bool (*)(void*) noexcept>("kite_terrain_has_loaded_hlod");
    ok &= Check(fnHasCookedPhys && fnHasHlod, "Resolve cooked-status TerrainRuntime diagnostics");
    if (!ok) return false;

    const std::filesystem::path pakPath = tempDir / "m43_strict_shipping.kitepak";
    const std::string cellVfs = "world_cells/cell_195_-196.kitecell";

    Kite::WorldPartitionCellPayload cellPayload{};
    cellPayload.TileX = 195;
    cellPayload.TileZ = -196;
    cellPayload.CellSizeMeters = 256.0;
    cellPayload.SceneDeltaText = "# strict shipping cell\n";
    cellPayload.TerrainTilePaths = {"terrain/world.kiteterrain"};
    std::vector<std::uint8_t> cellBytes;
    ok &= Check(Kite::WorldPartitionContainer::SerializeCell(cellPayload, cellBytes),
                "Serialize strict VFS .kitecell payload");

    Kite::CookManifest manifest;
    {
        Kite::CookPhysicsShapeManifestEntry physEntry{};
        physEntry.AuthoredMeshRef = "terrain/world.kiteterrain";
        physEntry.ShapeKindTag = "TerrainMesh";
        physEntry.DerivedPath = physRes.DerivedPath;
        physEntry.JoltVersion = physRes.JoltVersion;
        physEntry.JoltFeatures = physRes.JoltFeatures;
        physEntry.TriangleOrVertexCount = physRes.TriangleCount;
        physEntry.SourceRevision = 1ull;
        manifest.AddPhysicsShape(physEntry);

        Kite::CookPhysicsShapeManifestEntry hlodEntry{};
        hlodEntry.AuthoredMeshRef = "terrain/world.kiteterrain";
        hlodEntry.ShapeKindTag = "TerrainHlod";
        hlodEntry.DerivedPath = hlodRes.DerivedPath;
        hlodEntry.TriangleOrVertexCount = hlodRes.SuperChunkCount;
        hlodEntry.SourceRevision = 1ull;
        manifest.AddPhysicsShape(hlodEntry);
    }
    std::string manifestText;
    manifest.Serialize(manifestText);

    {
        Kite::PackageWriter writer;
        ok &= Check(writer.Begin(pakPath), "Begin strict shipping PackageWriter");
        ok &= Check(writer.AddData("terrain/world.kiteterrain", rawTerrain.data(), rawTerrain.size(),
                                   Kite::UUID(101ull), 0u, false),
                    "Pack store-only .kiteterrain");
        ok &= Check(writer.AddData(physRes.DerivedPath, physRes.CookedBytes.data(), physRes.CookedBytes.size(),
                                   Kite::UUID(102ull), 0u, false),
                    "Pack cooked .kitephys");
        ok &= Check(writer.AddData(hlodRes.DerivedPath, hlodRes.CookedBytes.data(), hlodRes.CookedBytes.size(),
                                   Kite::UUID(103ull), 0u, false),
                    "Pack cooked .kitehlod");
        ok &= Check(writer.AddData(cellVfs, cellBytes.data(), cellBytes.size(),
                                   Kite::UUID(104ull), 0u, false),
                    "Pack store-only .kitecell");
        ok &= Check(writer.AddData(Kite::CookManifest::CanonicalPackagePath,
                                   manifestText.data(), manifestText.size(), Kite::UUID(105ull), 0u, true),
                    "Pack CookManifest");
        ok &= Check(writer.Finish(), "Finish strict shipping KTPK v2");
    }

    // Verify store-only encoding for .kitecell directly inside KTPK directory
    {
        Kite::Package pkg;
        ok &= Check(pkg.Open(pakPath), "Open strict shipping KTPK v2");
        const auto* ce = pkg.GetEntry(cellVfs);
        ok &= Check(ce != nullptr &&
                    ce->Compression == static_cast<std::uint32_t>(Kite::PackageCompressionCodec::None),
                    "KTPK v2 stores .kitecell uncompressed (PackageCompressionCodec::None) for range streaming");
    }

    // Mount package & enforce strict package mode with zero loose files on disk
    ok &= Check(Kite::FileSystem::MountPackage(pakPath), "Mount m43_strict_shipping.kitepak");
    Kite::FileSystem::SetStrictPackageMode(true);

    Kite::WorldPartitionCellPayload loadedCell{};
    ok &= Check(Kite::WorldPartitionContainer::LoadCellFromVfs(cellVfs, loadedCell) &&
                loadedCell.TileX == 195 && loadedCell.TileZ == -196,
                "LoadCellFromVfs succeeds under StrictPackageMode");

    const std::uint64_t tOwner = terrainRt.Plugin.GetHostApi()->owner_id;
    const std::uint32_t tagGrass = Kite::SurfaceTagRegistry::ComputeTagId("Grass");
    const std::uint32_t tagRock  = Kite::SurfaceTagRegistry::ComputeTagId("Rock");
    const std::uint32_t tagMud   = Kite::SurfaceTagRegistry::ComputeTagId("Mud");

    {
        Kite::PhysicsScene phys{};
        Kite::Scene scene;

        // 1. Non-streaming terrain -> loads cooked .kitephys from CookManifest under StrictVFS
        Kite::Entity nonStreamEnt = scene.CreateEntity("StrictCookedPhysTerrain");
        nonStreamEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        KiteTerrain::NativeTerrain tDesc{};
        tDesc.DataPath = "terrain/world.kiteterrain";
        tDesc.EnableStreaming = false;
        tDesc.EnsureRuntimeStorage(true);
        scene.DeserializeExtension(nonStreamEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                   MakePluginSectionLines(2u, true, false, tDesc.Write()));
        void* nonStreamComp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, tOwner,
            {scene.GetInstanceId(), static_cast<std::uint64_t>(nonStreamEnt.GetUUID())},
            "kite.terrain/Terrain");

        // 2. Streaming terrain -> loads cooked .kitehlod from CookManifest under StrictVFS
        Kite::Entity streamEnt = scene.CreateEntity("StrictCookedHlodTerrain");
        streamEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f, 0.0f, 500.0f});
        KiteTerrain::NativeTerrain sDesc{};
        sDesc.DataPath = "terrain/world.kiteterrain";
        sDesc.EnableStreaming = true;
        sDesc.StreamInRadius = 64.0f;
        sDesc.StreamOutRadius = 128.0f;
        sDesc.EnsureRuntimeStorage(true);
        scene.DeserializeExtension(streamEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                   MakePluginSectionLines(2u, true, false, sDesc.Write()));
        void* streamComp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, tOwner,
            {scene.GetInstanceId(), static_cast<std::uint64_t>(streamEnt.GetUUID())},
            "kite.terrain/Terrain");

        scene.OnRuntimeStart(&phys);
        ok &= Check(nonStreamComp != nullptr && fnHasCookedPhys(nonStreamComp) &&
                    phys.GetCookedShapeRestoreCount() >= 1u,
                    "TerrainRuntime mounts pre-cooked .kitephys in Strict VFS Shipping mode");
        ok &= Check(streamComp != nullptr && fnHasHlod(streamComp),
                    "TerrainStreamPager mounts pre-cooked .kitehlod from CookManifest in Strict VFS Shipping mode");

        Kite::RayCastHit hit{};
        ok &= Check(phys.CastRay({10.0f, 100.0f, 20.0f}, {0.0f, -1.0f, 0.0f}, 200.0f, hit) &&
                    hit.SurfaceTagId == tagGrass,
                    "Strict VFS cooked TerrainPhysics reports Grass SurfaceTagId");
        ok &= Check(phys.CastRay({50.0f, 100.0f, 20.0f}, {0.0f, -1.0f, 0.0f}, 200.0f, hit) &&
                    hit.SurfaceTagId == tagRock,
                    "Strict VFS cooked TerrainPhysics reports Rock SurfaceTagId");
        ok &= Check(phys.CastRay({90.0f, 100.0f, 20.0f}, {0.0f, -1.0f, 0.0f}, 200.0f, hit) &&
                    hit.SurfaceTagId == tagMud,
                    "Strict VFS cooked TerrainPhysics reports Mud SurfaceTagId");

        scene.OnRuntimeStop();
        scene.Clear();
    }

    return ok;
}

bool Test_AssetLinterW004W005W006(const std::filesystem::path& tempDir,
                                   const Kite::SDK::AssetIOService* assetIO,
                                   std::uint64_t helperOwner) {
    std::cout << "[Test] M43-D1.3 AssetLinter W004 (far origin), W005 (.kitecell) & W006 (streaming ring)...\n";
    bool ok = true;

    const std::filesystem::path projRoot = tempDir / "lint_m43_proj";
    const std::filesystem::path assetsRoot = projRoot / "Assets";
    std::error_code ec;
    std::filesystem::remove_all(projRoot, ec);
    std::filesystem::create_directories(assetsRoot / "Scenes");
    std::filesystem::create_directories(assetsRoot / "Terrain");
    std::filesystem::create_directories(assetsRoot / "world_cells");

    const std::filesystem::path projPath = projRoot / "M43Lint.kiteproj";
    {
        auto proj = std::make_shared<Kite::Project>();
        auto& cfg = proj->GetConfig();
        cfg.Name = "M43Lint";
        cfg.AssetDirectory = "Assets";
        cfg.StartScene = "Scenes/Main.kitescene";
        cfg.DefaultCookProfile = "Shipping";
        Kite::ProjectCookProfileConfig ship{};
        ship.Name = "Shipping";
        cfg.CookProfiles = {Kite::ProjectCookProfileConfig{"Development"}, ship};
        ok &= Check(Kite::ProjectSerializer(proj).Serialize(projPath), "Serialize M43Lint.kiteproj");
    }

    // Valid small .kiteterrain
    KiteTerrain::NativeTerrain ktdcT{};
    ktdcT.Width = 33u; ktdcT.Depth = 33u; ktdcT.ChunkSize = 33u; ktdcT.Spacing = 2.0f;
    ktdcT.EnsureRuntimeStorage(true);
    std::vector<std::uint8_t> ktdcBytes;
    ok &= Check(KiteTerrain::TerrainContainer::SerializeToBytesWithHlod(ktdcT, assetIO, helperOwner, ktdcBytes),
                "Serialize valid helper .kiteterrain");
    ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(
                    assetsRoot / "Terrain" / "tile.kiteterrain", ktdcBytes.data(), ktdcBytes.size()),
                "Write Assets/Terrain/tile.kiteterrain");

    // Corrupt .kitecell (W005 Error) & cell with missing ref (W005 Warning)
    {
        const std::vector<std::uint8_t> garbage{0x42u, 0x41u, 0x44u, 0x21u};
        ok &= Check(Kite::FileSystem::WriteBinaryFileAtomically(
                        assetsRoot / "world_cells" / "corrupt.kitecell", garbage.data(), garbage.size()),
                    "Write corrupt .kitecell");

        Kite::WorldPartitionCellPayload missingRefCell{};
        missingRefCell.TileX = 1; missingRefCell.TileZ = 2;
        missingRefCell.TerrainTilePaths = {"Terrain/does_not_exist.kiteterrain"};
        std::vector<std::uint8_t> missBytes;
        ok &= Check(Kite::WorldPartitionContainer::SerializeCell(missingRefCell, missBytes) &&
                    Kite::FileSystem::WriteBinaryFileAtomically(
                        assetsRoot / "world_cells" / "missing_ref.kitecell", missBytes.data(), missBytes.size()),
                    "Write .kitecell referencing missing tile");
    }

    // Scene containing W004 entity (>10 km float32) + safe LWC entity + W006 bad streaming ring + W006 huge non-streaming terrain
    {
        Kite::Scene scene;

        Kite::Entity badOrigin = scene.CreateEntity("FarFloat32");
        badOrigin.GetComponent<Kite::TransformComponent>().Translation = glm::vec3{50000.0f, 0.0f, 0.0f};
        badOrigin.GetComponent<Kite::TransformComponent>().UseDoubleTranslation = false;

        Kite::Entity safeLwc = scene.CreateEntity("SafeDoubleLWC");
        safeLwc.GetComponent<Kite::TransformComponent>().SetTranslationD(glm::dvec3{50000.0, 0.0, 0.0});

        Kite::Entity badRingTerr = scene.CreateEntity("BadRingTerrain");
        KiteTerrain::NativeTerrain badRing{};
        badRing.DataPath = "Terrain/tile.kiteterrain";
        badRing.EnableStreaming = true;
        badRing.StreamInRadius = 250.0f;
        badRing.StreamOutRadius = 120.0f; // Invalid: out <= in
        scene.StorePassiveSection(badRingTerr, MakePluginSectionName("kite.terrain/Terrain"),
                                  MakePluginSectionLines(2u, true, false, badRing.Write()));

        const std::filesystem::path mainScenePath = assetsRoot / "Scenes" / "Main.kitescene";
        ok &= Check(Kite::SceneSerializer(&scene).Serialize(mainScenePath),
                    "Serialize M43 lint scene");

        // Append passive HugeNonStream (2049x2049, EnableStreaming=0) YAML block directly so
        // TerrainRuntime doesn't build 4,096 unstreamed chunks during fixture generation.
        std::ostringstream payload;
        payload << "terrain-native-v2 2049 2049 33 32 2 0 0 60 0.85 0.05 - - h:"
                << HexEncode("Terrain/tile.kiteterrain")
                << " - 1 h:" << HexEncode("Default")
                << " - - - h:" << HexEncode("Terrain")
                << " 0.25 1 0 0.5 0.5 0.5 0 90 -10000 10000";
        std::string sceneText = Kite::FileSystem::ReadTextFile(mainScenePath);
        sceneText += "\n  - Entity: 99002\n"
                     "    TagComponent:\n"
                     "      Tag: HugeNonStream\n"
                     "    TransformComponent:\n"
                     "      Translation: [0, 0, 0]\n"
                     "      Rotation: [1, 0, 0, 0]\n"
                     "      Scale: [1, 1, 1]\n"
                     "    " + MakePluginSectionName("kite.terrain/Terrain") + ":\n"
                     "      Schema: 2\n"
                     "      Required: true\n"
                     "      EntityReferences: false\n"
                     "      Payload: " + HexEncode(payload.str()) + "\n";
        ok &= Check(Kite::FileSystem::WriteTextFileAtomically(mainScenePath, sceneText),
                    "Append passive 2049x2049 non-streaming terrain fixture to Main.kitescene");
    }

    Kite::AssetLintOptions opts{};
    opts.ProfileName = "Shipping";
    opts.ValidateTextures = false;
    opts.ValidateNaniteGeometry = false;
    opts.GraphOptions.ValidateScriptSymbols = false;

    const auto lintStart = std::chrono::steady_clock::now();
    const auto report = Kite::AssetLinter::LintProject(projPath, opts);
    const auto elapsed = std::chrono::steady_clock::now() - lintStart;
    std::cout << "[M43-D1.3] Shipping project lint took "
              << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms\n";
    int w004Count = 0;
    bool sawW005Err = false, sawW005Warn = false;
    int w006Count = 0;
    for (const auto& d : report.Diagnostics) {
        if (d.Code == "W004") ++w004Count;
        if (d.Code == "W005") {
            if (d.Severity == Kite::CookGraphDiagnosticSeverity::Error) sawW005Err = true;
            else sawW005Warn = true;
        }
        if (d.Code == "W006") ++w006Count;
    }

    ok &= Check(w004Count == 1, "W004 flags far-origin float32 entity (>10km) and ignores UseDoubleTranslation=true entity");
    ok &= Check(sawW005Err && sawW005Warn, "W005 flags both corrupt .kitecell Error and missing-tile ref Warning");
    ok &= Check(w006Count >= 2, "W006 flags invalid streaming ring and large non-streaming >=2049 terrain");
    return ok;
}

bool Test_Integrated50KmOpenWorld(const std::filesystem::path& tempDir,
                                  LoadedTestDll& terrainRt,
                                  LoadedTestDll& splineRt,
                                  LoadedTestDll& foliageRt,
                                  const Kite::SDK::WorldQueryService* worldQuery,
                                  std::uint64_t helperOwner) {
    std::cout << "[Test] M43-D1.4 Integrated ±50 km Open World (WorldPartition + Grid + Spline + Foliage + Nav + Physics)...\n";
    bool ok = true;
    StrictModePackageGuard guard;

    auto fnCarveEx = terrainRt.Resolve<void* (*)(void*, std::uint64_t, std::uint8_t, float, std::int32_t, std::int32_t,
                                                 float, float, float, float, std::uint8_t) noexcept>("kite_terrain_carve_spline_ex");
    auto fnUndoDestroy = terrainRt.Resolve<void (*)(void*) noexcept>("kite_terrain_carve_undo_destroy");
    auto fnGetH = terrainRt.Resolve<bool (*)(const void*, std::uint32_t, std::uint32_t, float*) noexcept>("kite_terrain_get_height");
    auto fnSetH = terrainRt.Resolve<bool (*)(void*, std::uint32_t, std::uint32_t, float) noexcept>("kite_terrain_set_height");
    auto fnCommitDirty = terrainRt.Resolve<bool (*)(void*, std::uint32_t) noexcept>("kite_terrain_commit_dirty");
    auto fnFolFind = foliageRt.Resolve<void* (*)(std::uint64_t, std::uint64_t) noexcept>("kite_foliage_find_volume");
    auto fnFolScatter = foliageRt.Resolve<bool (*)(void*, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::uint32_t) noexcept>("kite_foliage_scatter_region");
    auto fnFolExclCount = foliageRt.Resolve<std::uint32_t (*)(std::uint64_t) noexcept>("kite_foliage_get_exclusion_corridor_count");

    ok &= Check(fnCarveEx && fnUndoDestroy && fnGetH && fnSetH && fnCommitDirty &&
                fnFolFind && fnFolScatter && fnFolExclCount && worldQuery,
                "Resolve cross-plugin C-ABI + WorldQuery v4 exports for 50km test");
    if (!ok) return false;

    const glm::dvec3 baseCoordD(50000.0, 0.0, -50000.0);
    const Kite::WorldTileCoord coord50k = Kite::WorldTileCoord::FromWorldPosition(baseCoordD, 256.0); // (195, -196)

    // 1. WorldPartitionSystem async streaming & eviction at +50km / -50km
    const std::filesystem::path wpPak = tempDir / "m43_50km_wpar.kitepak";
    const std::string cellPath50k = "world_cells/cell_" + std::to_string(coord50k.X) + "_" + std::to_string(coord50k.Z) + ".kitecell";
    {
        Kite::PackageWriter w;
        ok &= Check(w.Begin(wpPak), "Begin 50km WPAR package");
        Kite::WorldPartitionCellPayload cp{};
        cp.TileX = coord50k.X; cp.TileZ = coord50k.Z;
        cp.CellSizeMeters = 256.0;
        cp.SceneDeltaText = "# 50km integration tile\n";
        std::vector<std::uint8_t> bytes;
        ok &= Check(Kite::WorldPartitionContainer::SerializeCell(cp, bytes), "Serialize 50km cell");
        ok &= Check(w.AddData(cellPath50k, bytes.data(), bytes.size(), Kite::UUID(8801ull), 0u, false),
                    "Add 50km store-only cell");
        ok &= Check(w.Finish(), "Finish 50km WPAR package");
    }
    ok &= Check(Kite::FileSystem::MountPackage(wpPak), "Mount 50km WPAR package");
    Kite::FileSystem::SetStrictPackageMode(true);

    Kite::Scene wpsScene;
    wpsScene.SetWorldOrigin(baseCoordD);
    Kite::WorldPartitionSystem wps;
    Kite::WorldPartitionConfig wpCfg{};
    wpCfg.Enabled = true;
    wpCfg.CellSizeMeters = 256.0;
    wpCfg.StreamInRadiusMeters = 320.0;
    wpCfg.StreamOutRadiusMeters = 480.0;
    wps.Configure(wpCfg);
    wps.RegisterCell(coord50k, cellPath50k);

    const glm::dvec3 anchor50k[1]{ glm::dvec3(50064.0, 0.0, -49936.0) };
    for (int i = 0; i < 60 && !wps.IsCellResident(coord50k); ++i) {
        wps.UpdateWithAnchors(&wpsScene, nullptr, anchor50k);
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    ok &= Check(wps.IsCellResident(coord50k) && QueryWorldPartitionGauge() > 0ull,
                "WorldPartitionSystem asynchronously streams 50km cell into telemetry");

    const glm::dvec3 farAnchor[1]{ glm::dvec3(-50000.0, 0.0, 50000.0) };
    for (int i = 0; i < 10 && wps.IsCellResident(coord50k); ++i) {
        wps.UpdateWithAnchors(&wpsScene, nullptr, farAnchor);
    }
    ok &= Check(!wps.IsCellResident(coord50k), "WorldPartitionSystem evicts 50km cell when anchor jumps to -50km");
    wps.Shutdown(nullptr, nullptr);
    Kite::FileSystem::SetStrictPackageMode(false);
    Kite::FileSystem::UnmountPackage();

    // 2. Procedural Infinite TerrainWorldGrid at +50km
    KiteTerrain::TerrainWorldGrid grid;
    KiteTerrain::TerrainWorldGridConfig gCfg{};
    gCfg.TileVertsPerSide = 65u; gCfg.ChunkSize = 33u; gCfg.Spacing = 2.0f;
    gCfg.Procedural.Enabled = true;
    gCfg.Procedural.Seed = 2026ull;
    gCfg.Procedural.Amplitude = 40.0f;
    gCfg.Procedural.BaseElevation = 5.0f;
    grid.Configure(gCfg);
    const auto gCoord = grid.WorldToTileCoordD(50064.0, -49936.0);
    KiteTerrain::StreamedChunkPayload procChunk{};
    const float procH = grid.EvaluateProceduralHeightD(50064.0, -49936.0);
    ok &= Check(grid.BuildTileChunkPayload(gCoord, 0u, 0u, procChunk) &&
                !procChunk.LocalHeights.empty() && std::isfinite(procH),
                "TerrainWorldGrid synthesizes and queries infinite tile at (+50064, -49936)");

    // 3. Integrated Scene at +50 km: LWC Terrain + SplineCarver + Foliage Exclusion + NavMesh + Physics
    const std::uint64_t tOwner = terrainRt.Plugin.GetHostApi()->owner_id;
    Kite::PhysicsScene phys{};
    Kite::Scene scene;
    scene.SetWorldOrigin(baseCoordD);

    Kite::Entity tEnt = scene.CreateEntity("Terrain50Km");
    tEnt.GetComponent<Kite::TransformComponent>().SetTranslationD(baseCoordD);
    KiteTerrain::NativeTerrain tInit{};
    tInit.Width = 65u; tInit.Depth = 65u; tInit.ChunkSize = 33u; tInit.Spacing = 2.0f;
    tInit.Layers.resize(2u);
    tInit.Layers[0].Name = "Grass"; tInit.Layers[0].SurfaceTag = "Grass";
    tInit.Layers[1].Name = "Asphalt"; tInit.Layers[1].SurfaceTag = "Asphalt";
    tInit.EnsureRuntimeStorage(true);
    std::fill(tInit.Heights.begin(), tInit.Heights.end(), 14.0f);
    tInit.LayerStack.EnsureBaseCaptured(tInit);
    scene.DeserializeExtension(tEnt, MakePluginSectionName("kite.terrain/Terrain"),
                               MakePluginSectionLines(2u, true, false, tInit.Write()));
    void* tComp = KiteRuntimeHost_GetV1()->GetComponent(
        KiteRuntimeHost_GetV1()->User, tOwner,
        {scene.GetInstanceId(), static_cast<std::uint64_t>(tEnt.GetUUID())}, "kite.terrain/Terrain");
    if (tComp) {
        for (std::uint32_t z = 0u; z < 65u; ++z) {
            for (std::uint32_t x = 0u; x < 65u; ++x) {
                (void)fnSetH(tComp, x, z, 14.0f);
            }
        }
        (void)fnCommitDirty(tComp, 0x1u);
    }

    Kite::Entity spEnt = scene.CreateEntity("Road50Km");
    scene.DeserializeExtension(spEnt, MakePluginSectionName("kite.spline/Spline"),
                               MakePluginSectionLines(2u, true, false, BuildSplinePayload(
                                   {{50016.0f, 10.0f, -49936.0f}, {50112.0f, 10.0f, -49936.0f}}, 6.0f)));

    Kite::Entity folEnt = scene.CreateEntity("Foliage50Km");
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

    scene.UpdateWorldTransforms();
    scene.OnRuntimeStart(&phys);

    // Double-precision WorldQuery at (+50064, -49936) before & after carve
    Kite::SDK::WorldTerrainSamplePOD wqSample{};
    wqSample.StructSize = sizeof(wqSample);
    wqSample.Version = Kite::SDK::Version;
    ok &= Check(worldQuery->SampleTerrainSurfaceD(
                    worldQuery->User, helperOwner, scene.GetInstanceId(), 50064.0, -49936.0, &wqSample) == Kite::SDK::WorldQueryStatus::Ok &&
                wqSample.Valid && std::abs(wqSample.Height - 14.0f) < 0.25f,
                "WorldQueryService::SampleTerrainSurfaceD queries terrain accurately at +50km");

    // Carve road down from 14m -> 10m across the 50km terrain & emit FoliageExclusionCorridorV1
    void* carveSnap = fnCarveEx(tComp, static_cast<std::uint64_t>(spEnt.GetUUID()),
                                0u, 4.0f, 1, -1, 0.0f, 2.5f, 3.0f, 6.0f, 0u);
    float hCarvedCenter = 0.0f;
    (void)fnGetH(tComp, 32u, 32u, &hCarvedCenter);
    ok &= Check(carveSnap != nullptr && std::abs(hCarvedCenter - 10.0f) < 0.2f &&
                fnFolExclCount(scene.GetInstanceId()) > 0u,
                "TerrainSplineCarver 2.0 carves road at 50km and emits FoliageExclusionCorridorV1");
    if (carveSnap) fnUndoDestroy(carveSnap);

    // Scatter Foliage cell [50048..50112] x [-49984..-49920] => cx=782, cz=-781
    if (fVolPtr && fnFolScatter(fVolPtr, 782, -781, 782, -781, 42u)) {
        auto* vol = static_cast<KiteFoliage::NativeFoliageVolume*>(fVolPtr);
        std::uint32_t total = 0u, violations = 0u;
        for (const auto& cell : vol->Cells) {
            for (const auto& grp : cell.Species) {
                for (const auto& inst : grp.Instances) {
                    ++total;
                    if (inst.TransformRow0[3] >= 50018.0f && inst.TransformRow0[3] <= 50110.0f &&
                        std::abs(inst.TransformRow2[3] - (-49936.0f)) <= 5.0f) {
                        ++violations;
                    }
                }
            }
        }
        ok &= Check(total > 0u && violations == 0u,
                    "M35 Foliage scatters at +50km while honoring road exclusion corridor");
    } else {
        ok = false;
    }

    // M31 NavMesh bake & FindPath along the carved 50km road
    {
        KiteTerrain::NativeTerrain carvedSnapTerrain = tInit;
        for (std::uint32_t z = 0u; z < 65u; ++z) {
            for (std::uint32_t x = 0u; x < 65u; ++x) {
                float h = 14.0f;
                (void)fnGetH(tComp, x, z, &h);
                carvedSnapTerrain.Heights[static_cast<std::size_t>(z) * 65u + x] = h;
            }
        }
        Kite::ParsedTerrainKtdc parsedNav{};
        std::vector<std::uint8_t> navTerrBytes;
        ok &= Check(KiteTerrain::TerrainContainer::SerializeToBytes(carvedSnapTerrain, HelperQueryPlugin::s_AssetIO, helperOwner, navTerrBytes) &&
                    Kite::TerrainCooker::ParseKtdcTerrain(navTerrBytes, parsedNav),
                    "Serialize carved 50km terrain for NavMesh bake");

        std::vector<glm::vec3> navVerts;
        std::vector<std::uint32_t> navInds;
        std::vector<std::uint32_t> navTags;
        Kite::TerrainCooker::BuildWalkableTriangles(parsedNav, navVerts, navInds, &navTags, true);

        Kite::Navigation::NavGeometryBuilder geo;
        const glm::mat4 tileXf = glm::translate(glm::mat4(1.0f), glm::vec3(50000.0f, 0.0f, -50000.0f));
        std::vector<std::uint8_t> areaOverrides(navTags.size(), static_cast<std::uint8_t>(Kite::Navigation::NavAreaId::Walkable));
        geo.AppendTriangleSoup(navVerts, navInds, tileXf, navTags, areaOverrides);

        Kite::Navigation::NavAgentProfile agent{};
        agent.AgentTypeId = 0u;
        agent.CellSize = 0.5f;
        agent.CellHeight = 0.25f;
        agent.TileSizeVoxels = 64;
        const std::array<Kite::Navigation::NavAgentProfile, 1> profiles{agent};
        const auto navGeoInput = geo.Finalize(profiles);
        const auto bakeRes = Kite::Navigation::NavMeshBaker::BakeSync(navGeoInput, profiles);
        ok &= Check(bakeRes.Succeeded && !bakeRes.AssetData.Layers.empty() && !bakeRes.AssetData.Layers[0].Tiles.empty(),
                    "M31 NavMeshBaker bakes 50km carved terrain tiles");

        Kite::Navigation::NavigationWorld navWorld;
        Kite::Navigation::NavVolumeMountDesc mDesc{};
        mDesc.VolumeId = 1ull;
        mDesc.BoundsMin = navGeoInput.BoundsMin;
        mDesc.BoundsMax = navGeoInput.BoundsMax;
        ok &= Check(navWorld.MountVolume(mDesc, bakeRes.AssetData), "Mount 50km NavMesh volume");
        const auto pathRes = navWorld.FindPath(
            0u, glm::vec3{50020.0f, 10.2f, -49936.0f}, glm::vec3{50108.0f, 10.2f, -49936.0f},
            Kite::Navigation::NavQueryFilter{}, glm::vec3{4.0f, 8.0f, 4.0f});
        ok &= Check(pathRes.Status == Kite::Navigation::NavPathStatus::Success && pathRes.Points.size() >= 2u,
                    "M31 NavigationWorld::FindPath succeeds along 50km carved road");
    }

    // M29D Double-Precision Physics dynamic sphere settling on carved 50km road
    {
        Kite::Entity ball = scene.CreateEntity("Sphere50Km");
        ball.GetComponent<Kite::TransformComponent>().SetTranslationD(glm::dvec3{50064.0, 12.5, -49936.0});
        scene.UpdateWorldTransforms();

        Kite::BodyDesc bd{};
        bd.Shape.Kind = Kite::PhysicsShapeKind::Sphere;
        bd.Shape.Radius = 0.5f;
        bd.IsDynamic = true;
        bd.Position = glm::dvec3{50064.0, 12.5, -49936.0};
        const Kite::PhysicsBodyHandle bid = phys.CreateBody(bd);
        ok &= Check(!bid.IsInvalid(), "Spawn M29D double-precision sphere at +50km");

        for (int step = 0; step < 120; ++step) {
            phys.Step(Kite::Timestep(1.0f / 60.0f));
        }
        const glm::dvec3 restD = phys.GetBodyPositionD(bid);
        ok &= Check(std::isfinite(restD.y) && std::abs(restD.y - 10.5) < 0.75,
                    "M29D dynamic sphere settles onto 10.0m carved road at +50km");
        phys.DestroyBody(bid);
    }

    scene.OnRuntimeStop();
    scene.Clear();
    return ok;
}

} // namespace

int main() {
    std::cout << std::unitbuf;
    Kite::RegisterCoreEngineSubsystems();
    std::string initErr;
    if (!Kite::EngineSubsystemRegistry::Get().InitAll(&initErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << initErr << "\n";
        return 1;
    }

    const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "kite_m43_wave3_tests";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);

    bool ok = true;
    {
        Kite::PluginRuntime::RegistrationRegistry registry;
        Kite::PluginServiceSession session(registry);
        std::string bindErr;
        if (!session.Bind(bindErr)) {
            std::cerr << "[FAIL] PluginServiceSession::Bind failed: " << bindErr << "\n";
            Kite::EngineSubsystemRegistry::Get().ShutdownAll();
            return 1;
        }

        Kite::PluginRuntime::NativePlugin helperPlugin;
        LoadedTestDll terrainRt, splineRt, foliageRt;
        ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load HelperQueryPlugin");
        ok &= Check(terrainRt.Load<0>(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, "kite.terrain", "TerrainRuntime",
                                      KiteRuntimeHost_SdkFingerprint(), session, registry),
                    "Load TerrainRuntime DLL");
        ok &= Check(splineRt.Load<1>(KITE_TEST_SPLINE_RUNTIME_DLL_PATH, "kite.spline", "SplineRuntime",
                                     KiteRuntimeHost_SdkFingerprint(), session, registry),
                    "Load SplineRuntime DLL");
        ok &= Check(foliageRt.Load<2>(KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH, "kite.foliage", "FoliageRuntime",
                                      KiteRuntimeHost_SdkFingerprint(), session, registry),
                    "Load FoliageRuntime DLL");

        if (ok) {
            std::vector<std::uint8_t> rawTerrain;
            Kite::TerrainPhysicsCookResult physRes{};
            Kite::TerrainHlodCookResult hlodRes{};
            ok &= Test_CookerPerQuadTagsAndShadedHlod(
                tempDir, HelperQueryPlugin::s_AssetIO, HelperQueryPlugin::s_Owner, rawTerrain, physRes, hlodRes);
            if (ok) {
                ok &= Test_StrictVfsCookedShippingLoad(tempDir, terrainRt, rawTerrain, physRes, hlodRes);
            }
            ok &= Test_AssetLinterW004W005W006(tempDir, HelperQueryPlugin::s_AssetIO, HelperQueryPlugin::s_Owner);
            ok &= Test_Integrated50KmOpenWorld(
                tempDir, terrainRt, splineRt, foliageRt, HelperQueryPlugin::s_WorldQuery, HelperQueryPlugin::s_Owner);
        }

        session.Stop();
    }

    std::filesystem::remove_all(tempDir, ec);
    Kite::EngineSubsystemRegistry::Get().ShutdownAll();
    if (!ok) {
        std::cerr << "[FAIL] Test_M43InfiniteOpenWorldCPUTests failed\n";
        return 1;
    }
    std::cout << "[PASS] Test_M43InfiniteOpenWorldCPUTests passed all M43 Wave 3 checks.\n";
    return 0;
}
