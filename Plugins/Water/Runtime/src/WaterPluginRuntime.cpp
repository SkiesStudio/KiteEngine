#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteWater/NativeWater.hpp>
#include <KiteWater/WaterInternal.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace {

constexpr std::uint64_t kWaterSpatialProviderId = 0x57415452504C4731ull;

void OnTerrainDeformEvent(void*,
                          std::uint64_t sceneId,
                          const char*,
                          const void* payloadBytes,
                          std::uint32_t byteSize) {
    if (!payloadBytes || byteSize < sizeof(Kite::SDK::Contracts::TerrainDeformEventV1)) return;
    Kite::SDK::Contracts::TerrainDeformEventV1 evt{};
    std::memcpy(&evt, payloadBytes, sizeof(evt));
    const std::uint64_t sid = (evt.SceneId != 0ull) ? evt.SceneId : sceneId;
    if (sid == 0ull || !std::isfinite(evt.RadiusMeters) || evt.RadiusMeters <= 0.0f) return;

    Kite::SDK::WorldWaterSamplePOD ws{};
    ws.StructSize = sizeof(ws);
    ws.Version = Kite::SDK::Version;
    if (!KiteWater::EvaluateLocalWaterSpatialSurfaceD(sid, evt.WorldPositionD[0], evt.WorldPositionD[2], &ws) ||
        ws.Valid == 0u) {
        return;
    }
    const double lowestGroundY = evt.WorldPositionD[1] + static_cast<double>(evt.DepthDeltaMeters);
    const double highestSplashY = evt.WorldPositionD[1] + static_cast<double>(evt.RadiusMeters);
    if (lowestGroundY <= ws.SurfaceHeightD + 0.5 &&
        highestSplashY >= ws.SurfaceHeightD - static_cast<double>(std::max(ws.WaterDepth, 2.0f))) {
        KiteWater::SyncOceanAndLakeBodiesToRenderer(sid);
    }
}

bool QueryWaterSurfaceD(void*,
                        std::uint64_t sceneId,
                        double worldX,
                        double worldZ,
                        Kite::SDK::WorldWaterSamplePOD* outSample) {
    return KiteWater::EvaluateLocalWaterSpatialSurfaceD(sceneId, worldX, worldZ, outSample);
}

std::uint32_t BatchQueryWaterSurfaceD(void*,
                                      std::uint64_t sceneId,
                                      const double* worldXZ2,
                                      std::uint32_t count,
                                      Kite::SDK::WorldWaterSamplePOD* outSamples) {
    return KiteWater::BatchEvaluateLocalWaterSpatialSurfaceD(sceneId, worldXZ2, count, outSamples);
}

bool BusSampleWaterSurface(void*,
                           std::uint64_t sceneId,
                           double worldX,
                           double worldZ,
                           Kite::SDK::Contracts::WaterSurfaceSampleV1* outSample) {
    if (!outSample) return false;
    *outSample = {};
    outSample->StructSize = sizeof(*outSample);
    outSample->Version = Kite::SDK::Version;

    Kite::SDK::WorldWaterSamplePOD pod{};
    pod.StructSize = sizeof(pod);
    pod.Version = Kite::SDK::Version;
    const auto& host = KiteWater::GetWaterHostContext();
    bool ok = false;
    if (host.WorldQuery && host.WorldQuery->StructSize >= Kite::SDK::kWorldQueryServiceV4Size &&
        host.WorldQuery->SampleWaterSurfaceD && host.OwnerId != 0ull) {
        ok = (host.WorldQuery->SampleWaterSurfaceD(
                  host.WorldQuery->User, host.OwnerId, sceneId, worldX, worldZ, &pod) ==
              Kite::SDK::WorldQueryStatus::Ok) && (pod.Valid != 0u);
    } else {
        ok = KiteWater::EvaluateLocalWaterSpatialSurfaceD(sceneId, worldX, worldZ, &pod);
    }
    if (!ok) return false;

    outSample->Found = 1u;
    outSample->BodyKind = pod.BodyKind;
    outSample->Flags = pod.Flags;
    outSample->SurfaceHeightD = pod.SurfaceHeightD;
    outSample->WaterDepth = pod.WaterDepth;
    outSample->FluidDensity = pod.FluidDensity;
    outSample->Turbidity = pod.Turbidity;
    outSample->ShoreDistanceMeters = pod.ShoreDistanceMeters;
    std::memcpy(outSample->Normal, pod.Normal, sizeof(pod.Normal));
    std::memcpy(outSample->FlowVelocity, pod.FlowVelocity, sizeof(pod.FlowVelocity));
    std::memcpy(outSample->WaveVelocity, pod.WaveVelocity, sizeof(pod.WaveVelocity));
    outSample->WaterEntityUUID = pod.WaterEntityUUID;
    return true;
}

Kite::SDK::Contracts::WaterSurfaceInterfaceV1 g_WaterBusInterface{
    sizeof(Kite::SDK::Contracts::WaterSurfaceInterfaceV1),
    Kite::SDK::Version,
    nullptr,
    &BusSampleWaterSurface
};

template <typename T>
void UntrackBody(T* comp) noexcept {
    if constexpr (std::is_same_v<T, KiteWater::NativeOceanWater>) {
        KiteWater::UntrackOceanComponent(comp);
    } else if constexpr (std::is_same_v<T, KiteWater::NativeLakeWater>) {
        KiteWater::UntrackLakeComponent(comp);
    } else if constexpr (std::is_same_v<T, KiteWater::NativeWaterVolume>) {
        KiteWater::UntrackVolumeComponent(comp);
    } else if constexpr (std::is_same_v<T, KiteWater::NativeBuoyancyComponent>) {
        KiteWater::UntrackBuoyancyComponent(comp);
    } else if constexpr (std::is_same_v<T, KiteWater::NativeWakeEmitterComponent>) {
        KiteWater::UntrackWakeComponent(comp);
    }
}

template <typename T>
void TrackBody(T* comp) noexcept {
    if constexpr (std::is_same_v<T, KiteWater::NativeOceanWater>) {
        KiteWater::TrackOceanComponent(comp);
    } else if constexpr (std::is_same_v<T, KiteWater::NativeLakeWater>) {
        KiteWater::TrackLakeComponent(comp);
    } else if constexpr (std::is_same_v<T, KiteWater::NativeWaterVolume>) {
        KiteWater::TrackVolumeComponent(comp);
    } else if constexpr (std::is_same_v<T, KiteWater::NativeBuoyancyComponent>) {
        KiteWater::TrackBuoyancyComponent(comp);
    } else if constexpr (std::is_same_v<T, KiteWater::NativeWakeEmitterComponent>) {
        KiteWater::TrackWakeComponent(comp);
    }
}

template <typename T>
void DestroyRendererWaterHandle(T* comp) noexcept {
    if constexpr (std::is_same_v<T, KiteWater::NativeOceanWater> ||
                  std::is_same_v<T, KiteWater::NativeLakeWater> ||
                  std::is_same_v<T, KiteWater::NativeWaterVolume>) {
        const auto& host = KiteWater::GetWaterHostContext();
        if (!comp || comp->SceneId == 0ull || host.OwnerId == 0ull || !host.ProcGeo) return;
        if (comp->RendererWaterId != 0ull && host.ProcGeo->DestroyWaterBody) {
            (void)host.ProcGeo->DestroyWaterBody(
                host.ProcGeo->User, host.OwnerId, comp->SceneId, comp->RendererWaterId);
            comp->RendererWaterId = 0ull;
        }
        if constexpr (std::is_same_v<T, KiteWater::NativeOceanWater>) {
            if (comp->ClipmapProxyId != 0ull && host.ProcGeo->DestroyMeshProxy) {
                (void)host.ProcGeo->DestroyMeshProxy(
                    host.ProcGeo->User, host.OwnerId, comp->SceneId, comp->ClipmapProxyId);
                comp->ClipmapProxyId = 0ull;
            }
            comp->HasClipmapOrigin = false;
        } else if constexpr (std::is_same_v<T, KiteWater::NativeLakeWater>) {
            if (comp->RenderProxyId != 0ull && host.ProcGeo->DestroyMeshProxy) {
                (void)host.ProcGeo->DestroyMeshProxy(
                    host.ProcGeo->User, host.OwnerId, comp->SceneId, comp->RenderProxyId);
                comp->RenderProxyId = 0ull;
            }
        }
    }
}

template <typename T>
void* CreateWaterComp(void*, Kite::SDK::EntityRef entity, const char* payload, std::uint32_t bytes) {
    auto* comp = new T();
    comp->SceneId = entity.Scene;
    comp->EntityId = entity.Entity;
    if (payload && bytes > 0u) {
        (void)comp->Read(std::string(payload, bytes));
    }
    TrackBody(comp);
    return comp;
}

template <typename T>
void DestroyWaterComp(void*, void* instance) {
    auto* comp = static_cast<T*>(instance);
    if (comp) {
        DestroyRendererWaterHandle(comp);
        UntrackBody(comp);
    }
    delete comp;
}

template <typename T>
bool SerializeWaterComp(void*, const void* instance, Kite::SDK::TextSink sink, void* sinkUser) {
    if (!instance || !sink) return false;
    const std::string encoded = static_cast<const T*>(instance)->Write();
    if (encoded.empty()) return false;
    return sink(sinkUser, encoded.data(), static_cast<std::uint32_t>(encoded.size()));
}

template <typename T>
void* CloneWaterComp(void*,
                     const void* instance,
                     Kite::SDK::EntityRef destination,
                     const Kite::SDK::EntityRemap* remaps,
                     std::uint32_t remapCount) {
    if (!instance) return nullptr;
    auto* copy = new T(*static_cast<const T*>(instance));
    copy->SceneId = destination.Scene;
    copy->EntityId = destination.Entity;
    copy->Running = false;
    if constexpr (std::is_same_v<T, KiteWater::NativeOceanWater> ||
                  std::is_same_v<T, KiteWater::NativeLakeWater> ||
                  std::is_same_v<T, KiteWater::NativeWaterVolume>) {
        copy->RendererWaterId = 0ull;
    }
    copy->RemapEntities(remaps, remapCount);
    TrackBody(copy);
    return copy;
}

template <typename T>
void StartWaterComp(void*, void* instance, Kite::SDK::EntityRef entity) {
    if (auto* comp = static_cast<T*>(instance)) {
        comp->SceneId = entity.Scene;
        comp->EntityId = entity.Entity;
        comp->Running = true;
        TrackBody(comp);
        if constexpr (std::is_same_v<T, KiteWater::NativeOceanWater> ||
                      std::is_same_v<T, KiteWater::NativeLakeWater> ||
                      std::is_same_v<T, KiteWater::NativeWaterVolume>) {
            KiteWater::AdvanceWaterSceneFrame(entity.Scene, 0.0f);
            KiteWater::FinishWaterSceneFrame(entity.Scene);
        }
    }
}

template <typename T>
void StopWaterComp(void*, void* instance, Kite::SDK::EntityRef) {
    if (auto* comp = static_cast<T*>(instance)) {
        comp->Running = false;
        DestroyRendererWaterHandle(comp);
    }
}

void UpdateWaterSurfaceBatch(void*,
                             void* const* instances,
                             const Kite::SDK::EntityRef* entities,
                             std::uint32_t count,
                             Kite::SDK::Phase phase,
                             float dt) {
    (void)instances;
    if (!entities || count == 0u) return;
    const std::uint64_t sceneId = entities[0].Scene;
    if (phase == Kite::SDK::Phase::Frame) {
        KiteWater::AdvanceWaterSceneFrame(sceneId, dt);
    } else if (phase == Kite::SDK::Phase::Late) {
        KiteWater::FinishWaterSceneFrame(sceneId);
    }
}

void UpdateBuoyancyBatch(void*,
                         void* const* instances,
                         const Kite::SDK::EntityRef* entities,
                         std::uint32_t count,
                         Kite::SDK::Phase phase,
                         float dt) {
    if (phase != Kite::SDK::Phase::FixedControls || !instances || count == 0u) return;
    KiteWater::StepBuoyancyBatch(
        reinterpret_cast<KiteWater::NativeBuoyancyComponent* const*>(instances),
        entities, count, dt);
}

void UpdateWakeBatch(void*,
                     void* const* instances,
                     const Kite::SDK::EntityRef* entities,
                     std::uint32_t count,
                     Kite::SDK::Phase phase,
                     float dt) {
    if (phase != Kite::SDK::Phase::PostPhysics || !instances || count == 0u) return;
    KiteWater::StepWakeEmitterBatch(
        reinterpret_cast<KiteWater::NativeWakeEmitterComponent* const*>(instances),
        entities, count, dt);
}

template <typename T>
bool RegisterWaterComponentType(const char* typeId,
                                bool containsEntityRefs,
                                void (*updateBatchFn)(void*, void* const*, const Kite::SDK::EntityRef*,
                                                      std::uint32_t, Kite::SDK::Phase, float)) {
    const auto& host = KiteWater::GetWaterHostContext();
    if (!host.Runtime || !host.Runtime->RegisterComponent || host.OwnerId == 0ull) return false;
    Kite::SDK::ComponentType type{};
    type.StructSize = sizeof(type);
    type.TypeId = typeId;
    type.Schema = 1u;
    type.Required = false;
    type.ContainsEntityReferences = containsEntityRefs;
    type.Create = &CreateWaterComp<T>;
    type.Destroy = &DestroyWaterComp<T>;
    type.Serialize = &SerializeWaterComp<T>;
    type.Clone = &CloneWaterComp<T>;
    type.Start = &StartWaterComp<T>;
    type.Stop = &StopWaterComp<T>;
    type.UpdateBatch = updateBatchFn;
    return host.Runtime->RegisterComponent(host.Runtime->User, host.OwnerId, &type);
}

} // namespace

#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
#endif

KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    try {
        if (!host || host->struct_size != sizeof(*host) ||
            host->abi_version != Kite::PluginRuntime::kPluginAbiVersion || !host->get_service) {
            return false;
        }
        const auto* runtimeSvc = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        if (!runtimeSvc || runtimeSvc != KiteRuntimeHost_GetV1()) return false;

        auto& ctx = KiteWater::GetWaterHostContext();
        ctx = {};
        ctx.Runtime = runtimeSvc;
        ctx.OwnerId = host->owner_id;
        ctx.Physics = static_cast<const Kite::SDK::PhysicsService*>(
            host->get_service(host->user_data, Kite::SDK::PhysicsServiceId, sizeof(Kite::SDK::PhysicsService)));
        ctx.Environment = static_cast<const Kite::SDK::EnvironmentService*>(
            host->get_service(host->user_data, Kite::SDK::EnvironmentServiceId, sizeof(Kite::SDK::EnvironmentService)));
        ctx.ProcGeo = static_cast<const Kite::SDK::ProceduralGeometryService*>(
            host->get_service(host->user_data, Kite::SDK::ProceduralGeometryServiceId,
                              sizeof(Kite::SDK::ProceduralGeometryService)));
        ctx.Bus = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        ctx.WorldQuery = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));
        ctx.SimScale = static_cast<const Kite::SDK::SimulationScaleService*>(
            host->get_service(host->user_data, Kite::SDK::SimulationScaleServiceId, sizeof(Kite::SDK::SimulationScaleService)));

        if (ctx.WorldQuery && ctx.WorldQuery->StructSize >= Kite::SDK::kWorldQueryServiceV4Size &&
            ctx.WorldQuery->RegisterWaterSurfaceProviderD) {
            (void)ctx.WorldQuery->RegisterWaterSurfaceProviderD(
                ctx.WorldQuery->User, ctx.OwnerId, kWaterSpatialProviderId,
                &QueryWaterSurfaceD, &BatchQueryWaterSurfaceD, nullptr);
        }
        if (ctx.Bus && ctx.Bus->RegisterPluginInterface) {
            (void)ctx.Bus->RegisterPluginInterface(
                ctx.Bus->User, ctx.OwnerId,
                Kite::SDK::Contracts::kWaterSurfaceInterfaceV1,
                &g_WaterBusInterface, sizeof(g_WaterBusInterface));
        }
        if (ctx.Bus && ctx.Bus->SubscribePluginEvent) {
            (void)ctx.Bus->SubscribePluginEvent(
                ctx.Bus->User, ctx.OwnerId,
                Kite::SDK::Contracts::kTerrainDeformEventTopic,
                &OnTerrainDeformEvent, nullptr, &ctx.TerrainDeformSubId);
        }

        return RegisterWaterComponentType<KiteWater::NativeOceanWater>("kite.water/Ocean", false, &UpdateWaterSurfaceBatch) &&
               RegisterWaterComponentType<KiteWater::NativeLakeWater>("kite.water/Lake", false, &UpdateWaterSurfaceBatch) &&
               RegisterWaterComponentType<KiteWater::NativeWaterVolume>("kite.water/WaterVolume", false, &UpdateWaterSurfaceBatch) &&
               RegisterWaterComponentType<KiteWater::NativeBuoyancyComponent>("kite.water/Buoyancy", true, &UpdateBuoyancyBatch) &&
               RegisterWaterComponentType<KiteWater::NativeWakeEmitterComponent>("kite.water/WakeEmitter", true, &UpdateWakeBatch);
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    auto& ctx = KiteWater::GetWaterHostContext();
    if (ctx.Bus && ctx.Bus->UnsubscribePluginEvent && ctx.TerrainDeformSubId != 0ull && ctx.OwnerId != 0ull) {
        (void)ctx.Bus->UnsubscribePluginEvent(ctx.Bus->User, ctx.OwnerId, ctx.TerrainDeformSubId);
        ctx.TerrainDeformSubId = 0ull;
    }
    if (ctx.Bus && ctx.Bus->UnregisterPluginInterface && ctx.OwnerId != 0ull) {
        (void)ctx.Bus->UnregisterPluginInterface(
            ctx.Bus->User, ctx.OwnerId, Kite::SDK::Contracts::kWaterSurfaceInterfaceV1);
    }
    if (ctx.WorldQuery && ctx.WorldQuery->StructSize >= Kite::SDK::kWorldQueryServiceV4Size &&
        ctx.WorldQuery->UnregisterWaterSurfaceProvider && ctx.OwnerId != 0ull) {
        (void)ctx.WorldQuery->UnregisterWaterSurfaceProvider(
            ctx.WorldQuery->User, ctx.OwnerId, kWaterSpatialProviderId);
    }
    KiteWater::ClearAllTrackedWaterState();
    ctx = {};
}
