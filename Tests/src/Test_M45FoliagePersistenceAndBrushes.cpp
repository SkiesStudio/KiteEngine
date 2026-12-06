#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/FileSystem.hpp>
#include <Kite/FoliageCooker.hpp>
#include <Kite/FoliageSpeciesAsset.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneTransactionHistory.hpp>

#include <KiteFoliage/FoliageContainer.hpp>
#include <KiteFoliage/FoliageScatterEngine.hpp>
#include <KiteFoliage/NativeFoliage.hpp>
#include <KiteFoliageEditor/FoliageBrushes.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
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
        if (!utf8Path) {
            return false;
        }
        const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
        if (wideLen <= 0) {
            return false;
        }
        std::wstring widePath(static_cast<std::size_t>(wideLen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, widePath.data(), wideLen);

        Handle = LoadLibraryExW(
            widePath.c_str(),
            nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!Handle) {
            return false;
        }

        s_ActiveDesc[Slot] = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
        s_ActiveStart[Slot] = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
        s_ActiveStop[Slot] = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
        if (!s_ActiveDesc[Slot] || !s_ActiveStart[Slot] || !s_ActiveStop[Slot]) {
            return false;
        }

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
        return Plugin.LoadStatic(req, mod, registry, err);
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

struct MockHelperPlugin {
    static constexpr const char* kPluginId = "kite.test.m45helper";
    static constexpr const char* kModuleName = "MockM45Helper";
    inline static const Kite::SDK::AssetIOService* s_AssetIO = nullptr;
    inline static std::uint64_t s_Owner = 0ull;

    static bool Start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_AssetIO = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        return s_AssetIO != nullptr;
    }

    static void Stop() noexcept {
        s_AssetIO = nullptr;
        s_Owner = 0ull;
    }
};

bool LoadMockHelper(Kite::PluginServiceSession& session,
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
    mod.Start = &MockHelperPlugin::Start;
    mod.Stop = &MockHelperPlugin::Stop;
    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = MockHelperPlugin::kPluginId;
    req.Expected.ModuleName = MockHelperPlugin::kModuleName;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);
    std::string err;
    return outPlugin.LoadStatic(req, mod, registry, err);
}

std::string HexEncode(std::string_view input) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(input.size() * 2u);
    for (unsigned char c : input) {
        out.push_back(kHex[(c >> 4u) & 0x0Fu]);
        out.push_back(kHex[c & 0x0Fu]);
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

KiteFoliage::FoliageSpeciesRuntimeDesc MakeRichOakSpecies() {
    KiteFoliage::FoliageSpeciesRuntimeDesc sp{};
    sp.SpeciesId = "OakTree";
    sp.SpeciesAssetPath = "Content/Foliage/OakTree.kitefoliagespecies";
    sp.MaterialPath = "Content/Materials/OakBarkAndLeaves.kitemat";
    sp.MeshPaths = {
        "Content/Meshes/Oak_LOD0.kitemesh",
        "Content/Meshes/Oak_LOD1.kitemesh",
        "Content/Meshes/Oak_LOD2.kitemesh",
        ""
    };
    sp.LODDistances = {30.0f, 90.0f, 180.0f, 260.0f};
    sp.LODCount = 3u;
    sp.ShadowPolicy = Kite::SDK::FoliageShadowPolicy::NearOnly;
    sp.MinSpacingMeters = 2.5f;
    sp.DensityPerSqM = 0.08f;
    sp.MinHeight = -25.0f;
    sp.MaxHeight = 250.0f;
    sp.MinSlopeDeg = 0.0f;
    sp.MaxSlopeDeg = 42.0f;
    sp.SplatLayerWeights = {1.0f, 0.4f, 0.0f, 0.0f, 0.25f, 0.1f, 0.85f, 0.5f};
    sp.FlowmapWeight = 0.2f;
    sp.AlignToNormalBlend = 0.35f;
    sp.MinScale = 0.8f;
    sp.MaxScale = 1.4f;
    sp.CullDistance = 260.0f;
    sp.ScaleToZeroStart = 210.0f;
    sp.DitherTransitionWidth = 10.0f;
    sp.NoiseClumpingScale = 0.12f;
    sp.NoiseClumpingStrength = 0.65f;
    sp.CanopyRadiusMeters = 4.5f;
    sp.ShadeTolerance = 0.8f;
    sp.IsProceduralOnly = false;
    sp.ProceduralRingRadius = 85.0f;
    sp.EnableTrunkCollider = true;
    sp.TrunkColliderRadius = 0.48f;
    sp.TrunkColliderHeight = 5.2f;
    sp.EnableNavObstacle = true;
    sp.Destructible = true;
    sp.DynamicFellingPrefabPath = "Content/Prefabs/FelledOakLog.kiteprefab";
    sp.SpecHash = KiteFoliage::FoliageContainer::ComputeSpeciesSpecHash(sp);
    return sp;
}

std::size_t CountAllActiveInstances(const KiteFoliage::NativeFoliageVolume& vol,
                                    const std::string& speciesFilter = "") {
    std::size_t count = 0u;
    for (const auto& cell : vol.Cells) {
        for (const auto& g : cell.Species) {
            if (!speciesFilter.empty() && g.SpeciesId != speciesFilter) {
                continue;
            }
            for (const auto& inst : g.Instances) {
                if ((inst.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagFelled) == 0u) {
                    ++count;
                }
            }
        }
    }
    return count;
}

bool Test_NativePayloadV2AndSpeciesAsset() {
    bool ok = true;
    KiteFoliage::NativeFoliageVolume src{};
    src.Visible = true;
    src.EnableStreaming = true;
    src.StreamInRadius = 220.0f;
    src.StreamOutRadius = 260.0f;
    src.CellSizeMeters = 48.0f;
    src.MaxActiveTrunkColliders = 384u;
    src.TrunkCollisionRadiusMeters = 52.0f;
    src.DataPath = "Content/Foliage/ForestAlpha.kitefoliage";

    const auto oak = MakeRichOakSpecies();
    KiteFoliage::FoliageSpeciesRuntimeDesc fern{};
    fern.SpeciesId = "ForestFern";
    fern.ParentSpeciesId = "OakTree";
    fern.MinSpacingMeters = 0.8f;
    fern.MinScale = 0.6f;
    fern.MaxScale = 1.1f;
    fern.SplatLayerWeights = {0.9f, 0.0f, 0.0f, 0.0f, 0.0f, 0.7f, 0.0f, 0.15f};
    fern.IsProceduralOnly = true;
    fern.ProceduralRingRadius = 45.0f;
    fern.SpecHash = KiteFoliage::FoliageContainer::ComputeSpeciesSpecHash(fern);

    src.SpeciesPalette = {oak, fern};

    const std::string payload = KiteFoliage::FoliageContainer::SerializeNativeVolumePayloadV2(src);
    Kite::ParsedPassiveFoliageVolume passive{};
    ok &= Check(Kite::FoliageCooker::ParsePassiveFoliageVolumePayload(payload, passive),
                "FoliageCooker parses foliage-native-v2 payload compatibly");
    ok &= Check(passive.DataPath == src.DataPath && passive.EnableStreaming &&
                    std::abs(passive.CellSizeMeters - 48.0f) < 1e-3f,
                "Passive parser reads v2 scalars accurately");

    KiteFoliage::NativeFoliageVolume dst{};
    KiteFoliage::FoliageContainer::ParseNativeVolumePayload(
        dst, payload.data(), static_cast<std::uint32_t>(payload.size()));
    ok &= Check(dst.SpeciesPalette.size() == 2u, "v2 payload restores 2 species");
    if (dst.SpeciesPalette.size() == 2u) {
        const auto& rOak = dst.SpeciesPalette[0];
        const auto& rFern = dst.SpeciesPalette[1];
        ok &= Check(rOak.SpeciesId == "OakTree" && rOak.LODCount == 3u, "OakTree id & LODCount");
        ok &= Check(rOak.MeshPaths[2] == oak.MeshPaths[2] && rOak.MaterialPath == oak.MaterialPath,
                    "OakTree LOD meshes & material path");
        ok &= Check(std::abs(rOak.SplatLayerWeights[6] - 0.85f) < 1e-3f &&
                        std::abs(rOak.SplatLayerWeights[7] - 0.5f) < 1e-3f,
                    "OakTree 8-channel splat weights 4..7 round-trip");
        ok &= Check(rOak.EnableTrunkCollider && rOak.EnableNavObstacle && rOak.Destructible &&
                        rOak.DynamicFellingPrefabPath == oak.DynamicFellingPrefabPath,
                    "OakTree collider, nav obstacle & destructible felling fields retained");
        ok &= Check(std::abs(rOak.NoiseClumpingScale - 0.12f) < 1e-3f &&
                        std::abs(rOak.CanopyRadiusMeters - 4.5f) < 1e-3f,
                    "OakTree clumping & canopy fields retained");
        ok &= Check(rFern.ParentSpeciesId == "OakTree" && rFern.IsProceduralOnly &&
                        std::abs(rFern.ProceduralRingRadius - 45.0f) < 1e-3f,
                    "Fern procedural-only & parent species fields retained");
    }

    // Legacy v1 backward-compat check
    KiteFoliage::NativeFoliageVolume v1Vol{};
    const char* v1Payload = "Visible=0\nCellSizeMeters=32.0\nDataPath=Legacy/Old.kitefoliagecells\n";
    KiteFoliage::FoliageContainer::ParseNativeVolumePayload(
        v1Vol, v1Payload, static_cast<std::uint32_t>(std::strlen(v1Payload)));
    ok &= Check(!v1Vol.Visible && std::abs(v1Vol.CellSizeMeters - 32.0f) < 1e-3f &&
                    v1Vol.DataPath == "Legacy/Old.kitefoliagecells",
                "Legacy v1 payload still parses cleanly");

    // DSL round-trip & deterministic SpecHash
    const std::string dsl = KiteFoliage::FoliageContainer::SerializeSpeciesAssetDSL(oak);
    KiteFoliage::FoliageSpeciesRuntimeDesc parsedOak{};
    ok &= Check(KiteFoliage::FoliageContainer::ParseSpeciesAssetDSL(dsl.data(), dsl.size(), parsedOak),
                "ParseSpeciesAssetDSL parses serialized OakTree");
    ok &= Check(parsedOak.SpeciesId == oak.SpeciesId &&
                    std::abs(parsedOak.SplatLayerWeights[6] - 0.85f) < 1e-3f &&
                    KiteFoliage::FoliageContainer::ComputeSpeciesSpecHash(parsedOak) ==
                        KiteFoliage::FoliageContainer::ComputeSpeciesSpecHash(oak),
                "DSL round-trip produces identical SpecHash");

    // Engine/Asset FoliageSpeciesAsset 8-splat + 4-float backward compatibility
    Kite::FoliageSpeciesAsset engineAsset{};
    engineAsset.SpeciesId = "Pine";
    engineAsset.SplatLayerWeights = {0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f};
    engineAsset.IsProceduralOnly = true;
    engineAsset.ProceduralRingRadius = 72.0f;
    const std::string assetText = Kite::FoliageSpeciesAsset::Serialize(engineAsset);
    Kite::FoliageSpeciesAsset assetBack{};
    ok &= Check(Kite::FoliageSpeciesAsset::Deserialize(assetText, assetBack),
                "Engine FoliageSpeciesAsset 8-splat Deserialize");
    ok &= Check(std::abs(assetBack.SplatLayerWeights[7] - 0.8f) < 1e-3f && assetBack.IsProceduralOnly,
                "Engine FoliageSpeciesAsset preserves channels 4..7 and procedural flags");

    Kite::FoliageSpeciesAsset legacyAsset{};
    const std::string legacy4 = "FoliageSpecies {\n    speciesId: \"OldOak\"\n    splatLayerWeights: [0.80, 0.20, 0.10, 0.00]\n}\n";
    ok &= Check(Kite::FoliageSpeciesAsset::Deserialize(legacy4, legacyAsset) &&
                    std::abs(legacyAsset.SplatLayerWeights[0] - 0.8f) < 1e-3f &&
                    std::abs(legacyAsset.SplatLayerWeights[7]) < 1e-4f,
                "Engine FoliageSpeciesAsset reads legacy 4-float splat weights cleanly");
    return ok;
}

bool Test_KtdcV2AndOverridesSurvival() {
    bool ok = true;
    KiteFoliage::NativeFoliageVolume vol{};
    vol.CellSizeMeters = 32.0f;
    auto oak = MakeRichOakSpecies();
    oak.DensityPerSqM = 0.03f;
    vol.SpeciesPalette = {oak};

    KiteFoliage::ScatterEnvironmentContext env{};
    env.FallbackFlatIfNoTerrain = true;
    KiteFoliage::FoliageSpatialCell baseCell{};
    ok &= Check(KiteFoliage::FoliageScatterEngine::ScatterCellDirect(
                    env, vol.SpeciesPalette, 0, 0, vol.CellSizeMeters, 101u, baseCell),
                "Procedural base scatter produces cell (0,0)");
    ok &= Check(!baseCell.Species.empty() && baseCell.Species[0].Instances.size() >= 4u,
                "Base cell contains >= 4 procedural OakTree instances");
    vol.Cells.push_back(baseCell);

    const std::size_t procBefore = vol.Cells[0].Species[0].Instances.size();
    const auto victimPosX = vol.Cells[0].Species[0].Instances[0].TransformRow0[3];
    const auto victimPosZ = vol.Cells[0].Species[0].Instances[0].TransformRow2[3];
    const std::uint32_t erasedSeed = vol.Cells[0].Species[0].Instances[0].Seed;

    // 1. Erase one procedural instance (records SuppressedKey)
    KiteFoliageEditor::FoliageBrushSettings eraseCfg{};
    eraseCfg.Mode = KiteFoliageEditor::FoliageBrushMode::Erase;
    eraseCfg.RadiusMeters = 0.75f;
    eraseCfg.SpeciesFilterId = "OakTree";
    KiteFoliageEditor::FoliageStrokeDelta eraseDelta{};
    const std::uint32_t erasedCount = KiteFoliageEditor::FoliageBrushes::ApplyStroke(
        vol, eraseCfg, victimPosX, 0.0f, victimPosZ, &eraseDelta);
    ok &= Check(erasedCount >= 1u, "Erase removed targeted procedural instance");

    // 2. SinglePlace one manual instance at distinct position (records ManualAddition)
    KiteFoliageEditor::FoliageBrushSettings placeCfg{};
    placeCfg.Mode = KiteFoliageEditor::FoliageBrushMode::SinglePlace;
    placeCfg.SpeciesFilterId = "OakTree";
    placeCfg.MinSpacingMeters = 0.25f;
    placeCfg.Seed = 7777u;
    const std::uint32_t placed = KiteFoliageEditor::FoliageBrushes::ApplyStroke(
        vol, placeCfg, 3.0f, 0.0f, 3.0f, nullptr);
    ok &= Check(placed == 1u, "SinglePlace adds 1 manual instance");
    ok &= Check(!vol.Overrides.empty() &&
                    !vol.Overrides[0].ManualAdditions.empty() &&
                    !vol.Overrides[0].SuppressedKeys.empty(),
                "Volume Overrides tracks both ManualAdditions and SuppressedKeys");

    // 3. Serialize KTDC v2 (null AssetIO -> uncompressed SPEC/OVRD container)
    std::vector<std::uint8_t> ktdcBytes;
    ok &= Check(KiteFoliage::FoliageContainer::SerializeVolumeToBytes(
                    vol.Cells, vol.CellSizeMeters, vol.SpeciesPalette, vol.Overrides, nullptr, 0ull, ktdcBytes),
                "SerializeVolumeToBytes writes KTDC v2");

    // Verify KiteCooker still parses SPEC/OVRD KTDC cleanly
    Kite::ParsedFoliageKtdc cookerParsed{};
    std::string cookerErr;
    ok &= Check(Kite::FoliageCooker::ParseFoliageKtdc(ktdcBytes, cookerParsed, &cookerErr),
                "FoliageCooker::ParseFoliageKtdc parses v2 KTDC container cleanly");
    ok &= Check(cookerParsed.CellCount == 1u &&
                    cookerParsed.TotalInstanceCount == procBefore - erasedCount + 1u,
                "FoliageCooker sees exact instance total");

    // Verify DeserializeVolumeFromBytes restores palette + overrides + cells
    float outCellSize = 0.0f;
    std::vector<KiteFoliage::FoliageSpatialCell> outCells;
    std::vector<KiteFoliage::FoliageSpeciesRuntimeDesc> outPalette;
    std::vector<KiteFoliage::FoliageCellOverride> outOverrides;
    ok &= Check(KiteFoliage::FoliageContainer::DeserializeVolumeFromBytes(
                    ktdcBytes, nullptr, 0ull, outCellSize, outCells, outPalette, outOverrides),
                "DeserializeVolumeFromBytes restores KTDC v2 SPEC & OVRD");
    ok &= Check(outPalette.size() == 1u && outPalette[0].SpeciesId == "OakTree" &&
                    std::abs(outPalette[0].SplatLayerWeights[6] - 0.85f) < 1e-3f,
                "KTDC v2 SPEC section restores full species palette");
    ok &= Check(outOverrides.size() == 1u &&
                    outOverrides[0].ManualAdditions.size() == 1u &&
                    !outOverrides[0].SuppressedKeys.empty(),
                "KTDC v2 OVRD section restores ManualAdditions & SuppressedKeys");

    // 4. Dirty rescatter preserves ManualAdditions and suppresses erased Seed
    KiteFoliage::FoliageSpatialCell rebuiltCell{};
    ok &= Check(KiteFoliage::FoliageScatterEngine::ScatterCellDirect(
                    env, vol.SpeciesPalette, 0, 0, vol.CellSizeMeters, 101u, rebuiltCell),
                "Re-scatter base cell procedurally");
    const auto* ov = KiteFoliage::FoliageContainer::FindOrCreateOverride(outOverrides, 0, 0, false);
    KiteFoliage::FoliageContainer::MergeProceduralCellWithOverrides(rebuiltCell, ov, vol.SpeciesPalette);

    bool foundSuppressedSeed = false;
    bool foundManual = false;
    for (const auto& inst : rebuiltCell.Species[0].Instances) {
        if (inst.Seed == erasedSeed &&
            (inst.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagManual) == 0u) {
            foundSuppressedSeed = true;
        }
        if ((inst.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagManual) != 0u &&
            std::abs(inst.TransformRow0[3] - 3.0f) < 0.01f &&
            std::abs(inst.TransformRow2[3] - 3.0f) < 0.01f) {
            foundManual = true;
        }
    }
    ok &= Check(!foundSuppressedSeed, "Erased procedural seed stays suppressed after dirty rescatter");
    ok &= Check(foundManual, "Manually placed instance survives dirty rescatter");
    return ok;
}

struct MockWorldSurface {
    float HeightOffset = 0.0f;
};

KiteFoliageEditor::FoliageSurfaceHit QueryMockWorld(void* userData,
                                                    float worldX,
                                                    float,
                                                    float worldZ,
                                                    bool allowTerrain,
                                                    bool allowStaticMesh) {
    const auto* mock = static_cast<const MockWorldSurface*>(userData);
    const float hOff = mock ? mock->HeightOffset : 0.0f;
    KiteFoliageEditor::FoliageSurfaceHit hit{};

    // Static Mesh roof/bridge patch: [6, 12] x [6, 12]
    if (allowStaticMesh && worldX >= 6.0f && worldX <= 12.0f && worldZ >= 6.0f && worldZ <= 12.0f) {
        hit.Valid = true;
        hit.IsMeshSurface = true;
        hit.WorldPos[0] = worldX;
        hit.WorldPos[1] = 6.5f + hOff;
        hit.WorldPos[2] = worldZ;
        // Tilted deck (~14.5 deg slope along +X)
        const float len = std::sqrt(0.25f * 0.25f + 0.968f * 0.968f);
        hit.Normal[0] = 0.25f / len;
        hit.Normal[1] = 0.968f / len;
        hit.Normal[2] = 0.0f;
        hit.SplatWeights.fill(1.0f);
        hit.GroundColorTintRGBA8 = 0xAA88FFFFu;
        return hit;
    }

    if (!allowTerrain) {
        return hit;
    }

    // Terrain hole at [-2, 2] x [-2, 2]
    if (std::abs(worldX) <= 2.0f && std::abs(worldZ) <= 2.0f) {
        hit.Valid = true;
        hit.IsHole = true;
        return hit;
    }

    // Spline exclusion corridor x in [18, 21]
    if (worldX >= 18.0f && worldX <= 21.0f) {
        hit.BlockedBySpline = true;
    }

    hit.Valid = true;
    hit.IsMeshSurface = false;
    hit.WorldPos[0] = worldX;
    hit.WorldPos[1] = 0.35f * worldX + hOff;
    hit.WorldPos[2] = worldZ;

    // Steep cliff for x > 25 (~65 deg > MaxSlopeDeg=42)
    if (worldX > 25.0f) {
        hit.Normal[0] = -0.906f;
        hit.Normal[1] = 0.423f;
        hit.Normal[2] = 0.0f;
    } else {
        const float len = std::sqrt(0.35f * 0.35f + 1.0f);
        hit.Normal[0] = -0.35f / len;
        hit.Normal[1] = 1.0f / len;
        hit.Normal[2] = 0.0f;
    }

    // Splat weights: z < -15 is barren rock (layer 3 only)
    hit.SplatWeights.fill(0.0f);
    if (worldZ < -15.0f) {
        hit.DominantSplatLayer = 3u;
        hit.SplatWeights[3] = 1.0f;
    } else {
        hit.DominantSplatLayer = 0u;
        hit.SplatWeights[0] = 1.0f;
    }
    hit.GroundColorTintRGBA8 = 0x44BB33FFu;
    return hit;
}

bool Test_SurfaceAwareBrushesAndSpatialHash() {
    bool ok = true;
    KiteFoliage::NativeFoliageVolume vol{};
    vol.CellSizeMeters = 64.0f;
    auto oak = MakeRichOakSpecies();
    oak.SplatLayerWeights = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    oak.MinSpacingMeters = 1.6f;
    oak.AlignToNormalBlend = 0.7f;
    oak.MinScale = 0.9f;
    oak.MaxScale = 1.25f;
    oak.MaxSlopeDeg = 42.0f;
    vol.SpeciesPalette = {oak};

    MockWorldSurface world{0.0f};
    KiteFoliageEditor::FoliageBrushContext ctx{};
    ctx.QuerySurface = &QueryMockWorld;
    ctx.UserData = &world;

    KiteFoliageEditor::FoliageBrushSettings brush{};
    brush.Mode = KiteFoliageEditor::FoliageBrushMode::Paint;
    brush.RadiusMeters = 14.0f;
    brush.Density = 1.5f;
    brush.MinSpacingMeters = 1.6f;
    brush.SpeciesFilterId = "OakTree";
    brush.PaintOnTerrain = true;
    brush.PaintOnStaticMeshes = true;
    brush.AlignToSurfaceNormal = true;

    // Paint over hole + terrain + mesh deck (around center (8, 0, 8))
    KiteFoliageEditor::FoliageStrokeDelta d1{};
    brush.StrokeSalt = 1u;
    const std::uint32_t added1 = KiteFoliageEditor::FoliageBrushes::ApplyStrokeEx(
        vol, brush, &ctx, 8.0f, 0.0f, 8.0f, &d1);
    ok &= Check(added1 >= 4u, "Surface-aware Paint places >= 4 instances on terrain + mesh");

    // Repeated dab with incremented StrokeSalt adds more without violating spacing
    KiteFoliageEditor::FoliageStrokeDelta d2{};
    brush.StrokeSalt = 2u;
    const std::uint32_t added2 = KiteFoliageEditor::FoliageBrushes::ApplyStrokeEx(
        vol, brush, &ctx, 8.0f, 0.0f, 8.0f, &d2);
    ok &= Check(added2 > 0u, "StrokeSalt increments allow additive fill up to capacity");

    // Paint over cliff/spline (center (24, 0, 2)) and barren rock splat (center (8, 0, -20))
    KiteFoliageEditor::FoliageBrushSettings cliffBrush = brush;
    cliffBrush.RadiusMeters = 8.0f;
    cliffBrush.StrokeSalt = 3u;
    (void)KiteFoliageEditor::FoliageBrushes::ApplyStrokeEx(vol, cliffBrush, &ctx, 24.0f, 0.0f, 2.0f, nullptr);
    cliffBrush.StrokeSalt = 4u;
    const std::uint32_t wrongSplatCount = KiteFoliageEditor::FoliageBrushes::ApplyStrokeEx(
        vol, cliffBrush, &ctx, 8.0f, 0.0f, -24.0f, nullptr);
    ok &= Check(wrongSplatCount == 0u, "Splat filter blocks all placements on incompatible terrain layer 3");

    // Verify constraints on all placed instances
    std::vector<Kite::SDK::FoliageInstancePOD> allPlaced;
    std::size_t meshCount = 0u;
    std::size_t terrainSlopeCount = 0u;
    for (const auto& cell : vol.Cells) {
        for (const auto& g : cell.Species) {
            for (const auto& inst : g.Instances) {
                const float x = inst.TransformRow0[3];
                const float y = inst.TransformRow1[3];
                const float z = inst.TransformRow2[3];
                ok &= Check(!(std::abs(x) <= 2.0f && std::abs(z) <= 2.0f), "No instance placed inside terrain hole");
                ok &= Check(!(x >= 18.0f && x <= 21.0f), "No instance placed inside spline exclusion corridor");
                ok &= Check(x <= 25.0f, "No instance placed on steep cliff > MaxSlopeDeg");
                ok &= Check(z >= -15.0f, "No instance placed on disallowed splat zone");

                if ((inst.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagMeshSurface) != 0u) {
                    ok &= Check(std::abs(y - 6.5f) < 1e-3f && inst.TransformRow0[1] > 0.05f,
                                "Static mesh instance snaps to roof Y=6.5 and tilts along mesh normal");
                    ++meshCount;
                } else {
                    ok &= Check(std::abs(y - 0.35f * x) < 1e-3f && inst.TransformRow0[1] < -0.05f,
                                "Sloped terrain instance snaps to y=0.35*x and tilts along terrain normal");
                    ++terrainSlopeCount;
                }
                allPlaced.push_back(inst);
            }
        }
    }
    ok &= Check(meshCount > 0u && terrainSlopeCount > 0u,
                "Both static mesh and sloped terrain instances verified");

    // Verify O(1) spatial hash spacing guarantee
    bool spacingOk = true;
    for (std::size_t i = 0; i < allPlaced.size(); ++i) {
        for (std::size_t j = i + 1u; j < allPlaced.size(); ++j) {
            const float dx = allPlaced[i].TransformRow0[3] - allPlaced[j].TransformRow0[3];
            const float dz = allPlaced[i].TransformRow2[3] - allPlaced[j].TransformRow2[3];
            if (std::sqrt(dx * dx + dz * dz) + 1e-3f < 1.6f) {
                spacingOk = false;
            }
        }
    }
    ok &= Check(spacingOk, "O(1) spatial hash prevents any pair closer than MinSpacingMeters");

    // DensityScale: thinning (TargetDensity=0.1f) + synchronized Overrides Undo/Redo
    const std::size_t countPreThin = CountAllActiveInstances(vol);
    const std::size_t manualPreThin = vol.Overrides[0].ManualAdditions.size();
    KiteFoliageEditor::FoliageBrushSettings thinBrush = brush;
    thinBrush.Mode = KiteFoliageEditor::FoliageBrushMode::DensityScale;
    thinBrush.RadiusMeters = 20.0f;
    thinBrush.TargetDensity = 0.08f;
    KiteFoliageEditor::FoliageStrokeDelta thinDelta{};
    const std::uint32_t thinned = KiteFoliageEditor::FoliageBrushes::ApplyStrokeEx(
        vol, thinBrush, &ctx, 8.0f, 0.0f, 8.0f, &thinDelta);
    ok &= Check(thinned > 0u && CountAllActiveInstances(vol) < countPreThin,
                "DensityScale thinning removes excess instances inside brush");
    ok &= Check(thinDelta.ApplyBefore(vol) &&
                    CountAllActiveInstances(vol) == countPreThin &&
                    vol.Overrides[0].ManualAdditions.size() == manualPreThin,
                "DensityScale Undo restores both instances AND Overrides cleanly");
    ok &= Check(thinDelta.ApplyAfter(vol) && CountAllActiveInstances(vol) == countPreThin - thinned,
                "DensityScale Redo re-applies cleanly");
    ok &= Check(thinDelta.ApplyBefore(vol), "Restore pre-thin state");

    // DensityScale legacy ScaleMultiplier mode (TargetDensity < 0)
    const float preScale = vol.Cells[0].Species[0].Instances[0].ScaleBias;
    KiteFoliageEditor::FoliageBrushSettings scaleOnlyBrush = brush;
    scaleOnlyBrush.Mode = KiteFoliageEditor::FoliageBrushMode::DensityScale;
    scaleOnlyBrush.RadiusMeters = 25.0f;
    scaleOnlyBrush.TargetDensity = -1.0f;
    scaleOnlyBrush.ScaleMultiplier = 1.25f;
    KiteFoliageEditor::FoliageStrokeDelta scaleDelta{};
    ok &= Check(KiteFoliageEditor::FoliageBrushes::ApplyStrokeEx(vol, scaleOnlyBrush, &ctx, 8.0f, 0.0f, 8.0f, &scaleDelta) > 0u &&
                    std::abs(vol.Cells[0].Species[0].Instances[0].ScaleBias - preScale * 1.25f) < 1e-3f &&
                    scaleDelta.ApplyBefore(vol),
                "Legacy TargetDensity < 0 ScaleMultiplier mode + Undo works cleanly");

    // ReSeed preserves tilt normal and respects species [MinScale, MaxScale]
    {
        const float preUpX = vol.Cells[0].Species[0].Instances[0].TransformRow0[1];
        const std::uint32_t preSeed = vol.Cells[0].Species[0].Instances[0].Seed;
        KiteFoliageEditor::FoliageBrushSettings rsBrush = brush;
        rsBrush.Mode = KiteFoliageEditor::FoliageBrushMode::ReSeed;
        rsBrush.RadiusMeters = 25.0f;
        rsBrush.Seed = 9999u;
        ok &= Check(KiteFoliageEditor::FoliageBrushes::ApplyStrokeEx(vol, rsBrush, &ctx, 8.0f, 0.0f, 8.0f, nullptr) > 0u,
                    "ReSeed executes across brush");
        const auto& afterInst = vol.Cells[0].Species[0].Instances[0];
        ok &= Check(afterInst.Seed != preSeed &&
                        std::abs(afterInst.TransformRow0[1] / afterInst.ScaleBias - preUpX / preScale) < 0.02f &&
                        afterInst.ScaleBias >= oak.MinScale - 1e-3f &&
                        afterInst.ScaleBias <= oak.MaxScale + 1e-3f,
                    "ReSeed preserves tilted normal and stays within species [MinScale, MaxScale]");
    }

    // Reapply updates surface elevation & filters slope violations
    {
        world.HeightOffset = 2.0f;
        vol.SpeciesPalette[0].MaxSlopeDeg = 16.0f; // Terrain slope ~19.3 deg becomes ineligible, roof ~14.5 deg stays!
        KiteFoliageEditor::FoliageBrushSettings raBrush = brush;
        raBrush.Mode = KiteFoliageEditor::FoliageBrushMode::Reapply;
        raBrush.RadiusMeters = 25.0f;
        KiteFoliageEditor::FoliageStrokeDelta raDelta{};
        ok &= Check(KiteFoliageEditor::FoliageBrushes::ApplyStrokeEx(vol, raBrush, &ctx, 8.0f, 0.0f, 8.0f, &raDelta) > 0u,
                    "Reapply modifies/filters instances");
        bool allRemainingAreRoofAt85 = !vol.Cells[0].Species[0].Instances.empty();
        for (const auto& inst : vol.Cells[0].Species[0].Instances) {
            if ((inst.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagMeshSurface) == 0u ||
                std::abs(inst.TransformRow1[3] - 8.5f) > 1e-2f) {
                allRemainingAreRoofAt85 = false;
            }
        }
        ok &= Check(allRemainingAreRoofAt85, "Reapply removes slope-violating terrain trees and snaps roof Y=8.5");
        ok &= Check(raDelta.ApplyBefore(vol), "Reapply Undo restores original state");
        world.HeightOffset = 0.0f;
        vol.SpeciesPalette[0].MaxSlopeDeg = 42.0f;
    }

    // Lasso polygon paint + erase inside diamond [( -6, 30), (-3, 35), (-6, 40), (-9, 35)]
    {
        ctx.LassoPolygonXZ = {-6.0f, 30.0f, -3.0f, 35.0f, -6.0f, 40.0f, -9.0f, 35.0f};
        ctx.LassoEraseMode = false;
        KiteFoliageEditor::FoliageBrushSettings lassoBrush = brush;
        lassoBrush.Mode = KiteFoliageEditor::FoliageBrushMode::Lasso;
        lassoBrush.MinSpacingMeters = 1.0f;
        lassoBrush.Density = 1.5f;
        const std::uint32_t lassoAdded = KiteFoliageEditor::FoliageBrushes::ApplyLassoStroke(vol, lassoBrush, ctx, nullptr);
        ok &= Check(lassoAdded > 0u, "Lasso paint places instances inside polygon");

        ctx.LassoEraseMode = true;
        KiteFoliageEditor::FoliageStrokeDelta lassoEraseDelta{};
        const std::uint32_t lassoErased = KiteFoliageEditor::FoliageBrushes::ApplyLassoStroke(
            vol, lassoBrush, ctx, &lassoEraseDelta);
        ok &= Check(lassoErased == lassoAdded && lassoEraseDelta.ApplyBefore(vol) && lassoEraseDelta.ApplyAfter(vol),
                    "Lasso erase removes polygon instances cleanly with working Undo/Redo");
    }

    // Select & MoveSelectedInstance across cell boundary (CellX=0 -> CellX=1)
    {
        const auto target = vol.Cells[0].Species[0].Instances[0];
        const float tx = target.TransformRow0[3];
        const float ty = target.TransformRow1[3];
        const float tz = target.TransformRow2[3];
        const float rayOrigin[3]{tx, ty + 10.0f, tz};
        const float rayDir[3]{0.0f, -1.0f, 0.0f};
        KiteFoliageEditor::FoliageSelectedInstance picked{};
        ok &= Check(KiteFoliageEditor::FoliageBrushes::PickNearestInstance(vol, rayOrigin, rayDir, 100.0f, "OakTree", picked) &&
                        picked.Valid && picked.SpeciesId == "OakTree",
                    "PickNearestInstance selects ray-hit instance");

        const float dstPos[3]{72.0f, 4.0f, 10.0f}; // CellX = 1 (>= 64m)
        const float dstNorm[3]{0.0f, 1.0f, 0.0f};
        KiteFoliageEditor::FoliageStrokeDelta moveDelta{};
        const std::int32_t oldCellX = picked.CellX;
        ok &= Check(KiteFoliageEditor::FoliageBrushes::MoveSelectedInstance(
                        vol, picked, dstPos, dstNorm, true, false, &moveDelta) &&
                        picked.CellX == 1 && picked.CellX != oldCellX,
                    "MoveSelectedInstance migrates instance to destination cell (CellX=1)");
        ok &= Check(moveDelta.ApplyBefore(vol), "Move Undo migrates instance back cleanly");
    }

    return ok;
}

bool Test_LiveDllCAbiSmoke() {
    using namespace Kite;
    bool ok = true;
    const auto prevAssetDir = FileSystem::GetAssetDirectory();
    const auto tempRoot = std::filesystem::temp_directory_path() / "kite_m45_wave0_cabi";
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
    std::filesystem::create_directories(tempRoot / "Content" / "Foliage", ec);
    FileSystem::SetAssetDirectory(tempRoot);

    const bool didInitJobs = !JobSystem::IsInitialized();
    if (didInitJobs) {
        JobSystem::Init(2);
    }

    FoliageSpeciesAsset pine{};
    pine.SpeciesId = "SilverPine";
    pine.MaterialPath = "Content/Materials/Pine.kitemat";
    pine.MeshPaths[0] = "Content/Meshes/Pine.kitemesh";
    pine.LODCount = 1u;
    pine.SplatLayerWeights = {0.5f, 0.5f, 0.0f, 0.0f, 0.0f, 0.2f, 0.0f, 0.9f};
    ok &= Check(FoliageSpeciesAsset::Save(tempRoot / "Content" / "Foliage" / "SilverPine.kitefoliagespecies", pine),
                "Save .kitefoliagespecies fixture on disk");

    PluginRuntime::RegistrationRegistry registry;
    PluginServiceSession session(registry);
    std::string bindErr;
    ok &= Check(session.Bind(bindErr), "Bind PluginServiceSession for M45 Wave 0");

    {
        Scene scene;
        SceneTransactionHistory history;
        session.SetSceneTransactionHistory(scene.GetInstanceId(), &history);

        PluginRuntime::NativePlugin helper;
        ok &= Check(LoadMockHelper(session, registry, helper), "Load mock helper plugin for AssetIOService");

        SDK::EditorServices editorServices{};
        editorServices.StructSize = sizeof(editorServices);
        editorServices.Version = SDK::Version;
        editorServices.User = &editorServices;
        editorServices.Context = [](void* u) -> const void* { return u; };
        editorServices.RegisterInspector = [](void*, std::uint64_t, const char*, SDK::InspectorDraw, void*) -> bool {
            return true;
        };
        editorServices.Text = [](void*, const char*) {};
        editorServices.DragFloat = [](void*, const char*, float*, float) -> bool { return false; };
        editorServices.Button = [](void*, const char*) -> bool { return false; };
        KiteEditorHost_BindV1(&editorServices);
        session.SetEditorServices(KiteEditorHost_GetV1(), nullptr);

        LoadedTestDll rtDll;
        ok &= Check(rtDll.Load<0>(
                        KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH,
                        "kite.foliage", "FoliageRuntime",
                        Plugin::ModuleKind::Runtime,
                        Plugin::ProductKind::Runtime,
                        KiteRuntimeHost_SdkFingerprint(),
                        KiteRuntimeHost_ToolchainFingerprint(),
                        session, registry),
                    "Load KiteTestFoliageRuntimeDll");

        LoadedTestDll edDll;
        ok &= Check(edDll.Load<1>(
                        KITE_TEST_FOLIAGE_EDITOR_DLL_PATH,
                        "kite.foliage", "FoliageEditor",
                        Plugin::ModuleKind::Runtime,
                        Plugin::ProductKind::Runtime,
                        KiteEditorHost_SdkFingerprint(),
                        KiteRuntimeHost_ToolchainFingerprint(),
                        session, registry),
                    "Load KiteTestFoliageEditorDll");

        using FnFindVol = void* (*)(std::uint64_t, std::uint64_t) noexcept;
        using FnLoadSp = bool (*)(void*, const char*) noexcept;
        using FnSaveVol = bool (*)(void*, const char*) noexcept;
        using FnMarkDirty = void (*)(void*) noexcept;
        using FnApplyBrush = std::uint32_t (*)(void*, std::uint64_t, std::uint64_t, std::uint8_t,
                                              float, float, float, float, float, float, std::uint32_t, const char*, float) noexcept;
        using FnLastUndo = bool (*)(void*, bool) noexcept;

        auto fnFindVol = rtDll.Resolve<FnFindVol>("kite_foliage_find_volume");
        auto fnLoadSp = rtDll.Resolve<FnLoadSp>("kite_foliage_load_species_asset");
        auto fnSaveVol = rtDll.Resolve<FnSaveVol>("kite_foliage_save_volume_data");
        auto fnMarkDirty = rtDll.Resolve<FnMarkDirty>("kite_foliage_mark_content_dirty");
        auto fnApplyBrush = edDll.Resolve<FnApplyBrush>("kite_foliage_editor_apply_brush");
        auto fnLastUndo = edDll.Resolve<FnLastUndo>("kite_foliage_editor_apply_last_undo");

        ok &= Check(fnFindVol && fnLoadSp && fnSaveVol && fnMarkDirty && fnApplyBrush && fnLastUndo,
                    "Resolve M45 C-ABI runtime + editor exports");

        Entity ent = scene.CreateEntity("TestVol");
        ok &= Check(scene.DeserializeExtension(ent,
                                               MakePluginSectionName("kite.foliage/FoliageVolume"),
                                               MakePluginSectionLines(1u, false, false, "Visible=1\nCellSizeMeters=64.0\n")),
                    "Deserialize kite.foliage/FoliageVolume onto entity");

        void* volPtr = fnFindVol(scene.GetInstanceId(), static_cast<std::uint64_t>(ent.GetUUID()));
        ok &= Check(volPtr != nullptr, "Find live volume via kite_foliage_find_volume");

        if (volPtr) {
            auto* vol = static_cast<KiteFoliage::NativeFoliageVolume*>(volPtr);
            const std::uint64_t rev0 = vol->ContentRevision;
            fnMarkDirty(volPtr);
            ok &= Check(vol->ContentRevision > rev0, "kite_foliage_mark_content_dirty bumps ContentRevision");

            ok &= Check(fnLoadSp(volPtr, "Content/Foliage/SilverPine.kitefoliagespecies") &&
                            vol->SpeciesPalette.size() == 1u &&
                            vol->SpeciesPalette[0].SpeciesId == "SilverPine",
                        "kite_foliage_load_species_asset appends SilverPine to runtime palette");

            const std::uint32_t added = fnApplyBrush(
                volPtr, scene.GetInstanceId(), static_cast<std::uint64_t>(ent.GetUUID()),
                static_cast<std::uint8_t>(KiteFoliageEditor::FoliageBrushMode::Paint),
                12.0f, 0.0f, 12.0f, 8.0f, 1.0f, 1.0f, 42u, "SilverPine", 1.5f);
            ok &= Check(added > 0u, "kite_foliage_editor_apply_brush paints SilverPine instances");
            ok &= Check(fnSaveVol(volPtr, "Content/Foliage/SavedWorld.kitefoliage"),
                        "kite_foliage_save_volume_data persists KTDC v2 to project");

            ok &= Check(fnLastUndo(volPtr, true) && CountAllActiveInstances(*vol, "SilverPine") == 0u,
                        "kite_foliage_editor_apply_last_undo(true) reverts brush stroke");
            ok &= Check(fnLastUndo(volPtr, false) && CountAllActiveInstances(*vol, "SilverPine") == added,
                        "kite_foliage_editor_apply_last_undo(false) redoes brush stroke");
        }

        history.Clear();
        session.SetSceneTransactionHistory(scene.GetInstanceId(), nullptr);
        scene.Clear();
        session.Stop();
        edDll.Unload();
        rtDll.Unload();
        helper.Stop();
        session.SetEditorServices(nullptr, nullptr);
        KiteEditorHost_UnbindV1(&editorServices);
    }
    FileSystem::SetAssetDirectory(prevAssetDir);
    if (didInitJobs) {
        JobSystem::Shutdown();
    }
    std::filesystem::remove_all(tempRoot, ec);
    return ok;
}

} // namespace

int main() {
    bool ok = true;
    ok &= Test_NativePayloadV2AndSpeciesAsset();
    ok &= Test_KtdcV2AndOverridesSurvival();
    ok &= Test_SurfaceAwareBrushesAndSpatialHash();
    ok &= Test_LiveDllCAbiSmoke();
    if (!ok) {
        std::cerr << "[M45] KiteM45FoliagePersistenceAndBrushesTests FAILED\n";
        return 1;
    }
    std::cout << "[M45] KiteM45FoliagePersistenceAndBrushesTests PASSED\n";
    return 0;
}
