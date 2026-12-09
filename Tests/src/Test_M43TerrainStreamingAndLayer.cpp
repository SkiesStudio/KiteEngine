#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/Package.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
#include <KiteTerrain/TerrainHLOD.hpp>
#include <KiteTerrain/TerrainLayerStack.hpp>
#include <KiteTerrain/TerrainMeshBuilder.hpp>
#include <KiteTerrain/TerrainPhysics.hpp>
#include <KiteTerrain/TerrainQuery.hpp>
#include <KiteTerrain/TerrainSplatPool.hpp>
#include <KiteTerrain/TerrainStreamPager.hpp>
#include <KiteTerrain/TerrainWorldGrid.hpp>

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
#include <thread>
#include <unordered_map>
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

struct StrictModePackageGuard {
    ~StrictModePackageGuard() {
        Kite::FileSystem::SetStrictPackageMode(false);
        Kite::FileSystem::UnmountPackage();
    }
};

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
              Kite::Plugin::ModuleKind kind = Kite::Plugin::ModuleKind::Runtime,
              Kite::Plugin::ProductKind product = Kite::Plugin::ProductKind::Runtime,
              const char* toolchainFp = nullptr) {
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
        req.Expected.Kind = kind;
        req.Expected.Product = product;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = expectedSdkFingerprint;
        req.Expected.ToolchainFingerprint = toolchainFp ? toolchainFp : KiteRuntimeHost_ToolchainFingerprint();
        session.Attach(req);

        std::string diag;
        if (!Plugin.LoadStatic(req, mod, registry, diag)) {
            std::cerr << "[FAIL] LoadStatic(" << expectedModuleName << "): " << diag << "\n";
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

struct HelperWave1Plugin {
    static constexpr const char* kPluginId = "kite.test.m43wave1helper";
    static constexpr const char* kModuleName = "M43Wave1Helper";
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::RuntimeServices* s_Runtime = nullptr;
    inline static const Kite::SDK::AssetIOService* s_AssetIO = nullptr;
    inline static const Kite::SDK::WorldQueryService* s_WorldQuery = nullptr;
    inline static const Kite::SDK::PhysicsService* s_Physics = nullptr;
    inline static const Kite::SDK::ProceduralGeometryService* s_ProcGeo = nullptr;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        if (!host || !host->get_service) return false;
        s_Owner = host->owner_id;
        s_Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, Kite::SDK::kRuntimeServicesV1Size));
        s_AssetIO = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        s_WorldQuery = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));
        s_Physics = static_cast<const Kite::SDK::PhysicsService*>(
            host->get_service(host->user_data, Kite::SDK::PhysicsServiceId, sizeof(Kite::SDK::PhysicsService)));
        s_ProcGeo = static_cast<const Kite::SDK::ProceduralGeometryService*>(
            host->get_service(host->user_data, Kite::SDK::ProceduralGeometryServiceId, sizeof(Kite::SDK::ProceduralGeometryService)));
        return s_Runtime != nullptr && s_AssetIO != nullptr && s_WorldQuery != nullptr;
    }

    static void StopPlugin() noexcept {
        s_ProcGeo = nullptr;
        s_Physics = nullptr;
        s_WorldQuery = nullptr;
        s_AssetIO = nullptr;
        s_Runtime = nullptr;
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
            HelperWave1Plugin::kPluginId,
            HelperWave1Plugin::kModuleName,
            CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(),
            KiteRuntimeHost_ToolchainFingerprint()
        };
        return &desc;
    };
    mod.Start = &HelperWave1Plugin::StartPlugin;
    mod.Stop = &HelperWave1Plugin::StopPlugin;

    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = HelperWave1Plugin::kPluginId;
    req.Expected.ModuleName = HelperWave1Plugin::kModuleName;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);

    std::string diag;
    return outPlugin.LoadStatic(req, mod, registry, diag);
}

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

struct CapturedTexture {
    std::uint64_t Id = 0u;
    std::uint32_t Width = 0u;
    std::uint32_t Height = 0u;
    std::uint32_t ArrayLayers = 0u;
    std::vector<std::uint8_t> Bytes;
};

struct CapturedProxy {
    std::uint64_t Id = 0u;
    std::string MaterialPath;
    std::vector<std::uint32_t> Indices;
    std::vector<Kite::SDK::ProceduralVertexPOD> Vertices;
    std::unordered_map<std::string, std::uint64_t> TexOverrides;
    std::unordered_map<std::string, float> ScalarOverrides;
};

struct MockProcGeoCapture {
    Kite::SDK::ProceduralGeometryService Service{};
    std::uint64_t NextTexId = 1u;
    std::uint64_t NextProxyId = 100u;
    std::uint32_t SliceUpdateCount = 0u;
    std::unordered_map<std::uint64_t, CapturedTexture> Textures;
    std::unordered_map<std::uint64_t, CapturedProxy> Proxies;

    MockProcGeoCapture() {
        Service.StructSize = sizeof(Service);
        Service.Version = Kite::SDK::Version;
        Service.User = this;

        Service.CreateMeshProxy = [](void* u, std::uint64_t, std::uint64_t,
                                     const Kite::SDK::ProceduralMeshProxyDescPOD* desc,
                                     std::uint64_t* outId) noexcept -> Kite::SDK::ProceduralGeometryStatus {
            auto* self = static_cast<MockProcGeoCapture*>(u);
            const std::uint64_t id = self->NextProxyId++;
            CapturedProxy p{};
            p.Id = id;
            if (desc && desc->MaterialPath) p.MaterialPath = desc->MaterialPath;
            self->Proxies.emplace(id, std::move(p));
            if (outId) *outId = id;
            return Kite::SDK::ProceduralGeometryStatus::Ok;
        };
        Service.DestroyMeshProxy = [](void* u, std::uint64_t, std::uint64_t, std::uint64_t id) noexcept -> Kite::SDK::ProceduralGeometryStatus {
            static_cast<MockProcGeoCapture*>(u)->Proxies.erase(id);
            return Kite::SDK::ProceduralGeometryStatus::Ok;
        };
        Service.UpdateMeshProxy = [](void* u, std::uint64_t, std::uint64_t, std::uint64_t id,
                                     const Kite::SDK::ProceduralMeshLODDescPOD* lod0) noexcept -> Kite::SDK::ProceduralGeometryStatus {
            auto* self = static_cast<MockProcGeoCapture*>(u);
            if (lod0 && lod0->Vertices && lod0->Indices) {
                auto& p = self->Proxies[id];
                p.Vertices.assign(lod0->Vertices, lod0->Vertices + lod0->VertexCount);
                p.Indices.assign(lod0->Indices, lod0->Indices + lod0->IndexCount);
            }
            return Kite::SDK::ProceduralGeometryStatus::Ok;
        };
        Service.SetProxyLODChain = [](void* u, std::uint64_t, std::uint64_t, std::uint64_t id,
                                      const Kite::SDK::ProceduralMeshLODDescPOD* lods,
                                      std::uint32_t lodCount) noexcept -> Kite::SDK::ProceduralGeometryStatus {
            auto* self = static_cast<MockProcGeoCapture*>(u);
            if (lods && lodCount > 0u && lods[0].Vertices && lods[0].Indices) {
                auto& p = self->Proxies[id];
                p.Vertices.assign(lods[0].Vertices, lods[0].Vertices + lods[0].VertexCount);
                p.Indices.assign(lods[0].Indices, lods[0].Indices + lods[0].IndexCount);
            }
            return Kite::SDK::ProceduralGeometryStatus::Ok;
        };
        Service.SetProxyTransformAndBounds = [](void*, std::uint64_t, std::uint64_t, std::uint64_t,
                                                const float[3], const float[4], const float[3],
                                                const float[3], const float[3], bool) noexcept -> Kite::SDK::ProceduralGeometryStatus {
            return Kite::SDK::ProceduralGeometryStatus::Ok;
        };
        Service.SetProxyMaterialAndOverrides = [](void* u, std::uint64_t, std::uint64_t, std::uint64_t id,
                                                  const char* matPath,
                                                  const Kite::SDK::ProceduralScalarOverridePOD* scl, std::uint32_t sclCount,
                                                  const Kite::SDK::ProceduralTextureBindingPOD* tex, std::uint32_t texCount) noexcept -> Kite::SDK::ProceduralGeometryStatus {
            auto* self = static_cast<MockProcGeoCapture*>(u);
            auto& p = self->Proxies[id];
            if (matPath) p.MaterialPath = matPath;
            if (scl) {
                for (std::uint32_t i = 0u; i < sclCount; ++i) {
                    if (scl[i].Name) p.ScalarOverrides[scl[i].Name] = scl[i].Value[0];
                }
            }
            if (tex) {
                for (std::uint32_t i = 0u; i < texCount; ++i) {
                    if (tex[i].SlotName) p.TexOverrides[tex[i].SlotName] = tex[i].TextureId;
                }
            }
            return Kite::SDK::ProceduralGeometryStatus::Ok;
        };
        Service.UpsertProceduralTexture = [](void* u, std::uint64_t, std::uint64_t,
                                             std::uint64_t existingId,
                                             const Kite::SDK::ProceduralTextureDescPOD* desc,
                                             std::uint64_t* outId) noexcept -> Kite::SDK::ProceduralGeometryStatus {
            auto* self = static_cast<MockProcGeoCapture*>(u);
            if (!desc || !desc->PixelData || desc->ByteSize == 0u || desc->ArrayLayers > 2048u) {
                return Kite::SDK::ProceduralGeometryStatus::InvalidArgument;
            }
            const std::uint64_t id = (existingId != 0u) ? existingId : self->NextTexId++;
            CapturedTexture t{};
            t.Id = id;
            t.Width = desc->Width;
            t.Height = desc->Height;
            t.ArrayLayers = desc->ArrayLayers;
            const auto* b = static_cast<const std::uint8_t*>(desc->PixelData);
            t.Bytes.assign(b, b + desc->ByteSize);
            self->Textures[id] = std::move(t);
            if (outId) *outId = id;
            return Kite::SDK::ProceduralGeometryStatus::Ok;
        };
        Service.UpdateTextureRegion = [](void* u, std::uint64_t, std::uint64_t, std::uint64_t,
                                         std::uint32_t, std::uint32_t, std::uint32_t,
                                         std::uint32_t, std::uint32_t, const void*, std::uint64_t) noexcept -> Kite::SDK::ProceduralGeometryStatus {
            ++static_cast<MockProcGeoCapture*>(u)->SliceUpdateCount;
            return Kite::SDK::ProceduralGeometryStatus::Ok;
        };
        Service.DestroyProceduralTexture = [](void* u, std::uint64_t, std::uint64_t, std::uint64_t id) noexcept -> Kite::SDK::ProceduralGeometryStatus {
            static_cast<MockProcGeoCapture*>(u)->Textures.erase(id);
            return Kite::SDK::ProceduralGeometryStatus::Ok;
        };
    }
};

std::uint32_t Crc32(const std::uint8_t* data, std::size_t len) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0u; i < len; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1u) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return ~crc;
}

std::uint32_t Adler32(const std::uint8_t* data, std::size_t len) noexcept {
    std::uint32_t s1 = 1u, s2 = 0u;
    for (std::size_t i = 0u; i < len; ++i) {
        s1 = (s1 + data[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    return (s2 << 16u) | s1;
}

void AppendBE32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void AppendPngChunk(std::vector<std::uint8_t>& out, const char tag[4], const std::vector<std::uint8_t>& body) {
    AppendBE32(out, static_cast<std::uint32_t>(body.size()));
    const std::size_t tagStart = out.size();
    out.insert(out.end(), tag, tag + 4);
    out.insert(out.end(), body.begin(), body.end());
    AppendBE32(out, Crc32(out.data() + tagStart, out.size() - tagStart));
}

bool WriteSolid2x2RgbaPng(const std::filesystem::path& path, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    std::vector<std::uint8_t> png{0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    std::vector<std::uint8_t> ihdr;
    AppendBE32(ihdr, 2u);
    AppendBE32(ihdr, 2u);
    ihdr.push_back(8u); // bit depth
    ihdr.push_back(6u); // RGBA
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    AppendPngChunk(png, "IHDR", ihdr);

    std::vector<std::uint8_t> rawScan;
    for (int y = 0; y < 2; ++y) {
        rawScan.push_back(0u); // filter None
        for (int x = 0; x < 2; ++x) {
            rawScan.push_back(r); rawScan.push_back(g); rawScan.push_back(b); rawScan.push_back(a);
        }
    }
    std::vector<std::uint8_t> zlib;
    zlib.push_back(0x78u); zlib.push_back(0x01u); // zlib header
    zlib.push_back(0x01u); // final uncompressed block
    const std::uint16_t len = static_cast<std::uint16_t>(rawScan.size());
    const std::uint16_t nlen = static_cast<std::uint16_t>(~len);
    zlib.push_back(static_cast<std::uint8_t>(len & 0xFFu));
    zlib.push_back(static_cast<std::uint8_t>((len >> 8u) & 0xFFu));
    zlib.push_back(static_cast<std::uint8_t>(nlen & 0xFFu));
    zlib.push_back(static_cast<std::uint8_t>((nlen >> 8u) & 0xFFu));
    zlib.insert(zlib.end(), rawScan.begin(), rawScan.end());
    AppendBE32(zlib, Adler32(rawScan.data(), rawScan.size()));
    AppendPngChunk(png, "IDAT", zlib);
    AppendPngChunk(png, "IEND", {});

    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;
    out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return out.good();
}

// ============================================================================
// CPU TEST 1: Bounded LRU Splat Pool (3000 > 2048) + Streaming Splat Upload
// ============================================================================
bool Test_LruSplatPoolAndStreamingUpload(Kite::PluginServiceSession& session,
                                         Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;

    // 1A. TerrainSplatPool bounded LRU capacity across 3000 logical chunks (> 2048 cap)
    KiteTerrain::TerrainSplatPool pool{};
    pool.Configure(3000u, 8u);
    ok &= Check(pool.Capacity == KiteTerrain::TerrainSplatPool::kMaxSlices && pool.Capacity == 2048u,
                "TerrainSplatPool must clamp capacity to 2048 array slices");

    std::uint32_t evictedCount = 0u;
    std::uint32_t evictedChunk = UINT32_MAX;
    std::unordered_map<std::uint32_t, std::uint32_t> activeMap;
    for (std::uint32_t ci = 0u; ci < 3000u; ++ci) {
        std::uint32_t evicted = UINT32_MAX;
        const std::uint32_t slice = pool.AcquireSlice(ci, &evicted);
        ok &= Check(slice < 2048u, "AcquireSlice must always stay within [0..2047]");
        if (evicted != UINT32_MAX) {
            ++evictedCount;
            evictedChunk = evicted;
            activeMap.erase(evicted);
        }
        activeMap[ci] = slice;
        ok &= Check(pool.ResidentSliceCount() <= 2048u, "ResidentSliceCount must stay <= 2048");
    }
    ok &= Check(pool.ResidentSliceCount() == 2048u && evictedCount == 3000u - 2048u,
                "LRU pool over 3000 chunks must hold 2048 slices and evict exactly 952 LRU chunks");
    ok &= Check(pool.FindSlice(evictedChunk) == UINT32_MAX && pool.FindSlice(2999u) < 2048u,
                "Evicted LRU chunk must have no slice while most recent chunk remains resident");
    ok &= Check(pool.ReleaseSlice(2999u) && pool.ResidentSliceCount() == 2047u,
                "ReleaseSlice must free slice slot cleanly");

    // 1B. Streaming Pager + TerrainMaterialSync splat slice upload + eviction release
    Kite::PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load helper for StreamingSplatUpload");
    const auto* runtimeSvc = HelperWave1Plugin::s_Runtime;
    const auto* assetIO = HelperWave1Plugin::s_AssetIO;
    const std::uint64_t owner = HelperWave1Plugin::s_Owner;

    Kite::Scene pagerScene;
    KiteTerrain::NativeTerrain terrain{};
    terrain.SceneId = pagerScene.GetInstanceId();
    terrain.EntityId = 7u;
    terrain.Width = 129u;
    terrain.Depth = 129u;
    terrain.ChunkSize = 33u; // 4x4 = 16 chunks
    terrain.SplatResolutionPerChunk = 16u;
    terrain.Spacing = 2.0f;
    terrain.MaterialPath = "materials/TestTerrainMat.kiteasset";
    terrain.EnsureRuntimeStorage(true);
    for (std::uint32_t ci = 0u; ci < terrain.ChunkCount(); ++ci) {
        std::fill(terrain.Chunks[ci].Splat0RGBA.begin(), terrain.Chunks[ci].Splat0RGBA.end(), static_cast<std::uint8_t>((ci * 17u) & 0xFFu));
    }

    MockProcGeoCapture mockProc;
    KiteTerrain::TerrainStreamPager pager{};
    KiteTerrain::TerrainStreamingConfig cfg{};
    cfg.Enabled = true;
    cfg.StreamInRadius = 70.0f;
    cfg.StreamOutRadius = 110.0f;
    cfg.RamBudgetBytes = 64ull * 1024ull * 1024ull;
    cfg.VramBudgetBytes = 64ull * 1024ull * 1024ull;
    cfg.MaxConcurrentLoads = 4u;
    pager.InitializeInMemory(terrain, cfg);

    Kite::SDK::Transform xf{{0.f, 0.f, 0.f}, {1.f, 0.f, 0.f, 0.f}, {1.f, 1.f, 1.f}};
    const float obsOrigin[3]{32.0f, 0.0f, 32.0f};
    for (int f = 0; f < 60; ++f) {
        session.Drain();
        Kite::JobSystem::PumpMainThreadCompletions(1024u);
        pager.Tick(runtimeSvc, &mockProc.Service, nullptr, assetIO, owner, terrain, xf, obsOrigin);
        session.Drain();
        Kite::JobSystem::PumpMainThreadCompletions(1024u);
        if (pager.GetStats().ResidentChunkCount > 0u && pager.GetStats().PendingLoadCount == 0u) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    session.Drain();
    Kite::JobSystem::PumpMainThreadCompletions(1024u);

    ok &= Check(pager.GetStats().ResidentChunkCount > 0u && terrain.SplatPool.ResidentSliceCount() > 0u,
                "StreamPager must mount chunks and acquire LRU SplatPool slices");
    ok &= Check(terrain.Splat0ArrayTexId != 0u && terrain.Splat1ArrayTexId != 0u,
                "Streaming splat upload must allocate Splat0/Splat1 Texture2DArrays");

    bool sawUploadedSliceOverride = false;
    for (const auto& [proxyId, proxy] : mockProc.Proxies) {
        if (proxy.TexOverrides.count("SplatWeightArray0") && proxy.TexOverrides.count("SplatWeightArray1") &&
            proxy.ScalarOverrides.count("ChunkSliceIndex")) {
            sawUploadedSliceOverride = true;
            break;
        }
    }
    ok &= Check(sawUploadedSliceOverride && mockProc.SliceUpdateCount > 0u,
                "Streamed chunk proxy must bind SplatWeightArray0/1, ChunkSliceIndex, and upload splat slices");

    pager.Shutdown(&mockProc.Service, nullptr, owner, terrain);
    session.Drain();
    Kite::JobSystem::PumpMainThreadCompletions(1024u);
    ok &= Check(terrain.SplatPool.ResidentSliceCount() == 0u,
                "Evicting all chunks on Shutdown must release all SplatPool slices");

    pagerScene.Clear();
    helperPlugin.Stop();
    return ok;
}

// ============================================================================
// CPU TEST 2: Seam Halo Normals, Majority-Rule Holes at Coarse LODs, Cliff Skirts
// ============================================================================
bool Test_HaloNormalsLodHolesAndCliffSkirts() {
    bool ok = true;

    KiteTerrain::NativeTerrain t{};
    t.Width = 65u;
    t.Depth = 65u;
    t.ChunkSize = 33u; // 2x2 chunks
    t.SplatResolutionPerChunk = 16u;
    t.Spacing = 2.0f;
    t.EnsureRuntimeStorage(true);

    // Smooth curved heightfield across chunk(0,0) <-> chunk(1,0) seam (gx = 32)
    auto heightFn = [](std::uint32_t x, std::uint32_t z) -> float {
        return 10.0f + 0.35f * static_cast<float>(x) + 3.0f * std::sin(static_cast<float>(x) * 0.15f) +
               0.15f * static_cast<float>(z);
    };
    for (std::uint32_t z = 0u; z < t.Depth; ++z) {
        for (std::uint32_t x = 0u; x < t.Width; ++x) {
            t.Heights[static_cast<std::size_t>(z) * t.Width + x] = heightFn(x, z);
        }
    }

    auto makePayload = [&](std::uint32_t cx, std::uint32_t cz) {
        KiteTerrain::StreamedChunkPayload p{};
        p.ChunkIndex = cz * 2u + cx;
        p.ChunkX = cx;
        p.ChunkZ = cz;
        p.ChunkSide = 33u;
        p.SplatResolution = 16u;
        p.Spacing = t.Spacing;
        p.Elevation = t.Elevation;
        p.LocalHeights.resize(33u * 33u);
        p.LocalHoles.assign(32u * 32u, 0u);
        const std::uint32_t sx = cx * 32u;
        const std::uint32_t sz = cz * 32u;
        for (std::uint32_t lz = 0u; lz < 33u; ++lz) {
            for (std::uint32_t lx = 0u; lx < 33u; ++lx) {
                p.LocalHeights[lz * 33u + lx] = t.Heights[(sz + lz) * t.Width + (sx + lx)];
            }
        }
        if (sx > 0u) {
            p.HaloWest.resize(33u);
            for (std::uint32_t lz = 0u; lz < 33u; ++lz) p.HaloWest[lz] = t.Heights[(sz + lz) * t.Width + (sx - 1u)];
        }
        if (sx + 33u < t.Width) {
            p.HaloEast.resize(33u);
            for (std::uint32_t lz = 0u; lz < 33u; ++lz) p.HaloEast[lz] = t.Heights[(sz + lz) * t.Width + (sx + 33u)];
        }
        if (sz > 0u) {
            p.HaloSouth.resize(33u);
            for (std::uint32_t lx = 0u; lx < 33u; ++lx) p.HaloSouth[lx] = t.Heights[(sz - 1u) * t.Width + (sx + lx)];
        }
        if (sz + 33u < t.Depth) {
            p.HaloNorth.resize(33u);
            for (std::uint32_t lx = 0u; lx < 33u; ++lx) p.HaloNorth[lx] = t.Heights[(sz + 33u) * t.Width + (sx + lx)];
        }
        return p;
    };

    const KiteTerrain::StreamedChunkPayload p00 = makePayload(0u, 0u);
    const KiteTerrain::StreamedChunkPayload p10 = makePayload(1u, 0u);
    const auto c00 = KiteTerrain::TerrainMeshBuilder::BuildChunkFromPayload(t.Width, t.Depth, p00);
    const auto c10 = KiteTerrain::TerrainMeshBuilder::BuildChunkFromPayload(t.Width, t.Depth, p10);
    ok &= Check(c00.HasAnyGeometry && c10.HasAnyGeometry, "BuildChunkFromPayload produces geometry for seam pair");

    float maxNormalDiff = 0.0f;
    for (std::uint32_t lz = 1u; lz < 32u; ++lz) {
        const auto& vL = c00.LODs[0].Vertices[lz * 33u + 32u];
        const auto& vR = c10.LODs[0].Vertices[lz * 33u + 0u];
        for (int a = 0; a < 3; ++a) {
            maxNormalDiff = std::max(maxNormalDiff, std::abs(vL.Normal[a] - vR.Normal[a]));
        }
    }
    ok &= Check(maxNormalDiff < 1e-4f, "Halo normals along chunk seam must match within < 1e-4");

    // Hole majority rule: 1 hole out of 4x4 coarse LOD2 cell omits 1 quad in LOD0, NOT in LOD2.
    KiteTerrain::StreamedChunkPayload pOneHole = p00;
    pOneHole.LocalHoles[0] = 1u;
    const auto cOneHole = KiteTerrain::TerrainMeshBuilder::BuildChunkFromPayload(t.Width, t.Depth, pOneHole);
    ok &= Check(cOneHole.LODs[0].Indices.size() < c00.LODs[0].Indices.size(),
                "Single hole quad must reduce LOD0 triangle count");
    ok &= Check(cOneHole.LODs[2].Indices.size() == c00.LODs[2].Indices.size(),
                "1/16 hole must NOT discard entire coarse LOD2 quad (majority rule >= 50%)");

    // 10/16 (>= 50%) holes inside coarse cell (0..4, 0..4) DOES discard coarse LOD2 quad
    KiteTerrain::StreamedChunkPayload pMajorityHole = p00;
    for (std::uint32_t qz = 0u; qz < 4u; ++qz) {
        for (std::uint32_t qx = 0u; qx < 4u; ++qx) {
            if (qz * 4u + qx < 10u) pMajorityHole.LocalHoles[qz * 32u + qx] = 1u;
        }
    }
    const auto cMajHole = KiteTerrain::TerrainMeshBuilder::BuildChunkFromPayload(t.Width, t.Depth, pMajorityHole);
    ok &= Check(cMajHole.LODs[2].Indices.size() < c00.LODs[2].Indices.size(),
                ">= 50% holes in coarse LOD2 cell must omit coarse quad cleanly");

    // Steep cliff > 20m drop along east seam must generate adaptive deep skirts (> 2m)
    KiteTerrain::StreamedChunkPayload pCliff = p00;
    for (std::uint32_t lz = 0u; lz < 33u; ++lz) {
        pCliff.LocalHeights[lz * 33u + 32u] = 50.0f;
        pCliff.HaloEast[lz] = 10.0f; // 40m cliff drop!
    }
    const auto cCliff = KiteTerrain::TerrainMeshBuilder::BuildChunkFromPayload(t.Width, t.Depth, pCliff);
    float minSkirtY = std::numeric_limits<float>::max();
    for (const auto& v : cCliff.LODs[0].Vertices) {
        if (std::abs(v.Position[0] - 64.0f) < 0.01f) {
            minSkirtY = std::min(minSkirtY, v.Position[1]);
        }
    }
    ok &= Check(minSkirtY <= 25.0f,
                "Steep cliff skirt on seam must drop well below fixed 2m cap (dropped >= 25m)");

    return ok;
}

// ============================================================================
// CPU TEST 3: HLOD 16-bit Per-Child Masking + Tangents + Material Binding
// ============================================================================
bool Test_HlodPerChildMaskingAndMaterialBinding() {
    bool ok = true;

    KiteTerrain::NativeTerrain t{};
    t.SceneId = 101u;
    t.EntityId = 202u;
    t.Width = 129u;
    t.Depth = 129u;
    t.ChunkSize = 33u; // 4x4 chunks = 1 HLOD superchunk
    t.SplatResolutionPerChunk = 16u;
    t.Spacing = 2.0f;
    t.MaterialPath = "materials/HlodTestMat.kiteasset";
    t.Layers = {
        KiteTerrain::TerrainLayerInfo{"Grass", {}, {}, {}, "Grass", 0.5f, 1.0f, 0.0f, {0.2f, 0.8f, 0.3f}}
    };
    t.EnsureRuntimeStorage(true);
    for (std::uint32_t z = 0u; z < t.Depth; ++z) {
        for (std::uint32_t x = 0u; x < t.Width; ++x) {
            t.Heights[static_cast<std::size_t>(z) * t.Width + x] = 5.0f + 0.05f * static_cast<float>(x);
        }
    }

    KiteTerrain::TerrainHlodSet hlod{};
    std::array<std::uint8_t, 32> dummyHash{};
    dummyHash[0] = 0x5Au;
    ok &= Check(hlod.BuildFromTerrain(t, dummyHash), "BuildFromTerrain HLOD");
    ok &= Check(hlod.GetSuperChunks().size() == 1u, "4x4 chunk terrain builds 1 HLOD superchunk");

    const auto& sc0 = hlod.GetSuperChunks()[0];
    ok &= Check(!sc0.Vertices.empty(), "HLOD superchunk must contain vertices");
    float maxTanDot = 0.0f;
    bool hasNonTrivialAlbedo = false;
    for (const auto& v : sc0.Vertices) {
        const float d = v.Normal[0] * v.Tangent[0] + v.Normal[1] * v.Tangent[1] + v.Normal[2] * v.Tangent[2];
        maxTanDot = std::max(maxTanDot, std::abs(d));
        if (v.Color[1] > v.Color[0]) hasNonTrivialAlbedo = true;
    }
    ok &= Check(maxTanDot < 1e-4f && hasNonTrivialAlbedo,
                "HLOD vertices must have orthogonal tangents and layer GroundAlbedoRGB vertex colors");

    MockProcGeoCapture mockProc;
    KiteTerrain::TerrainMeshBuilder::EnsureMaterialArrays(&mockProc.Service, 1u, t, nullptr);

    std::uint32_t visibleCount = 0u;
    std::vector<bool> maskNone(16u, false);
    hlod.SyncVisibility(&mockProc.Service, 1u, t, 4u, 4u, maskNone, visibleCount);
    const std::uint32_t trisAll = hlod.GetSuperChunks()[0].ActiveTriangleCount;
    ok &= Check(visibleCount == 1u && hlod.GetSuperChunks()[0].LastResidencyMask == 0x0000u && trisAll > 0u,
                "All non-resident children must keep full HLOD mesh visible");

    // Bind check on uploaded HLOD proxy
    const std::uint64_t hlodProxyId = hlod.GetSuperChunks()[0].RenderProxyId;
    ok &= Check(hlodProxyId != 0u && mockProc.Proxies[hlodProxyId].MaterialPath == "materials/HlodTestMat.kiteasset" &&
                    mockProc.Proxies[hlodProxyId].TexOverrides.count("AlbedoArray") > 0u,
                "HLOD proxy must receive Terrain material path and Texture2DArray bindings");

    // Partial residency: bottom row (4 children) resident -> LastResidencyMask == 0x000Fu, fewer tris, 0 overlap
    std::vector<bool> maskRow0(16u, false);
    maskRow0[0] = maskRow0[1] = maskRow0[2] = maskRow0[3] = true;
    hlod.SyncVisibility(&mockProc.Service, 1u, t, 4u, 4u, maskRow0, visibleCount);
    const std::uint32_t trisPartial = hlod.GetSuperChunks()[0].ActiveTriangleCount;
    ok &= Check(visibleCount == 1u && hlod.GetSuperChunks()[0].LastResidencyMask == 0x000Fu &&
                    trisPartial > 0u && trisPartial < trisAll,
                "Partial 4/16 child residency must reduce HLOD active triangle count");

    // Verify zero non-skirt HLOD triangles exist inside resident row 0 (z < 64.0m)
    const auto& partialInds = mockProc.Proxies[hlodProxyId].Indices;
    const auto& partialVerts = mockProc.Proxies[hlodProxyId].Vertices;
    bool overlapsResidentChild = false;
    for (std::size_t i = 0u; i + 2u < partialInds.size(); i += 3u) {
        const auto& a = partialVerts[partialInds[i + 0u]];
        const auto& b = partialVerts[partialInds[i + 1u]];
        const auto& c = partialVerts[partialInds[i + 2u]];
        // Check surface triangles (+Y normal component, non-vertical skirts)
        if (std::abs(a.Normal[1]) > 0.5f && std::abs(b.Normal[1]) > 0.5f && std::abs(c.Normal[1]) > 0.5f) {
            const float cy = (a.Position[1] + b.Position[1] + c.Position[1]) / 3.0f;
            const float cz = (a.Position[2] + b.Position[2] + c.Position[2]) / 3.0f;
            if (cz < 63.0f && cy > -1.0f) {
                overlapsResidentChild = true;
                break;
            }
        }
    }
    ok &= Check(!overlapsResidentChild, "Masked HLOD must emit zero surface triangles over resident child chunks");

    // All 16 children resident -> ActiveTriangleCount == 0
    std::vector<bool> maskAll(16u, true);
    hlod.SyncVisibility(&mockProc.Service, 1u, t, 4u, 4u, maskAll, visibleCount);
    ok &= Check(visibleCount == 0u && hlod.GetSuperChunks()[0].ActiveTriangleCount == 0u &&
                    hlod.GetSuperChunks()[0].LastResidencyMask == 0xFFFFu,
                "Full child residency must hide HLOD completely with 0 active triangles");

    hlod.DestroyHandles(&mockProc.Service, 1u, t.SceneId);
    return ok;
}

// ============================================================================
// CPU TEST 4: Auto Height Range Serialization + Independent Per-Layer Texture Fallback
// ============================================================================
bool Test_AutoHeightRangeAndPerLayerTextureFallback(Kite::PluginServiceSession& session,
                                                    Kite::PluginRuntime::RegistrationRegistry& registry,
                                                    const std::filesystem::path& tempDir) {
    bool ok = true;
    Kite::PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load helper for Range+Fallback");
    const auto* assetIO = HelperWave1Plugin::s_AssetIO;
    const std::uint64_t owner = HelperWave1Plugin::s_Owner;

    // 4A. Auto MinHeight / MaxHeight range expansion (-40m .. +145m) without clipping to default bounds
    KiteTerrain::NativeTerrain src{};
    src.Width = 33u;
    src.Depth = 33u;
    src.ChunkSize = 33u;
    src.SplatResolutionPerChunk = 16u;
    src.MinHeight = 0.0f;
    src.MaxHeight = 10.0f; // intentionally narrow!
    src.EnsureRuntimeStorage(true);
    src.Heights[0] = -40.0f;
    src.Heights[src.Heights.size() - 1u] = 145.0f;

    std::vector<std::uint8_t> bytes;
    ok &= Check(KiteTerrain::TerrainContainer::SerializeToBytes(src, assetIO, owner, bytes) && !bytes.empty(),
                "Serialize wide-height KTDC with narrow initial MinHeight/MaxHeight");
    KiteTerrain::NativeTerrain dst{};
    ok &= Check(KiteTerrain::TerrainContainer::DeserializeFromBytes(bytes.data(), bytes.size(), assetIO, owner, dst),
                "Deserialize wide-height KTDC");
    ok &= Check(std::abs(dst.Heights[0] - (-40.0f)) < 0.05f &&
                    std::abs(dst.Heights.back() - 145.0f) < 0.05f,
                "Auto height range expansion must preserve -40m and +145m without clipping");

    // 4B. Independent per-layer PNG decode + color fallback
    const std::filesystem::path prevAssetDir = Kite::FileSystem::GetAssetDirectory();
    Kite::FileSystem::SetAssetDirectory(tempDir);
    ok &= Check(WriteSolid2x2RgbaPng(tempDir / "textures" / "layer0_albedo.png", 12u, 220u, 240u, 255u),
                "Write test 2x2 PNG to temp asset VFS");

    KiteTerrain::NativeTerrain matT{};
    matT.SceneId = 55u;
    matT.EntityId = 66u;
    matT.Width = 33u;
    matT.Depth = 33u;
    matT.ChunkSize = 33u;
    matT.SplatResolutionPerChunk = 16u;
    matT.Layers = {
        KiteTerrain::TerrainLayerInfo{"Layer0Png", "textures/layer0_albedo.png", {}, {}, "Snow", 0.5f, 1.0f, 0.0f, {0.1f, 0.1f, 0.1f}},
        KiteTerrain::TerrainLayerInfo{"Layer1Fallback", "", {}, {}, "Mud", 0.5f, 1.0f, 0.0f, {0.8f, 0.2f, 0.1f}}
    };
    matT.EnsureRuntimeStorage(true);

    MockProcGeoCapture mockProc;
    KiteTerrain::TerrainMeshBuilder::EnsureMaterialArrays(&mockProc.Service, owner, matT, assetIO);
    ok &= Check(matT.AlbedoArrayTexId != 0u && mockProc.Textures.count(matT.AlbedoArrayTexId) > 0u,
                "EnsureMaterialArrays must allocate AlbedoArrayTexId");
    const auto& albTex = mockProc.Textures[matT.AlbedoArrayTexId];
    const std::size_t sliceBytes = static_cast<std::size_t>(albTex.Width) * albTex.Height * 4u;
    ok &= Check(albTex.ArrayLayers == 2u && albTex.Bytes.size() >= sliceBytes * 2u,
                "AlbedoArrayTex must have 2 array layers");
    // Layer 0 pixel 0 must reflect the cyan PNG (12, 220, 240), NOT Layer 0's dark fallback {0.1,0.1,0.1}
    ok &= Check(std::abs(static_cast<int>(albTex.Bytes[0]) - 12) <= 2 &&
                    std::abs(static_cast<int>(albTex.Bytes[1]) - 220) <= 2 &&
                    std::abs(static_cast<int>(albTex.Bytes[2]) - 240) <= 2,
                "Layer 0 valid PNG must survive even when sibling Layer 1 falls back");
    // Layer 1 pixel 0 must reflect Layer 1's solid fallback (~204, 51, 26)
    const std::size_t l1 = sliceBytes;
    ok &= Check(albTex.Bytes[l1 + 0u] > 180u && albTex.Bytes[l1 + 1u] < 70u && albTex.Bytes[l1 + 2u] < 40u,
                "Layer 1 missing path must independently fall back to its GroundAlbedoRGB");

    Kite::FileSystem::SetAssetDirectory(prevAssetDir);
    helperPlugin.Stop();
    return ok;
}

// ============================================================================
// CPU TEST 5: Streaming WorldQuery + Non-Square Edge MeshShape + SurfaceTagId
// ============================================================================
bool Test_StreamingWorldQueryPhysicsMeshShapeAndSurfaceTag(Kite::PluginServiceSession& session,
                                                             Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    const bool initPhysHere = !Kite::PhysicsEngine::IsInitialized();
    if (initPhysHere) Kite::PhysicsEngine::Init();
    struct PhysGuard {
        bool Owned = false;
        ~PhysGuard() { if (Owned && Kite::PhysicsEngine::IsInitialized()) Kite::PhysicsEngine::Shutdown(); }
    } physGuard{initPhysHere};

    Kite::PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load helper for Query+Physics+Nav");

    KiteTerrain::NativeTerrain t{};
    t.SceneId = 88u;
    t.EntityId = 99u;
    t.Running = true;
    t.Width = 41u;  // chunk(0,0) = 33x33, chunk(1,0) = 9x33 non-square edge chunk!
    t.Depth = 33u;
    t.ChunkSize = 33u;
    t.SplatResolutionPerChunk = 16u;
    t.Spacing = 2.0f;
    t.Layers = {
        KiteTerrain::TerrainLayerInfo{"Grass", {}, {}, {}, "Grass", 0.5f, 1.0f, 0.0f, {0.2f, 0.7f, 0.2f}},
        KiteTerrain::TerrainLayerInfo{"Gravel", {}, {}, {}, "Gravel", 0.5f, 1.0f, 0.0f, {0.5f, 0.5f, 0.5f}}
    };
    t.EnsureRuntimeStorage(true);
    std::fill(t.Heights.begin(), t.Heights.end(), 6.0f);
    // Chunk 1 dominates Layer 1 ("Gravel")
    for (std::size_t p = 0u; p < 16u * 16u; ++p) {
        t.Chunks[1].Splat0RGBA[p * 4u + 0u] = 0u;
        t.Chunks[1].Splat0RGBA[p * 4u + 1u] = 255u;
    }

    // 5A. Unified WorldQuery fallback: loaded heightfield + infinite WorldGrid fallback
    KiteTerrain::TerrainWorldGrid grid{};
    KiteTerrain::TerrainWorldGridConfig gcfg{};
    gcfg.Procedural.Enabled = true;
    gcfg.Procedural.BaseElevation = 42.0f;
    gcfg.Procedural.Amplitude = 0.0f;
    grid.Configure(gcfg);

    t.EnableStreaming = true;
    t.Heights.clear(); // simulate streaming mode where full Heights array isn't kept resident
    KiteTerrain::TerrainStreamPager pager{};
    KiteTerrain::TerrainStreamingConfig scfg{};
    scfg.Enabled = true;
    pager.InitializeInMemory(t, scfg);

    Kite::SDK::Transform identXf{{0.f, 0.f, 0.f}, {1.f, 0.f, 0.f, 0.f}, {1.f, 1.f, 1.f}};
    Kite::SDK::Contracts::TerrainSurfaceSampleV1 gridFallback{};
    const bool qOk = KiteTerrain::SampleTerrainSurfaceAtWorldXZWithFallback(
        t, identXf, nullptr, 5000.0, 5000.0, &pager, &grid, gridFallback);
    ok &= Check(qOk && std::abs(gridFallback.Height - 42.0f) < 0.05f,
                "SampleTerrainSurfaceAtWorldXZWithFallback must fall back to TerrainWorldGrid outside resident chunks");

    // 5B. Non-square edge chunk (nx=9, nz=33) -> MeshShape fallback + per-quad Gravel SurfaceTagId
    {
        Kite::PhysicsScene physScene{};
        Kite::Scene dummyScene;
        dummyScene.OnRuntimeStart(&physScene);
        const std::uint64_t savedScene = dummyScene.GetInstanceId();
        t.SceneId = savedScene;

        KiteTerrain::StreamedChunkPayload edgePayload{};
        edgePayload.ChunkIndex = 1u;
        edgePayload.ChunkX = 1u;
        edgePayload.ChunkZ = 0u;
        edgePayload.ChunkSide = 33u;
        edgePayload.SplatResolution = 16u;
        edgePayload.Spacing = t.Spacing;
        edgePayload.LocalHeights.assign(33u * 33u, 6.0f);
        edgePayload.LocalHoles.assign(32u * 32u, 0u);
        edgePayload.Splat0RGBA = t.Chunks[1].Splat0RGBA;
        edgePayload.Splat1RGBA = t.Chunks[1].Splat1RGBA;

        KiteTerrain::TerrainPhysics::SyncSingleChunkPhysicsBodyFromPayload(
            HelperWave1Plugin::s_Runtime, HelperWave1Plugin::s_Physics, HelperWave1Plugin::s_Owner, t, edgePayload);
        ok &= Check(t.Chunks[1].PhysicsBodyId != 0u && t.Chunks[1].PhysicsIsMesh,
                    "Non-square streamed edge chunk must trigger MeshShape physics fallback");
        const auto qDom = KiteTerrain::SamplePayloadQuadDominantLayer(t, edgePayload, 2u, 2u);
        ok &= Check(qDom.LayerIndex == 1u && qDom.SurfaceTagId == KiteTerrain::ComputeSurfaceTagId("Gravel") && qDom.SurfaceTagId != 0u,
                    "SamplePayloadQuadDominantLayer must emit exact Gravel SurfaceTagId");

        Kite::RayCastHit hit{};
        // Edge chunk covers world X in [64m .. 80m], Z in [0 .. 64m]
        ok &= Check(physScene.CastRay({70.0f, 20.0f, 16.0f}, {0.0f, -1.0f, 0.0f}, 40.0f, hit) &&
                        std::abs(hit.Position.y - 6.0f) < 0.1f && hit.SurfaceTagId == qDom.SurfaceTagId,
                    "Edge chunk MeshShape raycast must hit height 6.0m with Gravel SurfaceTagId");

        KiteTerrain::TerrainPhysics::DestroyPhysicsHandles(HelperWave1Plugin::s_Physics, HelperWave1Plugin::s_Owner, t);
        dummyScene.OnRuntimeStop();
        dummyScene.Clear();
    }

    // 5C. Runtime NavMesh walkable SurfaceTagId check on loaded TerrainRuntime DLL
    {
        LoadedTestDll terrainRuntimeDll;
        const bool dllLoaded = Check(terrainRuntimeDll.Load<0>(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, "kite.terrain", "TerrainRuntime",
                                                               KiteRuntimeHost_SdkFingerprint(), session, registry),
                                     "Load TerrainRuntime for NavMesh SurfaceTag test");
        ok &= dllLoaded;
        if (dllLoaded) {
            using FnSetSplatPixel = bool (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, const std::uint8_t*) noexcept;
            auto fnSetSplat = terrainRuntimeDll.ResolveSymbol<FnSetSplatPixel>("kite_terrain_set_splat_pixel");
            ok &= Check(fnSetSplat != nullptr, "Resolve kite_terrain_set_splat_pixel");

            {
                Kite::Scene navScene;
                const std::uint64_t navSceneId = navScene.GetInstanceId();
                Kite::Entity te = navScene.CreateEntity("NavTerrain");
                te.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
                KiteTerrain::NativeTerrain navTerr{};
                navTerr.Width = 33u;
                navTerr.Depth = 33u;
                navTerr.ChunkSize = 33u;
                navTerr.SplatResolutionPerChunk = 16u;
                navTerr.Spacing = 2.0f;
                navTerr.Layers = {
                    KiteTerrain::TerrainLayerInfo{"Grass", {}, {}, {}, "Grass", 0.5f, 1.0f, 0.0f, {0.2f, 0.7f, 0.2f}},
                    KiteTerrain::TerrainLayerInfo{"Cobble", {}, {}, {}, "Cobble", 0.5f, 1.0f, 0.0f, {0.6f, 0.6f, 0.6f}}
                };
                navTerr.EnsureRuntimeStorage(true);
                ok &= Check(navScene.DeserializeExtension(
                                te, MakePluginSectionName("kite.terrain/Terrain"),
                                MakePluginSectionLines(2u, true, false, navTerr.Write())),
                            "Deserialize NavTag terrain");

                const std::uint64_t tOwner = terrainRuntimeDll.Plugin.GetHostApi()->owner_id;
                void* navComp = KiteRuntimeHost_GetV1()->GetComponent(
                    KiteRuntimeHost_GetV1()->User, tOwner, {navSceneId, static_cast<std::uint64_t>(te.GetUUID())},
                    "kite.terrain/Terrain");
                ok &= Check(navComp != nullptr, "Lookup live NavTerrain component");
                if (navComp && fnSetSplat) {
                    const std::uint8_t cobbleW[8]{0u, 255u, 0u, 0u, 0u, 0u, 0u, 0u};
                    for (std::uint32_t py = 0u; py < 16u; ++py) {
                        for (std::uint32_t px = 8u; px < 16u; ++px) {
                            fnSetSplat(navComp, 0u, px, py, cobbleW);
                        }
                    }
                }

                Kite::Entity volEnt = navScene.CreateEntity("NavVol");
                volEnt.AddComponent<Kite::TransformComponent>(glm::vec3{32.0f, 0.0f, 32.0f});
                auto& navVol = volEnt.AddComponent<Kite::NavMeshVolumeComponent>();
                navVol.HalfExtents = glm::vec3{40.0f, 20.0f, 40.0f};
                navVol.SurfaceAreaRules.push_back({"Grass", 11u});
                navVol.SurfaceAreaRules.push_back({"Cobble", 12u});
                navScene.PropagateEntityState();
                navScene.UpdateWorldTransforms();

                Kite::Navigation::NavGeometryInput navIn{};
                std::string navErr;
                ok &= Check(Kite::SceneNavigationBridge::ExtractVolumeGeometry(navScene, static_cast<entt::entity>(volEnt), navIn, &navErr),
                            "ExtractVolumeGeometry on splat-tagged terrain");
                const bool hasGrass = std::find(navIn.TriangleAreas.begin(), navIn.TriangleAreas.end(), 11u) != navIn.TriangleAreas.end();
                const bool hasCobble = std::find(navIn.TriangleAreas.begin(), navIn.TriangleAreas.end(), 12u) != navIn.TriangleAreas.end();
                ok &= Check(hasGrass && hasCobble, "NavMesh walkable emission must output per-quad dominant SurfaceTagIds");

                navScene.Clear();
            }
            terrainRuntimeDll.Unload();
        }
    }

    helperPlugin.Stop();
    return ok;
}

// ============================================================================
// CPU TEST 6: Batched LayerStack Speedup (>= 50x) + LayerId-Scoped Undo + LayerOps/Erosion Undo
// ============================================================================
bool Test_BatchedLayerStackPerformanceAndScopedUndo(Kite::PluginServiceSession& session,
                                                    Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;

    // 6A. Batched LayerStack performance (>= 50x faster on 257x257 with 2 active layers, identical output)
    {
        auto setupTerrain = []() {
            KiteTerrain::NativeTerrain t{};
            t.Width = 257u;
            t.Depth = 257u;
            t.ChunkSize = 33u;
            t.SplatResolutionPerChunk = 16u;
            t.Spacing = 2.0f;
            t.EnsureRuntimeStorage(true);
            t.LayerStack.EnsureBaseCaptured(t);
            const std::uint32_t idA = t.LayerStack.CreateLayer("LayerA", KiteTerrain::TerrainEditLayerKind::Sculpt, KiteTerrain::TerrainLayerBlendMode::Add, 1.0f);
            (void)t.LayerStack.CreateLayer("LayerB", KiteTerrain::TerrainEditLayerKind::Sculpt, KiteTerrain::TerrainLayerBlendMode::Add, 0.5f);
            t.LayerStack.ActiveLayerId = idA;
            return t;
        };

        KiteTerrain::NativeTerrain tUnbatched = setupTerrain();
        KiteTerrain::NativeTerrain tBatched = setupTerrain();

        auto collectVertexChunks = [](const KiteTerrain::NativeTerrain& data, std::uint32_t vx, std::uint32_t vz, std::vector<std::uint32_t>& out) {
            out.clear();
            const std::uint32_t cxCount = data.ChunksX();
            const std::uint32_t czCount = data.ChunksZ();
            const std::uint32_t step = data.ChunkSize - 1u;
            const std::uint32_t minCx = (vx > 0u && (vx % step) == 0u) ? ((vx / step) - 1u) : std::min(vx / step, cxCount - 1u);
            const std::uint32_t maxCx = std::min(vx / step, cxCount - 1u);
            const std::uint32_t minCz = (vz > 0u && (vz % step) == 0u) ? ((vz / step) - 1u) : std::min(vz / step, czCount - 1u);
            const std::uint32_t maxCz = std::min(vz / step, czCount - 1u);
            for (std::uint32_t cz = minCz; cz <= maxCz; ++cz) {
                for (std::uint32_t cx = minCx; cx <= maxCx; ++cx) out.push_back(cz * cxCount + cx);
            }
        };

        constexpr std::uint32_t kSide = 32u; // 1024 vertices spanning 4 chunks around center
        std::vector<std::uint32_t> tmpChunks;
        const auto t0 = std::chrono::steady_clock::now();
        for (std::uint32_t dz = 0u; dz < kSide; ++dz) {
            for (std::uint32_t dx = 0u; dx < kSide; ++dx) {
                const std::uint32_t gx = 16u + dx;
                const std::uint32_t gz = 16u + dz;
                tUnbatched.LayerStack.WriteHeightDelta(tUnbatched, tUnbatched.LayerStack.ActiveLayerId, gx, gz, 2.5f + 0.01f * static_cast<float>(dx + dz), 255u);
                collectVertexChunks(tUnbatched, gx, gz, tmpChunks);
                tUnbatched.LayerStack.RecompositeChunks(tUnbatched, tmpChunks);
            }
        }
        const auto t1 = std::chrono::steady_clock::now();

        tBatched.LayerStack.BeginEditBatch();
        for (std::uint32_t dz = 0u; dz < kSide; ++dz) {
            for (std::uint32_t dx = 0u; dx < kSide; ++dx) {
                const std::uint32_t gx = 16u + dx;
                const std::uint32_t gz = 16u + dz;
                tBatched.LayerStack.WriteHeightDelta(tBatched, tBatched.LayerStack.ActiveLayerId, gx, gz, 2.5f + 0.01f * static_cast<float>(dx + dz), 255u);
                tBatched.LayerStack.MarkBatchVertexDirty(tBatched, gx, gz);
            }
        }
        tBatched.LayerStack.EndEditBatch(tBatched);
        const auto t2 = std::chrono::steady_clock::now();

        const double unbatchedUs = static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
        const double batchedUs = std::max(1.0, static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(t2 - t1).count()));
        const double speedup = unbatchedUs / batchedUs;
        std::cout << "[INFO] LayerStack batch speedup on 257x257 (1024 verts): unbatched="
                  << unbatchedUs << "us, batched=" << batchedUs << "us (" << speedup << "x)\n" << std::flush;

        ok &= Check(tBatched.Heights == tUnbatched.Heights,
                    "Batched LayerStack output must match unbatched per-vertex recomposite bit-for-bit");
        ok &= Check(speedup >= 50.0,
                    "Batched LayerStack must deliver >= 50x speedup over per-vertex RecompositeChunks");
    }

    // 6B. LayerId-scoped Brush Stroke Undo + Layer-Op Undo + Erosion Undo via live DLLs + SceneTransactionHistory
    auto editorServices = MakeDummyEditorServices();
    KiteEditorHost_BindV1(&editorServices);
    session.SetEditorServices(KiteEditorHost_GetV1(), nullptr);

    Kite::PluginRuntime::NativePlugin helperPlugin;
    ok &= Check(LoadHelperPlugin(session, registry, helperPlugin), "Load helper for LayerId Undo test");

    LoadedTestDll terrainRuntimeDll, terrainEditorDll;
    ok &= Check(terrainRuntimeDll.Load<0>(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, "kite.terrain", "TerrainRuntime",
                                          KiteRuntimeHost_SdkFingerprint(), session, registry),
                "Load TerrainRuntime for Scoped Undo test");
    ok &= Check(terrainEditorDll.Load<1>(KITE_TEST_TERRAIN_EDITOR_DLL_PATH, "kite.terrain", "TerrainEditor",
                                         KiteEditorHost_SdkFingerprint(), session, registry),
                "Load TerrainEditor for Scoped Undo test");
    if (!ok) {
        session.SetEditorServices(nullptr, nullptr);
        KiteEditorHost_UnbindV1(&editorServices);
        return false;
    }

    using FnGetHeight = bool (*)(const void*, std::uint32_t, std::uint32_t, float*) noexcept;
    using FnLayerCreate = std::uint32_t (*)(void*, const char*, std::uint8_t, std::uint8_t, float) noexcept;
    using FnLayerSetActive = bool (*)(void*, std::uint32_t) noexcept;
    using FnLayerCount = std::uint32_t (*)(const void*) noexcept;
    using FnGetLayerRawH = bool (*)(const void*, std::uint32_t, std::uint32_t, std::uint32_t, float*, std::uint8_t*) noexcept;
    using FnRunErosion = bool (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, float) noexcept;
    using FnIsErosionPending = bool (*)(const void*) noexcept;

    using FnEdSetMode = void (*)(std::int32_t) noexcept;
    using FnEdSetParams = void (*)(float, float, float, float, std::int32_t, float, float) noexcept;
    using FnEdDab = bool (*)(std::uint64_t, std::uint64_t, float, float, float, bool) noexcept;
    using FnEdEndStroke = std::uint32_t (*)(std::uint64_t, std::uint64_t) noexcept;
    using FnEdLayerCreate = std::uint32_t (*)(std::uint64_t, std::uint64_t, const char*, std::uint8_t, std::uint8_t, float) noexcept;
    using FnEdLayerRemove = bool (*)(std::uint64_t, std::uint64_t, std::uint32_t) noexcept;
    using FnEdLayerMove = bool (*)(std::uint64_t, std::uint64_t, std::uint32_t, std::uint32_t) noexcept;
    using FnEdLayerSetProps = bool (*)(std::uint64_t, std::uint64_t, std::uint32_t, std::uint8_t, float, std::uint32_t) noexcept;
    using FnEdFlushErosionUndo = std::uint32_t (*)(std::uint64_t, std::uint64_t) noexcept;

    auto fnGetH = terrainRuntimeDll.ResolveSymbol<FnGetHeight>("kite_terrain_get_height");
    auto fnSetActive = terrainRuntimeDll.ResolveSymbol<FnLayerSetActive>("kite_terrain_layer_set_active");
    auto fnLayerCount = terrainRuntimeDll.ResolveSymbol<FnLayerCount>("kite_terrain_layer_count");
    auto fnGetLayerRawH = terrainRuntimeDll.ResolveSymbol<FnGetLayerRawH>("kite_terrain_get_layer_height_raw");
    auto fnRunErosion = terrainRuntimeDll.ResolveSymbol<FnRunErosion>("kite_terrain_run_erosion_async");
    auto fnIsErosionPending = terrainRuntimeDll.ResolveSymbol<FnIsErosionPending>("kite_terrain_is_erosion_pending");

    auto fnEdSetMode = terrainEditorDll.ResolveSymbol<FnEdSetMode>("kite_terrain_editor_set_brush_mode");
    auto fnEdSetParams = terrainEditorDll.ResolveSymbol<FnEdSetParams>("kite_terrain_editor_set_brush_params");
    auto fnEdDab = terrainEditorDll.ResolveSymbol<FnEdDab>("kite_terrain_editor_apply_dab_local");
    auto fnEdEndStroke = terrainEditorDll.ResolveSymbol<FnEdEndStroke>("kite_terrain_editor_end_stroke");
    auto fnEdLayerCreate = terrainEditorDll.ResolveSymbol<FnEdLayerCreate>("kite_terrain_editor_layer_create");
    auto fnEdLayerRemove = terrainEditorDll.ResolveSymbol<FnEdLayerRemove>("kite_terrain_editor_layer_remove");
    auto fnEdLayerMove = terrainEditorDll.ResolveSymbol<FnEdLayerMove>("kite_terrain_editor_layer_move");
    auto fnEdLayerSetProps = terrainEditorDll.ResolveSymbol<FnEdLayerSetProps>("kite_terrain_editor_layer_set_props");
    auto fnEdFlushErosionUndo = terrainEditorDll.ResolveSymbol<FnEdFlushErosionUndo>("kite_terrain_editor_flush_erosion_undo");

    ok &= Check(fnGetH && fnSetActive && fnLayerCount && fnGetLayerRawH && fnRunErosion && fnIsErosionPending &&
                    fnEdSetMode && fnEdSetParams && fnEdDab && fnEdEndStroke &&
                    fnEdLayerCreate && fnEdLayerRemove && fnEdLayerMove && fnEdLayerSetProps && fnEdFlushErosionUndo,
                "Resolve all M43 Wave 1 Editor & Runtime Undo C-ABI symbols");

    if (ok) {
        Kite::Scene scene;
        const std::uint64_t sceneId = scene.GetInstanceId();
        Kite::SceneTransactionHistory history;
        session.SetSceneTransactionHistory(sceneId, &history);

        Kite::Entity te = scene.CreateEntity("UndoTerrain");
        te.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});
        KiteTerrain::NativeTerrain initT{};
        initT.Width = 65u;
        initT.Depth = 65u;
        initT.ChunkSize = 33u;
        initT.SplatResolutionPerChunk = 16u;
        initT.Spacing = 2.0f;
        initT.EnsureRuntimeStorage(true);
        for (std::uint32_t z = 0u; z < 65u; ++z) {
            for (std::uint32_t x = 0u; x < 65u; ++x) {
                initT.Heights[z * 65u + x] = 20.0f - 0.15f * std::hypot(float(x) - 32.0f, float(z) - 32.0f);
            }
        }
        ok &= Check(scene.DeserializeExtension(
                        te, MakePluginSectionName("kite.terrain/Terrain"),
                        MakePluginSectionLines(2u, true, false, initT.Write())),
                    "Create Undo test terrain entity");
        const std::uint64_t entUuid = static_cast<std::uint64_t>(te.GetUUID());
        const std::uint64_t tOwner = terrainRuntimeDll.Plugin.GetHostApi()->owner_id;
        void* comp = KiteRuntimeHost_GetV1()->GetComponent(
            KiteRuntimeHost_GetV1()->User, tOwner, {sceneId, entUuid}, "kite.terrain/Terrain");
        ok &= Check(comp != nullptr, "Lookup live Terrain component");

        if (comp) {
            // Create Layer A & Layer B via Undo-tracked editor C-ABI
            const std::uint32_t idA = fnEdLayerCreate(sceneId, entUuid, "SculptA", 1u, 0u, 1.0f);
            const std::uint32_t idB = fnEdLayerCreate(sceneId, entUuid, "SculptB", 1u, 0u, 1.0f);
            ok &= Check(idA != 0u && idB != 0u && fnLayerCount(comp) == 2u, "Create SculptA & SculptB layers");

            // Stroke 1 on Layer A at (16, 16) grid -> local (32m, 32m)
            ok &= Check(fnSetActive(comp, idA), "Activate SculptA");
            float baseH16 = 0.0f;
            ok &= Check(fnGetH(comp, 16u, 16u, &baseH16), "Read initial height (16,16)");
            fnEdSetMode(0); // RaiseLower
            fnEdSetParams(8.0f, 5.0f, 0.5f, 0.0f, 0, 0.1f, 0.0f);
            ok &= Check(fnEdDab(sceneId, entUuid, 32.0f, 32.0f, 0.2f, false), "Dab on SculptA");
            ok &= Check(fnEdEndStroke(sceneId, entUuid) > 0u, "EndStroke on SculptA pushes Undo");
            float postAH16 = 0.0f;
            ok &= Check(fnGetH(comp, 16u, 16u, &postAH16) && postAH16 > baseH16 + 0.1f,
                        "SculptA stroke must raise vertex (16,16)");

            // Switch ActiveLayerId to Layer B, sculpt at (24, 24) -> local (48m, 48m)
            ok &= Check(fnSetActive(comp, idB), "Switch ActiveLayerId to SculptB");
            float baseH24 = 0.0f;
            ok &= Check(fnGetH(comp, 24u, 24u, &baseH24), "Read initial height (24,24)");
            ok &= Check(fnEdDab(sceneId, entUuid, 48.0f, 48.0f, 0.2f, false), "Dab on SculptB");
            ok &= Check(fnEdEndStroke(sceneId, entUuid) > 0u, "EndStroke on SculptB pushes Undo");
            float postBH24 = 0.0f;
            ok &= Check(fnGetH(comp, 24u, 24u, &postBH24) && postBH24 > baseH24 + 0.1f,
                        "SculptB stroke must raise vertex (24,24)");

            // Undo Stroke 2 (SculptB) -> SculptB reverts, SculptA untouched
            ok &= Check(history.Undo(scene), "Undo Stroke 2 (SculptB)");
            float h16AfterUndoB = 0.0f, h24AfterUndoB = 0.0f;
            ok &= Check(fnGetH(comp, 16u, 16u, &h16AfterUndoB) && std::abs(h16AfterUndoB - postAH16) < 1e-4f,
                        "Undoing SculptB must leave SculptA untouched");
            ok &= Check(fnGetH(comp, 24u, 24u, &h24AfterUndoB) && std::abs(h24AfterUndoB - baseH24) < 1e-4f,
                        "Undoing SculptB must restore vertex (24,24)");

            // While SculptB is STILL active, Undo Stroke 1 (SculptA)!
            // Must restore SculptA raw deltas WITHOUT writing to SculptB!
            ok &= Check(history.Undo(scene), "Undo Stroke 1 (SculptA while SculptB active)");
            float h16AfterUndoA = 0.0f, rawB16 = 0.0f;
            std::uint8_t rawMaskB16 = 255u;
            ok &= Check(fnGetH(comp, 16u, 16u, &h16AfterUndoA) && std::abs(h16AfterUndoA - baseH16) < 1e-4f,
                        "Undoing SculptA while SculptB is active must restore vertex (16,16)");
            ok &= Check(fnGetLayerRawH(comp, idB, 16u, 16u, &rawB16, &rawMaskB16) && rawMaskB16 == 0u,
                        "Undoing SculptA must NOT write anything to active SculptB");

            // Redo Stroke 1 (SculptA) & Stroke 2 (SculptB)
            ok &= Check(history.Redo(scene) && history.Redo(scene), "Redo both layer strokes");
            float h16AfterRedo = 0.0f, h24AfterRedo = 0.0f;
            ok &= Check(fnGetH(comp, 16u, 16u, &h16AfterRedo) && std::abs(h16AfterRedo - postAH16) < 1e-4f &&
                            fnGetH(comp, 24u, 24u, &h24AfterRedo) && std::abs(h24AfterRedo - postBH24) < 1e-4f,
                        "Redo must restore both SculptA and SculptB strokes on their original LayerIds");

            // Layer Op Undo: props -> move -> remove -> Undo x3
            ok &= Check(fnEdLayerSetProps(sceneId, entUuid, idA, 0u, 0.5f, 1u), "Layer set_props");
            float halfAH16 = 0.0f;
            ok &= Check(fnGetH(comp, 16u, 16u, &halfAH16) && std::abs(halfAH16 - (baseH16 + 0.5f * (postAH16 - baseH16))) < 1e-3f,
                        "Setting opacity=0.5 on SculptA must recomposite cleanly");
            ok &= Check(fnEdLayerMove(sceneId, entUuid, idA, 1u), "Reorder layer");
            ok &= Check(fnEdLayerRemove(sceneId, entUuid, idA) && fnLayerCount(comp) == 1u, "Remove SculptA");
            ok &= Check(history.Undo(scene) && fnLayerCount(comp) == 2u, "Undo Delete restores SculptA");
            ok &= Check(history.Undo(scene), "Undo Reorder");
            ok &= Check(history.Undo(scene), "Undo SetProps restores full SculptA height");
            float restoredFullA = 0.0f;
            ok &= Check(fnGetH(comp, 16u, 16u, &restoredFullA) && std::abs(restoredFullA - postAH16) < 1e-4f,
                        "Undo Layer SetProps must restore exact height");

            // Async Erosion Undo / Redo
            float preErosionH = 0.0f;
            ok &= Check(fnGetH(comp, 30u, 30u, &preErosionH), "Read pre-erosion height");
            ok &= Check(fnRunErosion(comp, 42u, 4000u, 8u, 35.0f), "Start async erosion");
            for (int w = 0; w < 200; ++w) {
                session.Drain();
                Kite::JobSystem::PumpMainThreadCompletions(1024u);
                if (!fnIsErosionPending(comp)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            session.Drain();
            Kite::JobSystem::PumpMainThreadCompletions(1024u);
            ok &= Check(!fnIsErosionPending(comp), "Async erosion completed");
            ok &= Check(fnEdFlushErosionUndo(sceneId, entUuid) > 0u, "Flush async erosion undo command");
            float postErosionH = 0.0f;
            ok &= Check(fnGetH(comp, 30u, 30u, &postErosionH), "Read post-erosion height");
            ok &= Check(history.Undo(scene), "Undo async erosion");
            float undoneErosionH = 0.0f;
            ok &= Check(fnGetH(comp, 30u, 30u, &undoneErosionH) && std::abs(undoneErosionH - preErosionH) < 1e-4f,
                        "Undo async erosion must restore pre-erosion height");
            ok &= Check(history.Redo(scene), "Redo async erosion");
            float redoneErosionH = 0.0f;
            ok &= Check(fnGetH(comp, 30u, 30u, &redoneErosionH) && std::abs(redoneErosionH - postErosionH) < 1e-4f,
                        "Redo async erosion must re-apply erosion output");
        }

        session.SetSceneTransactionHistory(sceneId, nullptr);
        scene.Clear();
    }

    terrainEditorDll.Unload();
    terrainRuntimeDll.Unload();
    helperPlugin.Stop();
    session.SetEditorServices(nullptr, nullptr);
    KiteEditorHost_UnbindV1(&editorServices);
    return ok;
}

// ============================================================================
// GPU TEST: 2048-Slice Splat Pool Texture2DArray Upload + Streamed Terrain Material Parity
// ============================================================================
bool Test_Gpu2048SliceTexture2DArrayAndStreamedTerrainMaterial() {
    using namespace Kite;
    using namespace Kite::RHI;
    bool ok = true;

    if (!RHIShaderCompiler::Get().IsInitialized() && !RHIShaderCompiler::Get().Init()) {
        std::cerr << "[FAIL] RHIShaderCompiler::Init failed\n";
        return false;
    }

    MaterialGraphDocument doc = MaterialGraph::Create("M43SplatPoolMat");
    uint64_t surfId = 0u;
    for (const auto& n : doc.Nodes) {
        if (n.Type == "PBRMasterOutput") {
            surfId = n.ID;
            break;
        }
    }
    doc.Parameters.push_back(MaterialGraphParameter{"ChunkSliceIndex", MaterialValue{MaterialValueType::Float, {2047.0f}}});
    doc.Parameters.push_back(MaterialGraphParameter{"LayerCount", MaterialValue{MaterialValueType::Float, {4.0f}}});

    MaterialGraphNode uvNode{};
    uvNode.ID = 300u; uvNode.Type = "InputUV"; uvNode.Outputs = {{"uv", MaterialValueType::Float2}};
    MaterialGraphNode sliceNode{};
    sliceNode.ID = 301u; sliceNode.Type = "ParameterRef";
    sliceNode.Attributes = {{"parameter", MaterialNodePropertyValue{std::string("ChunkSliceIndex")}}};
    sliceNode.Outputs = {{"value", MaterialValueType::Float}};
    MaterialGraphNode countNode{};
    countNode.ID = 302u; countNode.Type = "ParameterRef";
    countNode.Attributes = {{"parameter", MaterialNodePropertyValue{std::string("LayerCount")}}};
    countNode.Outputs = {{"value", MaterialValueType::Float}};

    auto fVal = [](float v) { return std::optional<MaterialValue>{MaterialValue{MaterialValueType::Float, {v}}}; };
    MaterialGraphNode splatNode{};
    splatNode.ID = 303u; splatNode.Type = "TerrainSplatBlend";
    splatNode.Inputs = {
        {"uv", MaterialValueType::Float2, std::nullopt},
        {"chunkSlice", MaterialValueType::Float, std::nullopt},
        {"layerCount", MaterialValueType::Float, std::nullopt},
        {"tilingScale", MaterialValueType::Float, fVal(0.25f)},
        {"farTilingScale", MaterialValueType::Float, fVal(0.05f)},
        {"farBlendStart", MaterialValueType::Float, fVal(40.0f)},
        {"farBlendEnd", MaterialValueType::Float, fVal(120.0f)},
        {"heightContrast", MaterialValueType::Float, fVal(0.25f)},
        {"triplanarThreshold", MaterialValueType::Float, fVal(0.65f)},
    };
    splatNode.Outputs = {
        {"baseColor", MaterialValueType::Float3},
        {"normal", MaterialValueType::Float3},
        {"roughness", MaterialValueType::Float},
        {"metallic", MaterialValueType::Float},
        {"ao", MaterialValueType::Float},
    };
    doc.Nodes.push_back(uvNode); doc.Nodes.push_back(sliceNode); doc.Nodes.push_back(countNode); doc.Nodes.push_back(splatNode);
    doc.Connections.push_back({{300u, "uv"}, {303u, "uv"}});
    doc.Connections.push_back({{301u, "value"}, {303u, "chunkSlice"}});
    doc.Connections.push_back({{302u, "value"}, {303u, "layerCount"}});
    doc.Connections.push_back({{303u, "baseColor"}, {surfId, "BaseColor"}});
    doc.Connections.push_back({{303u, "normal"}, {surfId, "Normal"}});
    doc.Connections.push_back({{303u, "roughness"}, {surfId, "Roughness"}});
    doc.Connections.push_back({{303u, "metallic"}, {surfId, "Metallic"}});
    doc.Connections.push_back({{303u, "ao"}, {surfId, "AO"}});

    struct BackendRun {
        RHIType Backend;
        RHIShaderFormat Format;
        const char* Name;
    };
    const std::array<BackendRun, 2> runs{{
        {RHIType::Direct3D12, RHIShaderFormat::DXIL, "Direct3D12"},
        {RHIType::Vulkan, RHIShaderFormat::SPIRV, "Vulkan"}
    }};

    constexpr std::uint32_t kWidth = 16u;
    constexpr std::uint32_t kHeight = 16u;
    constexpr std::uint32_t kLayers = 2048u;
    const std::size_t sliceBytes = static_cast<std::size_t>(kWidth) * kHeight * 4u;
    std::vector<std::uint8_t> packed(sliceBytes * kLayers, 0u);
    for (std::uint32_t l = 0u; l < kLayers; ++l) {
        std::uint8_t* dst = packed.data() + static_cast<std::size_t>(l) * sliceBytes;
        for (std::size_t p = 0u; p < kWidth * kHeight; ++p) {
            dst[p * 4u + 0u] = static_cast<std::uint8_t>((l * 7u) & 0xFFu);
            dst[p * 4u + 3u] = 255u;
        }
    }

    for (const auto& r : runs) {
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = r.Backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = false;

        auto& device = RHIDevice::Get();
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << r.Name << " unavailable; skipping backend\n";
            continue;
        }

        {
            RHITextureDesc poolDesc = RHITextureDesc::Texture2DArray(
                kWidth, kHeight, kLayers, 1u, RHITextureFormat::RGBA8_UNORM, "M43TerrainSplatPool2048");
            poolDesc.IsTextureArray = true;
            RHITexture poolTex{};
            const bool texInit = poolTex.Init(poolDesc);
            ok &= Check(texInit, "2048-slice Texture2DArray Init must succeed on GPU backend");

            if (texInit) {
                const std::uint32_t rowPitch = ComputeTextureRowPitchBytes(RHITextureFormat::RGBA8_UNORM, kWidth);
                std::vector<nri::TextureSubresourceUploadDesc> subs(kLayers);
                for (std::uint32_t l = 0u; l < kLayers; ++l) {
                    subs[l].slices = packed.data() + static_cast<std::size_t>(l) * sliceBytes;
                    subs[l].sliceNum = 1u;
                    subs[l].rowPitch = rowPitch;
                    subs[l].slicePitch = static_cast<std::uint32_t>(sliceBytes);
                }
                nri::TextureUploadDesc upload{};
                upload.texture = poolTex.GetNative();
                upload.subresources = subs.data();
                upload.planes = nri::PlaneBits::COLOR;
                upload.after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL};
                ok &= Check(device.UploadData(&upload, 1u, nullptr, 0u) == nri::Result::SUCCESS,
                            "2048-slice Texture2DArray UploadData must succeed on GPU backend");
            }
            poolTex.Shutdown();

            MaterialGraphTarget target{};
            target.Format = r.Format;
            target.Native = true;
            target.Backend = device.GetBackend();
            MaterialGraphRuntime matRt(doc.Identity, target);
            const bool reloaded = matRt.Reload(doc);
            ok &= Check(reloaded && matRt.Ready() != nullptr && matRt.Ready()->Native != nullptr,
                        "MaterialGraphRuntime::Reload for ChunkSliceIndex=2047 terrain material must succeed");
            if (matRt.Ready() && matRt.Ready()->Native) {
                ok &= Check(matRt.Ready()->Native->LayoutDescription.DescriptorSets.size() <= 7u,
                            "Terrain material pipeline layout must stay <= 7 descriptor sets");
                ResolvedSurface baseSurface{};
                MaterialGraphInstance inst{};
                const ShaderSurfaceResult resolved = MaterialGraphRuntime::ResolveSurface(
                    *matRt.Ready(), baseSurface, inst, {}, {});
                ok &= Check(std::holds_alternative<ResolvedShaderSurface>(resolved),
                            "ResolveSurface must succeed for streamed terrain material on GPU backend");
            }
            matRt.Clear();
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
        const bool ok = Test_Gpu2048SliceTexture2DArrayAndStreamedTerrainMaterial();
        if (Kite::RHI::RHIShaderCompiler::Get().IsInitialized()) {
            Kite::RHI::RHIShaderCompiler::Get().Shutdown();
        }
        if (Kite::JobSystem::IsInitialized() && Kite::JobSystem::IsMainThread()) {
            Kite::JobSystem::Shutdown();
        }
        Kite::MemoryTelemetryRegistry::Get().Shutdown();
        Kite::Log::Shutdown();
        if (!ok) {
            std::cerr << "KiteM43TerrainStreamingAndLayerTests (--gpu) FAILED\n";
            return 1;
        }
        std::cout << "KiteM43TerrainStreamingAndLayerTests (--gpu) PASSED\n";
        return 0;
    }

    Kite::RegisterCoreEngineSubsystems();
    std::string initErr;
    if (!Kite::EngineSubsystemRegistry::Get().InitAll(&initErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll: " << initErr << "\n";
        return 1;
    }

    const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "kite_m43_wave1_streaming_layer_test";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);

    bool ok = true;
    {
        Kite::PluginRuntime::RegistrationRegistry registry;
        Kite::PluginServiceSession session(registry);
        std::string bindErr;
        if (!session.Bind(bindErr)) {
            std::cerr << "[FAIL] PluginServiceSession::Bind: " << bindErr << "\n";
            return 1;
        }

        ok &= Test_LruSplatPoolAndStreamingUpload(session, registry);
        ok &= Test_HaloNormalsLodHolesAndCliffSkirts();
        ok &= Test_HlodPerChildMaskingAndMaterialBinding();
        ok &= Test_AutoHeightRangeAndPerLayerTextureFallback(session, registry, tempDir);
        ok &= Test_StreamingWorldQueryPhysicsMeshShapeAndSurfaceTag(session, registry);
        ok &= Test_BatchedLayerStackPerformanceAndScopedUndo(session, registry);
        session.Stop();
    }

    std::filesystem::remove_all(tempDir, ec);
    if (Kite::RHI::RHIShaderCompiler::Get().IsInitialized()) {
        Kite::RHI::RHIShaderCompiler::Get().Shutdown();
    }
    Kite::EngineSubsystemRegistry::Get().ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM43TerrainStreamingAndLayerTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM43TerrainStreamingAndLayerTests PASSED\n";
    return 0;
}
