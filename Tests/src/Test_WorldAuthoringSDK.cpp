#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ViewportDebugDrawSettings.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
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

template <class ModuleTraits>
bool LoadMockStaticPlugin(Kite::PluginServiceSession& session,
                          Kite::PluginRuntime::RegistrationRegistry& registry,
                          Kite::PluginRuntime::NativePlugin& outPlugin) {
    Kite::PluginRuntime::StaticModule mod{};
    mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
        static const Kite::PluginRuntime::PluginDescriptor desc{
            sizeof(Kite::PluginRuntime::PluginDescriptor),
            Kite::PluginRuntime::kPluginAbiVersion,
            ModuleTraits::kPluginId,
            ModuleTraits::kModuleId,
            CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(),
            KiteRuntimeHost_ToolchainFingerprint()
        };
        return &desc;
    };
    mod.Start = &ModuleTraits::StartPlugin;
    mod.Stop = &ModuleTraits::StopPlugin;

    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = ModuleTraits::kPluginId;
    req.Expected.ModuleName = ModuleTraits::kModuleId;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);

    std::string diagnostic;
    if (!outPlugin.LoadStatic(req, mod, registry, diagnostic)) {
        std::cerr << "[FAIL] LoadStatic(" << ModuleTraits::kPluginId << "): " << diagnostic << "\n";
        return false;
    }
    return true;
}

struct MockWorldPluginA {
    static constexpr const char* kPluginId = "kite.test.worldA";
    static constexpr const char* kModuleId = "TestWorldARuntime";
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::RuntimeServices* s_Runtime = nullptr;
    inline static const Kite::SDK::ProceduralGeometryService* s_ProcGeo = nullptr;
    inline static const Kite::SDK::AssetIOService* s_AssetIO = nullptr;
    inline static const Kite::SDK::PhysicsService* s_Physics = nullptr;
    inline static const Kite::SDK::NavigationService* s_Nav = nullptr;
    inline static const Kite::SDK::PluginBusService* s_Bus = nullptr;
    inline static const Kite::SDK::WorldQueryService* s_WorldQuery = nullptr;
    inline static const Kite::SDK::EditorViewportToolService* s_ViewportTool = nullptr;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        auto getSvc = [&](std::uint32_t id, std::uint32_t sz) {
            return host->get_service(host->user_data, id, sz);
        };
        s_Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            getSvc(Kite::SDK::RuntimeService, Kite::SDK::kRuntimeServicesV1Size));
        s_ProcGeo = static_cast<const Kite::SDK::ProceduralGeometryService*>(
            getSvc(Kite::SDK::ProceduralGeometryServiceId, sizeof(Kite::SDK::ProceduralGeometryService)));
        s_AssetIO = static_cast<const Kite::SDK::AssetIOService*>(
            getSvc(Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        s_Physics = static_cast<const Kite::SDK::PhysicsService*>(
            getSvc(Kite::SDK::PhysicsServiceId, sizeof(Kite::SDK::PhysicsService)));
        s_Nav = static_cast<const Kite::SDK::NavigationService*>(
            getSvc(Kite::SDK::NavigationServiceId, sizeof(Kite::SDK::NavigationService)));
        s_Bus = static_cast<const Kite::SDK::PluginBusService*>(
            getSvc(Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        s_WorldQuery = static_cast<const Kite::SDK::WorldQueryService*>(
            getSvc(Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));
        s_ViewportTool = static_cast<const Kite::SDK::EditorViewportToolService*>(
            getSvc(Kite::SDK::EditorViewportToolServiceId, sizeof(Kite::SDK::EditorViewportToolService)));
        return s_Runtime && s_ProcGeo && s_AssetIO && s_Physics && s_Nav && s_Bus && s_WorldQuery && s_ViewportTool;
    }

    static void StopPlugin() noexcept {
        s_Owner = 0u;
        s_Runtime = nullptr;
        s_ProcGeo = nullptr;
        s_AssetIO = nullptr;
        s_Physics = nullptr;
        s_Nav = nullptr;
        s_Bus = nullptr;
        s_WorldQuery = nullptr;
        s_ViewportTool = nullptr;
    }
};

struct MockWorldPluginB {
    static constexpr const char* kPluginId = "kite.test.worldB";
    static constexpr const char* kModuleId = "TestWorldBRuntime";
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::PluginBusService* s_Bus = nullptr;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_Bus = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        return s_Bus != nullptr;
    }

    static void StopPlugin() noexcept {
        s_Owner = 0u;
        s_Bus = nullptr;
    }
};

Kite::SDK::ProceduralVertexPOD MakeVertex(float x, float y, float z, float u, float v) {
    Kite::SDK::ProceduralVertexPOD vert{};
    vert.Position[0] = x;
    vert.Position[1] = y;
    vert.Position[2] = z;
    vert.Normal[0] = 0.0f;
    vert.Normal[1] = 1.0f;
    vert.Normal[2] = 0.0f;
    vert.Tangent[0] = 1.0f;
    vert.Tangent[1] = 0.0f;
    vert.Tangent[2] = 0.0f;
    vert.Tangent[3] = 1.0f;
    vert.TexCoord[0] = u;
    vert.TexCoord[1] = v;
    vert.Color[0] = vert.Color[1] = vert.Color[2] = vert.Color[3] = 1.0f;
    return vert;
}

class TestProbeScript final : public Kite::ScriptableEntity {
};

bool Test_ProceduralGeometryServiceAndTeardown(Kite::PluginServiceSession& session,
                                             Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    Kite::PluginRuntime::NativePlugin pluginA;
    ok &= Check(LoadMockStaticPlugin<MockWorldPluginA>(session, registry, pluginA),
                "Load MockWorldPluginA for ProceduralGeometry test");
    if (!ok) return false;

    Kite::Scene scene;
    Kite::Entity ent = scene.CreateEntity("ProcMeshOwner");
    const std::uint64_t sceneId = scene.GetInstanceId();
    const std::uint64_t entUuid = static_cast<std::uint64_t>(ent.GetUUID());
    const auto* pg = MockWorldPluginA::s_ProcGeo;
    const std::uint64_t owner = MockWorldPluginA::s_Owner;

    Kite::SDK::ProceduralMeshProxyDescPOD proxyDesc{};
    proxyDesc.StructSize = sizeof(proxyDesc);
    proxyDesc.Version = Kite::SDK::Version;
    proxyDesc.AttachedEntity = {sceneId, entUuid};
    proxyDesc.Position[1] = 1.0f;
    proxyDesc.RotationWxyz[0] = 1.0f;
    proxyDesc.Scale[0] = proxyDesc.Scale[1] = proxyDesc.Scale[2] = 1.0f;
    proxyDesc.LocalBoundsMin[0] = -2.0f;
    proxyDesc.LocalBoundsMin[2] = -2.0f;
    proxyDesc.LocalBoundsMax[0] = 2.0f;
    proxyDesc.LocalBoundsMax[2] = 2.0f;
    proxyDesc.UseEntityTransform = 0u;
    proxyDesc.Visible = 1u;
    proxyDesc.CastsShadows = 1u;
    proxyDesc.MaterialPath = "materials/TestMat.kiteasset";

    std::uint64_t proxyId = 0u;
    ok &= Check(pg->CreateMeshProxy(pg->User, owner, sceneId, &proxyDesc, &proxyId) ==
                    Kite::SDK::ProceduralGeometryStatus::Ok && proxyId != 0u,
                "CreateMeshProxy must succeed in Edit mode");

    const std::array<Kite::SDK::ProceduralVertexPOD, 4> quadVerts = {
        MakeVertex(-1.0f, 0.0f, -1.0f, 0.0f, 0.0f),
        MakeVertex( 1.0f, 0.0f, -1.0f, 1.0f, 0.0f),
        MakeVertex( 1.0f, 0.0f,  1.0f, 1.0f, 1.0f),
        MakeVertex(-1.0f, 0.0f,  1.0f, 0.0f, 1.0f),
    };
    const std::array<std::uint32_t, 6> quadIndices0 = {0u, 2u, 1u, 0u, 3u, 2u};
    const std::array<std::uint32_t, 3> triIndices1 = {0u, 2u, 1u};

    Kite::SDK::ProceduralMeshLODDescPOD lods[2]{};
    lods[0].StructSize = sizeof(Kite::SDK::ProceduralMeshLODDescPOD);
    lods[0].Version = Kite::SDK::Version;
    lods[0].Vertices = quadVerts.data();
    lods[0].VertexCount = static_cast<std::uint32_t>(quadVerts.size());
    lods[0].Indices = quadIndices0.data();
    lods[0].IndexCount = static_cast<std::uint32_t>(quadIndices0.size());
    lods[0].MaxDistance = 25.0f;

    lods[1] = lods[0];
    lods[1].Indices = triIndices1.data();
    lods[1].IndexCount = static_cast<std::uint32_t>(triIndices1.size());
    lods[1].MaxDistance = 100.0f;

    ok &= Check(pg->SetProxyLODChain(pg->User, owner, sceneId, proxyId, lods, 2u) ==
                    Kite::SDK::ProceduralGeometryStatus::Ok,
                "SetProxyLODChain must accept 2 LOD levels");

    // 4x4 R16_UNORM Texture2DArray (4 layers) + CoW UpdateTextureRegion on slice 2
    std::vector<std::uint16_t> arrPixels(4u * 4u * 4u, 100u);
    Kite::SDK::ProceduralTextureDescPOD texDesc{};
    texDesc.StructSize = sizeof(texDesc);
    texDesc.Version = Kite::SDK::Version;
    texDesc.Width = 4u;
    texDesc.Height = 4u;
    texDesc.ArrayLayers = 4u;
    texDesc.Format = Kite::SDK::ProceduralTextureFormat::R16_UNORM;
    texDesc.IsTextureArray = 1u;
    texDesc.SRGB = 0u;
    texDesc.PixelData = arrPixels.data();
    texDesc.ByteSize = arrPixels.size() * sizeof(std::uint16_t);

    std::uint64_t arrTexId = 0u;
    ok &= Check(pg->UpsertProceduralTexture(pg->User, owner, sceneId, 0u, &texDesc, &arrTexId) ==
                    Kite::SDK::ProceduralGeometryStatus::Ok && arrTexId != 0u,
                "UpsertProceduralTexture must accept R16_UNORM Texture2DArray");

    const std::array<std::uint16_t, 4> patchPixels = {4242u, 4242u, 4242u, 4242u};
    ok &= Check(pg->UpdateTextureRegion(pg->User, owner, sceneId, arrTexId, 2u, 1u, 1u, 2u, 2u,
                                        patchPixels.data(), patchPixels.size() * sizeof(std::uint16_t)) ==
                    Kite::SDK::ProceduralGeometryStatus::Ok,
                "UpdateTextureRegion must update sub-rect on slice 2");

    const char* assetPaths[2] = {"textures/A.kitetex", "textures/B.kitetex"};
    std::uint64_t assetArrId = 0u;
    ok &= Check(pg->CreateTextureArrayFromAssets(pg->User, owner, sceneId, 0u, assetPaths, 2u, true, &assetArrId) ==
                    Kite::SDK::ProceduralGeometryStatus::Ok && assetArrId != 0u,
                "CreateTextureArrayFromAssets must register asset-backed array texture");

    Kite::SDK::ProceduralScalarOverridePOD scalarOv{};
    scalarOv.StructSize = sizeof(scalarOv);
    scalarOv.Version = Kite::SDK::Version;
    scalarOv.Name = "ChunkSliceIndex";
    scalarOv.ComponentCount = 1u;
    scalarOv.Value[0] = 2.0f;

    Kite::SDK::ProceduralTextureBindingPOD texBind{};
    texBind.StructSize = sizeof(texBind);
    texBind.Version = Kite::SDK::Version;
    texBind.SlotName = "SplatWeightArray0";
    texBind.TextureId = arrTexId;

    ok &= Check(pg->SetProxyMaterialAndOverrides(pg->User, owner, sceneId, proxyId,
                                                 "materials/TestTerrain.kiteasset",
                                                 &scalarOv, 1u, &texBind, 1u) ==
                    Kite::SDK::ProceduralGeometryStatus::Ok,
                "SetProxyMaterialAndOverrides must bind scalar and Texture2DArray slot overrides");

    const auto extractedMeshes = scene.ExtractExtensionProceduralMeshes();
    const auto extractedTexs = scene.ExtractExtensionProceduralTextures();
    ok &= Check(extractedMeshes.size() == 1u && extractedMeshes[0].LODCount == 2u &&
                    extractedMeshes[0].EntityHandle == entUuid &&
                    extractedMeshes[0].TextureBindings.size() == 1u &&
                    extractedMeshes[0].TextureBindings[0].SlotName == "SplatWeightArray0",
                "ExtractExtensionProceduralMeshes must return active LOD chain and overrides in Edit mode");
    ok &= Check(extractedTexs.size() == 2u,
                "ExtractExtensionProceduralTextures must expose array textures");

    bool foundUpdatedSlice = false;
    for (const auto& t : extractedTexs) {
        if (t.TextureId == arrTexId && t.Pixels && t.Pixels->size() == 4u * 4u * 4u * sizeof(std::uint16_t)) {
            const auto* words = reinterpret_cast<const std::uint16_t*>(t.Pixels->data());
            // Slice 2 offset = 2 * 16 = 32; texel (x=1, y=1) = 1*4 + 1 = 5 -> index 37
            foundUpdatedSlice = (words[32 + 5] == 4242u && words[0] == 100u);
        }
    }
    ok &= Check(foundUpdatedSlice, "UpdateTextureRegion must preserve slice 0 and write CoW pixels into slice 2");

    pluginA.Stop();
    ok &= Check(scene.ExtractExtensionProceduralMeshes().empty() &&
                    scene.ExtractExtensionProceduralTextures().empty(),
                "StopOwner teardown must clear all owner procedural meshes and textures");
    return ok;
}

bool Test_AssetIOServiceAndSecurity(Kite::PluginServiceSession& session,
                                    Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    Kite::PluginRuntime::NativePlugin pluginA;
    ok &= Check(LoadMockStaticPlugin<MockWorldPluginA>(session, registry, pluginA),
                "Load MockWorldPluginA for AssetIO test");
    if (!ok) return false;

    const auto* io = MockWorldPluginA::s_AssetIO;
    const std::uint64_t owner = MockWorldPluginA::s_Owner;

    // 1. LZ4 compress / decompress roundtrip
    std::vector<std::uint8_t> rawPattern(4096u);
    for (std::size_t i = 0; i < rawPattern.size(); ++i) {
        rawPattern[i] = static_cast<std::uint8_t>((i * 13u) & 0x7Fu);
    }
    std::vector<std::uint8_t> compressed;
    auto vecSink = [](void* u, const void* bytes, std::uint64_t sz) -> bool {
        auto* out = static_cast<std::vector<std::uint8_t>*>(u);
        const auto* p = static_cast<const std::uint8_t*>(bytes);
        if (sz > 0u && !p) return false;
        out->assign(p, p + sz);
        return true;
    };
    ok &= Check(io->CompressLZ4(io->User, owner, rawPattern.data(), rawPattern.size(), vecSink, &compressed) ==
                    Kite::SDK::AssetIOStatus::Ok && !compressed.empty(),
                "AssetIOService::CompressLZ4 must succeed");

    std::vector<std::uint8_t> decompressed;
    ok &= Check(io->DecompressLZ4(io->User, owner, compressed.data(), compressed.size(),
                                  rawPattern.size(), vecSink, &decompressed) ==
                    Kite::SDK::AssetIOStatus::Ok && decompressed == rawPattern,
                "AssetIOService::DecompressLZ4 must round-trip identically");

    // 2. EncodePng16 -> DecodeImage16 bit-exact non-power-of-two 17x9 test
    constexpr std::uint32_t kW = 17u, kH = 9u;
    std::vector<std::uint16_t> heightSrc(kW * kH);
    for (std::uint32_t i = 0; i < kW * kH; ++i) {
        heightSrc[i] = static_cast<std::uint16_t>((i * 427u) & 0xFFFFu);
    }
    heightSrc[0] = 0u;
    heightSrc[1] = 12345u;
    heightSrc[2] = 32768u;
    heightSrc[3] = 65535u;

    std::vector<std::uint8_t> png16Bytes;
    ok &= Check(io->EncodePng16(io->User, owner, kW, kH, 1u, heightSrc.data(), vecSink, &png16Bytes) ==
                    Kite::SDK::AssetIOStatus::Ok && png16Bytes.size() > 8u,
                "AssetIOService::EncodePng16 must emit valid PNG bytes");

    struct Img16Capture {
        std::uint32_t W = 0, H = 0, C = 0;
        std::vector<std::uint16_t> Pixels;
    } decoded;
    auto imgSink = [](void* u, std::uint32_t w, std::uint32_t h, std::uint32_t c,
                      const std::uint16_t* px, std::uint64_t count) -> bool {
        auto* out = static_cast<Img16Capture*>(u);
        out->W = w; out->H = h; out->C = c;
        out->Pixels.assign(px, px + count);
        return true;
    };
    ok &= Check(io->DecodeImage16(io->User, owner, png16Bytes.data(), png16Bytes.size(), 1u, imgSink, &decoded) ==
                    Kite::SDK::AssetIOStatus::Ok &&
                    decoded.W == kW && decoded.H == kH && decoded.C == 1u && decoded.Pixels == heightSrc,
                "AssetIOService::DecodeImage16 must bit-exactly round-trip EncodePng16 output");

    // 3. Project write + path traversal block + VFS binary / byte-range read
    const std::filesystem::path prevAssetDir = Kite::FileSystem::GetAssetDirectory();
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path tempRoot = std::filesystem::temp_directory_path() /
                                           ("KiteM33AssetIOTest_" + std::to_string(stamp));
    std::filesystem::create_directories(tempRoot);
    Kite::FileSystem::SetAssetDirectory(tempRoot);
    struct DirRestore {
        std::filesystem::path Prev;
        std::filesystem::path Temp;
        ~DirRestore() {
            Kite::FileSystem::SetAssetDirectory(Prev);
            std::error_code ec;
            std::filesystem::remove_all(Temp, ec);
        }
    } dirGuard{prevAssetDir, tempRoot};

    ok &= Check(io->WriteProjectBinary(io->User, owner, "../escape.bin", png16Bytes.data(), png16Bytes.size()) ==
                    Kite::SDK::AssetIOStatus::AccessDenied,
                "WriteProjectBinary must reject '..' path traversal");

    const std::array<std::uint8_t, 12> sampleBin = {10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21};
    ok &= Check(io->WriteProjectBinary(io->User, owner, "WorldTest/chunk.ktdc", sampleBin.data(), sampleBin.size()) ==
                    Kite::SDK::AssetIOStatus::Ok,
                "WriteProjectBinary must write relative project binary");

    std::vector<std::uint8_t> readBack;
    ok &= Check(io->ReadVfsBinary(io->User, owner, "WorldTest/chunk.ktdc", vecSink, &readBack) ==
                    Kite::SDK::AssetIOStatus::Ok &&
                    readBack.size() == sampleBin.size() &&
                    std::memcmp(readBack.data(), sampleBin.data(), sampleBin.size()) == 0,
                "ReadVfsBinary must read back written file");

    std::vector<std::uint8_t> readSlice;
    ok &= Check(io->ReadVfsBinaryRange(io->User, owner, "WorldTest/chunk.ktdc", 4u, 5u, vecSink, &readSlice) ==
                    Kite::SDK::AssetIOStatus::Ok &&
                    readSlice == std::vector<std::uint8_t>{14, 15, 16, 17, 18},
                "ReadVfsBinaryRange must return exact sub-range");

    pluginA.Stop();
    return ok;
}

bool Test_PhysicsHeightFieldHolesAndTeardown(Kite::PluginServiceSession& session,
                                            Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    const bool initHere = !Kite::PhysicsEngine::IsInitialized();
    if (initHere) Kite::PhysicsEngine::Init();
    struct PhysInitGuard {
        bool Owned = false;
        ~PhysInitGuard() { if (Owned && Kite::PhysicsEngine::IsInitialized()) Kite::PhysicsEngine::Shutdown(); }
    } physGuard{initHere};

    Kite::PluginRuntime::NativePlugin pluginA;
    ok &= Check(LoadMockStaticPlugin<MockWorldPluginA>(session, registry, pluginA),
                "Load MockWorldPluginA for Physics HeightField test");
    if (!ok) return false;

    Kite::PhysicsSettings pSettings{};
    pSettings.DeterministicSimulation = true;
    Kite::PhysicsScene physicsScene(pSettings);
    Kite::Scene scene;
    scene.OnRuntimeStart(&physicsScene);

    const std::uint64_t sceneId = scene.GetInstanceId();
    const auto* phys = MockWorldPluginA::s_Physics;
    const std::uint64_t owner = MockWorldPluginA::s_Owner;

    constexpr std::uint32_t kSamples = 33u;
    std::vector<float> heights(kSamples * kSamples, 2.0f);
    std::vector<std::uint8_t> holes((kSamples - 1u) * (kSamples - 1u), 0u);
    std::vector<std::uint32_t> surfaceTags = {11u, 22u};

    Kite::SDK::StaticHeightFieldBodyDescPOD hfDesc{};
    hfDesc.StructSize = sizeof(hfDesc);
    hfDesc.Version = Kite::SDK::Version;
    hfDesc.Scale[0] = hfDesc.Scale[1] = hfDesc.Scale[2] = 1.0f;
    hfDesc.SampleCount = kSamples;
    hfDesc.MinHeight = -100.0f;
    hfDesc.MaxHeight = 100.0f;
    hfDesc.ActiveEdgeCosThreshold = 0.9659258f;
    hfDesc.Heights = heights.data();
    hfDesc.HeightSampleCount = static_cast<std::uint32_t>(heights.size());
    hfDesc.SurfaceTagIds = surfaceTags.data();
    hfDesc.SurfaceTagCount = static_cast<std::uint32_t>(surfaceTags.size());
    hfDesc.Friction = 0.6f;

    std::uint64_t hfBodyId = 0u;
    ok &= Check(phys->CreateStaticHeightFieldBody(phys->User, owner, sceneId, &hfDesc, &hfBodyId) ==
                    Kite::SDK::PhysicsStatus::Ok && hfBodyId != 0u,
                "CreateStaticHeightFieldBody must succeed for 33x33 chunk");

    Kite::RayCastHit hit{};
    ok &= Check(physicsScene.CastRay({16.5f, 10.0f, 16.5f}, {0.0f, -1.0f, 0.0f}, 50.0f, hit) &&
                    std::abs(hit.Position.y - 2.0f) < 0.05f,
                "Raycast onto initial 33x33 HeightField must hit y=2.0");

    // Raise central region [8..24, 8..24] to 5.0f via UpdateStaticHeightFieldRegion
    for (std::uint32_t z = 8u; z <= 24u; ++z) {
        for (std::uint32_t x = 8u; x <= 24u; ++x) {
            heights[z * kSamples + x] = 5.0f;
        }
    }
    ok &= Check(phys->UpdateStaticHeightFieldRegion(phys->User, owner, sceneId, hfBodyId, &hfDesc, 8u, 8u, 17u, 17u) ==
                    Kite::SDK::PhysicsStatus::Ok,
                "UpdateStaticHeightFieldRegion must succeed");
    ok &= Check(physicsScene.CastRay({16.5f, 10.0f, 16.5f}, {0.0f, -1.0f, 0.0f}, 50.0f, hit) &&
                    std::abs(hit.Position.y - 5.0f) < 0.05f,
                "Raycast after UpdateStaticHeightFieldRegion must hit updated y=5.0");

    // Hole MeshShape fallback at Position=(100, 0, 0) with quad (16, 16) punched out
    std::vector<float> holeChunkHeights(kSamples * kSamples, 2.0f);
    holes[16u * (kSamples - 1u) + 16u] = 1u;
    Kite::SDK::StaticHeightFieldBodyDescPOD holeDesc = hfDesc;
    holeDesc.Position[0] = 100.0f;
    holeDesc.Heights = holeChunkHeights.data();
    holeDesc.HoleMask = holes.data();
    holeDesc.HoleQuadCount = static_cast<std::uint32_t>(holes.size());

    std::uint64_t holeBodyId = 0u;
    ok &= Check(phys->CreateStaticHeightFieldBody(phys->User, owner, sceneId, &holeDesc, &holeBodyId) ==
                    Kite::SDK::PhysicsStatus::Ok && holeBodyId != 0u,
                "CreateStaticHeightFieldBody with holes must create exact-hole MeshShape fallback");
    ok &= Check(!physicsScene.CastRay({116.5f, 10.0f, 16.5f}, {0.0f, -1.0f, 0.0f}, 50.0f, hit),
                "Raycast through punched HeightField hole quad must miss");
    ok &= Check(physicsScene.CastRay({114.5f, 10.0f, 14.5f}, {0.0f, -1.0f, 0.0f}, 50.0f, hit) &&
                    std::abs(hit.Position.y - 2.0f) < 0.05f,
                "Raycast onto solid neighbor quad of hole chunk must hit y=2.0");

    // StaticMeshBody at (200, 3, 0)
    const float meshVerts[] = {
        -2.0f, 0.0f, -2.0f,
         2.0f, 0.0f, -2.0f,
         2.0f, 0.0f,  2.0f,
        -2.0f, 0.0f,  2.0f
    };
    const std::uint32_t meshIdx[] = {0u, 2u, 1u, 0u, 3u, 2u};
    const std::uint32_t triTags[] = {7u, 7u};
    Kite::SDK::StaticMeshBodyDescPOD meshDesc{};
    meshDesc.StructSize = sizeof(meshDesc);
    meshDesc.Version = Kite::SDK::Version;
    meshDesc.Position[0] = 200.0f;
    meshDesc.Position[1] = 3.0f;
    meshDesc.RotationWxyz[0] = 1.0f;
    meshDesc.VerticesXYZ = meshVerts;
    meshDesc.VertexCount = 4u;
    meshDesc.Indices = meshIdx;
    meshDesc.IndexCount = 6u;
    meshDesc.PerTriangleSurfaceTagIds = triTags;
    meshDesc.TriangleTagCount = 2u;
    meshDesc.ActiveEdgeCosThreshold = 0.9659258f;

    std::uint64_t meshBodyId = 0u;
    ok &= Check(phys->CreateStaticMeshBody(phys->User, owner, sceneId, &meshDesc, &meshBodyId) ==
                    Kite::SDK::PhysicsStatus::Ok && meshBodyId != 0u,
                "CreateStaticMeshBody must succeed");
    ok &= Check(physicsScene.CastRay({200.0f, 10.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 50.0f, hit) &&
                    std::abs(hit.Position.y - 3.0f) < 0.05f,
                "Raycast onto CreateStaticMeshBody must hit y=3.0");

    // Owner unload must clean up all plugin-owned static bodies
    pluginA.Stop();
    ok &= Check(!physicsScene.CastRay({16.5f, 10.0f, 16.5f}, {0.0f, -1.0f, 0.0f}, 50.0f, hit) &&
                    !physicsScene.CastRay({114.5f, 10.0f, 14.5f}, {0.0f, -1.0f, 0.0f}, 50.0f, hit) &&
                    !physicsScene.CastRay({200.0f, 10.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 50.0f, hit),
                "StopOwner teardown must destroy all plugin-owned static HeightField and Mesh bodies");

    scene.OnRuntimeStop();
    return ok;
}

bool Test_NavigationInvalidationAndCustomUndo(Kite::PluginServiceSession& session,
                                              Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    const bool initHere = !Kite::PhysicsEngine::IsInitialized();
    if (initHere) Kite::PhysicsEngine::Init();
    struct PhysInitGuard {
        bool Owned = false;
        ~PhysInitGuard() { if (Owned && Kite::PhysicsEngine::IsInitialized()) Kite::PhysicsEngine::Shutdown(); }
    } physGuard{initHere};

    Kite::PluginRuntime::NativePlugin pluginA;
    ok &= Check(LoadMockStaticPlugin<MockWorldPluginA>(session, registry, pluginA),
                "Load MockWorldPluginA for Navigation invalidation test");
    if (!ok) return false;

    Kite::PhysicsScene physicsScene{};
    Kite::Scene scene;

    Kite::Entity volEnt = scene.CreateEntity("NavVol");
    volEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f, 1.0f, 0.0f});
    auto& vol = volEnt.AddComponent<Kite::NavMeshVolumeComponent>();
    vol.HalfExtents = glm::vec3{16.0f, 6.0f, 16.0f};
    vol.EnableDynamicObstacles = true;

    Kite::Entity floorEnt = scene.CreateEntity("Floor");
    floorEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f, -0.5f, 0.0f});
    floorEnt.AddComponent<Kite::RigidBody3D>().MotionType = Kite::BodyMotionType::Static;
    auto& floorCol = floorEnt.AddComponent<Kite::CollisionShape3D>();
    floorCol.ShapeType = Kite::CollisionShapeType::Box;
    floorCol.HalfExtent = glm::vec3{15.0f, 0.5f, 15.0f};

    scene.PropagateEntityState();
    scene.UpdateWorldTransforms();

    std::string bakeErr;
    ok &= Check(Kite::SceneNavigationBridge::BakeVolumeSync(scene, static_cast<entt::entity>(volEnt), &bakeErr),
                "BakeVolumeSync must succeed prior to dirty-tile invalidation");
    scene.OnRuntimeStart(&physicsScene);

    const float bmin[3] = {-3.0f, -1.0f, -3.0f};
    const float bmax[3] = { 3.0f,  3.0f,  3.0f};
    const auto* nav = MockWorldPluginA::s_Nav;
    ok &= Check(nav->InvalidateWalkableBounds(nav->User, MockWorldPluginA::s_Owner, scene.GetInstanceId(), bmin, bmax) ==
                    Kite::SDK::NavStatus::Ok,
                "NavigationService::InvalidateWalkableBounds must return Ok");
    ok &= Check(vol.HasDirtyBounds, "NavMeshVolumeComponent::HasDirtyBounds must become true");

    for (int step = 0; step < 6 && vol.HasDirtyBounds; ++step) {
        Kite::SceneNavigationBridge::SyncDynamicObstacles(scene, 0.25f);
    }
    ok &= Check(!vol.HasDirtyBounds && vol.DirtyRebuildCount > 0u,
                "Debounced SyncDynamicObstacles must run RebuildDirtyVolumeTiles and clear HasDirtyBounds");

    scene.OnRuntimeStop();

    // Direct SceneTransactionHistory::PushCustomCommand check
    Kite::SceneTransactionHistory history;
    int value = 10;
    ok &= Check(history.PushCustomCommand(
                    "SetValue20",
                    [&] { value = 10; return true; },
                    [&] { value = 20; return true; },
                    256u),
                "PushCustomCommand must succeed");
    value = 20;
    ok &= Check(history.GetRetainedBytes() >= 256u, "GetRetainedBytes must include custom command footprint");
    ok &= Check(history.Undo(scene) && value == 10, "Custom Undo must restore state");
    ok &= Check(history.Redo(scene) && value == 20, "Custom Redo must re-apply state");

    pluginA.Stop();
    return ok;
}

bool Test_PluginBusAndWorldQueryContracts(Kite::PluginServiceSession& session,
                                          Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    Kite::PluginRuntime::NativePlugin pluginA;
    Kite::PluginRuntime::NativePlugin pluginB;
    ok &= Check(LoadMockStaticPlugin<MockWorldPluginA>(session, registry, pluginA) &&
                LoadMockStaticPlugin<MockWorldPluginB>(session, registry, pluginB),
                "Load plugins A and B for PluginBus + WorldQuery test");
    if (!ok) return false;

    const auto* busA = MockWorldPluginA::s_Bus;
    const auto* busB = MockWorldPluginB::s_Bus;
    const auto* wqA = MockWorldPluginA::s_WorldQuery;
    const std::uint64_t ownerA = MockWorldPluginA::s_Owner;
    const std::uint64_t ownerB = MockWorldPluginB::s_Owner;

    Kite::Scene scene;
    const std::uint64_t sceneId = scene.GetInstanceId();
    Kite::Entity splineEnt = scene.CreateEntity("TestSpline");
    Kite::Entity queryEnt = scene.CreateEntity("TestAgent");
    const std::uint64_t splineUuid = static_cast<std::uint64_t>(splineEnt.GetUUID());

    // 1. PluginBus Interface Registry + Pub/Sub Events
    Kite::SDK::Contracts::TerrainSurfaceInterfaceV1 terrainVtable{};
    terrainVtable.StructSize = sizeof(terrainVtable);
    terrainVtable.Version = Kite::SDK::Version;
    terrainVtable.SampleSurface = [](void*, std::uint64_t, float wx, float wz,
                                     Kite::SDK::Contracts::TerrainSurfaceSampleV1* out) -> bool {
        if (!out) return false;
        *out = {};
        out->StructSize = sizeof(*out);
        out->Version = Kite::SDK::Version;
        out->Found = 1u;
        out->Height = 12.5f + 0.1f * wx;
        out->Normal[1] = 1.0f;
        out->DominantSurfaceTagId = 33u;
        out->LayerIndices[0] = 2u;
        out->LayerWeights[0] = 1.0f;
        out->GroundAlbedoRGB[0] = 0.2f;
        out->GroundAlbedoRGB[1] = 0.6f;
        out->GroundAlbedoRGB[2] = 0.15f;
        (void)wz;
        return true;
    };

    Kite::SDK::Contracts::SplineCurveInterfaceV1 splineVtable{};
    splineVtable.StructSize = sizeof(splineVtable);
    splineVtable.Version = Kite::SDK::Version;
    splineVtable.SampleAtDistance = [](void*, std::uint64_t, std::uint64_t entityId, float dist,
                                       Kite::SDK::Contracts::SplineSampleV1* out) -> bool {
        if (!out) return false;
        *out = {};
        out->StructSize = sizeof(*out);
        out->Version = Kite::SDK::Version;
        out->Valid = 1u;
        out->Position[0] = dist;
        out->Position[1] = 3.0f;
        out->Tangent[0] = 1.0f;
        out->Up[1] = 1.0f;
        out->Right[2] = 1.0f;
        out->Distance = dist;
        out->Width = 8.0f;
        out->SurfaceTagId = static_cast<std::uint32_t>(entityId != 0u ? 9u : 0u);
        return true;
    };

    ok &= Check(busA->RegisterPluginInterface(busA->User, ownerA,
                                              Kite::SDK::Contracts::kTerrainSurfaceInterfaceV1,
                                              &terrainVtable, sizeof(terrainVtable)) ==
                    Kite::SDK::PluginBusStatus::Ok,
                "Register kTerrainSurfaceInterfaceV1 must succeed");
    ok &= Check(busA->RegisterPluginInterface(busA->User, ownerA,
                                              Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                                              &splineVtable, sizeof(splineVtable)) ==
                    Kite::SDK::PluginBusStatus::Ok,
                "Register kSplineCurveInterfaceV1 must succeed");

    const auto* queriedTerrain = static_cast<const Kite::SDK::Contracts::TerrainSurfaceInterfaceV1*>(
        busB->QueryPluginInterface(busB->User, ownerB,
                                   Kite::SDK::Contracts::kTerrainSurfaceInterfaceV1,
                                   sizeof(Kite::SDK::Contracts::TerrainSurfaceInterfaceV1)));
    const auto* queriedSpline = static_cast<const Kite::SDK::Contracts::SplineCurveInterfaceV1*>(
        busB->QueryPluginInterface(busB->User, ownerB,
                                   Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                                   sizeof(Kite::SDK::Contracts::SplineCurveInterfaceV1)));
    ok &= Check(queriedTerrain != nullptr && queriedSpline != nullptr,
                "Plugin B must discover Plugin A's WorldPluginContracts interfaces");

    Kite::SDK::Contracts::TerrainSurfaceSampleV1 busSample{};
    ok &= Check(queriedTerrain && queriedTerrain->SampleSurface(queriedTerrain->User, sceneId, 5.0f, 0.0f, &busSample) &&
                    busSample.Found && std::abs(busSample.Height - 13.0f) < 1e-3f &&
                    std::abs(busSample.GroundAlbedoRGB[1] - 0.6f) < 1e-3f &&
                    busSample.DominantSurfaceTagId == 33u,
                "TerrainSurfaceInterfaceV1 sample must populate M35 GroundAlbedoRGB and height");

    Kite::SDK::Contracts::SplineSampleV1 busSpline{};
    ok &= Check(queriedSpline && queriedSpline->SampleAtDistance(queriedSpline->User, sceneId, splineUuid, 14.0f, &busSpline) &&
                    busSpline.Valid && std::abs(busSpline.Position[0] - 14.0f) < 1e-3f && busSpline.SurfaceTagId == 9u,
                "SplineCurveInterfaceV1 sample must return valid spline sample");

    int eventHits = 0;
    std::uint32_t lastMask = 0u;
    struct SubState { int* Hits; std::uint32_t* Mask; } subState{&eventHits, &lastMask};
    std::uint64_t subId = 0u;
    ok &= Check(busB->SubscribePluginEvent(
                    busB->User, ownerB, Kite::SDK::Contracts::kTerrainModifiedEventTopic,
                    [](void* u, std::uint64_t, const char*, const void* bytes, std::uint32_t sz) {
                        auto* s = static_cast<SubState*>(u);
                        if (bytes && sz == sizeof(Kite::SDK::Contracts::TerrainModifiedEventV1)) {
                            const auto* ev = static_cast<const Kite::SDK::Contracts::TerrainModifiedEventV1*>(bytes);
                            ++(*s->Hits);
                            *s->Mask = ev->ModificationMask;
                        }
                    },
                    &subState, &subId) == Kite::SDK::PluginBusStatus::Ok && subId != 0u,
                "SubscribePluginEvent must succeed");

    Kite::SDK::Contracts::TerrainModifiedEventV1 ev{};
    ev.StructSize = sizeof(ev);
    ev.Version = Kite::SDK::Version;
    ev.SceneId = sceneId;
    ev.ModificationMask = 0x5u;
    ok &= Check(busA->PublishPluginEvent(busA->User, ownerA, sceneId,
                                         Kite::SDK::Contracts::kTerrainModifiedEventTopic,
                                         &ev, sizeof(ev)) == Kite::SDK::PluginBusStatus::Ok &&
                    eventHits == 1 && lastMask == 0x5u,
                "PublishPluginEvent must deliver TerrainModifiedEventV1 synchronously to subscriber");

    // 2. WorldQueryService + ScriptableEntity ABI v5 + ViewportDebugDrawSettings
    ok &= Check(wqA->RegisterTerrainSurfaceProvider(
                    wqA->User, ownerA, 1u,
                    [](void*, std::uint64_t, float wx, float, Kite::SDK::WorldTerrainSamplePOD* out) -> bool {
                        *out = {};
                        out->StructSize = sizeof(*out);
                        out->Version = Kite::SDK::Version;
                        out->Valid = 1u;
                        out->Height = 7.25f + wx;
                        out->Normal[1] = 1.0f;
                        out->SurfaceTagId = 55u;
                        return true;
                    },
                    nullptr) == Kite::SDK::WorldQueryStatus::Ok,
                "RegisterTerrainSurfaceProvider must succeed");

    ok &= Check(wqA->RegisterSplineCurveProvider(
                    wqA->User, ownerA, 1u,
                    [](void*, std::uint64_t, std::uint64_t, float dist, Kite::SDK::WorldSplineSamplePOD* out) -> bool {
                        *out = {};
                        out->StructSize = sizeof(*out);
                        out->Version = Kite::SDK::Version;
                        out->Valid = 1u;
                        out->Position[0] = dist;
                        out->Tangent[0] = 1.0f;
                        out->Up[1] = 1.0f;
                        out->Right[2] = 1.0f;
                        out->Distance = dist;
                        out->Width = 6.0f;
                        out->SurfaceTagId = 77u;
                        return true;
                    },
                    [](void*, std::uint64_t, std::uint64_t, const float* pos3, Kite::SDK::WorldSplineSamplePOD* out) -> bool {
                        *out = {};
                        out->StructSize = sizeof(*out);
                        out->Version = Kite::SDK::Version;
                        out->Valid = 1u;
                        out->Position[0] = pos3[0];
                        out->Tangent[0] = 1.0f;
                        out->Up[1] = 1.0f;
                        out->Right[2] = 1.0f;
                        out->Distance = pos3[0];
                        out->Width = 6.0f;
                        out->SurfaceTagId = 77u;
                        return true;
                    },
                    nullptr) == Kite::SDK::WorldQueryStatus::Ok,
                "RegisterSplineCurveProvider must succeed");

    TestProbeScript script;
    script.SetEntity(queryEnt);
    const auto scriptTerrain = script.SampleTerrainSurface(2.0f, 0.0f);
    const auto scriptSplineDist = script.SampleSplineAtDistance(splineEnt, 11.0f);
    const auto scriptSplineClosest = script.ClosestPointOnSpline(splineEnt, glm::vec3(9.5f, 4.0f, 1.0f));
    ok &= Check(scriptTerrain.Valid && std::abs(scriptTerrain.Height - 9.25f) < 1e-3f &&
                    scriptTerrain.SurfaceTagId == 55u,
                "ScriptableEntity::SampleTerrainSurface must return provider sample");
    ok &= Check(scriptSplineDist.Valid && std::abs(scriptSplineDist.Position.x - 11.0f) < 1e-3f &&
                    scriptSplineClosest.Valid && std::abs(scriptSplineClosest.Distance - 9.5f) < 1e-3f,
                "ScriptableEntity spline ABI v5 queries must return provider samples");

    const Kite::ViewportDebugDrawSettings dbg{};
    ok &= Check(!dbg.IsNavChannelEnabled("TerrainChunkBounds") &&
                    !dbg.IsNavChannelEnabled("TerrainLODColors") &&
                    !dbg.IsNavChannelEnabled("TerrainSlopeHeatmap") &&
                    !dbg.IsNavChannelEnabled("SplineFrames"),
                "Terrain and Spline ViewportDebugDrawSettings channels must default to false");

    // 3. Teardown barriers across A & B
    pluginA.Stop();
    ok &= Check(busB->QueryPluginInterface(busB->User, ownerB,
                                           Kite::SDK::Contracts::kTerrainSurfaceInterfaceV1,
                                           sizeof(Kite::SDK::Contracts::TerrainSurfaceInterfaceV1)) == nullptr,
                "StopOwner(A) must revoke PluginBus interfaces");
    ok &= Check(!script.SampleTerrainSurface(2.0f, 0.0f).Valid &&
                    !script.SampleSplineAtDistance(splineEnt, 11.0f).Valid,
                "StopOwner(A) must revoke WorldQuery providers");

    pluginB.Stop();
    ok &= Check(LoadMockStaticPlugin<MockWorldPluginA>(session, registry, pluginA),
                "Reload Plugin A to verify dead Plugin B subscription is removed");
    MockWorldPluginA::s_Bus->PublishPluginEvent(
        MockWorldPluginA::s_Bus->User, MockWorldPluginA::s_Owner, sceneId,
        Kite::SDK::Contracts::kTerrainModifiedEventTopic, &ev, sizeof(ev));
    ok &= Check(eventHits == 1, "StopOwner(B) must remove B's PluginBus event subscription before FreeLibrary");

    pluginA.Stop();
    return ok;
}

bool Test_EditorViewportToolAndUndoBarrier(Kite::PluginServiceSession& session,
                                           Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    Kite::PluginRuntime::NativePlugin pluginA;
    ok &= Check(LoadMockStaticPlugin<MockWorldPluginA>(session, registry, pluginA),
                "Load MockWorldPluginA for EditorViewportTool test");
    if (!ok) return false;

    const auto* vt = MockWorldPluginA::s_ViewportTool;
    const auto* pg = MockWorldPluginA::s_ProcGeo;
    const std::uint64_t owner = MockWorldPluginA::s_Owner;

    Kite::Scene scene;
    const std::uint64_t sceneId = scene.GetInstanceId();
    Kite::Entity ent = scene.CreateEntity("SculptTarget");
    const std::uint64_t entUuid = static_cast<std::uint64_t>(ent.GetUUID());

    // Create procedural mesh quad at y = 4.0f (no PhysicsScene!)
    Kite::SDK::ProceduralMeshProxyDescPOD proxyDesc{};
    proxyDesc.StructSize = sizeof(proxyDesc);
    proxyDesc.Version = Kite::SDK::Version;
    proxyDesc.AttachedEntity = {sceneId, entUuid};
    proxyDesc.Position[1] = 4.0f;
    proxyDesc.RotationWxyz[0] = 1.0f;
    proxyDesc.Scale[0] = proxyDesc.Scale[1] = proxyDesc.Scale[2] = 1.0f;
    proxyDesc.LocalBoundsMin[0] = -5.0f;
    proxyDesc.LocalBoundsMin[2] = -5.0f;
    proxyDesc.LocalBoundsMax[0] = 5.0f;
    proxyDesc.LocalBoundsMax[2] = 5.0f;
    proxyDesc.Visible = 1u;

    std::uint64_t proxyId = 0u;
    ok &= Check(pg->CreateMeshProxy(pg->User, owner, sceneId, &proxyDesc, &proxyId) ==
                    Kite::SDK::ProceduralGeometryStatus::Ok,
                "CreateMeshProxy for Edit-mode raycast fallback must succeed");

    const std::array<Kite::SDK::ProceduralVertexPOD, 4> verts = {
        MakeVertex(-5.0f, 0.0f, -5.0f, 0.0f, 0.0f),
        MakeVertex( 5.0f, 0.0f, -5.0f, 1.0f, 0.0f),
        MakeVertex( 5.0f, 0.0f,  5.0f, 1.0f, 1.0f),
        MakeVertex(-5.0f, 0.0f,  5.0f, 0.0f, 1.0f),
    };
    const std::array<std::uint32_t, 6> indices = {0u, 2u, 1u, 0u, 3u, 2u};
    Kite::SDK::ProceduralMeshLODDescPOD lod0{};
    lod0.StructSize = sizeof(lod0);
    lod0.Version = Kite::SDK::Version;
    lod0.Vertices = verts.data();
    lod0.VertexCount = static_cast<std::uint32_t>(verts.size());
    lod0.Indices = indices.data();
    lod0.IndexCount = static_cast<std::uint32_t>(indices.size());
    lod0.MaxDistance = 200.0f;
    ok &= Check(pg->UpdateMeshProxy(pg->User, owner, sceneId, proxyId, &lod0) ==
                    Kite::SDK::ProceduralGeometryStatus::Ok,
                "UpdateMeshProxy for Edit-mode raycast fallback must succeed");

    const float origin[3] = {1.0f, 10.0f, -1.0f};
    const float dir[3] = {0.0f, -1.0f, 0.0f};
    Kite::SDK::ViewportRayHitPOD hit{};
    ok &= Check(vt->RaycastViewport(vt->User, owner, sceneId, origin, dir, 100.0f, &hit) ==
                    Kite::SDK::EditorViewportToolStatus::Ok &&
                    hit.Hit == 1u && hit.IsProceduralFallback == 1u &&
                    hit.ProxyId == proxyId && hit.EntityUUID == entUuid &&
                    std::abs(hit.Position[1] - 4.0f) < 1e-3f &&
                    std::abs(hit.Distance - 6.0f) < 1e-3f,
                "Edit-mode RaycastViewport without PhysicsScene must hit procedural proxy accurately");

    struct ToolState {
        const Kite::SDK::EditorViewportToolService* Vt = nullptr;
        std::uint64_t Owner = 0u;
        int EventCount = 0;
        int OverlayCount = 0;
        bool Destroyed = false;
    } toolState{vt, owner};

    Kite::SDK::ViewportToolCallbacksPOD toolDesc{};
    toolDesc.StructSize = sizeof(toolDesc);
    toolDesc.Version = Kite::SDK::Version;
    toolDesc.ToolId = "kite.test.worldA/brush";
    toolDesc.DisplayName = "Test Brush";
    toolDesc.User = &toolState;
    toolDesc.IsActive = [](void*, std::uint64_t, std::uint64_t) -> bool { return true; };
    toolDesc.WantsCapture = [](void*, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD* m) -> bool {
        return m && m->LeftDown != 0u;
    };
    toolDesc.OnViewportEvent = [](void* u, std::uint64_t, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD*) -> bool {
        ++static_cast<ToolState*>(u)->EventCount;
        return true;
    };
    toolDesc.OnDrawOverlay = [](void* u, std::uint64_t sId, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD*) {
        auto* ts = static_cast<ToolState*>(u);
        ++ts->OverlayCount;
        const float p[3] = {1.0f, 4.0f, -1.0f};
        const float n[3] = {0.0f, 1.0f, 0.0f};
        const float c[4] = {0.2f, 0.9f, 0.3f, 1.0f};
        ts->Vt->DrawGizmoHandle(ts->Vt->User, ts->Owner, sId, p, 0.5f, c, 0u);
        ts->Vt->DrawBrushDecalRing(ts->Vt->User, ts->Owner, sId, p, n, 1.0f, 2.5f, c);
    };
    toolDesc.DestroyUser = [](void* u) {
        static_cast<ToolState*>(u)->Destroyed = true;
    };

    ok &= Check(vt->RegisterViewportTool(vt->User, owner, &toolDesc) == Kite::SDK::EditorViewportToolStatus::Ok &&
                    vt->SetActiveViewportTool(vt->User, owner, "kite.test.worldA/brush") ==
                    Kite::SDK::EditorViewportToolStatus::Ok,
                "RegisterViewportTool and SetActiveViewportTool must succeed");

    Kite::SDK::ViewportMouseStatePOD mouse{};
    mouse.LeftDown = 1u;
    mouse.Hovered = 1u;
    bool consumed = false;
    ok &= Check(session.QueryViewportToolCapture(sceneId, entUuid, mouse),
                "QueryViewportToolCapture must honor active tool WantsCapture");
    ok &= Check(session.DispatchViewportToolFrame(sceneId, entUuid, mouse, true, &consumed) &&
                    consumed && toolState.EventCount == 1 && toolState.OverlayCount == 1,
                "DispatchViewportToolFrame must invoke OnViewportEvent and OnDrawOverlay");

    std::vector<Kite::PluginViewportOverlayLine> overlayLines;
    session.ExtractViewportToolOverlayLines(sceneId, overlayLines);
    ok &= Check(overlayLines.size() > 30u, "ExtractViewportToolOverlayLines must contain handle + decal ring lines");

    // PushPluginUndoCommand + live Undo/Redo + StopOwner safety barrier
    Kite::SceneTransactionHistory history;
    session.SetSceneTransactionHistory(sceneId, &history);

    struct UndoPayload {
        int HeightValue = 4;
        bool Destroyed = false;
    } undoData;
    int undoCallCount = 0;

    Kite::SDK::PluginUndoCallbacksPOD undoCb{};
    undoCb.StructSize = sizeof(undoCb);
    undoCb.Version = Kite::SDK::Version;
    undoCb.Data = &undoData;
    undoCb.EstimatedBytes = 512u;
    undoCb.Undo = [](void* d) -> bool {
        static_cast<UndoPayload*>(d)->HeightValue = 2;
        return true;
    };
    undoCb.Redo = [](void* d) -> bool {
        static_cast<UndoPayload*>(d)->HeightValue = 9;
        return true;
    };
    undoCb.Destroy = [](void* d) {
        static_cast<UndoPayload*>(d)->Destroyed = true;
    };
    ok &= Check(vt->PushPluginUndoCommand(vt->User, owner, sceneId, "Brush Stroke", &undoCb) ==
                    Kite::SDK::EditorViewportToolStatus::Ok,
                "PushPluginUndoCommand must succeed when SceneTransactionHistory is bound");

    ok &= Check(history.Undo(scene) && undoData.HeightValue == 2, "Undo must run plugin Undo callback");
    ok &= Check(history.Redo(scene) && undoData.HeightValue == 9, "Redo must run plugin Redo callback");

    // Regression: when PushPluginUndoCommand fails (open transaction or suspended recording),
    // host must NOT invoke callbacks->Destroy (caller retains ownership and deletes once).
    {
        struct RejectedPayload {
            int* DestroyCount = nullptr;
            bool DeletedByCaller = false;
        };
        int rejectedDestroyCalls = 0;

        auto makeRejectedCallbacks = [&](RejectedPayload* p) {
            Kite::SDK::PluginUndoCallbacksPOD cb{};
            cb.StructSize = sizeof(cb);
            cb.Version = Kite::SDK::Version;
            cb.Data = p;
            cb.EstimatedBytes = 128u;
            cb.Undo = [](void*) -> bool { return true; };
            cb.Redo = [](void*) -> bool { return true; };
            cb.Destroy = [](void* d) {
                auto* rp = static_cast<RejectedPayload*>(d);
                if (rp && rp->DestroyCount) ++(*rp->DestroyCount);
                delete rp;
            };
            return cb;
        };

        ok &= Check(history.BeginTransaction(scene, "Simulated Open Inspector Tx"),
                    "BeginTransaction must open history transaction");
        auto* pOpen = new RejectedPayload{&rejectedDestroyCalls};
        auto cbOpen = makeRejectedCallbacks(pOpen);
        ok &= Check(vt->PushPluginUndoCommand(vt->User, owner, sceneId, "Rejected During Open Tx", &cbOpen) ==
                        Kite::SDK::EditorViewportToolStatus::NotAvailable,
                    "PushPluginUndoCommand must return NotAvailable when transaction is open");
        ok &= Check(rejectedDestroyCalls == 0,
                    "PushPluginUndoCommand must not call Destroy when returning NotAvailable");
        delete pOpen;
        history.CancelTransaction();

        history.SetRecordingSuspended(true);
        auto* pSuspended = new RejectedPayload{&rejectedDestroyCalls};
        auto cbSuspended = makeRejectedCallbacks(pSuspended);
        ok &= Check(vt->PushPluginUndoCommand(vt->User, owner, sceneId, "Rejected While Suspended", &cbSuspended) ==
                        Kite::SDK::EditorViewportToolStatus::NotAvailable,
                    "PushPluginUndoCommand must return NotAvailable when recording is suspended");
        ok &= Check(rejectedDestroyCalls == 0,
                    "PushPluginUndoCommand must not call Destroy while recording is suspended");
        delete pSuspended;
        history.SetRecordingSuspended(false);
    }

    // Push a second command, then unload plugin BEFORE Undo runs
    Kite::SDK::PluginUndoCallbacksPOD undoCb2 = undoCb;
    struct UnloadedGuardPayload {
        int* Calls;
        bool Destroyed = false;
    } guardPayload{&undoCallCount};
    undoCb2.Data = &guardPayload;
    undoCb2.Undo = [](void* d) -> bool {
        ++(*static_cast<UnloadedGuardPayload*>(d)->Calls);
        return true;
    };
    undoCb2.Redo = [](void* d) -> bool {
        ++(*static_cast<UnloadedGuardPayload*>(d)->Calls);
        return true;
    };
    undoCb2.Destroy = [](void* d) {
        static_cast<UnloadedGuardPayload*>(d)->Destroyed = true;
    };
    ok &= Check(vt->PushPluginUndoCommand(vt->User, owner, sceneId, "Stroke Before Unload", &undoCb2) ==
                    Kite::SDK::EditorViewportToolStatus::Ok,
                "Second PushPluginUndoCommand must succeed");

    pluginA.Stop();
    ok &= Check(toolState.Destroyed && undoData.Destroyed && guardPayload.Destroyed,
                "StopOwner must destroy registered viewport tool and disarm+destroy plugin undo payloads before FreeLibrary");
    ok &= Check(!session.QueryViewportToolCapture(sceneId, entUuid, mouse),
                "Unloaded tool must no longer claim viewport capture");
    session.ExtractViewportToolOverlayLines(sceneId, overlayLines);
    ok &= Check(overlayLines.empty(), "StopOwner must clear owner viewport overlay lines");
    ok &= Check(!history.Undo(scene) && undoCallCount == 0,
                "Undo of a disarmed plugin command after owner unload must fail safely without calling unloaded code");

    session.SetSceneTransactionHistory(sceneId, nullptr);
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
    std::string bindError;
    if (!session.Bind(bindError)) {
        std::cerr << "[FAIL] PluginServiceSession::Bind: " << bindError << "\n";
        subsystems.ShutdownAll();
        return 1;
    }

    bool ok = true;
    ok &= Test_ProceduralGeometryServiceAndTeardown(session, registry);
    ok &= Test_AssetIOServiceAndSecurity(session, registry);
    ok &= Test_PhysicsHeightFieldHolesAndTeardown(session, registry);
    ok &= Test_NavigationInvalidationAndCustomUndo(session, registry);
    ok &= Test_PluginBusAndWorldQueryContracts(session, registry);
    ok &= Test_EditorViewportToolAndUndoBarrier(session, registry);

    session.Stop();
    subsystems.ShutdownAll();

    if (!ok) {
        std::cerr << "KiteWorldAuthoringSDKTests FAILED\n";
        return 1;
    }
    std::cout << "KiteWorldAuthoringSDKTests PASSED\n";
    return 0;
}
