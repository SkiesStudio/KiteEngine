#include "PluginServicesInternal.hpp"
#include <Kite/WorldQueryRegistry.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Kite::PluginServicesDetail {

namespace {

SDK::WorldQueryStatus ValidateWorldQueryCall(void* user,
                                             std::uint64_t owner,
                                             PluginServiceSession::State*& outState) {
    outState = nullptr;
    auto* state = static_cast<PluginServiceSession::State*>(user);
    if (!state) return SDK::WorldQueryStatus::InactiveScope;
    if (state->Thread != std::this_thread::get_id() || JobSystem::GetActiveTaskDepth() != 0)
        return SDK::WorldQueryStatus::WrongThread;
    if (!state->Access(owner)) return SDK::WorldQueryStatus::InactiveScope;
    outState = state;
    return SDK::WorldQueryStatus::Ok;
}

void FillSplineSamplePOD(const SplineQuerySample& src, SDK::WorldSplineSamplePOD& dst) {
    dst.Valid = src.Valid ? 1u : 0u;
    dst.ClosedLoop = src.ClosedLoop ? 1u : 0u;
    dst.Position[0] = src.Position.x; dst.Position[1] = src.Position.y; dst.Position[2] = src.Position.z;
    dst.Tangent[0] = src.Tangent.x; dst.Tangent[1] = src.Tangent.y; dst.Tangent[2] = src.Tangent.z;
    dst.Up[0] = src.Up.x; dst.Up[1] = src.Up.y; dst.Up[2] = src.Up.z;
    dst.Right[0] = src.Right.x; dst.Right[1] = src.Right.y; dst.Right[2] = src.Right.z;
    dst.Distance = src.Distance;
    dst.Width = src.Width;
    dst.RollDeg = src.RollDeg;
    dst.SurfaceTagId = src.SurfaceTagId;
    if (dst.StructSize == 0u || dst.StructSize >= sizeof(SDK::WorldSplineSamplePOD)) {
        dst.Param = src.Param;
        dst.HeightScale = src.HeightScale;
        dst.OrientationWxyz[0] = src.Orientation.w;
        dst.OrientationWxyz[1] = src.Orientation.x;
        dst.OrientationWxyz[2] = src.Orientation.y;
        dst.OrientationWxyz[3] = src.Orientation.z;
    }
}

void CopySplineSampleFromPOD(const SDK::WorldSplineSamplePOD& pod, SplineQuerySample& dst) {
    dst.Valid = (pod.Valid != 0u);
    dst.ClosedLoop = (pod.ClosedLoop != 0u);
    dst.Position = { pod.Position[0], pod.Position[1], pod.Position[2] };
    dst.Tangent = { pod.Tangent[0], pod.Tangent[1], pod.Tangent[2] };
    dst.Up = { pod.Up[0], pod.Up[1], pod.Up[2] };
    dst.Right = { pod.Right[0], pod.Right[1], pod.Right[2] };
    dst.Distance = pod.Distance;
    dst.Width = pod.Width;
    dst.RollDeg = pod.RollDeg;
    dst.SurfaceTagId = pod.SurfaceTagId;
    if (pod.StructSize == 0u || pod.StructSize >= sizeof(SDK::WorldSplineSamplePOD)) {
        dst.Param = pod.Param;
        dst.HeightScale = pod.HeightScale > 0.0f ? pod.HeightScale : 1.0f;
        dst.Orientation = glm::quat(
            pod.OrientationWxyz[0], pod.OrientationWxyz[1],
            pod.OrientationWxyz[2], pod.OrientationWxyz[3]);
    }
}

void CopyWaterPODToSample(const SDK::WorldWaterSamplePOD& pod, WaterSurfaceSample& dst) noexcept {
    dst.Valid = (pod.Valid != 0u);
    dst.BodyKind = pod.BodyKind;
    dst.Flags = pod.Flags;
    dst.SurfaceHeightD = pod.SurfaceHeightD;
    dst.WaterDepth = pod.WaterDepth;
    dst.FluidDensity = pod.FluidDensity;
    dst.Turbidity = pod.Turbidity;
    dst.ShoreDistanceMeters = pod.ShoreDistanceMeters;
    dst.Normal = { pod.Normal[0], pod.Normal[1], pod.Normal[2] };
    dst.FlowVelocity = { pod.FlowVelocity[0], pod.FlowVelocity[1], pod.FlowVelocity[2] };
    dst.WaveVelocity = { pod.WaveVelocity[0], pod.WaveVelocity[1], pod.WaveVelocity[2] };
    dst.WaterEntityUUID = pod.WaterEntityUUID;
}

void CopyWaterSampleToPOD(const WaterSurfaceSample& src, SDK::WorldWaterSamplePOD& dst) noexcept {
    dst.Valid = src.Valid ? 1u : 0u;
    dst.BodyKind = src.BodyKind;
    dst.Flags = src.Flags;
    dst.SurfaceHeightD = src.SurfaceHeightD;
    dst.WaterDepth = src.WaterDepth;
    dst.FluidDensity = src.FluidDensity;
    dst.Turbidity = src.Turbidity;
    dst.ShoreDistanceMeters = src.ShoreDistanceMeters;
    dst.Normal[0] = src.Normal.x;
    dst.Normal[1] = src.Normal.y;
    dst.Normal[2] = src.Normal.z;
    dst.FlowVelocity[0] = src.FlowVelocity.x;
    dst.FlowVelocity[1] = src.FlowVelocity.y;
    dst.FlowVelocity[2] = src.FlowVelocity.z;
    dst.WaveVelocity[0] = src.WaveVelocity.x;
    dst.WaveVelocity[1] = src.WaveVelocity.y;
    dst.WaveVelocity[2] = src.WaveVelocity.z;
    dst.WaterEntityUUID = src.WaterEntityUUID;
}

} // namespace

void InitWorldQueryService(PluginServiceSession::State& state) {
    state.WorldQueryApi = {};
    state.WorldQueryApi.StructSize = sizeof(SDK::WorldQueryService);
    state.WorldQueryApi.Version = SDK::Version;
    state.WorldQueryApi.SdkFingerprint = KITE_PLUGIN_SDK_FINGERPRINT;
    state.WorldQueryApi.User = &state;

    state.WorldQueryApi.RegisterTerrainSurfaceProvider = [](void* user, std::uint64_t owner, std::uint64_t providerId,
                                                            SDK::WorldTerrainQueryFn fn, void* providerUser) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!fn) return SDK::WorldQueryStatus::InvalidArgument;
        auto ctx = st->EnsureOwner(owner);
        if (!ctx || !ctx->Code) return SDK::WorldQueryStatus::InactiveScope;

        const bool ok = WorldQueryRegistry::RegisterTerrainSurfaceProvider(
            owner, providerId,
            [weakState = st->weak_from_this(), codeLease = ctx->Code, owner, fn, providerUser](
                uint64_t sceneId, float worldX, float worldZ, TerrainSurfaceSample& outSample) -> bool {
                auto locked = weakState.lock();
                if (!locked || !locked->Access(owner) || !codeLease) return false;
                SDK::WorldTerrainSamplePOD pod{};
                pod.StructSize = sizeof(pod);
                pod.Version = SDK::Version;
                if (!Checked([&] { return fn(providerUser, sceneId, worldX, worldZ, &pod); }) || pod.Valid == 0u) {
                    return false;
                }
                outSample.Valid = true;
                outSample.IsHole = (pod.IsHole != 0u);
                outSample.Height = pod.Height;
                outSample.Normal = { pod.Normal[0], pod.Normal[1], pod.Normal[2] };
                outSample.SurfaceTagId = pod.SurfaceTagId;
                outSample.DominantLayerIndex = pod.DominantLayerIndex;
                return true;
            });
        return ok ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::InvalidArgument;
    };

    state.WorldQueryApi.UnregisterTerrainSurfaceProvider = [](void* user, std::uint64_t owner, std::uint64_t providerId) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        return WorldQueryRegistry::UnregisterTerrainSurfaceProvider(owner, providerId)
            ? SDK::WorldQueryStatus::Ok
            : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.RegisterSplineCurveProvider = [](void* user, std::uint64_t owner, std::uint64_t providerId,
                                                         SDK::WorldSplineDistanceFn atDistFn,
                                                         SDK::WorldSplineClosestFn closestFn,
                                                         void* providerUser) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!atDistFn || !closestFn) return SDK::WorldQueryStatus::InvalidArgument;
        auto ctx = st->EnsureOwner(owner);
        if (!ctx || !ctx->Code) return SDK::WorldQueryStatus::InactiveScope;

        const bool ok = WorldQueryRegistry::RegisterSplineCurveProvider(
            owner, providerId,
            [weakState = st->weak_from_this(), codeLease = ctx->Code, owner, atDistFn, providerUser](
                uint64_t sceneId, uint64_t entityUuid, float distance, SplineQuerySample& outSample) -> bool {
                auto locked = weakState.lock();
                if (!locked || !locked->Access(owner) || !codeLease) return false;
                SDK::WorldSplineSamplePOD pod{};
                pod.StructSize = sizeof(pod);
                pod.Version = SDK::Version;
                pod.HeightScale = 1.0f;
                pod.OrientationWxyz[0] = 1.0f;
                if (!Checked([&] { return atDistFn(providerUser, sceneId, entityUuid, distance, &pod); }) || pod.Valid == 0u) {
                    return false;
                }
                CopySplineSampleFromPOD(pod, outSample);
                return true;
            },
            [weakState = st->weak_from_this(), codeLease = ctx->Code, owner, closestFn, providerUser](
                uint64_t sceneId, uint64_t entityUuid, const glm::vec3& worldPos, SplineQuerySample& outSample) -> bool {
                auto locked = weakState.lock();
                if (!locked || !locked->Access(owner) || !codeLease) return false;
                SDK::WorldSplineSamplePOD pod{};
                pod.StructSize = sizeof(pod);
                pod.Version = SDK::Version;
                pod.HeightScale = 1.0f;
                pod.OrientationWxyz[0] = 1.0f;
                const float pos[3] = { worldPos.x, worldPos.y, worldPos.z };
                if (!Checked([&] { return closestFn(providerUser, sceneId, entityUuid, pos, &pod); }) || pod.Valid == 0u) {
                    return false;
                }
                CopySplineSampleFromPOD(pod, outSample);
                return true;
            });
        return ok ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::InvalidArgument;
    };

    state.WorldQueryApi.UnregisterSplineCurveProvider = [](void* user, std::uint64_t owner, std::uint64_t providerId) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        return WorldQueryRegistry::UnregisterSplineCurveProvider(owner, providerId)
            ? SDK::WorldQueryStatus::Ok
            : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.SampleTerrainSurface = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                  float worldX, float worldZ,
                                                  SDK::WorldTerrainSamplePOD* outSample) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!outSample || outSample->StructSize != sizeof(SDK::WorldTerrainSamplePOD))
            return SDK::WorldQueryStatus::InvalidArgument;
        if (outSample->Version != SDK::Version) return SDK::WorldQueryStatus::UnsupportedVersion;
        if (!std::isfinite(worldX) || !std::isfinite(worldZ)) return SDK::WorldQueryStatus::InvalidArgument;

        const TerrainSurfaceSample sample = WorldQueryRegistry::SampleTerrainSurface(sceneId, worldX, worldZ);
        outSample->Valid = sample.Valid ? 1u : 0u;
        outSample->IsHole = sample.IsHole ? 1u : 0u;
        outSample->Height = sample.Height;
        outSample->Normal[0] = sample.Normal.x;
        outSample->Normal[1] = sample.Normal.y;
        outSample->Normal[2] = sample.Normal.z;
        outSample->SurfaceTagId = sample.SurfaceTagId;
        outSample->DominantLayerIndex = sample.DominantLayerIndex;
        return sample.Valid ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.SampleSplineAtDistance = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                    std::uint64_t entityId, float distance,
                                                    SDK::WorldSplineSamplePOD* outSample) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!outSample || outSample->StructSize < SDK::kWorldSplineSamplePODV1Size)
            return SDK::WorldQueryStatus::InvalidArgument;
        if (outSample->Version != SDK::Version) return SDK::WorldQueryStatus::UnsupportedVersion;
        if (!std::isfinite(distance)) return SDK::WorldQueryStatus::InvalidArgument;

        const SplineQuerySample sample = WorldQueryRegistry::SampleSplineAtDistance(sceneId, entityId, distance);
        FillSplineSamplePOD(sample, *outSample);
        return sample.Valid ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.ClosestPointOnSpline = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                  std::uint64_t entityId, const float* worldPos3,
                                                  SDK::WorldSplineSamplePOD* outSample) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!outSample || outSample->StructSize < SDK::kWorldSplineSamplePODV1Size)
            return SDK::WorldQueryStatus::InvalidArgument;
        if (outSample->Version != SDK::Version) return SDK::WorldQueryStatus::UnsupportedVersion;
        if (!IsFiniteFloat3(worldPos3)) return SDK::WorldQueryStatus::InvalidArgument;

        const SplineQuerySample sample = WorldQueryRegistry::ClosestPointOnSpline(
            sceneId, entityId, glm::vec3(worldPos3[0], worldPos3[1], worldPos3[2]));
        FillSplineSamplePOD(sample, *outSample);
        return sample.Valid ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.RegisterFoliageInteractionProvider = [](void* user, std::uint64_t owner, std::uint64_t providerId,
                                                                  SDK::WorldFoliageFellFn fn,
                                                                  void* providerUser) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!fn) return SDK::WorldQueryStatus::InvalidArgument;
        auto ctx = st->EnsureOwner(owner);
        if (!ctx || !ctx->Code) return SDK::WorldQueryStatus::InactiveScope;

        const bool ok = WorldQueryRegistry::RegisterFoliageInteractionProvider(
            owner, providerId,
            [weakState = st->weak_from_this(), codeLease = ctx->Code, owner, fn, providerUser](
                uint64_t sceneId, const glm::vec3& worldPos, float searchRadius, FoliageFellResult& outResult) -> bool {
                auto locked = weakState.lock();
                if (!locked || !locked->Access(owner) || !codeLease) return false;
                SDK::WorldFoliageFellResultPOD pod{};
                pod.StructSize = sizeof(pod);
                pod.Version = SDK::Version;
                const float pos[3]{ worldPos.x, worldPos.y, worldPos.z };
                if (!Checked([&] { return fn(providerUser, sceneId, pos, searchRadius, &pod); }) || pod.Felled == 0u) {
                    return false;
                }
                outResult.Felled = true;
                outResult.HasSpawnedEntity = (pod.HasSpawnedEntity != 0u);
                outResult.MissingPrefabWarning = (pod.MissingPrefabWarning != 0u);
                outResult.SpawnedEntityUUID = pod.SpawnedEntity.Entity;
                outResult.WorldPosition = { pod.WorldPosition[0], pod.WorldPosition[1], pod.WorldPosition[2] };
                outResult.WorldRotation = glm::quat(
                    pod.WorldRotationWxyz[0], pod.WorldRotationWxyz[1],
                    pod.WorldRotationWxyz[2], pod.WorldRotationWxyz[3]);
                outResult.Scale = pod.Scale;
                outResult.CellX = pod.CellX;
                outResult.CellZ = pod.CellZ;
                outResult.InstanceIndex = pod.InstanceIndex;
                pod.SpeciesId[sizeof(pod.SpeciesId) - 1u] = '\0';
                pod.DynamicPrefabPath[sizeof(pod.DynamicPrefabPath) - 1u] = '\0';
                outResult.SpeciesId = pod.SpeciesId;
                outResult.DynamicPrefabPath = pod.DynamicPrefabPath;
                return true;
            });
        return ok ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::InvalidArgument;
    };

    state.WorldQueryApi.UnregisterFoliageInteractionProvider = [](void* user, std::uint64_t owner,
                                                                    std::uint64_t providerId) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        return WorldQueryRegistry::UnregisterFoliageInteractionProvider(owner, providerId)
            ? SDK::WorldQueryStatus::Ok
            : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.FellFoliageInstance = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                  const float* worldPos3, float searchRadius,
                                                  SDK::WorldFoliageFellResultPOD* outResult) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!outResult || outResult->StructSize != sizeof(SDK::WorldFoliageFellResultPOD))
            return SDK::WorldQueryStatus::InvalidArgument;
        if (outResult->Version != SDK::Version) return SDK::WorldQueryStatus::UnsupportedVersion;
        if (!IsFiniteFloat3(worldPos3) || !std::isfinite(searchRadius)) return SDK::WorldQueryStatus::InvalidArgument;

        const FoliageFellResult res = WorldQueryRegistry::FellFoliageInstance(
            sceneId, glm::vec3(worldPos3[0], worldPos3[1], worldPos3[2]), searchRadius);
        outResult->Felled = res.Felled ? 1u : 0u;
        outResult->HasSpawnedEntity = res.HasSpawnedEntity ? 1u : 0u;
        outResult->MissingPrefabWarning = res.MissingPrefabWarning ? 1u : 0u;
        outResult->SpawnedEntity = { sceneId, res.SpawnedEntityUUID };
        outResult->WorldPosition[0] = res.WorldPosition.x;
        outResult->WorldPosition[1] = res.WorldPosition.y;
        outResult->WorldPosition[2] = res.WorldPosition.z;
        outResult->WorldRotationWxyz[0] = res.WorldRotation.w;
        outResult->WorldRotationWxyz[1] = res.WorldRotation.x;
        outResult->WorldRotationWxyz[2] = res.WorldRotation.y;
        outResult->WorldRotationWxyz[3] = res.WorldRotation.z;
        outResult->Scale = res.Scale;
        outResult->CellX = res.CellX;
        outResult->CellZ = res.CellZ;
        outResult->InstanceIndex = res.InstanceIndex;
        std::memset(outResult->SpeciesId, 0, sizeof(outResult->SpeciesId));
        std::memset(outResult->DynamicPrefabPath, 0, sizeof(outResult->DynamicPrefabPath));
        std::snprintf(outResult->SpeciesId, sizeof(outResult->SpeciesId), "%s", res.SpeciesId.c_str());
        std::snprintf(outResult->DynamicPrefabPath, sizeof(outResult->DynamicPrefabPath), "%s", res.DynamicPrefabPath.c_str());
        return res.Felled ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.RegisterSplineExtendedProvider = [](void* user, std::uint64_t owner, std::uint64_t providerId,
                                                            const SDK::WorldSplineExtendedProviderPOD* callbacks) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!callbacks || callbacks->StructSize != sizeof(SDK::WorldSplineExtendedProviderPOD))
            return SDK::WorldQueryStatus::InvalidArgument;
        if (callbacks->Version != SDK::Version) return SDK::WorldQueryStatus::UnsupportedVersion;
        auto ctx = st->EnsureOwner(owner);
        if (!ctx || !ctx->Code) return SDK::WorldQueryStatus::InactiveScope;

        const SDK::WorldSplineExtendedProviderPOD copy = *callbacks;
        WorldQueryRegistry::SplineExtendedCallbacks native{};
        auto weak = st->weak_from_this();
        auto lease = ctx->Code;
        native.GetLength = [weak, lease, owner, fn = copy.GetLength, u = copy.ProviderUser](
                               uint64_t sId, uint64_t eId, float& outLen) -> bool {
            auto locked = weak.lock();
            return locked && locked->Access(owner) && lease && fn &&
                   Checked([&] { return fn(u, sId, eId, &outLen); });
        };
        native.SampleAtParam = [weak, lease, owner, fn = copy.SampleAtParam, u = copy.ProviderUser](
                                   uint64_t sId, uint64_t eId, float t01, SplineQuerySample& outSample) -> bool {
            auto locked = weak.lock();
            if (!locked || !locked->Access(owner) || !lease || !fn) return false;
            SDK::WorldSplineSamplePOD pod{};
            pod.StructSize = sizeof(pod);
            pod.Version = SDK::Version;
            pod.HeightScale = 1.0f;
            pod.OrientationWxyz[0] = 1.0f;
            if (!Checked([&] { return fn(u, sId, eId, t01, &pod); }) || pod.Valid == 0u) return false;
            CopySplineSampleFromPOD(pod, outSample);
            return true;
        };
        native.GetPointCount = [weak, lease, owner, fn = copy.GetPointCount, u = copy.ProviderUser](
                                   uint64_t sId, uint64_t eId, uint32_t& outCount) -> bool {
            auto locked = weak.lock();
            return locked && locked->Access(owner) && lease && fn &&
                   Checked([&] { return fn(u, sId, eId, &outCount); });
        };
        native.GetControlPoint = [weak, lease, owner, fn = copy.GetControlPoint, u = copy.ProviderUser](
                                     uint64_t sId, uint64_t eId, uint32_t idx, SplineControlPointQuery& outPt) -> bool {
            auto locked = weak.lock();
            if (!locked || !locked->Access(owner) || !lease || !fn) return false;
            SDK::WorldSplineControlPointPOD pod{};
            pod.StructSize = sizeof(pod);
            pod.Version = SDK::Version;
            if (!Checked([&] { return fn(u, sId, eId, idx, &pod); })) return false;
            outPt.Valid = true;
            outPt.Position = { pod.Position[0], pod.Position[1], pod.Position[2] };
            outPt.TangentIn = { pod.TangentIn[0], pod.TangentIn[1], pod.TangentIn[2] };
            outPt.TangentOut = { pod.TangentOut[0], pod.TangentOut[1], pod.TangentOut[2] };
            outPt.Width = pod.Width;
            outPt.RollDeg = pod.RollDeg;
            outPt.TangentMode = pod.TangentMode;
            outPt.HeightScale = pod.HeightScale;
            return true;
        };
        native.SampleAttribute = [weak, lease, owner, fn = copy.SampleAttribute, u = copy.ProviderUser](
                                     uint64_t sId, uint64_t eId, uint32_t attrIdx, float dist, float& outVal) -> bool {
            auto locked = weak.lock();
            return locked && locked->Access(owner) && lease && fn &&
                   Checked([&] { return fn(u, sId, eId, attrIdx, dist, &outVal); });
        };
        native.ClearPoints = [weak, lease, owner, fn = copy.ClearPoints, u = copy.ProviderUser](
                                 uint64_t sId, uint64_t eId) -> bool {
            auto locked = weak.lock();
            return locked && locked->Access(owner) && lease && fn &&
                   Checked([&] { return fn(u, sId, eId); });
        };
        native.AddPoint = [weak, lease, owner, fn = copy.AddPoint, u = copy.ProviderUser](
                              uint64_t sId, uint64_t eId, const glm::vec3& localPos, float width, float rollDeg) -> bool {
            auto locked = weak.lock();
            if (!locked || !locked->Access(owner) || !lease || !fn) return false;
            const float p[3]{ localPos.x, localPos.y, localPos.z };
            return Checked([&] { return fn(u, sId, eId, p, width, rollDeg); });
        };
        native.SetPoint = [weak, lease, owner, fn = copy.SetPoint, u = copy.ProviderUser](
                              uint64_t sId, uint64_t eId, uint32_t index, const glm::vec3& localPos, float width, float rollDeg) -> bool {
            auto locked = weak.lock();
            if (!locked || !locked->Access(owner) || !lease || !fn) return false;
            const float p[3]{ localPos.x, localPos.y, localPos.z };
            return Checked([&] { return fn(u, sId, eId, index, p, width, rollDeg); });
        };
        native.RebuildSpline = [weak, lease, owner, fn = copy.RebuildSpline, u = copy.ProviderUser](
                                   uint64_t sId, uint64_t eId) -> bool {
            auto locked = weak.lock();
            return locked && locked->Access(owner) && lease && fn &&
                   Checked([&] { return fn(u, sId, eId); });
        };

        return WorldQueryRegistry::RegisterSplineExtendedProvider(owner, providerId, std::move(native))
            ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::InvalidArgument;
    };

    state.WorldQueryApi.UnregisterSplineExtendedProvider = [](void* user, std::uint64_t owner, std::uint64_t providerId) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        return WorldQueryRegistry::UnregisterSplineExtendedProvider(owner, providerId)
            ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.GetSplineLength = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                             std::uint64_t entityId, float* outLength) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!outLength) return SDK::WorldQueryStatus::InvalidArgument;
        *outLength = WorldQueryRegistry::GetSplineLength(sceneId, entityId);
        return (*outLength > 0.0f) ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.SampleSplineAtParam = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                 std::uint64_t entityId, float t01,
                                                 SDK::WorldSplineSamplePOD* outSample) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!outSample || outSample->StructSize < SDK::kWorldSplineSamplePODV1Size)
            return SDK::WorldQueryStatus::InvalidArgument;
        if (outSample->Version != SDK::Version) return SDK::WorldQueryStatus::UnsupportedVersion;
        if (!std::isfinite(t01)) return SDK::WorldQueryStatus::InvalidArgument;
        const SplineQuerySample sample = WorldQueryRegistry::SampleSplineAtParam(sceneId, entityId, t01);
        FillSplineSamplePOD(sample, *outSample);
        return sample.Valid ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.GetSplinePointCount = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                 std::uint64_t entityId, std::uint32_t* outCount) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!outCount) return SDK::WorldQueryStatus::InvalidArgument;
        *outCount = WorldQueryRegistry::GetSplinePointCount(sceneId, entityId);
        return (*outCount > 0u) ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.GetSplineControlPoint = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                   std::uint64_t entityId, std::uint32_t index,
                                                   SDK::WorldSplineControlPointPOD* outPoint) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!outPoint || outPoint->StructSize != sizeof(SDK::WorldSplineControlPointPOD))
            return SDK::WorldQueryStatus::InvalidArgument;
        if (outPoint->Version != SDK::Version) return SDK::WorldQueryStatus::UnsupportedVersion;
        const SplineControlPointQuery pt = WorldQueryRegistry::GetSplineControlPoint(sceneId, entityId, index);
        if (!pt.Valid) return SDK::WorldQueryStatus::NotFound;
        outPoint->Position[0] = pt.Position.x; outPoint->Position[1] = pt.Position.y; outPoint->Position[2] = pt.Position.z;
        outPoint->TangentIn[0] = pt.TangentIn.x; outPoint->TangentIn[1] = pt.TangentIn.y; outPoint->TangentIn[2] = pt.TangentIn.z;
        outPoint->TangentOut[0] = pt.TangentOut.x; outPoint->TangentOut[1] = pt.TangentOut.y; outPoint->TangentOut[2] = pt.TangentOut.z;
        outPoint->Width = pt.Width;
        outPoint->RollDeg = pt.RollDeg;
        outPoint->TangentMode = pt.TangentMode;
        outPoint->HeightScale = pt.HeightScale;
        return SDK::WorldQueryStatus::Ok;
    };

    state.WorldQueryApi.SampleSplineAttribute = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                   std::uint64_t entityId, std::uint32_t attrIndex,
                                                   float distance, float* outValue) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!outValue || !std::isfinite(distance)) return SDK::WorldQueryStatus::InvalidArgument;
        *outValue = WorldQueryRegistry::SampleSplineAttribute(sceneId, entityId, attrIndex, distance, 0.0f);
        return SDK::WorldQueryStatus::Ok;
    };

    state.WorldQueryApi.ClearSplinePoints = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                               std::uint64_t entityId) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        return WorldQueryRegistry::ClearSplinePoints(sceneId, entityId) ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.AddSplinePoint = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                            std::uint64_t entityId, const float* localPos3,
                                            float width, float rollDeg) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!IsFiniteFloat3(localPos3) || !std::isfinite(width) || !std::isfinite(rollDeg))
            return SDK::WorldQueryStatus::InvalidArgument;
        return WorldQueryRegistry::AddSplinePoint(sceneId, entityId, {localPos3[0], localPos3[1], localPos3[2]}, width, rollDeg)
            ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.SetSplinePoint = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                            std::uint64_t entityId, std::uint32_t index, const float* localPos3,
                                            float width, float rollDeg) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!IsFiniteFloat3(localPos3) || !std::isfinite(width) || !std::isfinite(rollDeg))
            return SDK::WorldQueryStatus::InvalidArgument;
        return WorldQueryRegistry::SetSplinePoint(sceneId, entityId, index, {localPos3[0], localPos3[1], localPos3[2]}, width, rollDeg)
            ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.RebuildSpline = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                           std::uint64_t entityId) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        return WorldQueryRegistry::RebuildSpline(sceneId, entityId) ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.GetWorldOriginD = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                             double* outOriginXYZ3) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!outOriginXYZ3) return SDK::WorldQueryStatus::InvalidArgument;
        SceneData* sd = SceneData::FindInstance(sceneId);
        if (!sd) return SDK::WorldQueryStatus::NotFound;
        const auto& origin = sd->GetWorldOriginFrame().OriginD;
        outOriginXYZ3[0] = origin.x;
        outOriginXYZ3[1] = origin.y;
        outOriginXYZ3[2] = origin.z;
        return SDK::WorldQueryStatus::Ok;
    };

    state.WorldQueryApi.SampleTerrainSurfaceD = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                   double worldX, double worldZ,
                                                   SDK::WorldTerrainSamplePOD* outSample) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!outSample || outSample->StructSize != sizeof(SDK::WorldTerrainSamplePOD))
            return SDK::WorldQueryStatus::InvalidArgument;
        if (outSample->Version != SDK::Version) return SDK::WorldQueryStatus::UnsupportedVersion;
        if (!std::isfinite(worldX) || !std::isfinite(worldZ)) return SDK::WorldQueryStatus::InvalidArgument;

        const TerrainSurfaceSample sample = WorldQueryRegistry::SampleTerrainSurfaceD(sceneId, worldX, worldZ);
        outSample->Valid = sample.Valid ? 1u : 0u;
        outSample->IsHole = sample.IsHole ? 1u : 0u;
        outSample->Height = sample.Height;
        outSample->Normal[0] = sample.Normal.x;
        outSample->Normal[1] = sample.Normal.y;
        outSample->Normal[2] = sample.Normal.z;
        outSample->SurfaceTagId = sample.SurfaceTagId;
        outSample->DominantLayerIndex = sample.DominantLayerIndex;
        return sample.Valid ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.RegisterTerrainSurfaceProviderD = [](void* user, std::uint64_t owner, std::uint64_t providerId,
                                                              SDK::WorldTerrainQueryDFn fn, void* providerUser) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!fn) return SDK::WorldQueryStatus::InvalidArgument;
        auto ctx = st->EnsureOwner(owner);
        if (!ctx || !ctx->Code) return SDK::WorldQueryStatus::InactiveScope;

        const bool ok = WorldQueryRegistry::RegisterTerrainSurfaceProviderD(
            owner, providerId,
            [weakState = st->weak_from_this(), codeLease = ctx->Code, owner, fn, providerUser](
                uint64_t sceneId, double worldX, double worldZ, TerrainSurfaceSample& outSample) -> bool {
                auto locked = weakState.lock();
                if (!locked || !locked->Access(owner) || !codeLease) return false;
                SDK::WorldTerrainSamplePOD pod{};
                pod.StructSize = sizeof(pod);
                pod.Version = SDK::Version;
                if (!Checked([&] { return fn(providerUser, sceneId, worldX, worldZ, &pod); }) || pod.Valid == 0u) {
                    return false;
                }
                outSample.Valid = true;
                outSample.IsHole = (pod.IsHole != 0u);
                outSample.Height = pod.Height;
                outSample.Normal = { pod.Normal[0], pod.Normal[1], pod.Normal[2] };
                outSample.SurfaceTagId = pod.SurfaceTagId;
                outSample.DominantLayerIndex = pod.DominantLayerIndex;
                return true;
            });
        return ok ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::InvalidArgument;
    };

    state.WorldQueryApi.RegisterWaterSurfaceProviderD = [](
                                                            void* user, std::uint64_t owner, std::uint64_t providerId,
                                                            SDK::WorldWaterQueryDFn fn,
                                                            SDK::WorldWaterBatchQueryDFn batchFn,
                                                            void* providerUser) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!fn && !batchFn) return SDK::WorldQueryStatus::InvalidArgument;
        auto ctx = st->EnsureOwner(owner);
        if (!ctx || !ctx->Code) return SDK::WorldQueryStatus::InactiveScope;

        WorldQueryRegistry::WaterSurfaceProviderDFn singleWrapper;
        if (fn) {
            singleWrapper = [weakState = st->weak_from_this(), codeLease = ctx->Code, owner, fn, providerUser](
                                uint64_t sceneId, double worldX, double worldZ, WaterSurfaceSample& outSample) -> bool {
                auto locked = weakState.lock();
                if (!locked || !locked->Access(owner) || !codeLease) return false;
                SDK::WorldWaterSamplePOD pod{};
                pod.StructSize = sizeof(pod);
                pod.Version = SDK::Version;
                if (!Checked([&] { return fn(providerUser, sceneId, worldX, worldZ, &pod); }) || pod.Valid == 0u) {
                    return false;
                }
                CopyWaterPODToSample(pod, outSample);
                return true;
            };
        }

        WorldQueryRegistry::WaterSurfaceBatchProviderDFn batchWrapper;
        if (batchFn) {
            batchWrapper = [weakState = st->weak_from_this(), codeLease = ctx->Code, owner, batchFn, providerUser](
                               uint64_t sceneId, const double* worldXZ2, uint32_t count, WaterSurfaceSample* outSamples) -> uint32_t {
                auto locked = weakState.lock();
                if (!locked || !locked->Access(owner) || !codeLease || !worldXZ2 || !outSamples || count == 0u) return 0u;
                thread_local std::vector<SDK::WorldWaterSamplePOD> tlPods;
                tlPods.resize(count);
                for (uint32_t i = 0u; i < count; ++i) {
                    tlPods[i] = SDK::WorldWaterSamplePOD{};
                    tlPods[i].StructSize = sizeof(SDK::WorldWaterSamplePOD);
                    tlPods[i].Version = SDK::Version;
                }
                uint32_t validCount = 0u;
                if (!Checked([&] { validCount = batchFn(providerUser, sceneId, worldXZ2, count, tlPods.data()); return true; })) {
                    return 0u;
                }
                for (uint32_t i = 0u; i < count; ++i) {
                    CopyWaterPODToSample(tlPods[i], outSamples[i]);
                }
                return validCount;
            };
        }

        const bool ok = WorldQueryRegistry::RegisterWaterSurfaceProviderD(
            owner, providerId, std::move(singleWrapper), std::move(batchWrapper));
        return ok ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::InvalidArgument;
    };

    state.WorldQueryApi.UnregisterWaterSurfaceProvider = [](void* user, std::uint64_t owner, std::uint64_t providerId) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        return WorldQueryRegistry::UnregisterWaterSurfaceProvider(owner, providerId)
            ? SDK::WorldQueryStatus::Ok
            : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.SampleWaterSurfaceD = [](
                                                  void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                  double worldX, double worldZ,
                                                  SDK::WorldWaterSamplePOD* outSample) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (!outSample || outSample->StructSize != sizeof(SDK::WorldWaterSamplePOD))
            return SDK::WorldQueryStatus::InvalidArgument;
        if (outSample->Version != SDK::Version) return SDK::WorldQueryStatus::UnsupportedVersion;
        if (!std::isfinite(worldX) || !std::isfinite(worldZ)) return SDK::WorldQueryStatus::InvalidArgument;

        const WaterSurfaceSample sample = WorldQueryRegistry::SampleWaterSurfaceD(sceneId, worldX, worldZ);
        CopyWaterSampleToPOD(sample, *outSample);
        return sample.Valid ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };

    state.WorldQueryApi.BatchSampleWaterSurfaceD = [](
                                                       void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                       const double* worldXZ2, std::uint32_t count,
                                                       SDK::WorldWaterSamplePOD* outSamples) -> SDK::WorldQueryStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateWorldQueryCall(user, owner, st); s != SDK::WorldQueryStatus::Ok) return s;
        if (count == 0u || !worldXZ2 || !outSamples) return SDK::WorldQueryStatus::InvalidArgument;
        for (std::uint32_t i = 0u; i < count; ++i) {
            if (outSamples[i].StructSize != sizeof(SDK::WorldWaterSamplePOD))
                return SDK::WorldQueryStatus::InvalidArgument;
            if (outSamples[i].Version != SDK::Version) return SDK::WorldQueryStatus::UnsupportedVersion;
            const double wx = worldXZ2[static_cast<std::size_t>(i) * 2u + 0u];
            const double wz = worldXZ2[static_cast<std::size_t>(i) * 2u + 1u];
            if (!std::isfinite(wx) || !std::isfinite(wz)) return SDK::WorldQueryStatus::InvalidArgument;
        }
        thread_local std::vector<WaterSurfaceSample> tlSamples;
        tlSamples.resize(count);
        const std::uint32_t validCount = WorldQueryRegistry::BatchSampleWaterSurfaceD(
            sceneId, worldXZ2, count, tlSamples.data());
        for (std::uint32_t i = 0u; i < count; ++i) {
            CopyWaterSampleToPOD(tlSamples[i], outSamples[i]);
        }
        return validCount > 0u ? SDK::WorldQueryStatus::Ok : SDK::WorldQueryStatus::NotFound;
    };
}

} // namespace Kite::PluginServicesDetail
