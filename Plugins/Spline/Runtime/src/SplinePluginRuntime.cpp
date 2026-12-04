#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteSpline/NativeSpline.hpp>
#include <KiteSpline/SplineCurve.hpp>
#include <KiteSpline/SplineExtruder.hpp>
#include <KiteSpline/SplineFollower.hpp>
#include <KiteSpline/SplineMeshDeformer.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

namespace {

using Data = KiteSpline::NativeSpline;
using FollowerData = KiteSpline::NativeSplineFollower;

const Kite::SDK::RuntimeServices* services = nullptr;
const Kite::SDK::PluginBusService* busService = nullptr;
const Kite::SDK::ProceduralGeometryService* procGeoService = nullptr;
const Kite::SDK::PhysicsService* physicsService = nullptr;
const Kite::SDK::AssetIOService* assetIOService = nullptr;
const Kite::SDK::WorldQueryService* worldQueryService = nullptr;
std::uint64_t owner = 0u;
constexpr std::uint64_t kWorldQueryProviderId = 1u;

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
std::vector<Kite::SDK::Transform> followerTransforms;
std::vector<Kite::SDK::DebugLineDesc> scratchLines;

void DestroySplineRuntimeHandles(Data& spline) {
    if (procGeoService && procGeoService->DestroyMeshProxy && spline.SceneId != 0u) {
        if (spline.RenderProxyId != 0u) {
            procGeoService->DestroyMeshProxy(procGeoService->User, owner, spline.SceneId, spline.RenderProxyId);
            spline.RenderProxyId = 0u;
        }
        if (spline.DeformerProxyId != 0u) {
            procGeoService->DestroyMeshProxy(procGeoService->User, owner, spline.SceneId, spline.DeformerProxyId);
            spline.DeformerProxyId = 0u;
        }
    }
    if (physicsService && physicsService->DestroyPluginBody && spline.SceneId != 0u) {
        if (spline.PhysicsBodyId != 0u) {
            physicsService->DestroyPluginBody(physicsService->User, owner, spline.SceneId, spline.PhysicsBodyId);
            spline.PhysicsBodyId = 0u;
        }
        if (spline.DeformerPhysicsBodyId != 0u) {
            physicsService->DestroyPluginBody(physicsService->User, owner, spline.SceneId, spline.DeformerPhysicsBodyId);
            spline.DeformerPhysicsBodyId = 0u;
        }
    }
}

void CreateOrReplaceStaticMeshCollider(std::uint64_t sceneId,
                                       std::uint64_t entityId,
                                       const std::vector<float>& localVerticesXYZ,
                                       const std::vector<std::uint32_t>& indices,
                                       const std::vector<std::uint32_t>* surfaceTagIds,
                                       std::uint64_t& inOutBodyId) {
    if (!physicsService) return;
    if (inOutBodyId != 0u && physicsService->DestroyPluginBody) {
        physicsService->DestroyPluginBody(physicsService->User, owner, sceneId, inOutBodyId);
        inOutBodyId = 0u;
    }
    if (!physicsService->CreateStaticMeshBody || localVerticesXYZ.empty() || indices.empty()) return;

    Kite::SDK::Transform xf{};
    xf.Rotation[0] = 1.0f;
    xf.Scale[0] = xf.Scale[1] = xf.Scale[2] = 1.0f;
    if (services && services->GetTransform) {
        (void)services->GetTransform(services->User, owner, {sceneId, entityId}, &xf);
    }

    std::vector<float> scaledVerts = localVerticesXYZ;
    for (std::size_t i = 0u; i + 2u < scaledVerts.size(); i += 3u) {
        scaledVerts[i + 0u] *= xf.Scale[0];
        scaledVerts[i + 1u] *= xf.Scale[1];
        scaledVerts[i + 2u] *= xf.Scale[2];
    }

    Kite::SDK::StaticMeshBodyDescPOD bodyDesc{};
    bodyDesc.StructSize = sizeof(bodyDesc);
    bodyDesc.Version = Kite::SDK::Version;
    std::memcpy(bodyDesc.Position, xf.Position, sizeof(bodyDesc.Position));
    std::memcpy(bodyDesc.RotationWxyz, xf.Rotation, sizeof(bodyDesc.RotationWxyz));
    bodyDesc.VerticesXYZ = scaledVerts.data();
    bodyDesc.VertexCount = static_cast<std::uint32_t>(scaledVerts.size() / 3u);
    bodyDesc.Indices = indices.data();
    bodyDesc.IndexCount = static_cast<std::uint32_t>(indices.size());
    if (surfaceTagIds && !surfaceTagIds->empty()) {
        bodyDesc.PerTriangleSurfaceTagIds = surfaceTagIds->data();
        bodyDesc.TriangleTagCount = static_cast<std::uint32_t>(surfaceTagIds->size());
    }
    bodyDesc.ActiveEdgeCosThreshold = 0.9659258f;
    bodyDesc.Friction = 0.6f;
    bodyDesc.UserData = entityId;
    (void)physicsService->CreateStaticMeshBody(physicsService->User, owner, sceneId, &bodyDesc, &inOutBodyId);
}

void RebuildSplineDeformer(Data& spline,
                           const KiteSpline::SplineArcLengthTable& localTable,
                           bool buildPhysicsIfReady) {
    if (spline.DeformerMeshPath.empty() || !assetIOService || !assetIOService->ReadSourceMeshGeometry || !procGeoService) {
        if (procGeoService && procGeoService->DestroyMeshProxy && spline.DeformerProxyId != 0u) {
            procGeoService->DestroyMeshProxy(procGeoService->User, owner, spline.SceneId, spline.DeformerProxyId);
            spline.DeformerProxyId = 0u;
        }
        if (physicsService && physicsService->DestroyPluginBody && spline.DeformerPhysicsBodyId != 0u) {
            physicsService->DestroyPluginBody(physicsService->User, owner, spline.SceneId, spline.DeformerPhysicsBodyId);
            spline.DeformerPhysicsBodyId = 0u;
        }
        return;
    }

    struct SourceMeshCapture {
        std::vector<Kite::SDK::ProceduralVertexPOD> Vertices;
        std::vector<std::uint32_t> Indices;
    } capture{};
    float srcMin[3]{0.0f, 0.0f, 0.0f};
    float srcMax[3]{0.0f, 0.0f, 0.0f};

    const auto ioStatus = assetIOService->ReadSourceMeshGeometry(
        assetIOService->User,
        owner,
        spline.DeformerMeshPath.c_str(),
        [](void* u, const Kite::SDK::ProceduralVertexPOD* verts, std::uint32_t count) -> bool {
            if (count > 0u && !verts) return false;
            static_cast<SourceMeshCapture*>(u)->Vertices.assign(verts, verts + count);
            return true;
        },
        [](void* u, const std::uint32_t* inds, std::uint32_t count) -> bool {
            if (count > 0u && !inds) return false;
            static_cast<SourceMeshCapture*>(u)->Indices.assign(inds, inds + count);
            return true;
        },
        srcMin,
        srcMax,
        &capture);

    if (ioStatus != Kite::SDK::AssetIOStatus::Ok || capture.Vertices.empty() || capture.Indices.size() < 3u) {
        return;
    }

    const KiteSpline::DeformedMeshResult deformed = KiteSpline::SplineMeshDeformer::DeformAlongSpline(
        localTable, capture.Vertices, capture.Indices, srcMin, srcMax, spline.DeformerSpacing);
    if (deformed.Vertices.empty() || deformed.Indices.empty()) return;

    if (spline.DeformerProxyId == 0u) {
        Kite::SDK::ProceduralMeshProxyDescPOD desc{};
        desc.StructSize = sizeof(desc);
        desc.Version = Kite::SDK::Version;
        desc.AttachedEntity = {spline.SceneId, spline.EntityId};
        desc.RotationWxyz[0] = 1.0f;
        desc.Scale[0] = desc.Scale[1] = desc.Scale[2] = 1.0f;
        std::memcpy(desc.LocalBoundsMin, deformed.LocalBoundsMin, sizeof(desc.LocalBoundsMin));
        std::memcpy(desc.LocalBoundsMax, deformed.LocalBoundsMax, sizeof(desc.LocalBoundsMax));
        desc.UseEntityTransform = 1u;
        desc.Visible = 1u;
        desc.CastsShadows = 1u;
        desc.MaterialPath = spline.MaterialPath.empty() ? nullptr : spline.MaterialPath.c_str();
        procGeoService->CreateMeshProxy(procGeoService->User, owner, spline.SceneId, &desc, &spline.DeformerProxyId);
    }

    if (spline.DeformerProxyId != 0u) {
        Kite::SDK::ProceduralMeshLODDescPOD lod0{};
        lod0.StructSize = sizeof(lod0);
        lod0.Version = Kite::SDK::Version;
        lod0.Vertices = deformed.Vertices.data();
        lod0.VertexCount = static_cast<std::uint32_t>(deformed.Vertices.size());
        lod0.Indices = deformed.Indices.data();
        lod0.IndexCount = static_cast<std::uint32_t>(deformed.Indices.size());
        lod0.MaxDistance = 250.0f;
        procGeoService->UpdateMeshProxy(procGeoService->User, owner, spline.SceneId, spline.DeformerProxyId, &lod0);

        const float pos[3]{0.0f, 0.0f, 0.0f};
        const float rot[4]{1.0f, 0.0f, 0.0f, 0.0f};
        const float scl[3]{1.0f, 1.0f, 1.0f};
        procGeoService->SetProxyTransformAndBounds(
            procGeoService->User, owner, spline.SceneId, spline.DeformerProxyId,
            pos, rot, scl, deformed.LocalBoundsMin, deformed.LocalBoundsMax, true);
        procGeoService->SetProxyMaterialAndOverrides(
            procGeoService->User, owner, spline.SceneId, spline.DeformerProxyId,
            spline.MaterialPath.empty() ? nullptr : spline.MaterialPath.c_str(),
            nullptr, 0u, nullptr, 0u);
        procGeoService->SetProxyVisibility(
            procGeoService->User, owner, spline.SceneId, spline.DeformerProxyId, true, true);
    }

    if (buildPhysicsIfReady && spline.GenerateCollider) {
        CreateOrReplaceStaticMeshCollider(
            spline.SceneId,
            spline.EntityId,
            deformed.PhysicsVerticesXYZ,
            deformed.PhysicsIndices,
            nullptr,
            spline.DeformerPhysicsBodyId);
    }
}

void RebuildSplinePresentation(Data& spline, bool buildPhysicsIfReady) {
    if (!spline.Valid() || spline.SceneId == 0u || spline.EntityId == 0u) return;

    KiteSpline::SplineArcLengthTable localTable;
    localTable.BuildLocal(spline, 16u);
    localTable.ComputeBounds(spline.CachedBoundsMin.data(), spline.CachedBoundsMax.data());

    if (procGeoService) {
        if (spline.EnableExtrusion) {
            const KiteSpline::ExtrudedSplineResult extruded = KiteSpline::SplineExtruder::Build(spline, 3u);
            if (!extruded.LODs.empty()) {
                if (spline.RenderProxyId == 0u) {
                    Kite::SDK::ProceduralMeshProxyDescPOD proxyDesc{};
                    proxyDesc.StructSize = sizeof(proxyDesc);
                    proxyDesc.Version = Kite::SDK::Version;
                    proxyDesc.AttachedEntity = {spline.SceneId, spline.EntityId};
                    proxyDesc.RotationWxyz[0] = 1.0f;
                    proxyDesc.Scale[0] = proxyDesc.Scale[1] = proxyDesc.Scale[2] = 1.0f;
                    std::memcpy(proxyDesc.LocalBoundsMin, extruded.LocalBoundsMin, sizeof(proxyDesc.LocalBoundsMin));
                    std::memcpy(proxyDesc.LocalBoundsMax, extruded.LocalBoundsMax, sizeof(proxyDesc.LocalBoundsMax));
                    proxyDesc.UseEntityTransform = 1u;
                    proxyDesc.Visible = 1u;
                    proxyDesc.CastsShadows = 1u;
                    proxyDesc.MaterialPath = spline.MaterialPath.empty() ? nullptr : spline.MaterialPath.c_str();
                    procGeoService->CreateMeshProxy(
                        procGeoService->User, owner, spline.SceneId, &proxyDesc, &spline.RenderProxyId);
                }
                if (spline.RenderProxyId != 0u) {
                    std::array<Kite::SDK::ProceduralMeshLODDescPOD, 4> lodDescs{};
                    const std::uint32_t lodCount = static_cast<std::uint32_t>(
                        std::min<std::size_t>(extruded.LODs.size(), lodDescs.size()));
                    for (std::uint32_t i = 0u; i < lodCount; ++i) {
                        lodDescs[i].StructSize = sizeof(Kite::SDK::ProceduralMeshLODDescPOD);
                        lodDescs[i].Version = Kite::SDK::Version;
                        lodDescs[i].Vertices = extruded.LODs[i].Vertices.data();
                        lodDescs[i].VertexCount = static_cast<std::uint32_t>(extruded.LODs[i].Vertices.size());
                        lodDescs[i].Indices = extruded.LODs[i].Indices.data();
                        lodDescs[i].IndexCount = static_cast<std::uint32_t>(extruded.LODs[i].Indices.size());
                        lodDescs[i].MaxDistance = extruded.LODs[i].MaxDistance;
                    }
                    procGeoService->SetProxyLODChain(
                        procGeoService->User, owner, spline.SceneId, spline.RenderProxyId, lodDescs.data(), lodCount);
                    const float pos[3]{0.0f, 0.0f, 0.0f};
                    const float rot[4]{1.0f, 0.0f, 0.0f, 0.0f};
                    const float scl[3]{1.0f, 1.0f, 1.0f};
                    procGeoService->SetProxyTransformAndBounds(
                        procGeoService->User, owner, spline.SceneId, spline.RenderProxyId,
                        pos, rot, scl, extruded.LocalBoundsMin, extruded.LocalBoundsMax, true);
                    procGeoService->SetProxyMaterialAndOverrides(
                        procGeoService->User, owner, spline.SceneId, spline.RenderProxyId,
                        spline.MaterialPath.empty() ? nullptr : spline.MaterialPath.c_str(),
                        nullptr, 0u, nullptr, 0u);
                    procGeoService->SetProxyVisibility(
                        procGeoService->User, owner, spline.SceneId, spline.RenderProxyId, true, true);
                }

                if (buildPhysicsIfReady && spline.GenerateCollider) {
                    CreateOrReplaceStaticMeshCollider(
                        spline.SceneId,
                        spline.EntityId,
                        extruded.PhysicsVerticesXYZ,
                        extruded.PhysicsIndices,
                        &extruded.PhysicsSurfaceTagIds,
                        spline.PhysicsBodyId);
                }
            }
        } else if (spline.RenderProxyId != 0u && procGeoService->DestroyMeshProxy) {
            procGeoService->DestroyMeshProxy(procGeoService->User, owner, spline.SceneId, spline.RenderProxyId);
            spline.RenderProxyId = 0u;
        }
    }

    RebuildSplineDeformer(spline, localTable, buildPhysicsIfReady);

    if (!spline.GenerateCollider && physicsService && physicsService->DestroyPluginBody) {
        if (spline.PhysicsBodyId != 0u) {
            physicsService->DestroyPluginBody(physicsService->User, owner, spline.SceneId, spline.PhysicsBodyId);
            spline.PhysicsBodyId = 0u;
        }
        if (spline.DeformerPhysicsBodyId != 0u) {
            physicsService->DestroyPluginBody(physicsService->User, owner, spline.SceneId, spline.DeformerPhysicsBodyId);
            spline.DeformerPhysicsBodyId = 0u;
        }
    }

    spline.GeometryDirty = false;
    ++spline.GeometryRevision;
}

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

void FillWorldSplineSamplePOD(const KiteSpline::SplineFrameSample& src,
                              Kite::SDK::WorldSplineSamplePOD* dst) {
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

bool WorldQuerySplineAtDistance(void*,
                                std::uint64_t sceneId,
                                std::uint64_t entityId,
                                float distance,
                                Kite::SDK::WorldSplineSamplePOD* outSample) {
    if (!outSample || !std::isfinite(distance)) return false;
    KiteSpline::SplineArcLengthTable table;
    if (!BuildWorldSplineTable(sceneId, entityId, table)) return false;
    FillWorldSplineSamplePOD(table.SampleAtDistance(distance), outSample);
    return true;
}

bool WorldQuerySplineClosest(void*,
                             std::uint64_t sceneId,
                             std::uint64_t entityId,
                             const float* worldPos3,
                             Kite::SDK::WorldSplineSamplePOD* outSample) {
    if (!outSample || !worldPos3) return false;
    KiteSpline::SplineArcLengthTable table;
    if (!BuildWorldSplineTable(sceneId, entityId, table)) return false;
    FillWorldSplineSamplePOD(table.ClosestPoint(worldPos3), outSample);
    return true;
}

void* Create(void*, Kite::SDK::EntityRef entity, const char* bytes, std::uint32_t count) {
    try {
        auto value = std::make_unique<Data>();
        if (count && (!bytes || !value->Read(std::string(bytes, count)))) return nullptr;
        value->SceneId = entity.Scene;
        value->EntityId = entity.Entity;
        if (entity.Scene != 0u && entity.Entity != 0u) {
            g_SceneSplines[{entity.Scene, entity.Entity}] = value.get();
            RebuildSplinePresentation(*value, false);
        }
        return value.release();
    } catch (...) {
        return nullptr;
    }
}

void Destroy(void*, void* value) {
    auto* data = static_cast<Data*>(value);
    if (data) {
        DestroySplineRuntimeHandles(*data);
        if (data->SceneId != 0u && data->EntityId != 0u) {
            const auto it = g_SceneSplines.find({data->SceneId, data->EntityId});
            if (it != g_SceneSplines.end() && it->second == data) {
                g_SceneSplines.erase(it);
            }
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
            RebuildSplinePresentation(*copy, false);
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
    RebuildSplinePresentation(*data, true);
}

void Stop(void*, void* value, Kite::SDK::EntityRef) {
    auto* data = static_cast<Data*>(value);
    data->Running = false;
    if (physicsService && physicsService->DestroyPluginBody && data->SceneId != 0u) {
        if (data->PhysicsBodyId != 0u) {
            physicsService->DestroyPluginBody(physicsService->User, owner, data->SceneId, data->PhysicsBodyId);
            data->PhysicsBodyId = 0u;
        }
        if (data->DeformerPhysicsBodyId != 0u) {
            physicsService->DestroyPluginBody(physicsService->User, owner, data->SceneId, data->DeformerPhysicsBodyId);
            data->DeformerPhysicsBodyId = 0u;
        }
    }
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
    auto& data = *static_cast<Data*>(value);
    if (!data.Running || !data.Valid()) return;
    if (data.GeometryDirty) {
        RebuildSplinePresentation(data, true);
    }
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
        auto* value = static_cast<Data*>(instances[idx]);
        if (!value || !value->Running || !value->Valid()) continue;
        if (value->GeometryDirty) {
            RebuildSplinePresentation(*value, true);
        }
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

// ---------- SplineFollower Component Hooks ----------

void* FollowerCreate(void*, Kite::SDK::EntityRef, const char* bytes, std::uint32_t count) {
    try {
        auto value = std::make_unique<FollowerData>();
        if (count && (!bytes || !value->Read(std::string(bytes, count)))) return nullptr;
        return value.release();
    } catch (...) {
        return nullptr;
    }
}

void FollowerDestroy(void*, void* value) {
    delete static_cast<FollowerData*>(value);
}

bool FollowerSerialize(void*, const void* value, Kite::SDK::TextSink sink, void* user) {
    try {
        if (!value || !sink) return false;
        const std::string text = static_cast<const FollowerData*>(value)->Write();
        return !text.empty() && sink(user, text.data(), static_cast<std::uint32_t>(text.size()));
    } catch (...) {
        return false;
    }
}

void* FollowerClone(void*,
                    const void* value,
                    Kite::SDK::EntityRef,
                    const Kite::SDK::EntityRemap* remaps,
                    std::uint32_t remapCount) {
    try {
        if (!value) return nullptr;
        auto copy = std::make_unique<FollowerData>(*static_cast<const FollowerData*>(value));
        copy->Running = false;
        copy->RemapEntities(remaps, remapCount);
        return copy.release();
    } catch (...) {
        return nullptr;
    }
}

void FollowerStart(void*, void* value, Kite::SDK::EntityRef) {
    static_cast<FollowerData*>(value)->Running = true;
}

void FollowerStop(void*, void* value, Kite::SDK::EntityRef) {
    static_cast<FollowerData*>(value)->Running = false;
}

void FollowerUpdate(void*, void* value, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float dt) {
    if (!services || !value || phase != Kite::SDK::Phase::FixedControls) return;
    auto* f = static_cast<FollowerData*>(value);
    if (!f->Running || !f->Valid() || f->TargetSplineEntityUUID == 0u) return;

    KiteSpline::SplineArcLengthTable table;
    if (!BuildWorldSplineTable(entity.Scene, f->TargetSplineEntityUUID, table)) return;

    Kite::SDK::Transform xf{};
    if (!services->GetTransform(services->User, owner, entity, &xf)) return;
    f->Step(table, dt, xf);
    services->SetTransform(services->User, owner, entity, &xf);
}

void FollowerUpdateBatch(void*,
                         void* const* instances,
                         const Kite::SDK::EntityRef* entities,
                         std::uint32_t count,
                         Kite::SDK::Phase phase,
                         float dt) {
    if (!services || !instances || !entities || count == 0u || phase != Kite::SDK::Phase::FixedControls) return;
    followerTransforms.resize(count);
    services->BatchGetTransforms(services->User, owner, entities, followerTransforms.data(), count);

    std::uint64_t cachedScene = 0u;
    std::uint64_t cachedSplineId = 0u;
    KiteSpline::SplineArcLengthTable cachedTable;
    bool cachedValid = false;

    for (std::uint32_t i = 0u; i < count; ++i) {
        auto* f = static_cast<FollowerData*>(instances[i]);
        if (!f || !f->Running || !f->Valid() || f->TargetSplineEntityUUID == 0u) continue;
        if (entities[i].Scene != cachedScene || f->TargetSplineEntityUUID != cachedSplineId) {
            cachedScene = entities[i].Scene;
            cachedSplineId = f->TargetSplineEntityUUID;
            cachedValid = BuildWorldSplineTable(cachedScene, cachedSplineId, cachedTable);
        }
        if (!cachedValid) continue;
        f->Step(cachedTable, dt, followerTransforms[i]);
    }
    services->BatchSetTransforms(services->User, owner, entities, followerTransforms.data(), count);
}

} // namespace

KITE_PLUGIN_EXPORT float* kite_spline_width(void* value) noexcept { return value ? &static_cast<Data*>(value)->Width : nullptr; }
KITE_PLUGIN_EXPORT float* kite_spline_step(void* value) noexcept { return value ? &static_cast<Data*>(value)->Step : nullptr; }
KITE_PLUGIN_EXPORT void kite_spline_mark_dirty(void* value) noexcept {
    if (value) static_cast<Data*>(value)->GeometryDirty = true;
}
KITE_PLUGIN_EXPORT void kite_spline_rebuild_now(void* value) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        data->GeometryDirty = true;
        RebuildSplinePresentation(*data, data->Running);
    }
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
        owner = host->owner_id;

        procGeoService = static_cast<const Kite::SDK::ProceduralGeometryService*>(
            host->get_service(host->user_data, Kite::SDK::ProceduralGeometryServiceId, sizeof(Kite::SDK::ProceduralGeometryService)));
        physicsService = static_cast<const Kite::SDK::PhysicsService*>(
            host->get_service(host->user_data, Kite::SDK::PhysicsServiceId, sizeof(Kite::SDK::PhysicsService)));
        assetIOService = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        busService = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        worldQueryService = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));

        Kite::SDK::ComponentType splineType{};
        splineType.StructSize = sizeof(splineType);
        splineType.TypeId = "kite.spline/Spline";
        splineType.Schema = 2;
        splineType.Required = true;
        splineType.Create = Create;
        splineType.Destroy = Destroy;
        splineType.Serialize = Serialize;
        splineType.Clone = Clone;
        splineType.Start = Start;
        splineType.Stop = Stop;
        splineType.Update = Update;
        splineType.UpdateBatch = UpdateBatch;
        if (!services->RegisterComponent(services->User, owner, &splineType)) return false;

        Kite::SDK::ComponentType followerType{};
        followerType.StructSize = sizeof(followerType);
        followerType.TypeId = "kite.spline/SplineFollower";
        followerType.Schema = 1;
        followerType.Required = true;
        followerType.ContainsEntityReferences = true;
        followerType.Create = FollowerCreate;
        followerType.Destroy = FollowerDestroy;
        followerType.Serialize = FollowerSerialize;
        followerType.Clone = FollowerClone;
        followerType.Start = FollowerStart;
        followerType.Stop = FollowerStop;
        followerType.Update = FollowerUpdate;
        followerType.UpdateBatch = FollowerUpdateBatch;
        if (!services->RegisterComponent(services->User, owner, &followerType)) return false;

        if (busService && busService->RegisterPluginInterface) {
            busService->RegisterPluginInterface(
                busService->User, owner,
                Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                &g_SplineBusVTable,
                sizeof(g_SplineBusVTable));
        }
        if (worldQueryService && worldQueryService->RegisterSplineCurveProvider) {
            worldQueryService->RegisterSplineCurveProvider(
                worldQueryService->User, owner, kWorldQueryProviderId,
                &WorldQuerySplineAtDistance, &WorldQuerySplineClosest, nullptr);
        }
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    if (worldQueryService && worldQueryService->UnregisterSplineCurveProvider && owner != 0u) {
        worldQueryService->UnregisterSplineCurveProvider(worldQueryService->User, owner, kWorldQueryProviderId);
    }
    if (busService && busService->UnregisterPluginInterface && owner != 0u) {
        busService->UnregisterPluginInterface(busService->User, owner, Kite::SDK::Contracts::kSplineCurveInterfaceV1);
    }
    g_SceneSplines.clear();
    scratchTransforms.clear();
    followerTransforms.clear();
    scratchLines.clear();
    worldQueryService = nullptr;
    assetIOService = nullptr;
    procGeoService = nullptr;
    physicsService = nullptr;
    busService = nullptr;
    services = nullptr;
    owner = 0u;
}
