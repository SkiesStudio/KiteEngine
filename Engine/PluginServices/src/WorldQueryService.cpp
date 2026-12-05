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
        if (!outSample || outSample->StructSize != sizeof(SDK::WorldSplineSamplePOD))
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
        if (!outSample || outSample->StructSize != sizeof(SDK::WorldSplineSamplePOD))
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
}

} // namespace Kite::PluginServicesDetail
