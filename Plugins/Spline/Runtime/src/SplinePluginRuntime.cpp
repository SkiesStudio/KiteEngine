#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteSpline/NativeSpline.hpp>
#include <KiteSpline/SplineCurve.hpp>
#include <algorithm>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using Data = KiteSpline::NativeSpline;

const Kite::SDK::RuntimeServices* services = nullptr;
const Kite::SDK::PluginBusService* busService = nullptr;
std::uint64_t owner = 0u;

struct SceneEntityKey {
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    bool operator==(const SceneEntityKey&) const = default;
};

struct SceneEntityKeyHash {
    std::size_t operator()(const SceneEntityKey& k) const noexcept {
        return std::hash<std::uint64_t>{}(k.SceneId) ^ (std::hash<std::uint64_t>{}(k.EntityId) * 0x9E3779B97F4A7C15ull);
    }
};

std::unordered_map<SceneEntityKey, Data*, SceneEntityKeyHash> g_SceneSplines;
std::vector<Kite::SDK::Transform> scratchTransforms;
std::vector<Kite::SDK::DebugLineDesc> scratchLines;

bool BuildWorldSplineTable(std::uint64_t sceneId,
                           std::uint64_t entityId,
                           KiteSpline::SplineArcLengthTable& outTable) {
    const auto it = g_SceneSplines.find({sceneId, entityId});
    if (it == g_SceneSplines.end() || !it->second || !it->second->Valid()) return false;
    Kite::SDK::Transform xf{};
    xf.Rotation[0] = 1.0f;
    xf.Scale[0] = xf.Scale[1] = xf.Scale[2] = 1.0f;
    if (services && services->GetTransform) {
        (void)services->GetTransform(services->User, owner, {sceneId, entityId}, &xf);
    }
    outTable.Build(*it->second, xf, 16u);
    return !outTable.Entries().empty();
}

void FillSplineSampleV1(const KiteSpline::SplineFrameSample& src,
                        Kite::SDK::Contracts::SplineSampleV1* dst) {
    *dst = {};
    dst->StructSize = sizeof(*dst);
    dst->Version = Kite::SDK::Version;
    dst->Valid = 1u;
    dst->ClosedLoop = src.ClosedLoop ? 1u : 0u;
    std::memcpy(dst->Position, src.Position, sizeof(dst->Position));
    std::memcpy(dst->Tangent, src.Tangent, sizeof(dst->Tangent));
    std::memcpy(dst->Up, src.Up, sizeof(dst->Up));
    std::memcpy(dst->Right, src.Right, sizeof(dst->Right));
    dst->Distance = src.Distance;
    dst->Width = src.Width;
    dst->RollDeg = src.RollDeg;
    dst->SurfaceTagId = src.SurfaceTagId;
}

bool BusGetTotalLength(void*, std::uint64_t sceneId, std::uint64_t entityId, float* outLength) {
    if (!outLength) return false;
    *outLength = 0.0f;
    KiteSpline::SplineArcLengthTable table;
    if (!BuildWorldSplineTable(sceneId, entityId, table)) return false;
    *outLength = table.TotalLength();
    return true;
}

bool BusSampleAtDistance(void*,
                         std::uint64_t sceneId,
                         std::uint64_t entityId,
                         float distance,
                         Kite::SDK::Contracts::SplineSampleV1* outSample) {
    if (!outSample || !std::isfinite(distance)) return false;
    *outSample = {};
    outSample->StructSize = sizeof(*outSample);
    outSample->Version = Kite::SDK::Version;
    KiteSpline::SplineArcLengthTable table;
    if (!BuildWorldSplineTable(sceneId, entityId, table)) return false;
    FillSplineSampleV1(table.SampleAtDistance(distance), outSample);
    return true;
}

bool BusClosestPoint(void*,
                     std::uint64_t sceneId,
                     std::uint64_t entityId,
                     const float* worldPos3,
                     Kite::SDK::Contracts::SplineSampleV1* outSample) {
    if (!outSample || !worldPos3) return false;
    *outSample = {};
    outSample->StructSize = sizeof(*outSample);
    outSample->Version = Kite::SDK::Version;
    KiteSpline::SplineArcLengthTable table;
    if (!BuildWorldSplineTable(sceneId, entityId, table)) return false;
    FillSplineSampleV1(table.ClosestPoint(worldPos3), outSample);
    return true;
}

std::uint32_t BusListSceneSplines(void*,
                                  std::uint64_t sceneId,
                                  std::uint64_t* outEntityIds,
                                  std::uint32_t maxCount) {
    std::vector<std::uint64_t> matching;
    for (const auto& [key, splinePtr] : g_SceneSplines) {
        if (key.SceneId == sceneId && splinePtr && splinePtr->Valid()) {
            matching.push_back(key.EntityId);
        }
    }
    std::sort(matching.begin(), matching.end());
    const std::uint32_t total = static_cast<std::uint32_t>(matching.size());
    if (outEntityIds && maxCount > 0u) {
        const std::uint32_t toCopy = std::min(total, maxCount);
        for (std::uint32_t i = 0u; i < toCopy; ++i) {
            outEntityIds[i] = matching[i];
        }
    }
    return total;
}

Kite::SDK::Contracts::SplineCurveInterfaceV1 g_SplineBusVTable{
    sizeof(Kite::SDK::Contracts::SplineCurveInterfaceV1),
    Kite::SDK::Version,
    nullptr,
    &BusGetTotalLength,
    &BusSampleAtDistance,
    &BusClosestPoint,
    &BusListSceneSplines
};

void* Create(void*, Kite::SDK::EntityRef entity, const char* bytes, std::uint32_t count) {
    try {
        auto value = std::make_unique<Data>();
        if (count && (!bytes || !value->Read(std::string(bytes, count)))) return nullptr;
        value->SceneId = entity.Scene;
        value->EntityId = entity.Entity;
        if (entity.Scene != 0u && entity.Entity != 0u) {
            g_SceneSplines[{entity.Scene, entity.Entity}] = value.get();
        }
        return value.release();
    } catch (...) {
        return nullptr;
    }
}

void Destroy(void*, void* value) {
    auto* data = static_cast<Data*>(value);
    if (data && data->SceneId != 0u && data->EntityId != 0u) {
        const auto it = g_SceneSplines.find({data->SceneId, data->EntityId});
        if (it != g_SceneSplines.end() && it->second == data) {
            g_SceneSplines.erase(it);
        }
    }
    delete data;
}

bool Serialize(void*, const void* value, Kite::SDK::TextSink sink, void* user) {
    try {
        if (!value || !sink) return false;
        const auto text = static_cast<const Data*>(value)->Write();
        return !text.empty() && sink(user, text.data(), static_cast<std::uint32_t>(text.size()));
    } catch (...) {
        return false;
    }
}

void* Clone(void*,
            const void* value,
            Kite::SDK::EntityRef destination,
            const Kite::SDK::EntityRemap*,
            std::uint32_t) {
    try {
        if (!value) return nullptr;
        auto copy = std::make_unique<Data>(*static_cast<const Data*>(value));
        copy->Running = false;
        copy->SceneId = destination.Scene;
        copy->EntityId = destination.Entity;
        copy->RenderProxyId = 0u;
        copy->DeformerProxyId = 0u;
        copy->PhysicsBodyId = 0u;
        copy->DeformerPhysicsBodyId = 0u;
        copy->GeometryDirty = true;
        if (destination.Scene != 0u && destination.Entity != 0u) {
            g_SceneSplines[{destination.Scene, destination.Entity}] = copy.get();
        }
        return copy.release();
    } catch (...) {
        return nullptr;
    }
}

void Start(void*, void* value, Kite::SDK::EntityRef entity) {
    auto* data = static_cast<Data*>(value);
    data->Running = true;
    data->SceneId = entity.Scene;
    data->EntityId = entity.Entity;
}

void Stop(void*, void* value, Kite::SDK::EntityRef) {
    static_cast<Data*>(value)->Running = false;
}

void TransformPoint(const Kite::SDK::Transform& t, const float* point, float* out) {
    const float v[]{point[0] * t.Scale[0], point[1] * t.Scale[1], point[2] * t.Scale[2]};
    const auto* q = t.Rotation;
    const float cross[]{2.0f * (q[2] * v[2] - q[3] * v[1]),
                        2.0f * (q[3] * v[0] - q[1] * v[2]),
                        2.0f * (q[1] * v[1] - q[2] * v[0])};
    out[0] = t.Position[0] + v[0] + q[0] * cross[0] + q[2] * cross[2] - q[3] * cross[1];
    out[1] = t.Position[1] + v[1] + q[0] * cross[1] + q[3] * cross[0] - q[1] * cross[2];
    out[2] = t.Position[2] + v[2] + q[0] * cross[2] + q[1] * cross[1] - q[2] * cross[0];
}

void Update(void*, void* value, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float) {
    if (!services || !value || phase != Kite::SDK::Phase::Late) return;
    const auto& data = *static_cast<Data*>(value);
    if (!data.Running || !data.Valid()) return;
    Kite::SDK::Transform transform{};
    if (!services->GetTransform(services->User, owner, entity, &transform)) return;
    for (std::size_t i = 1u; i < data.ControlPoints.size(); ++i) {
        float from[3], to[3];
        TransformPoint(transform, data.ControlPoints[i - 1u].Position.data(), from);
        TransformPoint(transform, data.ControlPoints[i].Position.data(), to);
        const float color[]{0.2f, 0.7f, 1.0f, 1.0f};
        services->DebugLine(services->User, owner, entity.Scene, from, to, color);
    }
}

void UpdateBatch(void*,
                 void* const* instances,
                 const Kite::SDK::EntityRef* entities,
                 std::uint32_t count,
                 Kite::SDK::Phase phase,
                 float) {
    if (!services || !instances || !entities || count == 0u || phase != Kite::SDK::Phase::Late) return;
    scratchTransforms.resize(count);
    services->BatchGetTransforms(services->User, owner, entities, scratchTransforms.data(), count);
    scratchLines.clear();
    std::uint64_t currentScene = 0u;
    auto flushScene = [&]() {
        if (currentScene != 0u && !scratchLines.empty()) {
            services->SubmitDebugLines(services->User, owner, currentScene, "Spline",
                                       scratchLines.data(), static_cast<std::uint32_t>(scratchLines.size()));
            scratchLines.clear();
        }
    };
    for (std::uint32_t idx = 0u; idx < count; ++idx) {
        const auto* value = static_cast<const Data*>(instances[idx]);
        if (!value || !value->Running || !value->Valid()) continue;
        const std::uint64_t sceneId = entities[idx].Scene;
        if (sceneId == 0u) continue;
        if (sceneId != currentScene) {
            flushScene();
            currentScene = sceneId;
        }
        const Kite::SDK::Transform& t = scratchTransforms[idx];
        for (std::size_t p = 1u; p < value->ControlPoints.size(); ++p) {
            Kite::SDK::DebugLineDesc desc{};
            TransformPoint(t, value->ControlPoints[p - 1u].Position.data(), desc.From);
            TransformPoint(t, value->ControlPoints[p].Position.data(), desc.To);
            desc.Color[0] = 0.2f; desc.Color[1] = 0.7f; desc.Color[2] = 1.0f; desc.Color[3] = 1.0f;
            desc.DepthTest = 1u;
            scratchLines.push_back(desc);
        }
    }
    flushScene();
}

} // namespace

KITE_PLUGIN_EXPORT float* kite_spline_width(void* value) noexcept { return value ? &static_cast<Data*>(value)->Width : nullptr; }
KITE_PLUGIN_EXPORT float* kite_spline_step(void* value) noexcept { return value ? &static_cast<Data*>(value)->Step : nullptr; }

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
        owner = host->owner_id;

        Kite::SDK::ComponentType type{};
        type.StructSize = sizeof(type);
        type.TypeId = "kite.spline/Spline";
        type.Schema = 2;
        type.Required = true;
        type.Create = Create;
        type.Destroy = Destroy;
        type.Serialize = Serialize;
        type.Clone = Clone;
        type.Start = Start;
        type.Stop = Stop;
        type.Update = Update;
        type.UpdateBatch = UpdateBatch;
        if (!services->RegisterComponent(services->User, owner, &type)) return false;

        busService = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        if (busService && busService->RegisterPluginInterface) {
            busService->RegisterPluginInterface(
                busService->User, owner,
                Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                &g_SplineBusVTable,
                sizeof(g_SplineBusVTable));
        }
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    if (busService && busService->UnregisterPluginInterface && owner != 0u) {
        busService->UnregisterPluginInterface(busService->User, owner, Kite::SDK::Contracts::kSplineCurveInterfaceV1);
    }
    g_SceneSplines.clear();
    scratchTransforms.clear();
    scratchLines.clear();
    busService = nullptr;
    services = nullptr;
    owner = 0u;
}
