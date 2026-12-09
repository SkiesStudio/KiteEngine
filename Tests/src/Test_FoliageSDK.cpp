#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/AssetTypes.hpp>
#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/FoliageSpeciesAsset.hpp>
#include <Kite/GPUIndirectCuller.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Package.hpp>
#include <Kite/PersistentGrassBendMap.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/UnifiedGeometryArena.hpp>

#include <KiteFoliage/FoliageContainer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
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
            std::cerr << "[FAIL] LoadStatic(" << expectedModuleName << ") error: " << err << "\n";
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

    ~LoadedTestDll() {
        Unload();
    }
};

struct MockHelperPlugin {
    static constexpr const char* kPluginId = "kite.test.m35a1helper";
    static constexpr const char* kModuleName = "MockM35A1Helper";
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::ProceduralGeometryService* s_ProcGeo = nullptr;
    inline static const Kite::SDK::AssetIOService* s_AssetIO = nullptr;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_ProcGeo = static_cast<const Kite::SDK::ProceduralGeometryService*>(
            host->get_service(host->user_data, Kite::SDK::ProceduralGeometryServiceId,
                              sizeof(Kite::SDK::ProceduralGeometryService)));
        s_AssetIO = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId,
                              sizeof(Kite::SDK::AssetIOService)));
        return s_ProcGeo != nullptr && s_AssetIO != nullptr;
    }

    static void StopPlugin() noexcept {
        s_ProcGeo = nullptr;
        s_AssetIO = nullptr;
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
            MockHelperPlugin::kPluginId,
            MockHelperPlugin::kModuleName,
            CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(),
            KiteRuntimeHost_ToolchainFingerprint()
        };
        return &desc;
    };
    mod.Start = &MockHelperPlugin::StartPlugin;
    mod.Stop = &MockHelperPlugin::StopPlugin;

    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = MockHelperPlugin::kPluginId;
    req.Expected.ModuleName = MockHelperPlugin::kModuleName;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);
    std::string diag;
    return outPlugin.LoadStatic(req, mod, registry, diag);
}

bool Test_PODLayoutAndSpeciesAsset() {
    using namespace Kite;
    bool ok = true;
    static_assert(sizeof(Kite::SDK::FoliageInstancePOD) == 64u);
    static_assert(sizeof(Kite::ExtensionFoliageInstancePOD) == 64u);
    static_assert(sizeof(Kite::RenderFoliageInstancePOD) == 64u);

    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "kite_m35_foliage_sdk_test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);

    FoliageSpeciesAsset src{};
    src.SpeciesId = "NordicSpruce";
    src.Name = "Nordic Spruce Tree";
    src.LODCount = 3u;
    src.MeshPaths = {"meshes/spruce_lod0.kiteasset", "meshes/spruce_lod1.kiteasset", "meshes/spruce_lod2.kiteasset", ""};
    src.LODDistances = {30.0f, 90.0f, 220.0f, 400.0f};
    src.MaterialPath = "materials/spruce_bark_leaves.kiteasset";
    src.ImpostorAlbedoPath = "impostors/spruce_albedo.kitetex";
    src.ShadowPolicy = FoliageSpeciesShadowPolicy::Full;
    src.MinSpacingMeters = 4.2f;
    src.DensityPerSqM = 0.04f;
    src.MinSlopeDeg = 0.0f;
    src.MaxSlopeDeg = 38.0f;
    src.SplatLayerWeights = {0.9f, 0.4f, 0.0f, 0.0f};
    src.FlowmapWeight = 0.2f;
    src.EnableTrunkCollider = true;
    src.TrunkColliderRadius = 0.42f;
    src.TrunkColliderHeight = 5.5f;
    src.Destructible = true;
    src.DynamicFellingPrefabPath = "prefabs/spruce_log_dynamic.kiteasset";

    const auto filePath = dir / "NordicSpruce.kiteasset";
    ok &= Check(FoliageSpeciesAsset::Save(filePath, src), "Save FoliageSpecies .kiteasset");
    ok &= Check(GetAssetTypeFromPath(filePath) == AssetType::FoliageSpecies,
                "GetAssetTypeFromPath resolves FoliageSpecies .kiteasset as AssetType::FoliageSpecies");

    FoliageSpeciesAsset loaded{};
    ok &= Check(FoliageSpeciesAsset::Load(filePath, loaded), "Load FoliageSpecies .kiteasset");
    ok &= Check(loaded.SpeciesId == src.SpeciesId &&
                loaded.LODCount == 3u &&
                loaded.ShadowPolicy == FoliageSpeciesShadowPolicy::Full &&
                std::abs(loaded.MinSpacingMeters - 4.2f) < 1e-3f &&
                loaded.EnableTrunkCollider &&
                loaded.Destructible &&
                loaded.DynamicFellingPrefabPath == src.DynamicFellingPrefabPath,
                "FoliageSpecies .kiteasset roundtrip preserves all species parameters");
    ok &= Check(loaded.ComputeSpecHash() == src.ComputeSpecHash(),
                "Spec hash is deterministic across save/load roundtrip");

    std::filesystem::remove_all(dir, ec);
    return ok;
}

bool Test_PersistentGrassBendMapScrollAndRecovery() {
    using namespace Kite;
    bool ok = true;

    PersistentGrassBendMap map;
    PersistentGrassBendMapDesc desc{};
    desc.Resolution = 128u;
    desc.CoverageMeters = 64.0f;
    desc.RecoveryRate = 1.5f;
    ok &= Check(map.Init(desc), "PersistentGrassBendMap::Init succeeds");
    ok &= Check(map.GetBackingBytes() == 128ull * 128ull * 4ull,
                "RG16_FLOAT backing byte calculation matches 4 bytes/texel");

    RenderFoliageBendStamp stamp{};
    stamp.Position = glm::vec3(10.0f, 0.0f, 10.0f);
    stamp.Radius = 3.0f;
    stamp.Velocity = glm::vec3(4.0f, 0.0f, 0.0f);
    stamp.Strength = 1.0f;
    const std::array<RenderFoliageBendStamp, 1> stamps{stamp};

    map.Step(glm::vec2(10.0f, 10.0f), 0.016f, stamps, false);
    const glm::vec2 v0 = map.SampleBilinear(11.0f, 10.0f);
    ok &= Check(glm::length(v0) > 0.2f, "Stamp writes grass bend vector inside coverage radius");

    // Scroll camera 8m while stamps are cleared: trail stays inside overlapping window and decays
    map.Step(glm::vec2(18.0f, 10.0f), 0.5f, {}, false);
    const glm::vec2 vAfterScrollAndDecay = map.SampleBilinear(11.0f, 10.0f);
    ok &= Check(glm::length(vAfterScrollAndDecay) > 0.05f &&
                glm::length(vAfterScrollAndDecay) < glm::length(v0),
                "Rolling scroll preserves bend trail and applies exponential spring-back decay");

    for (int i = 0; i < 12; ++i) {
        map.Step(glm::vec2(18.0f, 10.0f), 0.5f, {}, false);
    }
    const glm::vec2 vSettled = map.SampleBilinear(11.0f, 10.0f);
    ok &= Check(glm::length(vSettled) < 1e-3f, "Grass bend decays to rest after extended recovery");
    return ok;
}

bool Test_SDKInstancingGatewayVfsAndTeardown() {
    using namespace Kite;
    bool ok = true;

    const std::filesystem::path prevAssetDir = FileSystem::GetAssetDirectory();
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "kite_m35_foliage_gateway_test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "foliage", ec);
    FileSystem::SetAssetDirectory(dir);

    PluginRuntime::RegistrationRegistry registry;
    PluginServiceSession session(registry);
    std::string bindErr;
    ok &= Check(session.Bind(bindErr), "PluginServiceSession::Bind succeeds");

    Scene scene;

    PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load M35 helper plugin");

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

    LoadedTestDll foliageRt{};
    LoadedTestDll foliageEd{};
    ok &= Check(foliageRt.Load<0>(
                    KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH,
                    "kite.foliage", "FoliageRuntime",
                    Plugin::ModuleKind::Runtime, Plugin::ProductKind::Runtime,
                    KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint(),
                    session, registry),
                "Load FoliageRuntime DLL");
    ok &= Check(foliageEd.Load<1>(
                    KITE_TEST_FOLIAGE_EDITOR_DLL_PATH,
                    "kite.foliage", "FoliageEditor",
                    Plugin::ModuleKind::Runtime, Plugin::ProductKind::Runtime,
                    KiteEditorHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint(),
                    session, registry),
                "Load FoliageEditor DLL");

    const auto* procGeo = MockHelperPlugin::s_ProcGeo;
    const auto* assetIO = MockHelperPlugin::s_AssetIO;
    const std::uint64_t owner = MockHelperPlugin::s_Owner;
    ok &= Check(procGeo && procGeo->UpsertInstancedBatch && procGeo->UpdateInstancedMask &&
                procGeo->DestroyInstancedBatch && procGeo->SetFoliageInteractionStamps,
                "ProceduralGeometryService v1 StructSize exposes M35 instancing endpoints");
    ok &= Check(assetIO != nullptr, "AssetIOService available");
    if (!ok) {
        scene.Clear();
        session.Stop();
        FileSystem::SetAssetDirectory(prevAssetDir);
        return false;
    }

    const std::uint64_t sceneId = scene.GetInstanceId();
    std::array<SDK::FoliageInstancePOD, 4> pods{};
    for (std::uint32_t i = 0; i < 4u; ++i) {
        pods[i].TransformRow0[0] = 1.0f;
        pods[i].TransformRow1[1] = 1.0f;
        pods[i].TransformRow2[2] = 1.0f;
        pods[i].TransformRow0[3] = static_cast<float>(i) * 5.0f;
        pods[i].TransformRow2[3] = 2.0f;
        pods[i].Seed = 100u + i;
        pods[i].GroundColorTintRGBA8 = 0xFF228833u;
        pods[i].ScaleBias = 1.0f;
        pods[i].DensityAndMaskFlags = 0x1u;
    }

    SDK::InstancedBatchDescPOD bDesc{};
    bDesc.StructSize = sizeof(bDesc);
    bDesc.Version = SDK::Version;
    bDesc.SpeciesId = "GrassTuft";
    bDesc.ShadowPolicy = SDK::FoliageShadowPolicy::None;
    bDesc.Visible = 1u;
    bDesc.BoundsMin[0] = 0.0f; bDesc.BoundsMin[1] = 0.0f; bDesc.BoundsMin[2] = 0.0f;
    bDesc.BoundsMax[0] = 64.0f; bDesc.BoundsMax[1] = 10.0f; bDesc.BoundsMax[2] = 64.0f;
    bDesc.CullDistance = 120.0f;
    bDesc.ScaleToZeroStart = 90.0f;
    bDesc.DitherTransitionWidth = 4.0f;
    bDesc.Instances = pods.data();
    bDesc.InstanceCount = 4u;

    std::uint64_t batchId = 0ull;
    ok &= Check(procGeo->UpsertInstancedBatch(procGeo->User, owner, sceneId, 0ull, &bDesc, &batchId) ==
                    SDK::ProceduralGeometryStatus::Ok && batchId != 0ull,
                "UpsertInstancedBatch registers instanced batch");

    const std::uint64_t maskWord = 0b1101ull; // mask index 1
    ok &= Check(procGeo->UpdateInstancedMask(procGeo->User, owner, sceneId, batchId, &maskWord, 1u) ==
                    SDK::ProceduralGeometryStatus::Ok,
                "UpdateInstancedMask updates instance visibility bitmask");

    SDK::FoliageBendStampPOD stampPod{};
    stampPod.StructSize = sizeof(stampPod);
    stampPod.Version = SDK::Version;
    stampPod.Position[0] = 5.0f; stampPod.Position[1] = 0.0f; stampPod.Position[2] = 2.0f;
    stampPod.Radius = 2.5f;
    stampPod.Velocity[0] = 3.0f;
    stampPod.Strength = 1.0f;
    ok &= Check(procGeo->SetFoliageInteractionStamps(procGeo->User, owner, sceneId, &stampPod, 1u) ==
                    SDK::ProceduralGeometryStatus::Ok,
                "SetFoliageInteractionStamps succeeds");

    const RenderWorld world = ExtractRenderWorld(scene);
    ok &= Check(world.InstancedBatches.size() == 1u, "ExtractRenderWorld emits RenderInstancedBatch");
    ok &= Check(world.FoliageBendStamps.size() == 1u, "ExtractRenderWorld emits RenderFoliageBendStamp");
    ok &= Check(world.GrassBendMap.Resolution == 512u, "GrassBendMap configured at 512x512");

    std::vector<GPUInstanceData> packedGpu;
    GPUInstanceStream::BuildInstancedBatchGPUData(world, packedGpu);
    ok &= Check(packedGpu.size() == 3u, "Masked instance excluded leaving 3 visible GPUInstanceData entries");
    for (const auto& inst : packedGpu) {
        ok &= Check((inst.MaterialAndFlags.z & kGPUInstanceFlagCastsShadows) == 0u,
                    "ShadowPolicy::None omits kGPUInstanceFlagCastsShadows");
    }

    auto& telemetry = MemoryTelemetryRegistry::Get();
    const uint32_t domainId = telemetry.RegisterCustomDomain("FoliageInstances", MemoryDomainKind::PhysicalBacking);
    ok &= Check(telemetry.GetDomainStats(domainId).CurrentBytes > 0ull,
                "M24 FoliageInstances domain gauge reports active bytes");

    std::vector<KiteFoliage::FoliageSpatialCell> cells(1);
    cells[0].CellX = 0;
    cells[0].CellZ = 0;
    cells[0].CellSizeMeters = 64.0f;
    cells[0].BoundsMin = {0.0f, 0.0f, 0.0f};
    cells[0].BoundsMax = {64.0f, 12.0f, 64.0f};
    cells[0].Species.resize(1);
    cells[0].Species[0].SpeciesId = "GrassTuft";
    cells[0].Species[0].Instances.assign(pods.begin(), pods.end());
    cells[0].Species[0].VisibilityBitmask = {maskWord};

    std::vector<std::uint8_t> ktdfBytes;
    ok &= Check(KiteFoliage::FoliageContainer::SerializeCellsToBytes(cells, 64.0f, assetIO, owner, ktdfBytes),
                "FoliageContainer serializes KTDC FOLI cells with LZ4");

    const auto packPath = dir / "FoliageTest.kitepak";
    PackageWriter writer;
    ok &= Check(writer.Begin(packPath) &&
                writer.AddData("foliage/test_cells.kitefoliagecells", ktdfBytes.data(), ktdfBytes.size(), 0, 0, false) &&
                writer.Finish(),
                "PackageWriter packs KTDC FOLI into store-only KTPK v2");
    FileSystem::MountPackage(packPath);
    FileSystem::SetStrictPackageMode(true);

    KiteFoliage::FoliageVfsIndex vfsIdx{};
    ok &= Check(KiteFoliage::FoliageContainer::ReadIndexFromVfs(
                    "foliage/test_cells.kitefoliagecells", assetIO, owner, vfsIdx) &&
                vfsIdx.Valid && vfsIdx.Cells.size() == 1u,
                "Strict VFS ReadIndexFromVfs reads KTDC FOLI directory");
    KiteFoliage::FoliageSpatialCell loadedCell{};
    ok &= Check(KiteFoliage::FoliageContainer::LoadCellFromVfs(
                    "foliage/test_cells.kitefoliagecells", vfsIdx, 0u, assetIO, owner, loadedCell) &&
                loadedCell.Species.size() == 1u &&
                loadedCell.Species[0].Instances.size() == 4u &&
                loadedCell.Species[0].VisibilityBitmask.size() == 1u &&
                loadedCell.Species[0].VisibilityBitmask[0] == maskWord,
                "Strict VFS LoadCellFromVfs restores cell instances and bitmask");

    FileSystem::SetStrictPackageMode(false);
    FileSystem::UnmountPackage();

    ok &= Check(procGeo->DestroyInstancedBatch(procGeo->User, owner, sceneId, batchId) ==
                    SDK::ProceduralGeometryStatus::Ok,
                "DestroyInstancedBatch succeeds");

    foliageEd.Unload();
    foliageRt.Unload();
    helperPlugin.Stop();

    ok &= Check(telemetry.GetDomainStats(domainId).CurrentBytes == 0ull,
                "Owner teardown resets M24 FoliageInstances telemetry gauge to 0");

    scene.Clear();
    session.Stop();
    session.SetEditorServices(nullptr, nullptr);
    KiteEditorHost_UnbindV1(&editorServices);
    FileSystem::SetAssetDirectory(prevAssetDir);
    std::filesystem::remove_all(dir, ec);
    return ok;
}

bool Test_GPUBackendFoliageStreamAndBendMap() {
    using namespace Kite;
    using namespace Kite::RHI;
    bool ok = true;

    if (!RHIShaderCompiler::Get().IsInitialized() && !RHIShaderCompiler::Get().Init()) {
        std::cerr << "[FAIL] RHIShaderCompiler::Init failed\n";
        return false;
    }

    const std::array<RHIType, 2> backends{ RHIType::Direct3D12, RHIType::Vulkan };
    for (RHIType b : backends) {
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = b;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = false;

        auto& device = RHIDevice::Get();
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless backend unavailable; skipping live GPU foliage test\n";
            continue;
        }

        {
            PersistentGrassBendMap bendMap;
            PersistentGrassBendMapDesc bDesc{};
            bDesc.Resolution = 128u;
            bDesc.CoverageMeters = 64.0f;
            ok &= Check(bendMap.Init(bDesc), "GPU GrassBendMap init");
            RenderFoliageBendStamp st{};
            st.Position = glm::vec3(0.0f);
            st.Radius = 4.0f;
            st.Velocity = glm::vec3(2.0f, 0.0f, 1.0f);
            st.Strength = 1.0f;
            const std::array<RenderFoliageBendStamp, 1> stamps{st};
            bendMap.Step(glm::vec2(0.0f), 0.016f, stamps, true);
            ok &= Check(bendMap.GetTexture() != nullptr && bendMap.GetTexture()->IsValid() &&
                        bendMap.GetTexture()->GetFormat() == RHITextureFormat::RG16_FLOAT,
                        "GrassBendMap uploads valid RG16_FLOAT GPU texture");

            std::vector<RHIVertex3D> verts(4);
            verts[0].Position = {-0.2f, 0.0f, 0.0f}; verts[0].Normal = {0, 0, 1};
            verts[1].Position = { 0.2f, 0.0f, 0.0f}; verts[1].Normal = {0, 0, 1};
            verts[2].Position = { 0.2f, 1.0f, 0.0f}; verts[2].Normal = {0, 0, 1};
            verts[3].Position = {-0.2f, 1.0f, 0.0f}; verts[3].Normal = {0, 0, 1};
            const std::vector<uint32_t> indices{0u, 1u, 2u, 0u, 2u, 3u};

            RHIMesh bladeMesh;
            ok &= Check(bladeMesh.Init(verts, indices, "FoliageGrassBladeGPU"), "RHIMesh init for grass blade");

            UnifiedGeometryArena arena;
            UnifiedGeometryArenaDesc arenaDesc{};
            arenaDesc.InitialCapacityBytes = 1024u * 1024u;
            ok &= Check(arena.Init(arenaDesc), "UnifiedGeometryArena::Init succeeds");

            GPUInstanceStream stream;
            ok &= Check(stream.Init(GPUInstanceStreamDesc{}), "GPUInstanceStream::Init succeeds");

            RenderWorld world;
            world.Camera.Position = glm::vec3(0.0f, 2.0f, -5.0f);
            RenderInstancedBatch rb{};
            rb.OwnerId = 1u;
            rb.BatchId = 1u;
            rb.ContentRevision = 1u;
            rb.Visible = true;
            rb.ShadowPolicy = RenderFoliageShadowPolicy::Full;
            rb.NativeView = bladeMesh.CaptureView();
            auto instVec = std::make_shared<std::vector<RenderFoliageInstancePOD>>(16);
            for (size_t i = 0; i < instVec->size(); ++i) {
                auto& p = (*instVec)[i];
                p.TransformRow0[0] = 1.0f;
                p.TransformRow1[1] = 1.0f;
                p.TransformRow2[2] = 1.0f;
                p.TransformRow0[3] = static_cast<float>(i % 4u) * 2.0f - 3.0f;
                p.TransformRow2[3] = static_cast<float>(i / 4u) * 2.0f;
                p.Seed = static_cast<uint32_t>(i + 1u);
                p.DensityAndMaskFlags = (i == 0u) ? 0u : 1u;
            }
            rb.Instances = std::move(instVec);
            world.InstancedBatches.push_back(std::move(rb));

            const GPUInstanceStreamSlice slice = stream.BeginUploadSlice(world, &arena);
            ok &= Check(slice.Valid && slice.InstanceCount == 15u,
                        "GPUInstanceStream packs 15 visible foliage instances after mask into space8 slice");

            GPUIndirectCuller culler;
            ok &= Check(culler.Init(GPUIndirectCullerDesc{}), "GPUIndirectCuller::Init succeeds");
            const glm::mat4 viewMat = glm::lookAt(world.Camera.Position, glm::vec3(0.0f, 0.5f, 3.0f), glm::vec3(0, 1, 0));
            const glm::mat4 projMat = glm::perspectiveZO(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 300.0f);
            const GPUCullViewDesc viewDesc = GPUIndirectCuller::BuildCameraCullView(
                viewMat, projMat, 0.1f, 1280u, 720u, LODSelectionPolicy{},
                0u, slice.InstanceCount, 0u, 1024u, 0u, 0u, 1u, 0u);
            ok &= Check(culler.Prepare(slice, arena, std::span<const GPUCullViewDesc>(&viewDesc, 1u)),
                        "GPUIndirectCuller::Prepare accepts instanced foliage slice on GPU backend");

            stream.AbandonSlice(slice, "Test cleanup");
            culler.Shutdown();
            stream.Shutdown();
            arena.Shutdown();
        }

        RHIBindlessRegistry::Get().Shutdown();
        device.Shutdown();
    }

    RHIShaderCompiler::Get().Shutdown();
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    bool runGpu = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--gpu") == 0) runGpu = true;
    }

    Kite::JobSystem::Init(4);
    bool ok = true;
    if (runGpu) {
        ok &= Test_GPUBackendFoliageStreamAndBendMap();
    } else {
        ok &= Test_PODLayoutAndSpeciesAsset();
        ok &= Test_PersistentGrassBendMapScrollAndRecovery();
        ok &= Test_SDKInstancingGatewayVfsAndTeardown();
    }
    Kite::JobSystem::Shutdown();

    if (!ok) {
        std::cerr << "KiteFoliageSDKTests FAILED\n";
        return 1;
    }
    std::cout << "KiteFoliageSDKTests" << (runGpu ? " (--gpu)" : "") << " PASSED\n";
    return 0;
}
