#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/Navigation/NavMeshSerializer.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/WindComponents.hpp>
#include <Kite/WindField.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <new>
#include <string>
#include <vector>

#ifdef _WIN32
#include <malloc.h>
#endif

namespace {

std::atomic<bool> g_TrackAllocs{false};
std::atomic<std::uint64_t> g_AllocCount{0};
std::atomic<std::uint64_t> g_AllocBytes{0};

void RecordTrackedAlloc(std::size_t bytes) noexcept {
    if (g_TrackAllocs.load(std::memory_order_relaxed)) {
        g_AllocCount.fetch_add(1u, std::memory_order_relaxed);
        g_AllocBytes.fetch_add(bytes, std::memory_order_relaxed);
    }
}

void* AllocUnaligned(std::size_t size) noexcept {
    const std::size_t actual = size ? size : 1u;
    RecordTrackedAlloc(actual);
    return std::malloc(actual);
}

void FreeUnaligned(void* ptr) noexcept {
    std::free(ptr);
}

void* AllocAligned(std::size_t size, std::size_t alignment) noexcept {
    const std::size_t actual = size ? size : 1u;
    const std::size_t align = alignment < sizeof(void*) ? sizeof(void*) : alignment;
    RecordTrackedAlloc(actual);
#ifdef _WIN32
    return _aligned_malloc(actual, align);
#else
    const std::size_t rounded = ((actual + align - 1u) / align) * align;
    return std::aligned_alloc(align, rounded);
#endif
}

void FreeAligned(void* ptr) noexcept {
#ifdef _WIN32
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
}

} // namespace

void* operator new(std::size_t size) {
    if (void* p = AllocUnaligned(size)) return p;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t size) {
    if (void* p = AllocUnaligned(size)) return p;
    throw std::bad_alloc{};
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    return AllocUnaligned(size);
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return AllocUnaligned(size);
}
void operator delete(void* ptr) noexcept { FreeUnaligned(ptr); }
void operator delete[](void* ptr) noexcept { FreeUnaligned(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { FreeUnaligned(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { FreeUnaligned(ptr); }
void operator delete(void* ptr, const std::nothrow_t&) noexcept { FreeUnaligned(ptr); }
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { FreeUnaligned(ptr); }

void* operator new(std::size_t size, std::align_val_t align) {
    if (void* p = AllocAligned(size, static_cast<std::size_t>(align))) return p;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t size, std::align_val_t align) {
    if (void* p = AllocAligned(size, static_cast<std::size_t>(align))) return p;
    throw std::bad_alloc{};
}
void* operator new(std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
    return AllocAligned(size, static_cast<std::size_t>(align));
}
void* operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
    return AllocAligned(size, static_cast<std::size_t>(align));
}
void operator delete(void* ptr, std::align_val_t) noexcept { FreeAligned(ptr); }
void operator delete[](void* ptr, std::align_val_t) noexcept { FreeAligned(ptr); }
void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept { FreeAligned(ptr); }
void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept { FreeAligned(ptr); }
void operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { FreeAligned(ptr); }
void operator delete[](void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { FreeAligned(ptr); }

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

std::string MakePluginSectionName(const char* typeId) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string name = "KitePlugin_";
    for (const unsigned char ch : std::string_view(typeId)) {
        name.push_back(kHex[(ch >> 4u) & 0xFu]);
        name.push_back(kHex[ch & 0xFu]);
    }
    return name;
}

// ---------- Mock Plugin 1: Legacy v1 StructSize (kComponentTypeV1Size) ----------

struct LegacyV1Data {
    float Value = 1.0f;
    std::uint32_t Updates = 0u;
    bool Started = false;
};

struct MockV1LegacyModule {
    static constexpr const char* kPluginId = "test.v1legacy";
    static constexpr const char* kModuleId = "TestV1LegacyRuntime";
    static constexpr const char* kTypeId = "test.v1legacy/LegacyComp";
    inline static const Kite::SDK::RuntimeServices* s_Services = nullptr;
    inline static std::uint64_t s_Owner = 0u;
    inline static std::uint32_t s_TotalUpdates = 0u;
    inline static std::uint32_t s_StopCount = 0u;
    inline static std::uint32_t s_DestroyCount = 0u;

    static void* Create(void*, Kite::SDK::EntityRef, const char*, std::uint32_t) {
        return new LegacyV1Data{};
    }
    static void Destroy(void*, void* p) {
        ++s_DestroyCount;
        delete static_cast<LegacyV1Data*>(p);
    }
    static bool Serialize(void*, const void*, Kite::SDK::TextSink sink, void* user) {
        static constexpr char kPayload[] = "v1";
        return sink(user, kPayload, 2u);
    }
    static void* Clone(void*, const void* p, Kite::SDK::EntityRef, const Kite::SDK::EntityRemap*, std::uint32_t) {
        return new LegacyV1Data(*static_cast<const LegacyV1Data*>(p));
    }
    static void Start(void*, void* p, Kite::SDK::EntityRef) {
        static_cast<LegacyV1Data*>(p)->Started = true;
    }
    static void Stop(void*, void* p, Kite::SDK::EntityRef) {
        static_cast<LegacyV1Data*>(p)->Started = false;
        ++s_StopCount;
    }
    static void Update(void*, void* p, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float) {
        auto* d = static_cast<LegacyV1Data*>(p);
        ++d->Updates;
        ++s_TotalUpdates;
        if (phase == Kite::SDK::Phase::Late) {
            const float from[3]{0.f, 0.f, 0.f};
            const float to[3]{1.f, d->Value, 0.f};
            const float color[4]{1.f, 0.5f, 0.f, 1.f};
            s_Services->DebugLine(s_Services->User, s_Owner, entity.Scene, from, to, color);
        }
    }

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_TotalUpdates = 0u;
        s_StopCount = 0u;
        s_DestroyCount = 0u;
        s_Services = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, Kite::SDK::kRuntimeServicesV1Size));
        if (!s_Services) return false;
        s_Owner = host->owner_id;
        Kite::SDK::ComponentType t{};
        t.StructSize = Kite::SDK::kComponentTypeV1Size;
        t.TypeId = kTypeId;
        t.Schema = 1u;
        t.Required = true;
        t.Create = &Create;
        t.Destroy = &Destroy;
        t.Serialize = &Serialize;
        t.Clone = &Clone;
        t.Start = &Start;
        t.Stop = &Stop;
        t.Update = &Update;
        t.UpdateBatch = nullptr; // Explicitly unset to verify kComponentTypeV1Size gating
        return s_Services->RegisterComponent(s_Services->User, s_Owner, &t);
    }
    static void StopPlugin() noexcept {
        s_Services = nullptr;
        s_Owner = 0u;
    }
};

// ---------- Mock Plugin 2: Reentrant Guard & Multi-Component Destroy ----------

struct MockGuardModule {
    static constexpr const char* kPluginId = "test.guard";
    static constexpr const char* kModuleId = "TestGuardRuntime";
    static constexpr const char* kTypeSingle = "test.guard/Single";
    static constexpr const char* kTypeBatch = "test.guard/Batch";
    inline static const Kite::SDK::RuntimeServices* s_Services = nullptr;
    inline static std::uint64_t s_Owner = 0u;
    inline static bool s_SingleSetRejected = false;
    inline static bool s_SingleRemoveRejected = false;
    inline static bool s_BatchSetRejected = false;
    inline static bool s_BatchRemoveRejected = false;
    inline static std::uint32_t s_StopCount = 0u;
    inline static std::uint32_t s_DestroyCount = 0u;

    struct CompData { std::uint32_t Tag = 1u; };

    static void* Create(void*, Kite::SDK::EntityRef, const char*, std::uint32_t) { return new CompData{}; }
    static void Destroy(void*, void* p) { ++s_DestroyCount; delete static_cast<CompData*>(p); }
    static bool Serialize(void*, const void*, Kite::SDK::TextSink sink, void* user) { return sink(user, "g", 1u); }
    static void* Clone(void*, const void* p, Kite::SDK::EntityRef, const Kite::SDK::EntityRemap*, std::uint32_t) {
        return new CompData(*static_cast<const CompData*>(p));
    }
    static void Start(void*, void*, Kite::SDK::EntityRef) {}
    static void Stop(void*, void*, Kite::SDK::EntityRef) { ++s_StopCount; }

    static void UpdateSingle(void*, void*, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float) {
        if (phase == Kite::SDK::Phase::Frame && s_Services) {
            s_SingleSetRejected = !s_Services->SetComponent(s_Services->User, s_Owner, entity, kTypeBatch, "x", 1u);
            s_SingleRemoveRejected = !s_Services->RemoveComponent(s_Services->User, s_Owner, entity, kTypeSingle);
        }
    }
    static void UpdateBatch(void*, void* const*, const Kite::SDK::EntityRef* entities, std::uint32_t count, Kite::SDK::Phase phase, float) {
        if (phase == Kite::SDK::Phase::Frame && s_Services && count > 0u) {
            s_BatchSetRejected = !s_Services->SetComponent(s_Services->User, s_Owner, entities[0], kTypeSingle, "x", 1u);
            s_BatchRemoveRejected = !s_Services->RemoveComponent(s_Services->User, s_Owner, entities[0], kTypeBatch);
        }
    }

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_StopCount = 0u;
        s_DestroyCount = 0u;
        s_SingleSetRejected = false;
        s_SingleRemoveRejected = false;
        s_BatchSetRejected = false;
        s_BatchRemoveRejected = false;
        s_Services = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        if (!s_Services) return false;
        s_Owner = host->owner_id;

        Kite::SDK::ComponentType t1{};
        t1.StructSize = sizeof(t1);
        t1.TypeId = kTypeSingle;
        t1.Schema = 1u;
        t1.Required = true;
        t1.Create = &Create;
        t1.Destroy = &Destroy;
        t1.Serialize = &Serialize;
        t1.Clone = &Clone;
        t1.Start = &Start;
        t1.Stop = &Stop;
        t1.Update = &UpdateSingle;

        Kite::SDK::ComponentType t2 = t1;
        t2.TypeId = kTypeBatch;
        t2.Update = nullptr;
        t2.UpdateBatch = &UpdateBatch;

        return s_Services->RegisterComponent(s_Services->User, s_Owner, &t1) &&
               s_Services->RegisterComponent(s_Services->User, s_Owner, &t2);
    }
    static void StopPlugin() noexcept { s_Services = nullptr; s_Owner = 0u; }
};

// ---------- Mock Plugin 3: High-Scale Mover Benchmark (v1 vs Batch v2) ----------

struct BenchMoverData {
    float Speed = 1.0f;
};

struct MockBenchSingleModule {
    static constexpr const char* kPluginId = "test.bench.single";
    static constexpr const char* kModuleId = "TestBenchSingleRuntime";
    static constexpr const char* kTypeId = "test.bench.single/Mover";
    inline static const Kite::SDK::RuntimeServices* s_Services = nullptr;
    inline static std::uint64_t s_Owner = 0u;

    static void* Create(void*, Kite::SDK::EntityRef, const char*, std::uint32_t) { return new BenchMoverData{}; }
    static void Destroy(void*, void* p) { delete static_cast<BenchMoverData*>(p); }
    static bool Serialize(void*, const void*, Kite::SDK::TextSink sink, void* user) { return sink(user, "s", 1u); }
    static void* Clone(void*, const void* p, Kite::SDK::EntityRef, const Kite::SDK::EntityRemap*, std::uint32_t) {
        return new BenchMoverData(*static_cast<const BenchMoverData*>(p));
    }
    static void Start(void*, void*, Kite::SDK::EntityRef) {}
    static void Stop(void*, void*, Kite::SDK::EntityRef) {}
    static void Update(void*, void* p, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float dt) {
        const auto* d = static_cast<const BenchMoverData*>(p);
        Kite::SDK::Transform t{};
        if (!s_Services->GetTransform(s_Services->User, s_Owner, entity, &t)) return;
        if (phase == Kite::SDK::Phase::FixedControls) {
            t.Position[0] += d->Speed * dt;
            s_Services->SetTransform(s_Services->User, s_Owner, entity, &t);
        } else if (phase == Kite::SDK::Phase::Late) {
            const float to[3]{t.Position[0], t.Position[1] + 1.0f, t.Position[2]};
            const float color[4]{0.2f, 0.8f, 1.0f, 1.0f};
            s_Services->DebugLine(s_Services->User, s_Owner, entity.Scene, t.Position, to, color);
        }
    }

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Services = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, Kite::SDK::kRuntimeServicesV1Size));
        if (!s_Services) return false;
        s_Owner = host->owner_id;
        Kite::SDK::ComponentType t{};
        t.StructSize = Kite::SDK::kComponentTypeV1Size;
        t.TypeId = kTypeId;
        t.Schema = 1u;
        t.Required = true;
        t.Create = &Create;
        t.Destroy = &Destroy;
        t.Serialize = &Serialize;
        t.Clone = &Clone;
        t.Start = &Start;
        t.Stop = &Stop;
        t.Update = &Update;
        return s_Services->RegisterComponent(s_Services->User, s_Owner, &t);
    }
    static void StopPlugin() noexcept { s_Services = nullptr; s_Owner = 0u; }
};

struct MockBenchBatchModule {
    static constexpr const char* kPluginId = "test.bench.batch";
    static constexpr const char* kModuleId = "TestBenchBatchRuntime";
    static constexpr const char* kTypeId = "test.bench.batch/Mover";
    inline static const Kite::SDK::RuntimeServices* s_Services = nullptr;
    inline static std::uint64_t s_Owner = 0u;
    inline static std::vector<Kite::SDK::Transform> s_ScratchTransforms;
    inline static std::vector<Kite::SDK::DebugLineDesc> s_ScratchLines;

    static void* Create(void*, Kite::SDK::EntityRef, const char*, std::uint32_t) { return new BenchMoverData{}; }
    static void Destroy(void*, void* p) { delete static_cast<BenchMoverData*>(p); }
    static bool Serialize(void*, const void*, Kite::SDK::TextSink sink, void* user) { return sink(user, "b", 1u); }
    static void* Clone(void*, const void* p, Kite::SDK::EntityRef, const Kite::SDK::EntityRemap*, std::uint32_t) {
        return new BenchMoverData(*static_cast<const BenchMoverData*>(p));
    }
    static void Start(void*, void*, Kite::SDK::EntityRef) {}
    static void Stop(void*, void*, Kite::SDK::EntityRef) {}
    static void UpdateBatch(void*, void* const* instances, const Kite::SDK::EntityRef* entities, std::uint32_t count, Kite::SDK::Phase phase, float dt) {
        if (!s_Services || count == 0u) return;
        if (phase == Kite::SDK::Phase::FixedControls) {
            s_ScratchTransforms.resize(count);
            s_Services->BatchGetTransforms(s_Services->User, s_Owner, entities, s_ScratchTransforms.data(), count);
            for (std::uint32_t i = 0u; i < count; ++i) {
                const auto* d = static_cast<const BenchMoverData*>(instances[i]);
                s_ScratchTransforms[i].Position[0] += d->Speed * dt;
            }
            s_Services->BatchSetTransforms(s_Services->User, s_Owner, entities, s_ScratchTransforms.data(), count);
        } else if (phase == Kite::SDK::Phase::Late) {
            s_ScratchTransforms.resize(count);
            s_Services->BatchGetTransforms(s_Services->User, s_Owner, entities, s_ScratchTransforms.data(), count);
            s_ScratchLines.clear();
            s_ScratchLines.reserve(count);
            for (std::uint32_t i = 0u; i < count; ++i) {
                const auto& t = s_ScratchTransforms[i];
                Kite::SDK::DebugLineDesc desc{};
                desc.From[0] = t.Position[0]; desc.From[1] = t.Position[1]; desc.From[2] = t.Position[2];
                desc.To[0] = t.Position[0]; desc.To[1] = t.Position[1] + 1.0f; desc.To[2] = t.Position[2];
                desc.Color[0] = 0.2f; desc.Color[1] = 0.8f; desc.Color[2] = 1.0f; desc.Color[3] = 1.0f;
                desc.DepthTest = 1u;
                s_ScratchLines.push_back(desc);
            }
            s_Services->SubmitDebugLines(s_Services->User, s_Owner, entities[0].Scene, "Vehicle", s_ScratchLines.data(), count);
        }
    }

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Services = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        if (!s_Services) return false;
        s_Owner = host->owner_id;
        Kite::SDK::ComponentType t{};
        t.StructSize = sizeof(t);
        t.TypeId = kTypeId;
        t.Schema = 1u;
        t.Required = true;
        t.Create = &Create;
        t.Destroy = &Destroy;
        t.Serialize = &Serialize;
        t.Clone = &Clone;
        t.Start = &Start;
        t.Stop = &Stop;
        t.UpdateBatch = &UpdateBatch;
        return s_Services->RegisterComponent(s_Services->User, s_Owner, &t);
    }
    static void StopPlugin() noexcept {
        s_ScratchTransforms.clear();
        s_ScratchLines.clear();
        s_Services = nullptr;
        s_Owner = 0u;
    }
};

// ---------- Individual Test Functions ----------

bool Test_V1LegacyStructSizeFallback(Kite::PluginServiceSession& session,
                                     Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    Kite::PluginRuntime::NativePlugin plugin;
    ok &= Check(LoadMockStaticPlugin<MockV1LegacyModule>(session, registry, plugin), "Load v1 legacy plugin");

    Kite::SceneData scene;
    const std::string sec = MakePluginSectionName(MockV1LegacyModule::kTypeId);
    const std::vector<std::string> lines = {
        "      Schema: 1",
        "      Required: true",
        "      EntityReferences: false",
        "      Payload: "
    };
    for (int i = 0; i < 100; ++i) {
        auto e = scene.CreateEntity("V1Ent");
        ok &= Check(scene.DeserializeExtension(e, sec, lines), "Attach v1 legacy component via DeserializeExtension");
    }
    ok &= Check(scene.StartExtensions(), "Start v1 scene extensions");
    ok &= Check(scene.UpdateExtensions(Kite::ExtensionPhase::Frame, 0.016f), "Update v1 Frame");
    ok &= Check(scene.UpdateExtensions(Kite::ExtensionPhase::Late, 0.016f), "Update v1 Late");
    ok &= Check(MockV1LegacyModule::s_TotalUpdates == 200u, "V1 fallback invoked Update 200 times across 2 phases");

    const auto debugLines = scene.ExtractExtensionDebug();
    ok &= Check(debugLines.size() == 100u, "V1 DebugLine emitted 100 lines via OwnerDebugBucket");
    ok &= Check(debugLines.empty() || (debugLines[0].Channel.empty() && debugLines[0].DepthTest && debugLines[0].CodeLease != nullptr),
                "V1 DebugLine carries default empty channel, DepthTest=true, valid CodeLease");

    scene.StopExtensions();
    scene.ClearExtensions();
    ok &= Check(MockV1LegacyModule::s_StopCount == 100u && MockV1LegacyModule::s_DestroyCount == 100u,
                "V1 Stop & Destroy fired for all 100 instances");
    plugin.Stop();
    return ok;
}

bool Test_NonReentrantMutationGuard(Kite::PluginServiceSession& session,
                                    Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    Kite::PluginRuntime::NativePlugin plugin;
    ok &= Check(LoadMockStaticPlugin<MockGuardModule>(session, registry, plugin), "Load guard plugin");

    Kite::SceneData scene;
    auto e = scene.CreateEntity("GuardEnt");
    ok &= Check(scene.DeserializeExtension(e, MakePluginSectionName(MockGuardModule::kTypeSingle),
        {"      Schema: 1", "      Required: true", "      EntityReferences: false", "      Payload: "}), "Attach guard Single");
    ok &= Check(scene.DeserializeExtension(e, MakePluginSectionName(MockGuardModule::kTypeBatch),
        {"      Schema: 1", "      Required: true", "      EntityReferences: false", "      Payload: "}), "Attach guard Batch");

    ok &= Check(scene.StartExtensions(), "Start guard scene");
    ok &= Check(scene.UpdateExtensions(Kite::ExtensionPhase::Frame, 0.016f), "Update guard Frame");
    ok &= Check(MockGuardModule::s_SingleSetRejected && MockGuardModule::s_SingleRemoveRejected,
                "Reentrant SetComponent/RemoveComponent rejected inside Update");
    ok &= Check(MockGuardModule::s_BatchSetRejected && MockGuardModule::s_BatchRemoveRejected,
                "Reentrant SetComponent/RemoveComponent rejected inside UpdateBatch");

    scene.StopExtensions();
    scene.ClearExtensions();
    plugin.Stop();
    return ok;
}

bool Test_SoASwapAndPopAndLinearDestroy(Kite::PluginServiceSession& session,
                                        Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    Kite::PluginRuntime::NativePlugin plugin;
    ok &= Check(LoadMockStaticPlugin<MockGuardModule>(session, registry, plugin), "Load multi-component plugin for Destroy test");

    constexpr std::size_t kCount = 5000u;
    Kite::SceneData scene;
    std::vector<Kite::Entity> entities;
    entities.reserve(kCount);
    const std::string sec1 = MakePluginSectionName(MockGuardModule::kTypeSingle);
    const std::string sec2 = MakePluginSectionName(MockGuardModule::kTypeBatch);
    const std::vector<std::string> lines = {"      Schema: 1", "      Required: true", "      EntityReferences: false", "      Payload: "};
    for (std::size_t i = 0u; i < kCount; ++i) {
        auto e = scene.CreateEntity("E");
        ok &= scene.DeserializeExtension(e, sec1, lines);
        ok &= scene.DeserializeExtension(e, sec2, lines);
        entities.push_back(e);
    }
    ok &= Check(scene.StartExtensions(), "Start 5,000 dual-component entities");

    const auto t0 = std::chrono::steady_clock::now();
    // Mixed front/middle/back deletion pattern to stress swap-and-pop across ActiveCount boundary
    for (std::size_t i = 0u; i < kCount / 2u; ++i) {
        scene.DestroyEntity(entities[i]);
        scene.DestroyEntity(entities[kCount - 1u - i]);
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double destroyMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::cout << "[BENCH] Destroy 5,000 entities x 2 components took " << destroyMs << " ms\n";

    ok &= Check(MockGuardModule::s_StopCount == kCount * 2u, "Stop fired once per destroyed instance (10,000)");
    ok &= Check(MockGuardModule::s_DestroyCount == kCount * 2u, "Destroy fired once per destroyed instance (10,000)");
    ok &= Check(scene.UpdateExtensions(Kite::ExtensionPhase::Frame, 0.016f), "Scene update succeeds cleanly after destroying all instances");
    ok &= Check(destroyMs < 2000.0, "O(k) swap-and-pop Destroy completed in linear time (< 2,000 ms)");

    scene.StopExtensions();
    scene.ClearExtensions();
    plugin.Stop();
    return ok;
}

bool Test_BatchDebugLinesAndChannels(Kite::PluginServiceSession& session,
                                     Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    Kite::PluginRuntime::NativePlugin plugin;
    ok &= Check(LoadMockStaticPlugin<MockGuardModule>(session, registry, plugin), "Load plugin for debug line channel test");

    Kite::SceneData scene;
    auto e = scene.CreateEntity("Dbg");
    ok &= Check(scene.DeserializeExtension(e, MakePluginSectionName(MockGuardModule::kTypeBatch),
        {"      Schema: 1", "      Required: true", "      EntityReferences: false", "      Payload: "}), "Attach entity");

    std::vector<Kite::SDK::DebugLineDesc> vehLines(2500u);
    for (auto& d : vehLines) {
        d.From[0] = 1.f; d.To[1] = 2.f; d.Color[0] = 1.f; d.Color[3] = 1.f; d.DepthTest = 1u;
    }
    std::vector<Kite::SDK::DebugLineDesc> splLines(2500u);
    for (auto& d : splLines) {
        d.From[2] = 3.f; d.To[2] = 4.f; d.Color[1] = 1.f; d.Color[3] = 2.f; d.DepthTest = 0u;
    }

    const auto* api = &session.Services();
    const std::uint64_t owner = plugin.GetHostApi()->owner_id;
    ok &= Check(api->SubmitDebugLines(api->User, owner, scene.GetInstanceId(), "Vehicle", vehLines.data(), 2500u),
                "SubmitDebugLines Vehicle channel succeeded");
    ok &= Check(api->SubmitDebugLines(api->User, owner, scene.GetInstanceId(), "Spline", splLines.data(), 2500u),
                "SubmitDebugLines Spline channel succeeded");

    // Non-finite batch must be rejected atomically without appending lines
    Kite::SDK::DebugLineDesc badLine{};
    badLine.From[0] = std::numeric_limits<float>::quiet_NaN();
    ok &= Check(!api->SubmitDebugLines(api->User, owner, scene.GetInstanceId(), "Bad", &badLine, 1u),
                "SubmitDebugLines rejects non-finite coordinates");

    const auto extracted = scene.ExtractExtensionDebug();
    ok &= Check(extracted.size() == 5000u, "ExtractExtensionDebug returned exact 5,000 lines");
    std::size_t vehCount = 0u, splCount = 0u;
    bool allSharedLease = !extracted.empty();
    for (const auto& l : extracted) {
        if (l.CodeLease != extracted[0].CodeLease) allSharedLease = false;
        if (l.Channel == "Vehicle" && l.DepthTest) ++vehCount;
        if (l.Channel == "Spline" && !l.DepthTest) {
            if (l.Color[3] <= 1.0001f) ++splCount; // clamped to [0,1]
        }
    }
    ok &= Check(vehCount == 2500u && splCount == 2500u, "Channel names, DepthTest flags, and color clamping preserved");
    ok &= Check(allSharedLease, "All lines share hoisted per-owner CodeLease");

    scene.StopExtensions();
    scene.ClearExtensions();
    plugin.Stop();
    return ok;
}

bool Test_ZeroAllocSteadyStateAndBatchSpeedup(Kite::PluginServiceSession& session,
                                               Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    Kite::PluginRuntime::NativePlugin singlePlugin;
    Kite::PluginRuntime::NativePlugin batchPlugin;
    ok &= Check(LoadMockStaticPlugin<MockBenchSingleModule>(session, registry, singlePlugin), "Load single-instance benchmark plugin");
    ok &= Check(LoadMockStaticPlugin<MockBenchBatchModule>(session, registry, batchPlugin), "Load batch v2 benchmark plugin");

    constexpr std::uint32_t kEntities = 5000u;
    constexpr int kWarmupFrames = 3;
    constexpr int kSteadyZeroAllocFrames = 10;
    constexpr int kBenchFrames = 40;
    constexpr float kDt = 0.016f;

    Kite::SceneData singleScene;
    Kite::SceneData batchScene;
    const std::string singleSec = MakePluginSectionName(MockBenchSingleModule::kTypeId);
    const std::string batchSec = MakePluginSectionName(MockBenchBatchModule::kTypeId);
    const std::vector<std::string> payloadLines = {"      Schema: 1", "      Required: true", "      EntityReferences: false", "      Payload: "};

    std::vector<Kite::Entity> singleEnts;
    std::vector<Kite::Entity> batchEnts;
    singleEnts.reserve(kEntities);
    batchEnts.reserve(kEntities);
    for (std::uint32_t i = 0u; i < kEntities; ++i) {
        auto es = singleScene.CreateEntity("S");
        ok &= singleScene.DeserializeExtension(es, singleSec, payloadLines);
        singleEnts.push_back(es);

        auto eb = batchScene.CreateEntity("B");
        ok &= batchScene.DeserializeExtension(eb, batchSec, payloadLines);
        batchEnts.push_back(eb);
    }

    ok &= Check(singleScene.StartExtensions() && batchScene.StartExtensions(), "Start both benchmark scenes");

    auto stepScene = [&](Kite::SceneData& s) {
        s.UpdateExtensions(Kite::ExtensionPhase::Frame, kDt);
        s.UpdateExtensions(Kite::ExtensionPhase::FixedControls, kDt);
        s.UpdateExtensions(Kite::ExtensionPhase::Late, kDt);
    };

    for (int f = 0; f < kWarmupFrames; ++f) {
        stepScene(singleScene);
        stepScene(batchScene);
    }

    // 1. Verify 0 steady-state heap allocations in Host + Batch Plugin
    const auto memBefore = Kite::MemoryTelemetryRegistry::Get().GetSnapshot();
    g_AllocCount.store(0u, std::memory_order_relaxed);
    g_AllocBytes.store(0u, std::memory_order_relaxed);
    g_TrackAllocs.store(true, std::memory_order_seq_cst);
    for (int f = 0; f < kSteadyZeroAllocFrames; ++f) {
        stepScene(batchScene);
    }
    g_TrackAllocs.store(false, std::memory_order_seq_cst);
    const auto memAfter = Kite::MemoryTelemetryRegistry::Get().GetSnapshot();
    ok &= Check(memAfter.TotalPhysicalBytes == memBefore.TotalPhysicalBytes,
                "Engine MemoryTelemetryRegistry TotalPhysicalBytes unchanged in steady state");
    const std::uint64_t steadyAllocs = g_AllocCount.load(std::memory_order_relaxed);
    const std::uint64_t steadyBytes = g_AllocBytes.load(std::memory_order_relaxed);
    std::cout << "[ZERO_ALLOC] Steady-state Host+Plugin allocations over " << kSteadyZeroAllocFrames
              << " frames (N=" << kEntities << "): " << steadyAllocs << " allocs (" << steadyBytes << " bytes)\n";
    ok &= Check(steadyAllocs == 0u, "Zero steady-state heap allocations across Host and Batch Plugin");

    // Integrate M24 MemoryTelemetryRegistry & ProfilerSession verification
    auto& profiler = Kite::ProfilerSession::Get();
    profiler.SetEnabled(true);
    const char* scopeName = profiler.InternName("PluginBatchUpdate_5000");
    const char* scopeCat = profiler.InternName("Plugins");

    // 2. Benchmark Single-Instance v1
    const auto s0 = std::chrono::steady_clock::now();
    for (int f = 0; f < kBenchFrames; ++f) {
        stepScene(singleScene);
    }
    const auto s1 = std::chrono::steady_clock::now();
    const double singleMs = std::chrono::duration<double, std::milli>(s1 - s0).count();

    // 3. Benchmark Batch v2
    const auto b0 = std::chrono::steady_clock::now();
    for (int f = 0; f < kBenchFrames; ++f) {
        profiler.BeginFrame(static_cast<std::uint64_t>(f + 1));
        profiler.EmitScopeBegin(scopeName, scopeCat);
        stepScene(batchScene);
        profiler.EmitScopeEnd();
        profiler.EndFrame();
    }
    const auto b1 = std::chrono::steady_clock::now();
    const double batchMs = std::chrono::duration<double, std::milli>(b1 - b0).count();

    const double speedup = singleMs / (batchMs > 1e-6 ? batchMs : 1e-6);
    std::cout << "[BENCH] N=" << kEntities << " x " << kBenchFrames << " frames (" << CurrentBuildConfig() << "): "
              << "single_v1=" << singleMs << " ms, batch_v2=" << batchMs << " ms, speedup=" << speedup << "x\n";

    // Parity check: after (kWarmupFrames + kSteadyZeroAllocFrames + kBenchFrames) on batch vs (kWarmupFrames + kBenchFrames) on single,
    // advance single by kSteadyZeroAllocFrames so total steps match!
    for (int f = 0; f < kSteadyZeroAllocFrames; ++f) {
        stepScene(singleScene);
    }
    const float expectedX = static_cast<float>(kWarmupFrames + kSteadyZeroAllocFrames + kBenchFrames) * kDt;
    const float singleX0 = singleEnts[0].GetComponent<Kite::TransformComponent>().Translation.x;
    const float batchX0 = batchEnts[0].GetComponent<Kite::TransformComponent>().Translation.x;
    const float singleXN = singleEnts.back().GetComponent<Kite::TransformComponent>().Translation.x;
    const float batchXN = batchEnts.back().GetComponent<Kite::TransformComponent>().Translation.x;
    ok &= Check(std::abs(singleX0 - expectedX) < 1e-2f && std::abs(batchX0 - expectedX) < 1e-2f &&
                std::abs(singleX0 - batchX0) < 1e-3f && std::abs(singleXN - batchXN) < 1e-3f,
                "Exact transform parity between Single-Instance v1 and Batch v2");

    const auto batchDbg = batchScene.ExtractExtensionDebug();
    ok &= Check(batchDbg.size() == kEntities, "Batch v2 debug lines count matches entity count (5,000)");

    const auto summaryPath = std::filesystem::temp_directory_path() / "kite_m25_plugin_batch_summary.json";
    ok &= Check(profiler.ExportSummaryJson(summaryPath), "ProfilerSession::ExportSummaryJson succeeded");
    std::error_code ec;
    std::filesystem::remove(summaryPath, ec);
    profiler.SetEnabled(false);

#ifdef NDEBUG
    ok &= Check(speedup >= 3.0, "Release Batch C-ABI speedup >= 3.0x at N=5,000");
#else
    ok &= Check(speedup >= 1.2, "Debug Batch C-ABI speedup >= 1.2x at N=5,000");
#endif

    singleScene.StopExtensions();
    batchScene.StopExtensions();
    singleScene.ClearExtensions();
    batchScene.ClearExtensions();
    singlePlugin.Stop();
    batchPlugin.Stop();
    return ok;
}

struct MockNavAIModule {
    static constexpr const char* kPluginId = "test.nav.ai";
    static constexpr const char* kModuleId = "TestNavAIRuntime";
    inline static const Kite::SDK::RuntimeServices* s_Services = nullptr;
    inline static const Kite::SDK::NavigationService* s_Nav = nullptr;
    inline static std::uint64_t s_Owner = 0u;
    inline static std::uint32_t s_ProviderCalls = 0u;

    static void ProvideTerrainPatch(void*,
                                    std::uint64_t sceneId,
                                    const float* clipMin3,
                                    const float* clipMax3,
                                    Kite::SDK::NavWalkableEmitFn emit,
                                    void* emitUser) {
        (void)sceneId;
        (void)clipMin3;
        (void)clipMax3;
        ++s_ProviderCalls;
        if (!emit) return;
        // Emit a 20m x 20m ground grid [-10, +10] with Y=0 and Terrain SurfaceTagId (+Y normal)
        constexpr float kVerts[12] = {
            -10.0f, 0.0f, -10.0f,
             10.0f, 0.0f, -10.0f,
            -10.0f, 0.0f,  10.0f,
             10.0f, 0.0f,  10.0f
        };
        constexpr std::uint32_t kIndices[6] = { 0u, 2u, 1u, 1u, 2u, 3u };
        const std::uint32_t tagId = Kite::Navigation::ComputeNavSurfaceTagId("Terrain");
        const std::uint32_t kTags[2] = { tagId, tagId };
        Kite::SDK::NavTriangleChunkPOD chunk{};
        chunk.StructSize = sizeof(chunk);
        chunk.Version = Kite::SDK::Version;
        chunk.VerticesXYZ = kVerts;
        chunk.VertexCount = 4u;
        chunk.Indices = kIndices;
        chunk.IndexCount = 6u;
        chunk.PerTriangleSurfaceTags = kTags;
        chunk.TriangleCount = 2u;
        emit(emitUser, &chunk);
    }

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Services = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, Kite::SDK::kRuntimeServicesV1Size));
        s_Nav = static_cast<const Kite::SDK::NavigationService*>(
            host->get_service(host->user_data, Kite::SDK::NavigationServiceId, sizeof(Kite::SDK::NavigationService)));
        if (!s_Services || !s_Nav) return false;
        s_Owner = host->owner_id;
        return s_Nav->RegisterWalkableGeometryProvider(
            s_Nav->User, s_Owner, 1001u, &ProvideTerrainPatch, nullptr) == Kite::SDK::NavStatus::Ok;
    }

    static void StopPlugin() noexcept {
        // Deliberately DO NOT manually unregister here so owner teardown barrier is exercised!
        s_Services = nullptr;
        s_Nav = nullptr;
        s_Owner = 0u;
    }
};

bool Test_NavigationServiceBatchAndProviderTeardown(Kite::PluginServiceSession& session,
                                                    Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;
    MockNavAIModule::s_ProviderCalls = 0u;

    Kite::PluginRuntime::NativePlugin plugin;
    ok &= Check(LoadMockStaticPlugin<MockNavAIModule>(session, registry, plugin),
                "Load mock NavigationService + WalkableProvider plugin");
    ok &= Check(MockNavAIModule::s_Nav != nullptr &&
                MockNavAIModule::s_Nav->StructSize == sizeof(Kite::SDK::NavigationService) &&
                MockNavAIModule::s_Nav->Version == Kite::SDK::Version,
                "SDK::NavigationServiceId=5 resolved with valid header");
    ok &= Check(Kite::SceneNavigationBridge::GetRegisteredWalkableProviderCount() == 1u,
                "WalkableGeometryProvider registered on bridge");

    Kite::Scene navScene;
    auto volEnt = navScene.CreateEntity("TerrainNavVolume");
    volEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 1.0f, 0.0f });
    auto& vol = volEnt.AddComponent<Kite::NavMeshVolumeComponent>();
    vol.HalfExtents = glm::vec3{ 14.0f, 5.0f, 14.0f };
    vol.GeometrySourceMask = Kite::NavGeoSource_ExternalProviders;
    vol.AgentProfiles[0].MaxAgents = 300u;
    vol.SurfaceAreaRules.push_back(Kite::NavSurfaceAreaMapping{
        "Terrain", static_cast<uint32_t>(Kite::Navigation::NavAreaId::Grass) });

    navScene.PropagateEntityState();
    navScene.UpdateWorldTransforms();

    std::string bakeErr;
    ok &= Check(Kite::SceneNavigationBridge::BakeVolumeSync(navScene, static_cast<entt::entity>(volEnt), &bakeErr),
                "BakeVolumeSync succeeds using ONLY C-ABI WalkableGeometryProvider");
    ok &= Check(MockNavAIModule::s_ProviderCalls >= 1u, "WalkableGeometryProvider callback invoked during bake");
    ok &= Check(vol.BakedNavBytes && !vol.BakedNavBytes->empty() && vol.LastLoadedExternalHash != 0u,
                "External provider produced non-empty BakedNavBytes & non-zero ExternalProviderHash");

    Kite::Navigation::NavMeshAssetData decoded;
    ok &= Check(Kite::Navigation::NavMeshSerializer::DeserializeFromKTDC(*vol.BakedNavBytes, decoded) &&
                (decoded.Meta.Flags & Kite::Navigation::kNavMetaFlag_HasExternalProviders) != 0u,
                "KTDC NAVM Meta flags record HasExternalProviders");

    constexpr std::uint32_t kNavAgents = 256u;
    std::vector<Kite::SDK::EntityRef> agentRefs(kNavAgents);
    std::vector<float> targetsXYZ(kNavAgents * 3u);
    std::vector<Kite::SDK::NavAgentStatePOD> agentStates(kNavAgents);
    const std::uint64_t sceneId = navScene.GetInstanceId();
    for (std::uint32_t i = 0u; i < kNavAgents; ++i) {
        const float x = -6.0f + static_cast<float>(i % 16u) * 0.8f;
        const float z = -6.0f + static_cast<float>(i / 16u) * 0.8f;
        auto e = navScene.CreateEntity("NavAgent");
        e.AddComponent<Kite::TransformComponent>(glm::vec3{ x, 0.0f, z });
        auto& ag = e.AddComponent<Kite::NavAgentComponent>();
        ag.DriveMode = static_cast<std::uint32_t>(Kite::NavAgentDriveMode::TransformOnly);
        agentRefs[i] = Kite::SDK::EntityRef{ sceneId, static_cast<std::uint64_t>(e.GetUUID()) };
        targetsXYZ[i * 3u + 0u] = -x;
        targetsXYZ[i * 3u + 1u] = 0.0f;
        targetsXYZ[i * 3u + 2u] = -z;
    }

    navScene.OnRuntimeStart(nullptr);
    navScene.ExecuteFixedTick(0.016f, nullptr);

    const auto* nav = MockNavAIModule::s_Nav;
    const std::uint64_t navOwner = MockNavAIModule::s_Owner;

    // Single query checks
    float pts[96]{};
    std::uint32_t ptCount = 0u;
    std::uint32_t pathStatus = 99u;
    const float start3[3] = { -6.0f, 0.0f, -6.0f };
    const float end3[3] = { 6.0f, 0.0f, 6.0f };
    ok &= Check(nav->FindPath(nav->User, navOwner, sceneId, 0u, start3, end3, nullptr, nullptr, pts, 32u, &ptCount, &pathStatus) == Kite::SDK::NavStatus::Ok &&
                ptCount >= 2u && pathStatus == static_cast<std::uint32_t>(Kite::Navigation::NavPathStatus::Success),
                "NavigationService::FindPath succeeds across external Terrain provider mesh");

    Kite::SDK::NavRaycastHitPOD rayHit{};
    ok &= Check(nav->Raycast(nav->User, navOwner, sceneId, 0u, start3, end3, nullptr, nullptr, &rayHit) == Kite::SDK::NavStatus::Ok &&
                rayHit.Hit == 0u,
                "NavigationService::Raycast succeeds across open terrain");

    Kite::SDK::NavPointSamplePOD nearest{};
    const float queryPt[3] = { 0.0f, 1.0f, 0.0f };
    ok &= Check(nav->FindNearestPoint(nav->User, navOwner, sceneId, 0u, queryPt, nullptr, nullptr, &nearest) == Kite::SDK::NavStatus::Ok &&
                nearest.Valid == 1u &&
                nearest.AreaId == static_cast<std::uint8_t>(Kite::Navigation::NavAreaId::Grass),
                "NavigationService::FindNearestPoint preserves Grass area from Terrain SurfaceTag");

    Kite::SDK::NavPointSamplePOD randPt{};
    ok &= Check(nav->FindRandomPoint(nav->User, navOwner, sceneId, 0u, nullptr, 42u, &randPt) == Kite::SDK::NavStatus::Ok &&
                randPt.Valid == 1u,
                "NavigationService::FindRandomPoint succeeds");

    // Warmup batch calls before zero-alloc measurement
    for (int w = 0; w < 3; ++w) {
        (void)nav->BatchSetAgentDestinations(nav->User, navOwner, agentRefs.data(), targetsXYZ.data(), kNavAgents);
        (void)nav->BatchGetAgentStates(nav->User, navOwner, agentRefs.data(), agentStates.data(), kNavAgents);
        (void)nav->BatchStopAgents(nav->User, navOwner, agentRefs.data(), kNavAgents);
    }

    g_AllocCount.store(0u, std::memory_order_relaxed);
    g_AllocBytes.store(0u, std::memory_order_relaxed);
    g_TrackAllocs.store(true, std::memory_order_seq_cst);
    std::uint32_t sumSet = 0u, sumGet = 0u, sumStop = 0u;
    for (int it = 0; it < 20; ++it) {
        sumSet += nav->BatchSetAgentDestinations(nav->User, navOwner, agentRefs.data(), targetsXYZ.data(), kNavAgents);
        sumGet += nav->BatchGetAgentStates(nav->User, navOwner, agentRefs.data(), agentStates.data(), kNavAgents);
        sumStop += nav->BatchStopAgents(nav->User, navOwner, agentRefs.data(), kNavAgents);
    }
    g_TrackAllocs.store(false, std::memory_order_seq_cst);
    const std::uint64_t navSteadyAllocs = g_AllocCount.load(std::memory_order_relaxed);
    std::cout << "[ZERO_ALLOC] NavigationService Batch (N=256 x 20): set=" << sumSet
              << ", get=" << sumGet << ", stop=" << sumStop << ", allocs=" << navSteadyAllocs << "\n";
    ok &= Check(sumSet == kNavAgents * 20u && sumGet == kNavAgents * 20u && sumStop == kNavAgents * 20u,
                "BatchSetAgentDestinations/BatchGetAgentStates/BatchStopAgents processed all 256 agents");
    ok &= Check(navSteadyAllocs == 0u, "Zero steady-state heap allocations in NavigationService batch C-ABI");

    ok &= Check(nav->BatchSetAgentDestinations(nav->User, navOwner, agentRefs.data(), targetsXYZ.data(), kNavAgents) == kNavAgents,
                "BatchSetAgentDestinations re-arms 256 targets");
    navScene.ExecuteFixedTick(0.02f, nullptr);
    ok &= Check(nav->BatchGetAgentStates(nav->User, navOwner, agentRefs.data(), agentStates.data(), kNavAgents) == kNavAgents &&
                agentStates[0].Active == 1u && agentStates[0].HasTarget == 1u,
                "BatchGetAgentStates observes active DetourCrowd target after FixedUpdate");

    navScene.OnRuntimeStop();

    // Unload plugin -> PluginServiceSession::State::StopOwner must clean up walkable providers automatically
    const std::uint32_t callsBeforeUnload = MockNavAIModule::s_ProviderCalls;
    plugin.Stop();
    ok &= Check(Kite::SceneNavigationBridge::GetRegisteredWalkableProviderCount() == 0u,
                "Owner teardown automatically unregisters WalkableGeometryProvider without dangling callback");
    vol.BakedNavBytes.reset();
    std::string afterUnloadErr;
    ok &= Check(Kite::SceneNavigationBridge::BakeVolumeSync(navScene, static_cast<entt::entity>(volEnt), &afterUnloadErr) &&
                MockNavAIModule::s_ProviderCalls == callsBeforeUnload &&
                vol.LastLoadedExternalHash == 0u,
                "Bake after unload never invokes unloaded provider and clears ExternalProviderHash");
    return ok;
}

struct MockWeatherPluginModule {
    static constexpr const char* kPluginId = "test.weather.env";
    static constexpr const char* kModuleId = "TestWeatherRuntime";
    inline static const Kite::SDK::RuntimeServices* s_Services = nullptr;
    inline static const Kite::SDK::EnvironmentService* s_Env = nullptr;
    inline static std::uint64_t s_Owner = 0u;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Services = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, Kite::SDK::kRuntimeServicesV1Size));
        s_Env = static_cast<const Kite::SDK::EnvironmentService*>(
            host->get_service(host->user_data, Kite::SDK::EnvironmentServiceId, sizeof(Kite::SDK::EnvironmentService)));
        s_Owner = host->owner_id;
        return s_Services != nullptr && s_Env != nullptr;
    }

    static void StopPlugin() noexcept {
        // Deliberately leave active weather overrides to verify automatic StopOwner teardown.
        s_Services = nullptr;
        s_Env = nullptr;
        s_Owner = 0u;
    }
};

bool Test_EnvironmentServiceBatchAndOverrideTeardown(Kite::PluginServiceSession& session,
                                                    Kite::PluginRuntime::RegistrationRegistry& registry) {
    bool ok = true;

    Kite::PluginRuntime::NativePlugin plugin;
    ok &= Check(LoadMockStaticPlugin<MockWeatherPluginModule>(session, registry, plugin),
                "Load service-only Weather plugin");
    const auto* env = MockWeatherPluginModule::s_Env;
    const std::uint64_t owner = MockWeatherPluginModule::s_Owner;
    ok &= Check(env != nullptr &&
                env->StructSize == sizeof(Kite::SDK::EnvironmentService) &&
                env->Version == Kite::SDK::Version,
                "SDK::EnvironmentServiceId=6 resolved with valid header");
    if (!env) return false;

    Kite::Scene sceneA;
    Kite::Scene sceneB;
    {
        auto gw = sceneA.CreateEntity("WindA");
        auto& g = gw.AddComponent<Kite::GlobalWindComponent>();
        g.Enabled = true;
        g.Direction = glm::vec3{ 1.0f, 0.0f, 0.0f };
        g.BaseSpeed = 8.0f;
        g.GustStrength = 0.0f;
        g.TurbulenceStrength = 0.0f;
    }
    {
        auto gw = sceneB.CreateEntity("WindB");
        auto& g = gw.AddComponent<Kite::GlobalWindComponent>();
        g.Enabled = true;
        g.Direction = glm::vec3{ 0.0f, 0.0f, 1.0f };
        g.BaseSpeed = 5.0f;
        g.GustStrength = 0.0f;
        g.TurbulenceStrength = 0.0f;
    }

    sceneA.OnRuntimeStart(nullptr);
    sceneB.OnRuntimeStart(nullptr);
    sceneA.ExecuteFixedTick(1.0f / 60.0f, nullptr);
    sceneB.ExecuteFixedTick(1.0f / 60.0f, nullptr);

    const std::uint64_t sceneAId = sceneA.GetInstanceId();
    const float probePos[3] = { 1.0f, 2.0f, 3.0f };
    Kite::SDK::WindSamplePOD sample{};
    ok &= Check(env->SampleWind(env->User, owner, sceneAId, probePos, 0xFFFFFFFFu, &sample) == Kite::SDK::EnvironmentStatus::Ok &&
                std::abs(sample.Speed - 8.0f) < 1e-3f &&
                std::abs(sample.Velocity[0] - 8.0f) < 1e-3f,
                "EnvironmentService::SampleWind returns scene A baseline wind");

    constexpr std::uint32_t kBatchCount = 10000u;
    std::vector<float> batchPos(static_cast<size_t>(kBatchCount) * 3u);
    std::vector<float> batchVel(static_cast<size_t>(kBatchCount) * 3u, 0.0f);
    for (std::uint32_t i = 0; i < kBatchCount; ++i) {
        batchPos[i * 3u + 0u] = static_cast<float>(i) * 0.25f;
        batchPos[i * 3u + 1u] = 2.0f;
        batchPos[i * 3u + 2u] = -1.5f;
    }

    // Warmup before allocation measurement
    for (int w = 0; w < 2; ++w) {
        (void)env->BatchSampleWind(env->User, owner, sceneAId, batchPos.data(), batchVel.data(), kBatchCount, 0xFFFFFFFFu);
    }

    g_AllocCount.store(0u, std::memory_order_relaxed);
    g_AllocBytes.store(0u, std::memory_order_relaxed);
    g_TrackAllocs.store(true, std::memory_order_seq_cst);
    const std::uint32_t sampledCount = env->BatchSampleWind(
        env->User, owner, sceneAId, batchPos.data(), batchVel.data(), kBatchCount, 0xFFFFFFFFu);
    g_TrackAllocs.store(false, std::memory_order_seq_cst);
    const std::uint64_t envBatchAllocs = g_AllocCount.load(std::memory_order_relaxed);
    std::cout << "[ZERO_ALLOC] EnvironmentService::BatchSampleWind (N=10000): count=" << sampledCount
              << ", allocs=" << envBatchAllocs << "\n";
    ok &= Check(sampledCount == kBatchCount && envBatchAllocs == 0u &&
                std::abs(batchVel[0] - 8.0f) < 1e-3f,
                "EnvironmentService::BatchSampleWind completes 10,000 points with zero heap allocations");

    Kite::SDK::WeatherWindOverridePOD ov{};
    ov.StructSize = sizeof(ov);
    ov.Version = Kite::SDK::Version;
    ov.Direction[0] = 0.0f; ov.Direction[1] = 1.0f; ov.Direction[2] = 0.0f;
    ov.BaseSpeed = 30.0f;
    ov.Enabled = 1u;
    ok &= Check(env->SetWeatherWindOverride(env->User, owner, sceneAId, &ov) == Kite::SDK::EnvironmentStatus::Ok,
                "EnvironmentService::SetWeatherWindOverride succeeds on sceneA");
    ok &= Check(sceneA.GetWindField().HasWeatherOverride() && !sceneB.GetWindField().HasWeatherOverride(),
                "WeatherWindOverride stays scoped strictly to target sceneA (sceneB isolated)");

    Kite::SDK::WindSamplePOD ovSample{};
    ok &= Check(env->SampleWind(env->User, owner, sceneAId, probePos, 0xFFFFFFFFu, &ovSample) == Kite::SDK::EnvironmentStatus::Ok &&
                std::abs(ovSample.Speed - 30.0f) < 1e-3f && std::abs(ovSample.Velocity[1] - 30.0f) < 1e-3f,
                "EnvironmentService::SampleWind observes active weather wind override");

    // Unload service-only plugin without clearing override -> StopOwner must clear override automatically
    plugin.Stop();
    ok &= Check(!sceneA.GetWindField().HasWeatherOverride() &&
                std::abs(sceneA.GetWindField().Sample({ 1.0f, 2.0f, 3.0f }, sceneA.GetDeterministicSimTimeSeconds()).Speed - 8.0f) < 1e-3f,
                "Owner teardown automatically clears active WeatherWindOverride for service-only plugin");

    // Reload plugin, re-apply override, and confirm Scene::OnRuntimeStop clears active overrides
    ok &= Check(LoadMockStaticPlugin<MockWeatherPluginModule>(session, registry, plugin),
                "Reload Weather plugin for OnRuntimeStop check");
    env = MockWeatherPluginModule::s_Env;
    ok &= Check(env->SetWeatherWindOverride(env->User, MockWeatherPluginModule::s_Owner, sceneAId, &ov) == Kite::SDK::EnvironmentStatus::Ok &&
                sceneA.GetWindField().HasWeatherOverride(),
                "Re-applied WeatherWindOverride active prior to OnRuntimeStop");
    sceneA.OnRuntimeStop();
    ok &= Check(!sceneA.GetWindField().HasWeatherOverride(),
                "Scene::OnRuntimeStop clears active WeatherWindOverride so Edit scene reverts to baseline");

    sceneB.OnRuntimeStop();
    plugin.Stop();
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
    ok &= Test_V1LegacyStructSizeFallback(session, registry);
    ok &= Test_NonReentrantMutationGuard(session, registry);
    ok &= Test_SoASwapAndPopAndLinearDestroy(session, registry);
    ok &= Test_BatchDebugLinesAndChannels(session, registry);
    ok &= Test_ZeroAllocSteadyStateAndBatchSpeedup(session, registry);
    ok &= Test_NavigationServiceBatchAndProviderTeardown(session, registry);
    ok &= Test_EnvironmentServiceBatchAndOverrideTeardown(session, registry);

    session.Stop();
    subsystems.ShutdownAll();

    if (!ok) {
        std::cerr << "KitePluginBatchTests FAILED\n";
        return 1;
    }
    std::cout << "KitePluginBatchTests PASSED\n";
    return 0;
}
