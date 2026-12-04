#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteFoliage/FoliageContainer.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {

using Data = KiteFoliage::NativeFoliageVolume;

const Kite::SDK::RuntimeServices* services = nullptr;
const Kite::SDK::ProceduralGeometryService* procGeoService = nullptr;
const Kite::SDK::PhysicsService* physicsService = nullptr;
const Kite::SDK::NavigationService* navService = nullptr;
const Kite::SDK::AssetIOService* assetIOService = nullptr;
const Kite::SDK::WorldQueryService* worldQueryService = nullptr;
const Kite::SDK::PluginBusService* busService = nullptr;
const Kite::SDK::SimulationScaleService* simScaleService = nullptr;
std::uint64_t g_Owner = 0ull;

std::mutex g_VolumesMutex;
std::vector<Data*> g_TrackedVolumes;

void SyncVolumeBatchesToGPU(Data& data) {
    if (!procGeoService || !procGeoService->UpsertInstancedBatch || g_Owner == 0ull || data.SceneId == 0ull) {
        return;
    }
    for (auto& cell : data.Cells) {
        for (const auto& sp : cell.Species) {
            if (sp.Instances.empty()) continue;
            Kite::SDK::InstancedBatchDescPOD desc{};
            desc.StructSize = sizeof(desc);
            desc.Version = Kite::SDK::Version;
            desc.SpeciesId = sp.SpeciesId.c_str();
            desc.MaterialPath = sp.MaterialPath.c_str();
            const char* meshPtrs[4]{
                sp.MeshPaths[0].c_str(), sp.MeshPaths[1].c_str(),
                sp.MeshPaths[2].c_str(), sp.MeshPaths[3].c_str()
            };
            desc.MeshPaths = meshPtrs;
            desc.LODDistances = sp.LODDistances.data();
            desc.LODCount = std::clamp<std::uint32_t>(sp.LODCount, 1u, 4u);
            desc.ShadowPolicy = sp.ShadowPolicy;
            desc.Visible = data.Visible ? 1u : 0u;
            std::copy_n(cell.BoundsMin.begin(), 3, desc.BoundsMin);
            std::copy_n(cell.BoundsMax.begin(), 3, desc.BoundsMax);
            desc.CullDistance = sp.CullDistance;
            desc.ScaleToZeroStart = sp.ScaleToZeroStart;
            desc.DitherTransitionWidth = sp.DitherTransitionWidth;
            desc.Instances = sp.Instances.data();
            desc.InstanceCount = static_cast<std::uint32_t>(sp.Instances.size());

            std::uint64_t assignedId = cell.BatchId;
            if (procGeoService->UpsertInstancedBatch(
                    procGeoService->User, g_Owner, data.SceneId, cell.BatchId, &desc, &assignedId) ==
                Kite::SDK::ProceduralGeometryStatus::Ok) {
                cell.BatchId = assignedId;
            }
        }
    }
    if (procGeoService->SetFoliageInteractionStamps) {
        procGeoService->SetFoliageInteractionStamps(
            procGeoService->User, g_Owner, data.SceneId,
            data.InteractionStamps.empty() ? nullptr : data.InteractionStamps.data(),
            static_cast<std::uint32_t>(data.InteractionStamps.size()));
    }
}

void DestroyVolumeBatches(Data& data) {
    if (procGeoService && procGeoService->DestroyInstancedBatch && g_Owner != 0ull && data.SceneId != 0ull) {
        for (auto& cell : data.Cells) {
            if (cell.BatchId != 0ull) {
                procGeoService->DestroyInstancedBatch(procGeoService->User, g_Owner, data.SceneId, cell.BatchId);
                cell.BatchId = 0ull;
            }
        }
    }
}

void ParsePayload(Data& d, const char* payload, std::uint32_t bytes) {
    if (!payload || bytes == 0u) return;
    std::string_view sv(payload, bytes);
    std::size_t pos = 0u;
    while (pos < sv.size()) {
        std::size_t nl = sv.find('\n', pos);
        if (nl == std::string_view::npos) nl = sv.size();
        std::string_view line = sv.substr(pos, nl - pos);
        pos = nl + 1u;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1u);
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string_view k = line.substr(0u, eq);
        const std::string val(line.substr(eq + 1u));
        if (k == "Visible") d.Visible = (val == "1" || val == "true");
        else if (k == "EnableStreaming") d.EnableStreaming = (val == "1" || val == "true");
        else if (k == "StreamInRadius") d.StreamInRadius = std::max(1.0f, std::strtof(val.c_str(), nullptr));
        else if (k == "StreamOutRadius") d.StreamOutRadius = std::max(1.0f, std::strtof(val.c_str(), nullptr));
        else if (k == "CellSizeMeters") d.CellSizeMeters = std::max(8.0f, std::strtof(val.c_str(), nullptr));
        else if (k == "TrunkCollisionRadiusMeters") d.TrunkCollisionRadiusMeters = std::max(1.0f, std::strtof(val.c_str(), nullptr));
        else if (k == "DataPath") d.DataPath = val;
    }
}

void* Create(void*, Kite::SDK::EntityRef entity, const char* payload, std::uint32_t bytes) {
    auto* d = new Data{};
    d->SceneId = entity.Scene;
    d->EntityId = entity.Entity;
    ParsePayload(*d, payload, bytes);
    std::lock_guard<std::mutex> lock(g_VolumesMutex);
    g_TrackedVolumes.push_back(d);
    return d;
}

void Destroy(void*, void* raw) {
    auto* d = static_cast<Data*>(raw);
    if (!d) return;
    DestroyVolumeBatches(*d);
    {
        std::lock_guard<std::mutex> lock(g_VolumesMutex);
        std::erase(g_TrackedVolumes, d);
    }
    delete d;
}

bool Serialize(void*, const void* raw, Kite::SDK::TextSink sink, void* sinkUser) {
    const auto* d = static_cast<const Data*>(raw);
    if (!d || !sink) return false;
    char buf[1024]{};
    const int n = std::snprintf(
        buf, sizeof(buf),
        "Visible=%u\nEnableStreaming=%u\nStreamInRadius=%.3f\nStreamOutRadius=%.3f\n"
        "CellSizeMeters=%.3f\nTrunkCollisionRadiusMeters=%.3f\nDataPath=%s\n",
        d->Visible ? 1u : 0u,
        d->EnableStreaming ? 1u : 0u,
        static_cast<double>(d->StreamInRadius),
        static_cast<double>(d->StreamOutRadius),
        static_cast<double>(d->CellSizeMeters),
        static_cast<double>(d->TrunkCollisionRadiusMeters),
        d->DataPath.c_str());
    if (n <= 0) return false;
    const std::uint32_t len = static_cast<std::uint32_t>(std::min<int>(n, static_cast<int>(sizeof(buf) - 1u)));
    return sink(sinkUser, buf, len);
}

void* Clone(void*, const void* srcRaw, Kite::SDK::EntityRef dstEntity, const Kite::SDK::EntityRemap*, std::uint32_t) {
    const auto* src = static_cast<const Data*>(srcRaw);
    if (!src) return nullptr;
    auto* copy = new Data(*src);
    copy->SceneId = dstEntity.Scene;
    copy->EntityId = dstEntity.Entity;
    copy->Running = false;
    for (auto& cell : copy->Cells) cell.BatchId = 0ull;
    std::lock_guard<std::mutex> lock(g_VolumesMutex);
    g_TrackedVolumes.push_back(copy);
    return copy;
}

void Start(void*, void* raw, Kite::SDK::EntityRef entity) {
    auto* d = static_cast<Data*>(raw);
    if (!d) return;
    d->SceneId = entity.Scene;
    d->EntityId = entity.Entity;
    d->Running = true;
    if (!d->DataPath.empty() && assetIOService && g_Owner != 0ull && d->Cells.empty()) {
        float cellSize = d->CellSizeMeters;
        if (KiteFoliage::FoliageContainer::LoadFromVfsProject(
                d->DataPath.c_str(), assetIOService, g_Owner, cellSize, d->Cells)) {
            d->CellSizeMeters = cellSize;
        }
    }
    SyncVolumeBatchesToGPU(*d);
}

void Stop(void*, void* raw, Kite::SDK::EntityRef) {
    auto* d = static_cast<Data*>(raw);
    if (!d) return;
    d->Running = false;
    DestroyVolumeBatches(*d);
}

void Update(void*, void* raw, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float) {
    if (phase != Kite::SDK::Phase::Frame) return;
    auto* d = static_cast<Data*>(raw);
    if (!d) return;
    d->SceneId = entity.Scene;
    d->EntityId = entity.Entity;
    SyncVolumeBatchesToGPU(*d);
}

void UpdateBatch(void*, void* const* instances, const Kite::SDK::EntityRef* entities,
                 std::uint32_t count, Kite::SDK::Phase phase, float dt) {
    for (std::uint32_t i = 0u; i < count; ++i) {
        Update(nullptr, instances[i], entities[i], phase, dt);
    }
}

} // namespace

KITE_PLUGIN_EXPORT std::uint32_t kite_foliage_get_api_version() noexcept {
    return 1u;
}

#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
#endif

KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    try {
        if (!host || host->struct_size != sizeof(*host) ||
            host->abi_version != Kite::PluginRuntime::kPluginAbiVersion || !host->get_service) {
            return false;
        }
        services = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        if (!services || services != KiteRuntimeHost_GetV1()) return false;
        g_Owner = host->owner_id;

        procGeoService = static_cast<const Kite::SDK::ProceduralGeometryService*>(
            host->get_service(host->user_data, Kite::SDK::ProceduralGeometryServiceId,
                              sizeof(Kite::SDK::ProceduralGeometryService)));
        physicsService = static_cast<const Kite::SDK::PhysicsService*>(
            host->get_service(host->user_data, Kite::SDK::PhysicsServiceId, sizeof(Kite::SDK::PhysicsService)));
        navService = static_cast<const Kite::SDK::NavigationService*>(
            host->get_service(host->user_data, Kite::SDK::NavigationServiceId, sizeof(Kite::SDK::NavigationService)));
        assetIOService = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        worldQueryService = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));
        busService = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        simScaleService = static_cast<const Kite::SDK::SimulationScaleService*>(
            host->get_service(host->user_data, Kite::SDK::SimulationScaleServiceId,
                              sizeof(Kite::SDK::SimulationScaleService)));

        Kite::SDK::ComponentType type{};
        type.StructSize = sizeof(type);
        type.TypeId = "kite.foliage/FoliageVolume";
        type.Schema = 1;
        type.Required = false;
        type.Create = Create;
        type.Destroy = Destroy;
        type.Serialize = Serialize;
        type.Clone = Clone;
        type.Start = Start;
        type.Stop = Stop;
        type.Update = Update;
        type.UpdateBatch = UpdateBatch;
        return services->RegisterComponent(services->User, g_Owner, &type);
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    {
        std::lock_guard<std::mutex> lock(g_VolumesMutex);
        for (Data* d : g_TrackedVolumes) {
            if (d) DestroyVolumeBatches(*d);
        }
        g_TrackedVolumes.clear();
    }
    simScaleService = nullptr;
    busService = nullptr;
    worldQueryService = nullptr;
    assetIOService = nullptr;
    navService = nullptr;
    physicsService = nullptr;
    procGeoService = nullptr;
    services = nullptr;
    g_Owner = 0ull;
}
