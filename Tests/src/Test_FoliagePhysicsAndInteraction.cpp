#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/FoliageCooker.hpp>
#include <Kite/FoliageSpeciesAsset.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/Package.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/SectionedBinaryContainer.hpp>

#include <KiteFoliage/FoliageContainer.hpp>
#include <KiteFoliage/FoliagePhysicsPool.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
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

        std::string diag;
        if (!Plugin.LoadStatic(req, mod, registry, diag)) {
            std::cerr << "[FAIL] LoadStatic(" << expectedModuleName << ") error: " << diag << "\n";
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

    ~LoadedTestDll() {
        Unload();
    }
};

class FoliageProbeScript : public Kite::ScriptableEntity {};

Kite::SDK::FoliageInstancePOD MakeTreeInstance(float x, float y, float z, float scale = 1.0f) {
    Kite::SDK::FoliageInstancePOD pod{};
    pod.TransformRow0[0] = scale; pod.TransformRow0[3] = x;
    pod.TransformRow1[1] = scale; pod.TransformRow1[3] = y;
    pod.TransformRow2[2] = scale; pod.TransformRow2[3] = z;
    pod.ScaleBias = scale;
    pod.GroundColorTintRGBA8 = 0xFFFFFFFFu;
    pod.DensityAndMaskFlags = 1u;
    pod.Seed = 12345u;
    return pod;
}

bool Test_ProximityPhysicsColliderPoolNavAndFelling() {
    using namespace Kite;
    std::cout << "[Test] ProximityPhysicsColliderPoolNavAndFelling...\n";
    bool ok = true;

    PluginRuntime::RegistrationRegistry registry;
    PluginServiceSession session(registry);
    std::string bindErr;
    ok &= Check(session.Bind(bindErr), "Bind PluginServiceSession");

    LoadedTestDll foliageRt;
    ok &= Check(foliageRt.Load<0>(
                    KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH,
                    "kite.foliage", "FoliageRuntime",
                    Plugin::ModuleKind::Runtime, Plugin::ProductKind::Runtime,
                    KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint(),
                    session, registry),
                "Load KiteTestFoliageRuntimeDll");

    using FnFindVol = void* (*)(std::uint64_t, std::uint64_t) noexcept;
    using FnUpdatePool = void (*)(void*, float, float, float) noexcept;
    using FnPoolStats = void (*)(const void*, std::uint32_t*, std::uint32_t*, bool*) noexcept;

    auto fnFindVol = foliageRt.Resolve<FnFindVol>("kite_foliage_find_volume");
    auto fnUpdatePool = foliageRt.Resolve<FnUpdatePool>("kite_foliage_update_physics_pool");
    auto fnPoolStats = foliageRt.Resolve<FnPoolStats>("kite_foliage_get_physics_pool_stats");
    ok &= Check(fnFindVol && fnUpdatePool && fnPoolStats, "Resolve physics pool exports from FoliageRuntime DLL");
    if (!fnFindVol || !fnUpdatePool || !fnPoolStats) {
        session.Stop();
        foliageRt.Unload();
        return false;
    }

    PhysicsScene physicsScene{};
    Scene scene;
    const std::uint64_t sceneId = scene.GetInstanceId();

    Entity foliageEnt = scene.CreateEntity("ForestVolume");
    foliageEnt.AddComponent<TransformComponent>(glm::vec3{0.0f});
    const std::string payload =
        "Visible=1\nEnableStreaming=0\nStreamInRadius=250.000\nStreamOutRadius=280.000\n"
        "CellSizeMeters=64.000\nTrunkCollisionRadiusMeters=40.000\nDataPath=\n";
    ok &= Check(scene.DeserializeExtension(
                    foliageEnt,
                    MakePluginSectionName("kite.foliage/FoliageVolume"),
                    MakePluginSectionLines(1u, false, false, payload)),
                "Deserialize kite.foliage/FoliageVolume onto entity");

    void* volPtr = fnFindVol(sceneId, static_cast<std::uint64_t>(foliageEnt.GetUUID()));
    ok &= Check(volPtr != nullptr, "Locate NativeFoliageVolume");
    if (!volPtr) {
        scene.Clear();
        session.Stop();
        foliageRt.Unload();
        return false;
    }

    auto* vol = static_cast<KiteFoliage::NativeFoliageVolume*>(volPtr);
    vol->TrunkCollisionRadiusMeters = 45.0f;
    vol->MaxActiveTrunkColliders = 4u;

    KiteFoliage::FoliageSpeciesRuntimeDesc pineDesc{};
    pineDesc.SpeciesId = "PineTrunk";
    pineDesc.MaterialPath = "materials/pine.kiteasset";
    pineDesc.MeshPaths[0] = "meshes/pine.kiteasset";
    pineDesc.EnableTrunkCollider = true;
    pineDesc.TrunkColliderRadius = 0.5f;
    pineDesc.TrunkColliderHeight = 4.0f;
    pineDesc.EnableNavObstacle = true;
    pineDesc.Destructible = true;
    pineDesc.DynamicFellingPrefabPath = "prefabs/FelledPine.kiteasset";

    KiteFoliage::FoliageSpeciesRuntimeDesc bushDesc{};
    bushDesc.SpeciesId = "NoPrefabBush";
    bushDesc.EnableTrunkCollider = false;
    bushDesc.EnableNavObstacle = false;
    bushDesc.Destructible = true;
    bushDesc.DynamicFellingPrefabPath = "";

    vol->SpeciesPalette = {pineDesc, bushDesc};

    KiteFoliage::FoliageSpatialCell cell0{};
    cell0.CellX = 0;
    cell0.CellZ = 0;
    cell0.CellSizeMeters = 64.0f;
    cell0.BoundsMin = {0.0f, -2.0f, -16.0f};
    cell0.BoundsMax = {64.0f, 16.0f, 16.0f};
    cell0.Resident = true;

    KiteFoliage::FoliageCellSpeciesGroup gPine0{};
    gPine0.SpeciesId = "PineTrunk";
    gPine0.MaterialPath = pineDesc.MaterialPath;
    gPine0.MeshPaths = pineDesc.MeshPaths;
    for (int i = 0; i < 6; ++i) {
        gPine0.Instances.push_back(MakeTreeInstance(5.0f + static_cast<float>(i) * 10.0f, 0.0f, 0.0f));
    }
    gPine0.VisibilityBitmask.assign(1u, ~0ull);
    cell0.Species.push_back(std::move(gPine0));

    KiteFoliage::FoliageSpatialCell cell1{};
    cell1.CellX = 1;
    cell1.CellZ = 0;
    cell1.CellSizeMeters = 64.0f;
    cell1.BoundsMin = {64.0f, -2.0f, -16.0f};
    cell1.BoundsMax = {128.0f, 16.0f, 16.0f};
    cell1.Resident = true;

    KiteFoliage::FoliageCellSpeciesGroup gPine1{};
    gPine1.SpeciesId = "PineTrunk";
    gPine1.MaterialPath = pineDesc.MaterialPath;
    gPine1.MeshPaths = pineDesc.MeshPaths;
    for (int i = 6; i < 10; ++i) {
        gPine1.Instances.push_back(MakeTreeInstance(5.0f + static_cast<float>(i) * 10.0f, 0.0f, 0.0f));
    }
    gPine1.VisibilityBitmask.assign(1u, ~0ull);
    cell1.Species.push_back(std::move(gPine1));

    KiteFoliage::FoliageCellSpeciesGroup gBush1{};
    gBush1.SpeciesId = "NoPrefabBush";
    gBush1.Instances.push_back(MakeTreeInstance(85.0f, 0.0f, 4.0f));
    gBush1.VisibilityBitmask.assign(1u, ~0ull);
    cell1.Species.push_back(std::move(gBush1));

    vol->Cells = {std::move(cell0), std::move(cell1)};

    scene.PropagateEntityState();
    scene.UpdateWorldTransforms();
    scene.OnRuntimeStart(&physicsScene);

    // Observer at X=5 -> closest 4 trunks are X=5, 15, 25, 35 (X=45 is within 40m radius too -> PoolSaturated!)
    fnUpdatePool(volPtr, 5.0f, 1.0f, 0.0f);
    std::uint32_t activeCount = 0u, eligibleCount = 0u;
    bool saturated = false;
    fnPoolStats(volPtr, &activeCount, &eligibleCount, &saturated);
    ok &= Check(activeCount == 4u && eligibleCount >= 5u && saturated,
                "FoliagePhysicsPool caps active Jolt trunk bodies at MaxActiveTrunkColliders=4 and reports saturation");

    RayCastHit hit{};
    ok &= Check(physicsScene.CastRay({5.0f, 1.5f, -3.0f}, {0.0f, 0.0f, 1.0f}, 6.0f, hit),
                "PhysicsScene::CastRay hits nearby trunk collider at X=5m");
    ok &= Check(!physicsScene.CastRay({95.0f, 1.5f, -3.0f}, {0.0f, 0.0f, 1.0f}, 6.0f, hit),
                "PhysicsScene::CastRay misses out-of-range trunk at X=95m");

    // Move observer to X=95 -> pool recycles colliders around X=95, 85, 75, 65
    fnUpdatePool(volPtr, 95.0f, 1.0f, 0.0f);
    fnPoolStats(volPtr, &activeCount, &eligibleCount, &saturated);
    ok &= Check(activeCount == 4u && eligibleCount >= 5u,
                "Moving observer maintains MaxActiveTrunkColliders=4 around new neighborhood");
    ok &= Check(physicsScene.CastRay({95.0f, 1.5f, -3.0f}, {0.0f, 0.0f, 1.0f}, 6.0f, hit),
                "PhysicsScene::CastRay hits trunk at X=95m after pool recycling");
    ok &= Check(!physicsScene.CastRay({5.0f, 1.5f, -3.0f}, {0.0f, 0.0f, 1.0f}, 6.0f, hit),
                "PhysicsScene::CastRay misses evicted trunk at X=5m after observer moved");

    // M31 NavMesh trunk obstacles
    {
        std::vector<SDK::NavModifierVolumePOD> capturedMods;
        auto captureEmit = [](void* user, const SDK::NavTriangleChunkPOD* chunk) -> bool {
            if (!user || !chunk || !chunk->Modifiers) return false;
            auto* dst = static_cast<std::vector<SDK::NavModifierVolumePOD>*>(user);
            dst->insert(dst->end(), chunk->Modifiers, chunk->Modifiers + chunk->ModifierCount);
            return true;
        };
        const float clipInMin[3]{0.0f, -5.0f, -5.0f};
        const float clipInMax[3]{30.0f, 10.0f, 5.0f}; // X=5, 15, 25 -> 3 trunks
        KiteFoliage::FoliagePhysicsPool::EmitNavMeshTrunkObstacles(*vol, clipInMin, clipInMax, captureEmit, &capturedMods);
        ok &= Check(capturedMods.size() == 3u && capturedMods[0].Shape == 1u && capturedMods[0].AreaId == 0u,
                    "EmitNavMeshTrunkObstacles emits 3 unwalkable cylinder NavModifierVolumes in clip region");

        capturedMods.clear();
        const float clipEmptyMin[3]{500.0f, -5.0f, 500.0f};
        const float clipEmptyMax[3]{520.0f, 10.0f, 520.0f};
        KiteFoliage::FoliagePhysicsPool::EmitNavMeshTrunkObstacles(*vol, clipEmptyMin, clipEmptyMax, captureEmit, &capturedMods);
        ok &= Check(capturedMods.empty(), "EmitNavMeshTrunkObstacles emits nothing outside clip bounds");
    }

    // C35-11: ScriptableEntity::FellFoliageInstance
    {
        Entity probeEnt = scene.CreateEntity("Lumberjack");
        FoliageProbeScript probe;
        probe.SetEntity(probeEnt);

        const FoliageFellResult fellRes = probe.FellFoliageInstance(glm::vec3{95.0f, 0.0f, 0.0f}, 2.5f);
        ok &= Check(fellRes.Felled &&
                        !fellRes.MissingPrefabWarning &&
                        fellRes.SpeciesId == "PineTrunk" &&
                        fellRes.DynamicPrefabPath == "prefabs/FelledPine.kiteasset" &&
                        std::abs(fellRes.WorldPosition.x - 95.0f) < 0.01f,
                    "ScriptableEntity::FellFoliageInstance fells PineTrunk at X=95m and reports prefab path");

        // Instance bitmask cleared & trunk Jolt collider immediately gone
        const auto& cell1After = vol->Cells[1];
        const std::size_t idx = fellRes.InstanceIndex;
        const bool bitCleared = idx < cell1After.Species[0].Instances.size() &&
                                ((cell1After.Species[0].VisibilityBitmask[idx / 64u] >> (idx % 64u)) & 1ull) == 0ull &&
                                (cell1After.Species[0].Instances[idx].DensityAndMaskFlags & 1u) == 0u;
        ok &= Check(bitCleared, "FellFoliageInstance clears VisibilityBitmask and mask flag without cell rebuild");
        ok &= Check(!physicsScene.CastRay({95.0f, 1.5f, -3.0f}, {0.0f, 0.0f, 1.0f}, 6.0f, hit),
                    "FellFoliageInstance immediately releases Jolt trunk collider");

        const FoliageFellResult fellRepeat = probe.FellFoliageInstance(glm::vec3{95.0f, 0.0f, 0.0f}, 2.5f);
        ok &= Check(!fellRepeat.Felled, "Re-felling an already masked instance returns Felled=false");

        const FoliageFellResult fellNoPrefab = probe.FellFoliageInstance(glm::vec3{85.0f, 0.0f, 4.0f}, 2.5f);
        ok &= Check(fellNoPrefab.Felled && fellNoPrefab.MissingPrefabWarning && fellNoPrefab.DynamicPrefabPath.empty(),
                    "Destructible species with empty DynamicFellingPrefabPath flags MissingPrefabWarning gracefully");
    }

    scene.OnRuntimeStop();
    scene.Clear();
    session.Stop();
    foliageRt.Unload();
    return ok;
}

Kite::KiteMeshSource MakeClosedOctahedronMesh(const std::string& name) {
    Kite::KiteMeshSource mesh;
    mesh.Name = name;
    mesh.Vertices = {
        {  1.0f,  0.0f,  0.0f }, { -1.0f,  0.0f,  0.0f },
        {  0.0f,  1.0f,  0.0f }, {  0.0f, -1.0f,  0.0f },
        {  0.0f,  0.0f,  1.0f }, {  0.0f,  0.0f, -1.0f }
    };
    mesh.Normals = mesh.Vertices;
    mesh.UVs.assign(mesh.Vertices.size(), { 0.5f, 0.5f });
    mesh.Indices = {
        0, 2, 4,   4, 2, 1,   1, 2, 5,   5, 2, 0,
        4, 3, 0,   1, 3, 4,   5, 3, 1,   0, 3, 5
    };
    mesh.BoundingSize = { 2.0f, 2.0f, 2.0f };
    mesh.HalfExtent = { 1.0f, 1.0f, 1.0f };
    return mesh;
}

bool HasLintCode(const Kite::AssetLintReport& rep,
                 Kite::CookGraphDiagnosticSeverity sev,
                 std::string_view code) {
    for (const auto& d : rep.Diagnostics) {
        if (d.Severity == sev && d.Code == code) return true;
    }
    return false;
}

bool Test_HeadlessFoliageCookerLinterAndProjectPack() {
    using namespace Kite;
    std::cout << "[Test] HeadlessFoliageCookerLinterAndProjectPack...\n";
    bool ok = true;

    std::error_code ec;
    const std::filesystem::path tmpRoot = std::filesystem::temp_directory_path(ec) / "KiteM35D22CookerTest";
    std::filesystem::remove_all(tmpRoot, ec);
    std::filesystem::create_directories(tmpRoot / "assets/foliage", ec);
    std::filesystem::create_directories(tmpRoot / "assets/meshes", ec);
    std::filesystem::create_directories(tmpRoot / "assets/materials", ec);

    // 1. Write valid .kiteasset mesh & MaterialGraph .kiteasset
    ok &= Check(AssetSerializer::SaveToKiteText(tmpRoot / "assets/meshes/oak.kiteasset", MakeClosedOctahedronMesh("OakLod0")),
                "Save valid manifold .kiteasset mesh");
    {
        MaterialGraphDocument mat = MaterialGraph::Create("OakFoliageMat");
        mat.Identity = 951001ull;
        ok &= Check(MaterialGraph::Save(tmpRoot / "assets/materials/oak.kiteasset", mat),
                    "Save valid MaterialGraph .kiteasset");
    }

    // 2. Write valid 2-cell KTDC FOLI .kitefoliagecells container
    std::vector<KiteFoliage::FoliageSpatialCell> srcCells(2u);
    for (int ci = 0; ci < 2; ++ci) {
        auto& c = srcCells[ci];
        c.CellX = ci;
        c.CellZ = 0;
        c.CellSizeMeters = 64.0f;
        c.BoundsMin = {static_cast<float>(ci) * 64.0f, 0.0f, 0.0f};
        c.BoundsMax = {static_cast<float>(ci + 1) * 64.0f, 16.0f, 64.0f};

        KiteFoliage::FoliageCellSpeciesGroup g{};
        g.SpeciesId = "OakTree";
        g.MaterialPath = "materials/oak.kiteasset";
        g.MeshPaths[0] = "meshes/oak.kiteasset";
        g.LODCount = 1u;
        g.LODDistances = {30.0f, 75.0f, 150.0f, 250.0f};
        g.CullDistance = 250.0f;
        g.ScaleToZeroStart = 200.0f;
        g.DitherTransitionWidth = 8.0f;
        g.SpecHash = 0x123456789ABCDEF0ull;
        g.Instances.push_back(MakeTreeInstance(10.0f + static_cast<float>(ci) * 64.0f, 0.0f, 10.0f));
        g.Instances.push_back(MakeTreeInstance(20.0f + static_cast<float>(ci) * 64.0f, 0.0f, 20.0f));
        g.VisibilityBitmask.assign(1u, ~0ull);
        c.Species.push_back(std::move(g));
    }
    const std::filesystem::path cellsPath = tmpRoot / "assets/foliage/world.kitefoliagecells";
    std::vector<std::uint8_t> ktdcRaw;
    ok &= Check(KiteFoliage::FoliageContainer::SerializeCellsToBytes(srcCells, 64.0f, nullptr, 0ull, ktdcRaw) &&
                    FileSystem::WriteBinaryFileAtomically(cellsPath, ktdcRaw.data(), ktdcRaw.size()),
                "SerializeCellsToBytes & write KTDC FOLI container");

    // Verify direct FoliageCooker parsing & binary summary cook
    {
        const auto rawBytes = FileSystem::ReadBinaryFile(cellsPath);
        ParsedFoliageKtdc parsed{};
        std::string err;
        ok &= Check(FoliageCooker::ParseFoliageKtdc(rawBytes, parsed, &err),
                    ("FoliageCooker::ParseFoliageKtdc succeeds: " + err).c_str());
        ok &= Check(parsed.CellCount == 2u && parsed.TotalInstanceCount == 4u &&
                        !parsed.ReferencedMaterialPaths.empty() && !parsed.ReferencedMeshPaths.empty(),
                    "ParsedFoliageKtdc reports 2 cells, 4 instances, and dependency closure refs");

        const SHA256Digest keyA = FoliageCooker::ComputeFoliageProductKey(
            42ull, "foliage/world.kitefoliagecells", parsed.PayloadHash, SHA256Digest{});
        const SHA256Digest keyB = FoliageCooker::ComputeFoliageProductKey(
            42ull, "foliage/world.kitefoliagecells", parsed.PayloadHash, SHA256Digest{});
        ok &= Check(keyA == keyB, "ComputeFoliageProductKey is deterministic");

        FoliageCookResult cookOut{};
        ok &= Check(FoliageCooker::CookFoliageKtdcBinary(parsed, keyA, cookOut) && cookOut.Success,
                    "FoliageCooker::CookFoliageKtdcBinary succeeds");
        SectionedBinaryReader reader;
        std::span<const uint8_t> secIndx;
        ok &= Check(reader.Parse(cookOut.CookedBytes, "FOLI", nullptr) &&
                        reader.ReadSection("INDX", 1u, secIndx, nullptr) == SectionedBinaryReader::SectionReadStatus::Ok,
                    "Cooked foliage derived blob is valid KTDC FOLI with INDX section");
    }

    // 3. Project + clean .kitefoliage + Scene with passive kite.foliage/FoliageVolume
    const std::filesystem::path projPath = tmpRoot / "FoliageFixture.kiteproj";
    {
        auto project = std::make_shared<Project>();
        auto& cfg = project->GetConfig();
        cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
        cfg.Name = "FoliageFixture";
        cfg.StartScene = "Start.kitescene";
        cfg.AssetDirectory = "assets";
        cfg.DefaultCookProfile = "Development";
        cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
        ProjectSerializer ser(project);
        ok &= Check(ser.Serialize(projPath), "Serialize test .kiteproj");
    }

    {
        FoliageSpeciesAsset validSp{};
        validSp.SpeciesId = "OakTree";
        validSp.Name = "OakTree";
        validSp.MaterialPath = "materials/oak.kiteasset";
        validSp.MeshPaths[0] = "meshes/oak.kiteasset";
        validSp.LODCount = 1u;
        validSp.LODDistances = {30.0f, 75.0f, 150.0f, 250.0f};
        validSp.CullDistance = 250.0f;
        validSp.DensityPerSqM = 0.05f;
        ok &= Check(FoliageSpeciesAsset::Save(tmpRoot / "assets/foliage/oak.kiteasset", validSp),
                    "Save clean FoliageSpecies .kiteasset descriptor");
    }

    {
        const std::string folPayload =
            "Visible=1\nEnableStreaming=1\nStreamInRadius=200.000\nStreamOutRadius=240.000\n"
            "CellSizeMeters=64.000\nTrunkCollisionRadiusMeters=40.000\nDataPath=foliage/world.kitefoliagecells\n";
        std::ostringstream oss;
        oss << "Scene: FoliageCookScene\nEntities:\n"
            << "  - Entity: 1001\n"
            << "    TagComponent:\n      Tag: MainCam\n"
            << "    TransformComponent:\n      Translation: [0, 2, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
            << "    CameraComponent:\n      Primary: true\n"
            << "  - Entity: 1002\n"
            << "    TagComponent:\n      Tag: FoliageVol\n"
            << "    TransformComponent:\n      Translation: [0, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
            << "    " << MakePluginSectionName("kite.foliage/FoliageVolume") << ":\n"
            << "      Schema: 1\n"
            << "      Required: false\n"
            << "      EntityReferences: false\n"
            << "      Payload: " << HexEncode(folPayload) << "\n";
        std::string wErr;
        ok &= Check(FileSystem::WriteTextFileAtomically(tmpRoot / "assets/Start.kitescene", oss.str(), &wErr),
                    "Write Start.kitescene with passive FoliageVolume");
    }

    {
        const AssetLintReport cleanRep = AssetLinter::LintProject(projPath);
        ok &= Check(cleanRep.Passed() &&
                        !HasLintCode(cleanRep, CookGraphDiagnosticSeverity::Error, "F001") &&
                        !HasLintCode(cleanRep, CookGraphDiagnosticSeverity::Error, "F002") &&
                        !HasLintCode(cleanRep, CookGraphDiagnosticSeverity::Warning, "F003") &&
                        !HasLintCode(cleanRep, CookGraphDiagnosticSeverity::Warning, "F004"),
                    ("Clean foliage fixture must pass AssetLinter with zero F001-F004:\n" + cleanRep.FormatText()).c_str());
    }

    // 4. Trigger AssetLinter F001-F004 with invalid species fixtures
    const std::filesystem::path bad1 = tmpRoot / "assets/foliage/bad_f001.kiteasset";
    const std::filesystem::path bad2 = tmpRoot / "assets/foliage/bad_f002.kiteasset";
    const std::filesystem::path bad3 = tmpRoot / "assets/foliage/bad_f003.kiteasset";
    const std::filesystem::path bad4 = tmpRoot / "assets/foliage/bad_f004.kiteasset";
    {
        FoliageSpeciesAsset sp1{};
        sp1.SpeciesId = "Bad1"; sp1.Name = "Bad1";
        sp1.MaterialPath = "materials/missing_mat.kiteasset";
        sp1.MeshPaths[0] = "meshes/missing_mesh.kiteasset";
        FoliageSpeciesAsset::Save(bad1, sp1);

        FoliageSpeciesAsset sp2{};
        sp2.SpeciesId = "Bad2"; sp2.Name = "Bad2";
        sp2.MaterialPath = "materials/oak.kiteasset";
        sp2.MeshPaths[0] = "meshes/oak.kiteasset";
        sp2.LODCount = 2u;
        sp2.LODDistances = {80.0f, 30.0f, 150.0f, 250.0f};
        sp2.CullDistance = -1.0f;
        FoliageSpeciesAsset::Save(bad2, sp2);

        FoliageSpeciesAsset sp3{};
        sp3.SpeciesId = "Bad3"; sp3.Name = "Bad3";
        sp3.MaterialPath = "materials/oak.kiteasset";
        sp3.MeshPaths[0] = "meshes/oak.kiteasset";
        sp3.DensityPerSqM = 4.0f;
        sp3.ShadowPolicy = FoliageSpeciesShadowPolicy::Full;
        sp3.EnableTrunkCollider = true;
        FoliageSpeciesAsset::Save(bad3, sp3);

        FoliageSpeciesAsset sp4{};
        sp4.SpeciesId = "Bad4"; sp4.Name = "Bad4";
        sp4.MaterialPath = "materials/oak.kiteasset";
        sp4.MeshPaths[0] = "meshes/oak.kiteasset";
        sp4.Destructible = true;
        sp4.DynamicFellingPrefabPath = "";
        sp4.LODCount = 3u;
        sp4.LODDistances = {20.0f, 60.0f, 120.0f, 250.0f};
        sp4.ImpostorAlbedoPath = "";
        FoliageSpeciesAsset::Save(bad4, sp4);

        const AssetLintReport badRep = AssetLinter::LintProject(projPath);
        ok &= Check(!badRep.Passed() &&
                        HasLintCode(badRep, CookGraphDiagnosticSeverity::Error, "F001") &&
                        HasLintCode(badRep, CookGraphDiagnosticSeverity::Error, "F002") &&
                        HasLintCode(badRep, CookGraphDiagnosticSeverity::Warning, "F003") &&
                        HasLintCode(badRep, CookGraphDiagnosticSeverity::Warning, "F004"),
                    ("AssetLinter must emit F001-F004 on invalid foliage descriptors:\n" + badRep.FormatText()).c_str());
    }

    std::filesystem::remove(bad1, ec);
    std::filesystem::remove(bad2, ec);
    std::filesystem::remove(bad3, ec);
    std::filesystem::remove(bad4, ec);

    // 5. Headless ProjectCooker::CookProject + Store-Only KTPK v2 + DerivedCache hit verification
    {
        CookSettings cs{};
        cs.ProjectPath = projPath;
        cs.AssetDirectory = tmpRoot / "assets";
        cs.OutputDirectory = tmpRoot / "export";
        cs.CopyExecutables = false;
        cs.IncludeShaders = false;
        cs.PrewarmShaders = false;
        cs.CookPhysicsShapes = false;
        cs.CookNavMeshes = false;
        cs.CookTextures = false;
        cs.EnableDerivedCache = true;
        cs.RunAssetLintPreflight = true;
        cs.VerifyStagedPackageIntegrity = true;
        cs.VerifyStagedRuntimeContent = false;
        cs.ValidatePluginDocument = [](const std::filesystem::path&, std::string&) { return true; };

        const CookResult r1 = ProjectCooker::CookProject(cs);
        ok &= Check(r1.Success && r1.VerifiedPackageIntegrity,
                    ("ProjectCooker::CookProject cold headless cook succeeds: " + r1.ErrorMessage).c_str());

        if (r1.Success) {
            Package pkg;
            std::string pkgErr;
            ok &= Check(pkg.Open(r1.PackagePath, &pkgErr), ("Open cooked KTPK: " + pkgErr).c_str());
            if (pkg.IsOpen()) {
                const PackageEntry* cellsEntry = pkg.GetEntry("foliage/world.kitefoliagecells");
                ok &= Check(cellsEntry != nullptr &&
                                cellsEntry->Compression == static_cast<uint32_t>(PackageCompressionCodec::None),
                            "Cooked KTPK stores .kitefoliagecells uncompressed (store-only for O(1) VFS range streaming)");

                bool foundDerivedFoli = false;
                for (const auto& [pathKey, entry] : pkg.GetEntries()) {
                    (void)entry;
                    if (pathKey.rfind("derived/foliage/foliage_", 0) == 0) {
                        foundDerivedFoli = true;
                        break;
                    }
                }
                ok &= Check(foundDerivedFoli, "Cooked KTPK contains derived/foliage/foliage_*.kitefoliagecells from DerivedCache");
                pkg.Close();
            }
        }

        const CookResult r2 = ProjectCooker::CookProject(cs);
        ok &= Check(r2.Success && r2.DerivedCacheHits >= 1u,
                    "Second ProjectCooker::CookProject hits DerivedCache for foliage container");
    }

    std::filesystem::remove_all(tmpRoot, ec);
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

    bool allPassed = true;
    allPassed &= Test_ProximityPhysicsColliderPoolNavAndFelling();
    allPassed &= Test_HeadlessFoliageCookerLinterAndProjectPack();

    subsystems.ShutdownAll();

    std::cout << (allPassed ? "[PASS] KiteFoliagePhysicsAndInteractionTests\n"
                            : "[FAIL] KiteFoliagePhysicsAndInteractionTests\n");
    return allPassed ? 0 : 1;
}
