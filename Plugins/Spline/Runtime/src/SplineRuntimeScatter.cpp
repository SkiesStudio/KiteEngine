#include "SplineRuntimeInternal.hpp"
#include <algorithm>
#include <cstring>
#include <memory>
#include <string>

namespace KiteSpline::Runtime {

std::unordered_map<SceneEntityKey, ScatterData*, SceneEntityKeyHash> SceneScatters;

namespace {

void* ScatterCreate(void*, Kite::SDK::EntityRef entity, const char* bytes, std::uint32_t count) {
    try {
        auto value = std::make_unique<ScatterData>();
        if (count && (!bytes || !value->Read(std::string(bytes, count)))) return nullptr;
        value->SceneId = entity.Scene;
        value->EntityId = entity.Entity;
        if (entity.Scene != 0u && entity.Entity != 0u) {
            SceneScatters[{entity.Scene, entity.Entity}] = value.get();
            RebuildSplineScatterPresentation(*value);
        }
        return value.release();
    } catch (...) {
        return nullptr;
    }
}

void ScatterDestroy(void*, void* value) {
    auto* data = static_cast<ScatterData*>(value);
    if (data) {
        DestroyScatterRuntimeHandles(*data);
        if (data->SceneId != 0u && data->EntityId != 0u) {
            const auto it = SceneScatters.find({data->SceneId, data->EntityId});
            if (it != SceneScatters.end() && it->second == data) SceneScatters.erase(it);
        }
    }
    delete data;
}

bool ScatterSerialize(void*, const void* value, Kite::SDK::TextSink sink, void* user) {
    try {
        if (!value || !sink) return false;
        const std::string text = static_cast<const ScatterData*>(value)->Write();
        return !text.empty() && sink(user, text.data(), static_cast<std::uint32_t>(text.size()));
    } catch (...) {
        return false;
    }
}

void* ScatterClone(void*,
                   const void* value,
                   Kite::SDK::EntityRef destination,
                   const Kite::SDK::EntityRemap* remaps,
                   std::uint32_t remapCount) {
    try {
        if (!value) return nullptr;
        auto copy = std::make_unique<ScatterData>(*static_cast<const ScatterData*>(value));
        copy->Running = false;
        copy->SceneId = destination.Scene;
        copy->EntityId = destination.Entity;
        copy->BatchId = 0u;
        copy->LastInstanceCount = 0u;
        copy->GeometryDirty = true;
        copy->RemapEntities(remaps, remapCount);
        if (destination.Scene != 0u && destination.Entity != 0u) {
            SceneScatters[{destination.Scene, destination.Entity}] = copy.get();
            RebuildSplineScatterPresentation(*copy);
        }
        return copy.release();
    } catch (...) {
        return nullptr;
    }
}

void ScatterStart(void*, void* value, Kite::SDK::EntityRef entity) {
    auto* data = static_cast<ScatterData*>(value);
    data->Running = true;
    data->SceneId = entity.Scene;
    data->EntityId = entity.Entity;
    RebuildSplineScatterPresentation(*data);
}

void ScatterStop(void*, void* value, Kite::SDK::EntityRef) {
    auto* data = static_cast<ScatterData*>(value);
    data->Running = false;
}

void ScatterUpdate(void*, void* value, Kite::SDK::EntityRef, Kite::SDK::Phase phase, float) {
    if (!Services || !value || phase != Kite::SDK::Phase::Late) return;
    auto& data = *static_cast<ScatterData*>(value);
    if (data.Running && data.GeometryDirty) {
        RebuildSplineScatterPresentation(data);
    }
}

} // namespace

void DestroyScatterRuntimeHandles(ScatterData& scatter) {
    if (ProcGeoService && ProcGeoService->DestroyInstancedBatch &&
        scatter.SceneId != 0u && scatter.BatchId != 0u) {
        ProcGeoService->DestroyInstancedBatch(
            ProcGeoService->User, Owner, scatter.SceneId, scatter.BatchId);
        scatter.BatchId = 0u;
    }
    scatter.LastInstanceCount = 0u;
}

void RebuildSplineScatterPresentation(ScatterData& scatter) {
    if (!scatter.Valid() || scatter.SceneId == 0u || scatter.EntityId == 0u) return;
    const std::uint64_t splineEid = (scatter.TargetSplineEntityUUID != 0u)
        ? scatter.TargetSplineEntityUUID : scatter.EntityId;

    const auto* worldTable = GetOrBuildWorldSplineTable(scatter.SceneId, splineEid);
    if (!worldTable || !scatter.Visible) {
        DestroyScatterRuntimeHandles(scatter);
        scatter.GeometryDirty = false;
        return;
    }

    KiteSpline::BuiltSplineScatterBatch built{};
    if (!KiteSpline::SplineScatterBuilder::Build(scatter, *worldTable, WorldQueryService, Owner, built) ||
        built.Instances.empty()) {
        DestroyScatterRuntimeHandles(scatter);
        scatter.GeometryDirty = false;
        return;
    }

    scatter.LastInstanceCount = static_cast<std::uint32_t>(built.Instances.size());
    std::memcpy(scatter.CachedBoundsMin.data(), built.BoundsMin, sizeof(built.BoundsMin));
    std::memcpy(scatter.CachedBoundsMax.data(), built.BoundsMax, sizeof(built.BoundsMax));

    if (ProcGeoService && ProcGeoService->UpsertInstancedBatch) {
        const std::string speciesId = "spline_scatter_" + std::to_string(scatter.EntityId);
        const char* meshPtr = scatter.MeshPath.empty() ? nullptr : scatter.MeshPath.c_str();
        Kite::SDK::InstancedBatchDescPOD desc{};
        desc.StructSize = sizeof(desc);
        desc.Version = Kite::SDK::Version;
        desc.SpeciesId = speciesId.c_str();
        desc.MaterialPath = scatter.MaterialPath.empty() ? nullptr : scatter.MaterialPath.c_str();
        if (meshPtr) {
            desc.MeshPaths = &meshPtr;
            desc.LODDistances = &scatter.CullDistance;
            desc.LODCount = 1u;
        }
        desc.ShadowPolicy = Kite::SDK::FoliageShadowPolicy::Full;
        desc.Visible = scatter.Visible ? 1u : 0u;
        std::memcpy(desc.BoundsMin, built.BoundsMin, sizeof(desc.BoundsMin));
        std::memcpy(desc.BoundsMax, built.BoundsMax, sizeof(desc.BoundsMax));
        desc.CullDistance = scatter.CullDistance;
        desc.ScaleToZeroStart = scatter.CullDistance * 0.85f;
        desc.DitherTransitionWidth = std::min(15.0f, scatter.CullDistance * 0.1f);
        desc.Instances = built.Instances.data();
        desc.InstanceCount = static_cast<std::uint32_t>(built.Instances.size());

        std::uint64_t assignedId = scatter.BatchId;
        if (ProcGeoService->UpsertInstancedBatch(
                ProcGeoService->User, Owner, scatter.SceneId, scatter.BatchId, &desc, &assignedId) ==
            Kite::SDK::ProceduralGeometryStatus::Ok) {
            scatter.BatchId = assignedId;
        }
    }

    scatter.GeometryDirty = false;
}

void RelinkScattersForSpline(std::uint64_t sceneId, std::uint64_t splineEntityId) {
    for (const auto& [sKey, sPtr] : SceneScatters) {
        if (sKey.SceneId == sceneId && sPtr &&
            (sPtr->TargetSplineEntityUUID == splineEntityId ||
             (sPtr->TargetSplineEntityUUID == 0u && sPtr->EntityId == splineEntityId))) {
            RebuildSplineScatterPresentation(*sPtr);
        }
    }
}

void RegisterScatterHook(Kite::SDK::ComponentType& outScatter) {
    outScatter = {};
    outScatter.StructSize = sizeof(outScatter);
    outScatter.TypeId = "kite.spline/SplineScatter";
    outScatter.Schema = 1;
    outScatter.Required = true;
    outScatter.ContainsEntityReferences = true;
    outScatter.Create = ScatterCreate;
    outScatter.Destroy = ScatterDestroy;
    outScatter.Serialize = ScatterSerialize;
    outScatter.Clone = ScatterClone;
    outScatter.Start = ScatterStart;
    outScatter.Stop = ScatterStop;
    outScatter.Update = ScatterUpdate;
}

} // namespace KiteSpline::Runtime
