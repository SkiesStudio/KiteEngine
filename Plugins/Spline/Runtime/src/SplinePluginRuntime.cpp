#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteSpline/NativeSpline.hpp>
#include <KiteSpline/SplineCurve.hpp>
#include <KiteSpline/SplineExtruder.hpp>
#include <KiteSpline/SplineFollower.hpp>
#include <KiteSpline/SplineJunction.hpp>
#include <KiteSpline/SplineMeshDeformer.hpp>
#include <KiteSpline/SplineWaterRibbon.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

namespace {

using Data = KiteSpline::NativeSpline;
using FollowerData = KiteSpline::NativeSplineFollower;
using JunctionData = KiteSpline::NativeSplineJunction;
using WaterRibbonData = KiteSpline::NativeWaterRibbon;

const Kite::SDK::RuntimeServices* services = nullptr;
const Kite::SDK::PluginBusService* busService = nullptr;
const Kite::SDK::ProceduralGeometryService* procGeoService = nullptr;
const Kite::SDK::PhysicsService* physicsService = nullptr;
const Kite::SDK::AssetIOService* assetIOService = nullptr;
const Kite::SDK::WorldQueryService* worldQueryService = nullptr;
const Kite::SDK::NavigationService* navService = nullptr;
std::uint64_t owner = 0u;
constexpr std::uint64_t kWorldQueryProviderId = 1u;
constexpr std::uint64_t kNavProviderId = 1u;
constexpr std::uint8_t kNavAreaRoad = 2u;  // Matches Kite::Navigation::NavAreaId::Road
constexpr std::uint8_t kNavAreaWater = 5u; // Matches Kite::Navigation::NavAreaId::Water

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
std::unordered_map<SceneEntityKey, JunctionData*, SceneEntityKeyHash> g_SceneJunctions;
std::unordered_map<SceneEntityKey, WaterRibbonData*, SceneEntityKeyHash> g_SceneWaterRibbons;
std::vector<Kite::SDK::Transform> scratchTransforms;
std::vector<Kite::SDK::Transform> followerTransforms;
std::vector<Kite::SDK::DebugLineDesc> scratchLines;
std::vector<Kite::SDK::DebugLineDesc> scratchFrameLines;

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

std::uint32_t ComputeSplineSurfaceTagId(std::string_view tagName) noexcept {
    if (tagName.empty()) return 0u;
    std::string lower;
    lower.reserve(tagName.size());
    for (unsigned char c : tagName) {
        lower.push_back(static_cast<char>((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c));
    }
    if (lower == "default") return 0u;
    std::uint32_t h = 2166136261u;
    for (unsigned char c : lower) {
        h ^= c;
        h *= 16777619u;
    }
    return (h == 0u) ? 1u : h;
}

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
                                       std::uint64_t& inOutBodyId,
                                       bool isTrigger = false) {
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
    bodyDesc.IsTrigger = isTrigger ? 1u : 0u;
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

bool BuildWorldSplineTable(std::uint64_t sceneId,
                           std::uint64_t entityId,
                           KiteSpline::SplineArcLengthTable& outTable);

std::vector<KiteSpline::ResolvedJunctionArm> ResolveJunctionArmsWorldToLocal(const JunctionData& junction) {
    Kite::SDK::Transform jXf{};
    jXf.Rotation[0] = 1.0f;
    jXf.Scale[0] = jXf.Scale[1] = jXf.Scale[2] = 1.0f;
    if (services && services->GetTransform && junction.SceneId != 0u && junction.EntityId != 0u) {
        (void)services->GetTransform(services->User, owner, {junction.SceneId, junction.EntityId}, &jXf);
    }

    std::vector<KiteSpline::ResolvedJunctionArm> resolved;
    for (const auto& arm : junction.Arms) {
        KiteSpline::ResolvedJunctionArm ra{};
        ra.SplineEntityUUID = arm.SplineEntityUUID;
        ra.Width = (arm.Width > 0.0f) ? arm.Width : junction.DefaultWidth;
        ra.RollDeg = arm.RollDeg;
        ra.Crosswalk = arm.Crosswalk;

        KiteSpline::SplineArcLengthTable st;
        if (arm.SplineEntityUUID != 0u && BuildWorldSplineTable(junction.SceneId, arm.SplineEntityUUID, st)) {
            const float len = st.TotalLength();
            const KiteSpline::SplineFrameSample sample = st.SampleAtDistance(arm.AttachEnd == 0u ? 0.0f : len);
            // Compute arm outward direction away from junction center
            float dx = sample.Position[0] - jXf.Position[0];
            float dz = sample.Position[2] - jXf.Position[2];
            const float dist = std::hypot(dx, dz);
            if (dist > 0.25f) {
                dx /= dist;
                dz /= dist;
            } else {
                const float sign = (arm.AttachEnd == 0u) ? 1.0f : -1.0f;
                dx = sample.Tangent[0] * sign;
                dz = sample.Tangent[2] * sign;
            }
            const float dLen = std::hypot(dx, dz);
            if (dLen > 1e-4f) {
                ra.OutDirXZ[0] = dx / dLen;
                ra.OutDirXZ[1] = dz / dLen;
            } else {
                const float rad = arm.FallbackAngleDeg * (3.14159265359f / 180.0f);
                ra.OutDirXZ[0] = std::cos(rad);
                ra.OutDirXZ[1] = std::sin(rad);
            }
            ra.EndPosOffsetY = sample.Position[1] - jXf.Position[1];
            if (sample.Width > 0.25f) ra.Width = sample.Width;
        } else {
            const float rad = arm.FallbackAngleDeg * (3.14159265359f / 180.0f);
            ra.OutDirXZ[0] = std::cos(rad);
            ra.OutDirXZ[1] = std::sin(rad);
        }
        resolved.push_back(ra);
    }
    return KiteSpline::SplineJunctionBuilder::BuildDefaultOrSortedArms(junction, resolved);
}

void DestroyJunctionRuntimeHandles(JunctionData& junction) {
    if (procGeoService && procGeoService->DestroyMeshProxy && junction.SceneId != 0u && junction.RenderProxyId != 0u) {
        procGeoService->DestroyMeshProxy(procGeoService->User, owner, junction.SceneId, junction.RenderProxyId);
        junction.RenderProxyId = 0u;
    }
    if (physicsService && physicsService->DestroyPluginBody && junction.SceneId != 0u && junction.PhysicsBodyId != 0u) {
        physicsService->DestroyPluginBody(physicsService->User, owner, junction.SceneId, junction.PhysicsBodyId);
        junction.PhysicsBodyId = 0u;
    }
}

void RebuildJunctionPresentation(JunctionData& junction, bool buildPhysicsIfReady) {
    if (!junction.Valid() || junction.SceneId == 0u || junction.EntityId == 0u) return;

    const auto arms = ResolveJunctionArmsWorldToLocal(junction);
    const std::uint32_t tagId = ComputeSplineSurfaceTagId(junction.SurfaceTag);
    KiteSpline::BuiltJunctionMesh built{};
    if (!KiteSpline::SplineJunctionBuilder::Build(junction, arms, tagId, built)) {
        return;
    }
    junction.CachedVertexCount = static_cast<std::uint32_t>(built.Vertices.size());
    junction.CachedIndexCount = static_cast<std::uint32_t>(built.Indices.size());
    junction.CachedOuterRadius = built.ComputedOuterRadius;
    std::memcpy(junction.CachedBoundsMin.data(), built.LocalBoundsMin, sizeof(built.LocalBoundsMin));
    std::memcpy(junction.CachedBoundsMax.data(), built.LocalBoundsMax, sizeof(built.LocalBoundsMax));

    if (procGeoService) {
        if (junction.RenderProxyId == 0u && procGeoService->CreateMeshProxy) {
            Kite::SDK::ProceduralMeshProxyDescPOD desc{};
            desc.StructSize = sizeof(desc);
            desc.Version = Kite::SDK::Version;
            desc.AttachedEntity = {junction.SceneId, junction.EntityId};
            desc.RotationWxyz[0] = 1.0f;
            desc.Scale[0] = desc.Scale[1] = desc.Scale[2] = 1.0f;
            std::memcpy(desc.LocalBoundsMin, built.LocalBoundsMin, sizeof(desc.LocalBoundsMin));
            std::memcpy(desc.LocalBoundsMax, built.LocalBoundsMax, sizeof(desc.LocalBoundsMax));
            desc.UseEntityTransform = 1u;
            desc.Visible = 1u;
            desc.CastsShadows = 1u;
            desc.MaterialPath = junction.MaterialPath.empty() ? nullptr : junction.MaterialPath.c_str();
            procGeoService->CreateMeshProxy(
                procGeoService->User, owner, junction.SceneId, &desc, &junction.RenderProxyId);
        }
        if (junction.RenderProxyId != 0u && procGeoService->UpdateMeshProxy) {
            Kite::SDK::ProceduralMeshLODDescPOD lod0{};
            lod0.StructSize = sizeof(lod0);
            lod0.Version = Kite::SDK::Version;
            lod0.Vertices = built.Vertices.data();
            lod0.VertexCount = static_cast<std::uint32_t>(built.Vertices.size());
            lod0.Indices = built.Indices.data();
            lod0.IndexCount = static_cast<std::uint32_t>(built.Indices.size());
            lod0.MaxDistance = 400.0f;
            procGeoService->UpdateMeshProxy(procGeoService->User, owner, junction.SceneId, junction.RenderProxyId, &lod0);
            const float pos[3]{0.0f, 0.0f, 0.0f}, rot[4]{1.0f, 0.0f, 0.0f, 0.0f}, scl[3]{1.0f, 1.0f, 1.0f};
            procGeoService->SetProxyTransformAndBounds(
                procGeoService->User, owner, junction.SceneId, junction.RenderProxyId,
                pos, rot, scl, built.LocalBoundsMin, built.LocalBoundsMax, true);
            procGeoService->SetProxyVisibility(
                procGeoService->User, owner, junction.SceneId, junction.RenderProxyId, true, true);
        }
    }

    if (buildPhysicsIfReady && junction.GenerateCollider) {
        CreateOrReplaceStaticMeshCollider(
            junction.SceneId,
            junction.EntityId,
            built.PhysicsVerticesXYZ,
            built.PhysicsIndices,
            &built.PhysicsSurfaceTagIds,
            junction.PhysicsBodyId);
    } else if (!junction.GenerateCollider && physicsService && physicsService->DestroyPluginBody &&
               junction.PhysicsBodyId != 0u) {
        physicsService->DestroyPluginBody(physicsService->User, owner, junction.SceneId, junction.PhysicsBodyId);
        junction.PhysicsBodyId = 0u;
    }

    junction.GeometryDirty = false;
}

void NotifyJunctionModifiedImpl(JunctionData& junction) {
    if (!junction.Valid()) return;
    RebuildJunctionPresentation(junction, junction.Running);
    if (junction.SceneId == 0u || junction.EntityId == 0u) return;

    Kite::SDK::Transform xf{{0,0,0},{1,0,0,0},{1,1,1}};
    if (services && services->GetTransform) {
        (void)services->GetTransform(services->User, owner, {junction.SceneId, junction.EntityId}, &xf);
    }
    const float wmin[3]{
        xf.Position[0] - junction.CachedOuterRadius,
        xf.Position[1] + junction.CachedBoundsMin[1] - 1.0f,
        xf.Position[2] - junction.CachedOuterRadius
    };
    const float wmax[3]{
        xf.Position[0] + junction.CachedOuterRadius,
        xf.Position[1] + junction.CachedBoundsMax[1] + 1.0f,
        xf.Position[2] + junction.CachedOuterRadius
    };
    if (navService && navService->InvalidateWalkableBounds) {
        navService->InvalidateWalkableBounds(navService->User, owner, junction.SceneId, wmin, wmax);
    }
    if (busService && busService->PublishPluginEvent) {
        Kite::SDK::Contracts::SplineModifiedEventV1 ev{};
        ev.StructSize = sizeof(ev);
        ev.Version = Kite::SDK::Version;
        ev.SceneId = junction.SceneId;
        ev.EntityId = junction.EntityId;
        std::memcpy(ev.BoundsMin, wmin, sizeof(wmin));
        std::memcpy(ev.BoundsMax, wmax, sizeof(wmax));
        busService->PublishPluginEvent(
            busService->User, owner, junction.SceneId,
            Kite::SDK::Contracts::kSplineModifiedEventTopic, &ev, sizeof(ev));
    }
}

void DestroyWaterRibbonRuntimeHandles(WaterRibbonData& ribbon) {
    if (procGeoService && procGeoService->DestroyMeshProxy && ribbon.SceneId != 0u && ribbon.RenderProxyId != 0u) {
        procGeoService->DestroyMeshProxy(procGeoService->User, owner, ribbon.SceneId, ribbon.RenderProxyId);
        ribbon.RenderProxyId = 0u;
    }
    if (physicsService && physicsService->DestroyPluginBody && ribbon.SceneId != 0u && ribbon.SensorBodyId != 0u) {
        physicsService->DestroyPluginBody(physicsService->User, owner, ribbon.SceneId, ribbon.SensorBodyId);
        ribbon.SensorBodyId = 0u;
    }
}

void RebuildWaterRibbonPresentation(WaterRibbonData& ribbon) {
    if (!ribbon.Valid() || ribbon.SceneId == 0u || ribbon.EntityId == 0u) return;
    const std::uint64_t splineEid = (ribbon.TargetSplineEntityUUID != 0u)
        ? ribbon.TargetSplineEntityUUID
        : ribbon.EntityId;
    const auto it = g_SceneSplines.find({ribbon.SceneId, splineEid});
    if (it == g_SceneSplines.end() || !it->second || !it->second->Valid()) return;

    Kite::SDK::Transform ribbonXf{{0,0,0},{1,0,0,0},{1,1,1}};
    Kite::SDK::Transform splineXf{{0,0,0},{1,0,0,0},{1,1,1}};
    if (services && services->GetTransform) {
        (void)services->GetTransform(services->User, owner, {ribbon.SceneId, ribbon.EntityId}, &ribbonXf);
        (void)services->GetTransform(services->User, owner, {ribbon.SceneId, splineEid}, &splineXf);
    }

    KiteSpline::BuiltWaterRibbonMesh built{};
    if (!KiteSpline::SplineWaterRibbonBuilder::Build(
            ribbon, *it->second, ribbonXf, splineXf, worldQueryService, owner,
            ComputeSplineSurfaceTagId(ribbon.SurfaceTag), built)) {
        return;
    }

    ribbon.CachedVertexCount = static_cast<std::uint32_t>(built.Vertices.size());
    ribbon.CachedIndexCount = static_cast<std::uint32_t>(built.Indices.size());
    ribbon.CachedSegments = std::move(built.WorldSegments);
    std::memcpy(ribbon.CachedBoundsMin.data(), built.LocalBoundsMin, sizeof(built.LocalBoundsMin));
    std::memcpy(ribbon.CachedBoundsMax.data(), built.LocalBoundsMax, sizeof(built.LocalBoundsMax));

    if (procGeoService) {
        if (ribbon.RenderProxyId == 0u && procGeoService->CreateMeshProxy) {
            Kite::SDK::ProceduralMeshProxyDescPOD desc{};
            desc.StructSize = sizeof(desc);
            desc.Version = Kite::SDK::Version;
            desc.AttachedEntity = {ribbon.SceneId, ribbon.EntityId};
            desc.RotationWxyz[0] = 1.0f;
            desc.Scale[0] = desc.Scale[1] = desc.Scale[2] = 1.0f;
            std::memcpy(desc.LocalBoundsMin, built.LocalBoundsMin, sizeof(desc.LocalBoundsMin));
            std::memcpy(desc.LocalBoundsMax, built.LocalBoundsMax, sizeof(desc.LocalBoundsMax));
            desc.UseEntityTransform = 1u;
            desc.Visible = 1u;
            desc.CastsShadows = 0u;
            desc.MaterialPath = ribbon.MaterialPath.empty() ? nullptr : ribbon.MaterialPath.c_str();
            procGeoService->CreateMeshProxy(
                procGeoService->User, owner, ribbon.SceneId, &desc, &ribbon.RenderProxyId);
        }
        if (ribbon.RenderProxyId != 0u && procGeoService->UpdateMeshProxy) {
            Kite::SDK::ProceduralMeshLODDescPOD lod0{};
            lod0.StructSize = sizeof(lod0);
            lod0.Version = Kite::SDK::Version;
            lod0.Vertices = built.Vertices.data();
            lod0.VertexCount = static_cast<std::uint32_t>(built.Vertices.size());
            lod0.Indices = built.Indices.data();
            lod0.IndexCount = static_cast<std::uint32_t>(built.Indices.size());
            lod0.MaxDistance = 600.0f;
            procGeoService->UpdateMeshProxy(procGeoService->User, owner, ribbon.SceneId, ribbon.RenderProxyId, &lod0);
            const float pos[3]{0,0,0}, rot[4]{1,0,0,0}, scl[3]{1,1,1};
            procGeoService->SetProxyTransformAndBounds(
                procGeoService->User, owner, ribbon.SceneId, ribbon.RenderProxyId,
                pos, rot, scl, built.LocalBoundsMin, built.LocalBoundsMax, true);
            procGeoService->SetProxyVisibility(
                procGeoService->User, owner, ribbon.SceneId, ribbon.RenderProxyId, true, false);
        }
    }

    if (ribbon.Running && ribbon.EnableSensor && !built.SensorVerticesXYZ.empty() && !built.SensorIndices.empty()) {
        CreateOrReplaceStaticMeshCollider(
            ribbon.SceneId,
            ribbon.EntityId,
            built.SensorVerticesXYZ,
            built.SensorIndices,
            &built.SensorSurfaceTagIds,
            ribbon.SensorBodyId,
            /*isTrigger=*/true);
    } else if ((!ribbon.Running || !ribbon.EnableSensor) && physicsService && physicsService->DestroyPluginBody &&
               ribbon.SensorBodyId != 0u) {
        physicsService->DestroyPluginBody(physicsService->User, owner, ribbon.SceneId, ribbon.SensorBodyId);
        ribbon.SensorBodyId = 0u;
    }

    ribbon.GeometryDirty = false;
}

void NotifySplineModifiedImpl(Data& spline) {
    if (!spline.Valid()) return;
    RebuildSplinePresentation(spline, spline.Running);
    if (spline.SceneId == 0u || spline.EntityId == 0u) return;

    float worldMin[3]{spline.CachedBoundsMin[0], spline.CachedBoundsMin[1], spline.CachedBoundsMin[2]};
    float worldMax[3]{spline.CachedBoundsMax[0], spline.CachedBoundsMax[1], spline.CachedBoundsMax[2]};
    KiteSpline::SplineArcLengthTable worldTable;
    if (BuildWorldSplineTable(spline.SceneId, spline.EntityId, worldTable)) {
        worldTable.ComputeBounds(worldMin, worldMax);
    }

    if (navService && navService->InvalidateWalkableBounds) {
        navService->InvalidateWalkableBounds(navService->User, owner, spline.SceneId, worldMin, worldMax);
    }
    if (busService && busService->PublishPluginEvent) {
        Kite::SDK::Contracts::SplineModifiedEventV1 ev{};
        ev.StructSize = sizeof(ev);
        ev.Version = Kite::SDK::Version;
        ev.SceneId = spline.SceneId;
        ev.EntityId = spline.EntityId;
        std::memcpy(ev.BoundsMin, worldMin, sizeof(ev.BoundsMin));
        std::memcpy(ev.BoundsMax, worldMax, sizeof(ev.BoundsMax));
        busService->PublishPluginEvent(
            busService->User,
            owner,
            spline.SceneId,
            Kite::SDK::Contracts::kSplineModifiedEventTopic,
            &ev,
            sizeof(ev));
    }

    // Auto-rebuild any road junctions connected to this spline
    std::vector<JunctionData*> linkedJunctions;
    for (const auto& [jKey, jPtr] : g_SceneJunctions) {
        if (jKey.SceneId == spline.SceneId && jPtr && jPtr->ReferencesSpline(spline.EntityId)) {
            linkedJunctions.push_back(jPtr);
        }
    }
    for (JunctionData* jPtr : linkedJunctions) {
        NotifyJunctionModifiedImpl(*jPtr);
    }

    // Auto-rebuild any WaterRibbons referencing this spline (explicit UUID or sibling entity)
    for (const auto& [wKey, wPtr] : g_SceneWaterRibbons) {
        if (wKey.SceneId == spline.SceneId && wPtr &&
            (wPtr->TargetSplineEntityUUID == spline.EntityId ||
             (wPtr->TargetSplineEntityUUID == 0u && wPtr->EntityId == spline.EntityId))) {
            RebuildWaterRibbonPresentation(*wPtr);
        }
    }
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

std::uint32_t BusListSceneJunctions(void*,
                                    std::uint64_t sceneId,
                                    std::uint64_t* outEntityIds,
                                    std::uint32_t maxCount) {
    std::vector<std::uint64_t> ids;
    for (const auto& [k, jPtr] : g_SceneJunctions) {
        if (k.SceneId == sceneId && jPtr && jPtr->Valid()) ids.push_back(k.EntityId);
    }
    std::sort(ids.begin(), ids.end());
    const std::uint32_t total = static_cast<std::uint32_t>(ids.size());
    if (outEntityIds && maxCount > 0u) {
        const std::uint32_t n = std::min(total, maxCount);
        for (std::uint32_t i = 0u; i < n; ++i) outEntityIds[i] = ids[i];
    }
    return total;
}

bool BusGetJunctionFootprint(void*,
                             std::uint64_t sceneId,
                             std::uint64_t junctionEntityId,
                             Kite::SDK::Contracts::SplineJunctionFootprintV1* outFootprint) {
    if (!outFootprint) return false;
    *outFootprint = {};
    outFootprint->StructSize = sizeof(*outFootprint);
    outFootprint->Version = Kite::SDK::Version;
    const auto it = g_SceneJunctions.find({sceneId, junctionEntityId});
    if (it == g_SceneJunctions.end() || !it->second || !it->second->Valid()) return false;
    const JunctionData& j = *it->second;
    Kite::SDK::Transform xf{{0,0,0},{1,0,0,0},{1,1,1}};
    if (services && services->GetTransform) {
        (void)services->GetTransform(services->User, owner, {sceneId, junctionEntityId}, &xf);
    }
    const auto arms = ResolveJunctionArmsWorldToLocal(j);
    outFootprint->Valid = 1u;
    outFootprint->Topology = static_cast<std::uint8_t>(j.Topology);
    outFootprint->ArmCount = static_cast<std::uint8_t>(std::min<std::size_t>(arms.size(), 8u));
    std::memcpy(outFootprint->Center, xf.Position, sizeof(outFootprint->Center));
    outFootprint->Radius = j.CachedOuterRadius;
    outFootprint->InnerIslandRadius = j.InnerIslandRadius;
    outFootprint->FilletRadius = j.FilletRadius;
    outFootprint->SurfaceTagId = ComputeSplineSurfaceTagId(j.SurfaceTag);
    for (std::uint8_t i = 0u; i < outFootprint->ArmCount; ++i) {
        outFootprint->ArmDirsXZ[i][0] = arms[i].OutDirXZ[0];
        outFootprint->ArmDirsXZ[i][1] = arms[i].OutDirXZ[1];
        outFootprint->ArmWidths[i] = arms[i].Width;
        outFootprint->ArmSplineUUIDs[i] = arms[i].SplineEntityUUID;
    }
    return true;
}

Kite::SDK::Contracts::SplineJunctionInterfaceV1 g_JunctionBusVTable{
    sizeof(Kite::SDK::Contracts::SplineJunctionInterfaceV1),
    Kite::SDK::Version,
    nullptr,
    &BusListSceneJunctions,
    &BusGetJunctionFootprint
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

void NavWalkableSplineProvider(void*,
                               std::uint64_t sceneId,
                               const float* clipMin3,
                               const float* clipMax3,
                               Kite::SDK::NavWalkableEmitFn emit,
                               void* emitUser) {
    if (!emit || sceneId == 0u) return;

    for (const auto& [key, spline] : g_SceneSplines) {
        if (key.SceneId != sceneId || !spline || !spline->Valid() || !spline->ExportNavRoad) continue;

        Kite::SDK::Transform xf{};
        xf.Rotation[0] = 1.0f;
        xf.Scale[0] = xf.Scale[1] = xf.Scale[2] = 1.0f;
        if (services && services->GetTransform) {
            (void)services->GetTransform(services->User, owner, {sceneId, key.EntityId}, &xf);
        }

        const KiteSpline::ExtrudedSplineResult extruded = KiteSpline::SplineExtruder::Build(*spline, 1u);
        if (extruded.LODs.empty() || extruded.LODs[0].Vertices.empty() || extruded.LODs[0].Indices.size() < 3u) {
            continue;
        }

        const auto& srcVerts = extruded.LODs[0].Vertices;
        const auto& srcIndices = extruded.LODs[0].Indices;
        std::vector<float> worldXYZ(srcVerts.size() * 3u);
        float wmin[3]{1e20f, 1e20f, 1e20f};
        float wmax[3]{-1e20f, -1e20f, -1e20f};
        for (std::size_t v = 0u; v < srcVerts.size(); ++v) {
            TransformPoint(xf, srcVerts[v].Position, worldXYZ.data() + v * 3u);
            for (int c = 0; c < 3; ++c) {
                wmin[c] = std::min(wmin[c], worldXYZ[v * 3u + c]);
                wmax[c] = std::max(wmax[c], worldXYZ[v * 3u + c]);
            }
        }

        if (clipMin3 && clipMax3) {
            if (wmax[0] < clipMin3[0] || wmin[0] > clipMax3[0] ||
                wmax[1] < clipMin3[1] || wmin[1] > clipMax3[1] ||
                wmax[2] < clipMin3[2] || wmin[2] > clipMax3[2]) {
                continue;
            }
        }

        const std::uint32_t triCount = static_cast<std::uint32_t>(srcIndices.size() / 3u);
        std::vector<std::uint8_t> areaOverrides(triCount, kNavAreaRoad);

        Kite::SDK::NavTriangleChunkPOD chunk{};
        chunk.StructSize = sizeof(chunk);
        chunk.Version = Kite::SDK::Version;
        chunk.VerticesXYZ = worldXYZ.data();
        chunk.VertexCount = static_cast<std::uint32_t>(srcVerts.size());
        chunk.Indices = srcIndices.data();
        chunk.IndexCount = static_cast<std::uint32_t>(srcIndices.size());
        chunk.PerTriangleSurfaceTags = extruded.PhysicsSurfaceTagIds.size() >= triCount
            ? extruded.PhysicsSurfaceTagIds.data()
            : nullptr;
        chunk.PerTriangleAreaOverrides = areaOverrides.data();
        chunk.TriangleCount = triCount;
        emit(emitUser, &chunk);
    }

    for (const auto& [key, junc] : g_SceneJunctions) {
        if (key.SceneId != sceneId || !junc || !junc->Valid() || !junc->ExportNavRoad) continue;
        Kite::SDK::Transform xf{{0,0,0},{1,0,0,0},{1,1,1}};
        if (services && services->GetTransform) {
            (void)services->GetTransform(services->User, owner, {sceneId, key.EntityId}, &xf);
        }
        const auto arms = ResolveJunctionArmsWorldToLocal(*junc);
        KiteSpline::BuiltJunctionMesh built{};
        if (!KiteSpline::SplineJunctionBuilder::Build(*junc, arms, ComputeSplineSurfaceTagId(junc->SurfaceTag), built)) {
            continue;
        }
        std::vector<float> worldXYZ(built.Vertices.size() * 3u);
        float wmin[3]{1e20f, 1e20f, 1e20f};
        float wmax[3]{-1e20f, -1e20f, -1e20f};
        for (std::size_t v = 0u; v < built.Vertices.size(); ++v) {
            TransformPoint(xf, built.Vertices[v].Position, worldXYZ.data() + v * 3u);
            for (int c = 0; c < 3; ++c) {
                wmin[c] = std::min(wmin[c], worldXYZ[v * 3u + c]);
                wmax[c] = std::max(wmax[c], worldXYZ[v * 3u + c]);
            }
        }
        if (clipMin3 && clipMax3) {
            if (wmax[0] < clipMin3[0] || wmin[0] > clipMax3[0] ||
                wmax[1] < clipMin3[1] || wmin[1] > clipMax3[1] ||
                wmax[2] < clipMin3[2] || wmin[2] > clipMax3[2]) {
                continue;
            }
        }
        const std::uint32_t triCount = static_cast<std::uint32_t>(built.Indices.size() / 3u);
        std::vector<std::uint8_t> areaOverrides(triCount, kNavAreaRoad);
        Kite::SDK::NavTriangleChunkPOD chunk{};
        chunk.StructSize = sizeof(chunk);
        chunk.Version = Kite::SDK::Version;
        chunk.VerticesXYZ = worldXYZ.data();
        chunk.VertexCount = static_cast<std::uint32_t>(built.Vertices.size());
        chunk.Indices = built.Indices.data();
        chunk.IndexCount = static_cast<std::uint32_t>(built.Indices.size());
        chunk.PerTriangleSurfaceTags = built.PhysicsSurfaceTagIds.data();
        chunk.PerTriangleAreaOverrides = areaOverrides.data();
        chunk.TriangleCount = triCount;
        emit(emitUser, &chunk);
    }

    for (const auto& [key, ribbon] : g_SceneWaterRibbons) {
        if (key.SceneId != sceneId || !ribbon || !ribbon->Valid() || !ribbon->ExportNavWater) continue;
        const std::uint64_t splineEid = (ribbon->TargetSplineEntityUUID != 0u)
            ? ribbon->TargetSplineEntityUUID
            : ribbon->EntityId;
        const auto sIt = g_SceneSplines.find({sceneId, splineEid});
        if (sIt == g_SceneSplines.end() || !sIt->second || !sIt->second->Valid()) continue;

        Kite::SDK::Transform ribbonXf{{0,0,0},{1,0,0,0},{1,1,1}};
        Kite::SDK::Transform splineXf{{0,0,0},{1,0,0,0},{1,1,1}};
        if (services) {
            if (services->GetTransform) {
                (void)services->GetTransform(services->User, owner, {sceneId, key.EntityId}, &ribbonXf);
                (void)services->GetTransform(services->User, owner, {sceneId, splineEid}, &splineXf);
            }
        }
        KiteSpline::BuiltWaterRibbonMesh built{};
        const std::uint32_t waterTag = ComputeSplineSurfaceTagId(ribbon->SurfaceTag);
        if (!KiteSpline::SplineWaterRibbonBuilder::Build(
                *ribbon, *sIt->second, ribbonXf, splineXf, worldQueryService, owner, waterTag, built)) {
            continue;
        }
        std::vector<float> worldXYZ(built.Vertices.size() * 3u);
        float wmin[3]{1e20f, 1e20f, 1e20f};
        float wmax[3]{-1e20f, -1e20f, -1e20f};
        for (std::size_t v = 0u; v < built.Vertices.size(); ++v) {
            TransformPoint(ribbonXf, built.Vertices[v].Position, worldXYZ.data() + v * 3u);
            for (int c = 0; c < 3; ++c) {
                wmin[c] = std::min(wmin[c], worldXYZ[v * 3u + c]);
                wmax[c] = std::max(wmax[c], worldXYZ[v * 3u + c]);
            }
        }
        if (clipMin3 && clipMax3) {
            if (wmax[0] < clipMin3[0] || wmin[0] > clipMax3[0] ||
                wmax[1] < clipMin3[1] || wmin[1] > clipMax3[1] ||
                wmax[2] < clipMin3[2] || wmin[2] > clipMax3[2]) {
                continue;
            }
        }
        const std::uint32_t triCount = static_cast<std::uint32_t>(built.Indices.size() / 3u);
        std::vector<std::uint32_t> tags(triCount, waterTag);
        std::vector<std::uint8_t> areas(triCount, kNavAreaWater);
        Kite::SDK::NavTriangleChunkPOD chunk{};
        chunk.StructSize = sizeof(chunk);
        chunk.Version = Kite::SDK::Version;
        chunk.VerticesXYZ = worldXYZ.data();
        chunk.VertexCount = static_cast<std::uint32_t>(built.Vertices.size());
        chunk.Indices = built.Indices.data();
        chunk.IndexCount = static_cast<std::uint32_t>(built.Indices.size());
        chunk.PerTriangleSurfaceTags = tags.data();
        chunk.PerTriangleAreaOverrides = areas.data();
        chunk.TriangleCount = triCount;
        emit(emitUser, &chunk);
    }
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
    std::uint64_t removedScene = 0u;
    std::uint64_t removedEntity = 0u;
    float boundsMin[3]{0.0f, 0.0f, 0.0f};
    float boundsMax[3]{0.0f, 0.0f, 0.0f};
    if (data) {
        removedScene = data->SceneId;
        removedEntity = data->EntityId;
        std::memcpy(boundsMin, data->CachedBoundsMin.data(), sizeof(boundsMin));
        std::memcpy(boundsMax, data->CachedBoundsMax.data(), sizeof(boundsMax));
        DestroySplineRuntimeHandles(*data);
        if (data->SceneId != 0u && data->EntityId != 0u) {
            const auto it = g_SceneSplines.find({data->SceneId, data->EntityId});
            if (it != g_SceneSplines.end() && it->second == data) {
                g_SceneSplines.erase(it);
            }
        }
    }
    delete data;
    if (removedScene != 0u && removedEntity != 0u && busService && busService->PublishPluginEvent && owner != 0u) {
        Kite::SDK::Contracts::SplineModifiedEventV1 ev{};
        ev.StructSize = sizeof(ev);
        ev.Version = Kite::SDK::Version;
        ev.SceneId = removedScene;
        ev.EntityId = removedEntity;
        std::memcpy(ev.BoundsMin, boundsMin, sizeof(ev.BoundsMin));
        std::memcpy(ev.BoundsMax, boundsMax, sizeof(ev.BoundsMax));
        busService->PublishPluginEvent(
            busService->User,
            owner,
            removedScene,
            Kite::SDK::Contracts::kSplineModifiedEventTopic,
            &ev,
            sizeof(ev));
    }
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

void AppendSplineFrameTriads(const Data& spline,
                             const Kite::SDK::Transform& worldTransform,
                             std::vector<Kite::SDK::DebugLineDesc>& out) {
    KiteSpline::SplineArcLengthTable table;
    table.Build(spline, worldTransform, 8u);
    const float totalLen = table.TotalLength();
    if (totalLen <= 1e-4f) return;

    const float step = std::max(1.0f, totalLen / 16.0f);
    for (float d = 0.0f; d <= totalLen + 1e-3f; d += step) {
        const KiteSpline::SplineFrameSample s = table.SampleAtDistance(std::min(d, totalLen));
        const float axisLen = std::clamp(s.Width * 0.2f, 0.4f, 1.5f);
        auto emitAxis = [&](const float dir[3], float r, float g, float b) {
            Kite::SDK::DebugLineDesc l{};
            for (int c = 0; c < 3; ++c) {
                l.From[c] = s.Position[c];
                l.To[c] = s.Position[c] + dir[c] * axisLen;
            }
            l.Color[0] = r; l.Color[1] = g; l.Color[2] = b; l.Color[3] = 1.0f;
            l.DepthTest = 1u;
            out.push_back(l);
        };
        emitAxis(s.Right, 0.95f, 0.25f, 0.25f);
        emitAxis(s.Up, 0.25f, 0.95f, 0.25f);
        emitAxis(s.Tangent, 0.25f, 0.45f, 0.95f);
    }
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
    scratchFrameLines.clear();
    std::uint64_t currentScene = 0u;
    auto flushScene = [&]() {
        if (currentScene != 0u) {
            if (!scratchLines.empty()) {
                services->SubmitDebugLines(services->User, owner, currentScene, "Spline",
                                           scratchLines.data(), static_cast<std::uint32_t>(scratchLines.size()));
                scratchLines.clear();
            }
            if (!scratchFrameLines.empty()) {
                services->SubmitDebugLines(services->User, owner, currentScene, "SplineFrames",
                                           scratchFrameLines.data(), static_cast<std::uint32_t>(scratchFrameLines.size()));
                scratchFrameLines.clear();
            }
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
        AppendSplineFrameTriads(*value, t, scratchFrameLines);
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

// ---------- SplineJunction Component Hooks ----------

void* JunctionCreate(void*, Kite::SDK::EntityRef entity, const char* bytes, std::uint32_t count) {
    try {
        auto value = std::make_unique<JunctionData>();
        if (count && (!bytes || !value->Read(std::string(bytes, count)))) return nullptr;
        value->SceneId = entity.Scene;
        value->EntityId = entity.Entity;
        if (entity.Scene != 0u && entity.Entity != 0u) {
            g_SceneJunctions[{entity.Scene, entity.Entity}] = value.get();
            RebuildJunctionPresentation(*value, false);
        }
        return value.release();
    } catch (...) {
        return nullptr;
    }
}

void JunctionDestroy(void*, void* value) {
    auto* data = static_cast<JunctionData*>(value);
    std::uint64_t rmScene = 0u, rmEnt = 0u;
    if (data) {
        rmScene = data->SceneId;
        rmEnt = data->EntityId;
        DestroyJunctionRuntimeHandles(*data);
        if (data->SceneId != 0u && data->EntityId != 0u) {
            const auto it = g_SceneJunctions.find({data->SceneId, data->EntityId});
            if (it != g_SceneJunctions.end() && it->second == data) g_SceneJunctions.erase(it);
        }
    }
    delete data;
    if (rmScene != 0u && rmEnt != 0u && busService && busService->PublishPluginEvent && owner != 0u) {
        Kite::SDK::Contracts::SplineModifiedEventV1 ev{
            sizeof(Kite::SDK::Contracts::SplineModifiedEventV1), Kite::SDK::Version, rmScene, rmEnt, {0,0,0}, {0,0,0}};
        busService->PublishPluginEvent(
            busService->User, owner, rmScene, Kite::SDK::Contracts::kSplineModifiedEventTopic, &ev, sizeof(ev));
    }
}

bool JunctionSerialize(void*, const void* value, Kite::SDK::TextSink sink, void* user) {
    try {
        if (!value || !sink) return false;
        const std::string text = static_cast<const JunctionData*>(value)->Write();
        return !text.empty() && sink(user, text.data(), static_cast<std::uint32_t>(text.size()));
    } catch (...) {
        return false;
    }
}

void* JunctionClone(void*,
                    const void* value,
                    Kite::SDK::EntityRef destination,
                    const Kite::SDK::EntityRemap* remaps,
                    std::uint32_t remapCount) {
    try {
        if (!value) return nullptr;
        auto copy = std::make_unique<JunctionData>(*static_cast<const JunctionData*>(value));
        copy->Running = false;
        copy->SceneId = destination.Scene;
        copy->EntityId = destination.Entity;
        copy->RenderProxyId = 0u;
        copy->PhysicsBodyId = 0u;
        copy->GeometryDirty = true;
        copy->RemapEntities(remaps, remapCount);
        if (destination.Scene != 0u && destination.Entity != 0u) {
            g_SceneJunctions[{destination.Scene, destination.Entity}] = copy.get();
            RebuildJunctionPresentation(*copy, false);
        }
        return copy.release();
    } catch (...) {
        return nullptr;
    }
}

void JunctionStart(void*, void* value, Kite::SDK::EntityRef entity) {
    auto* data = static_cast<JunctionData*>(value);
    data->Running = true;
    data->SceneId = entity.Scene;
    data->EntityId = entity.Entity;
    RebuildJunctionPresentation(*data, true);
}

void JunctionStop(void*, void* value, Kite::SDK::EntityRef) {
    auto* data = static_cast<JunctionData*>(value);
    data->Running = false;
    if (physicsService && physicsService->DestroyPluginBody && data->SceneId != 0u && data->PhysicsBodyId != 0u) {
        physicsService->DestroyPluginBody(physicsService->User, owner, data->SceneId, data->PhysicsBodyId);
        data->PhysicsBodyId = 0u;
    }
}

void JunctionUpdate(void*, void* value, Kite::SDK::EntityRef, Kite::SDK::Phase phase, float) {
    if (!services || !value || phase != Kite::SDK::Phase::Late) return;
    auto& data = *static_cast<JunctionData*>(value);
    if (data.Running && data.GeometryDirty) {
        RebuildJunctionPresentation(data, true);
    }
}

// ---------- SplineWaterRibbon Component Hooks ----------

void* WaterRibbonCreate(void*, Kite::SDK::EntityRef entity, const char* bytes, std::uint32_t count) {
    try {
        auto value = std::make_unique<WaterRibbonData>();
        if (count && (!bytes || !value->Read(std::string(bytes, count)))) return nullptr;
        value->SceneId = entity.Scene;
        value->EntityId = entity.Entity;
        if (entity.Scene != 0u && entity.Entity != 0u) {
            g_SceneWaterRibbons[{entity.Scene, entity.Entity}] = value.get();
            RebuildWaterRibbonPresentation(*value);
        }
        return value.release();
    } catch (...) {
        return nullptr;
    }
}

void WaterRibbonDestroy(void*, void* value) {
    auto* data = static_cast<WaterRibbonData*>(value);
    if (data) {
        DestroyWaterRibbonRuntimeHandles(*data);
        if (data->SceneId != 0u && data->EntityId != 0u) {
            const auto it = g_SceneWaterRibbons.find({data->SceneId, data->EntityId});
            if (it != g_SceneWaterRibbons.end() && it->second == data) g_SceneWaterRibbons.erase(it);
        }
    }
    delete data;
}

bool WaterRibbonSerialize(void*, const void* value, Kite::SDK::TextSink sink, void* user) {
    try {
        if (!value || !sink) return false;
        const std::string text = static_cast<const WaterRibbonData*>(value)->Write();
        return !text.empty() && sink(user, text.data(), static_cast<std::uint32_t>(text.size()));
    } catch (...) {
        return false;
    }
}

void* WaterRibbonClone(void*,
                       const void* value,
                       Kite::SDK::EntityRef destination,
                       const Kite::SDK::EntityRemap* remaps,
                       std::uint32_t remapCount) {
    try {
        if (!value) return nullptr;
        auto copy = std::make_unique<WaterRibbonData>(*static_cast<const WaterRibbonData*>(value));
        copy->Running = false;
        copy->SceneId = destination.Scene;
        copy->EntityId = destination.Entity;
        copy->RenderProxyId = 0u;
        copy->SensorBodyId = 0u;
        copy->GeometryDirty = true;
        copy->RemapEntities(remaps, remapCount);
        if (destination.Scene != 0u && destination.Entity != 0u) {
            g_SceneWaterRibbons[{destination.Scene, destination.Entity}] = copy.get();
            RebuildWaterRibbonPresentation(*copy);
        }
        return copy.release();
    } catch (...) {
        return nullptr;
    }
}

void WaterRibbonStart(void*, void* value, Kite::SDK::EntityRef entity) {
    auto* data = static_cast<WaterRibbonData*>(value);
    data->Running = true;
    data->SceneId = entity.Scene;
    data->EntityId = entity.Entity;
    RebuildWaterRibbonPresentation(*data);
}

void WaterRibbonStop(void*, void* value, Kite::SDK::EntityRef) {
    auto* data = static_cast<WaterRibbonData*>(value);
    data->Running = false;
    if (physicsService && physicsService->DestroyPluginBody && data->SceneId != 0u && data->SensorBodyId != 0u) {
        physicsService->DestroyPluginBody(physicsService->User, owner, data->SceneId, data->SensorBodyId);
        data->SensorBodyId = 0u;
    }
}

void WaterRibbonUpdate(void*, void* value, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float) {
    if (!services || !value) return;
    auto& data = *static_cast<WaterRibbonData*>(value);
    if (!data.Running || !data.Valid()) return;

    if (phase == Kite::SDK::Phase::FixedControls && data.EnableSensor && physicsService &&
        physicsService->OverlapSphere && physicsService->AddForce && !data.CachedSegments.empty()) {
        std::vector<std::uint64_t> boostedEntities;
        Kite::SDK::EntityRef hits[32]{};
        for (std::size_t si = 0u; si < data.CachedSegments.size(); si += 2u) {
            const auto& seg = data.CachedSegments[si];
            const float probeCenter[3]{
                seg.WorldCenter[0],
                seg.WorldCenter[1] - seg.Depth * 0.45f,
                seg.WorldCenter[2]
            };
            const float probeR = std::max(seg.HalfWidth, seg.Depth * 0.6f) + 0.5f;
            std::uint32_t hitCount = 0u;
            if (physicsService->OverlapSphere(
                    physicsService->User, owner, entity.Scene,
                    probeCenter, probeR, 0xFFFFFFFFu, /*ignoreTriggers=*/true,
                    hits, 32u, &hitCount) != Kite::SDK::PhysicsStatus::Ok || hitCount == 0u) {
                continue;
            }
            const std::uint32_t n = std::min<std::uint32_t>(hitCount, 32u);
            for (std::uint32_t h = 0u; h < n; ++h) {
                const Kite::SDK::EntityRef& target = hits[h];
                if (target.Entity == 0u || target.Entity == entity.Entity) continue;
                if (std::find(boostedEntities.begin(), boostedEntities.end(), target.Entity) != boostedEntities.end()) {
                    continue;
                }
                Kite::SDK::Transform bXf{};
                if (!services->GetTransform(services->User, owner, target, &bXf)) continue;
                if (bXf.Position[1] > seg.WorldCenter[1] + 0.5f ||
                    bXf.Position[1] < seg.WorldCenter[1] - seg.Depth - 1.0f) {
                    continue;
                }
                boostedEntities.push_back(target.Entity);
                const float submerged = std::clamp(
                    (seg.WorldCenter[1] + 0.35f - bXf.Position[1]) / std::max(0.5f, seg.Depth),
                    0.15f, 1.0f);
                const float buoyForceY = std::max(15.0f, data.BuoyancyDensity * 0.025f * submerged);
                const float flowPush = data.FlowSpeed * data.DragCoefficient * submerged * 2.5f;
                const float force3[3]{
                    seg.TangentXZ[0] * flowPush,
                    buoyForceY,
                    seg.TangentXZ[1] * flowPush
                };
                (void)physicsService->AddForce(physicsService->User, owner, target, force3);
            }
        }
        return;
    }

    if (phase != Kite::SDK::Phase::Late) return;
    if (data.GeometryDirty) {
        RebuildWaterRibbonPresentation(data);
    }
    if (services->SubmitDebugLines && !data.CachedSegments.empty()) {
        std::vector<Kite::SDK::DebugLineDesc> flowLines;
        const std::size_t stride = std::max<std::size_t>(1u, data.CachedSegments.size() / 16u);
        for (std::size_t i = 0u; i < data.CachedSegments.size(); i += stride) {
            const auto& seg = data.CachedSegments[i];
            const float arrowLen = std::clamp(std::abs(data.FlowSpeed) * 0.9f, 0.8f, 3.0f);
            Kite::SDK::DebugLineDesc shaft{};
            shaft.From[0] = seg.WorldCenter[0];
            shaft.From[1] = seg.WorldCenter[1] + 0.15f;
            shaft.From[2] = seg.WorldCenter[2];
            shaft.To[0] = seg.WorldCenter[0] + seg.TangentXZ[0] * arrowLen;
            shaft.To[1] = seg.WorldCenter[1] + 0.15f;
            shaft.To[2] = seg.WorldCenter[2] + seg.TangentXZ[1] * arrowLen;
            shaft.Color[0] = 0.15f; shaft.Color[1] = 0.78f; shaft.Color[2] = 1.0f; shaft.Color[3] = 1.0f;
            shaft.DepthTest = 1u;
            flowLines.push_back(shaft);
        }
        if (!flowLines.empty()) {
            services->SubmitDebugLines(
                services->User, owner, entity.Scene, "WaterFlow",
                flowLines.data(), static_cast<std::uint32_t>(flowLines.size()));
        }
    }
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
KITE_PLUGIN_EXPORT void kite_spline_notify_modified(void* value) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        NotifySplineModifiedImpl(*data);
    }
}

KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_point_count(void* value) noexcept {
    const auto* data = static_cast<const Data*>(value);
    return data ? static_cast<std::uint32_t>(data->ControlPoints.size()) : 0u;
}
KITE_PLUGIN_EXPORT bool kite_spline_get_point(void* value,
                                              std::uint32_t idx,
                                              float* outPos3,
                                              float* outTanIn3,
                                              float* outTanOut3,
                                              float* outWidth,
                                              float* outRollDeg) noexcept {
    const auto* data = static_cast<const Data*>(value);
    if (!data || idx >= data->ControlPoints.size()) return false;
    const auto& cp = data->ControlPoints[idx];
    if (outPos3) std::memcpy(outPos3, cp.Position.data(), sizeof(float) * 3u);
    if (outTanIn3) std::memcpy(outTanIn3, cp.TangentIn.data(), sizeof(float) * 3u);
    if (outTanOut3) std::memcpy(outTanOut3, cp.TangentOut.data(), sizeof(float) * 3u);
    if (outWidth) *outWidth = cp.Width;
    if (outRollDeg) *outRollDeg = cp.RollDeg;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_spline_set_point(void* value,
                                              std::uint32_t idx,
                                              const float* pos3,
                                              const float* tanIn3,
                                              const float* tanOut3,
                                              float width,
                                              float rollDeg) noexcept {
    auto* data = static_cast<Data*>(value);
    if (!data || idx >= data->ControlPoints.size()) return false;
    auto& cp = data->ControlPoints[idx];
    if (pos3) std::memcpy(cp.Position.data(), pos3, sizeof(float) * 3u);
    if (tanIn3) std::memcpy(cp.TangentIn.data(), tanIn3, sizeof(float) * 3u);
    if (tanOut3) std::memcpy(cp.TangentOut.data(), tanOut3, sizeof(float) * 3u);
    if (std::isfinite(width) && width > 0.0f && width <= 100000.0f) cp.Width = width;
    if (std::isfinite(rollDeg) && std::abs(rollDeg) <= 3600.0f) cp.RollDeg = rollDeg;
    data->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_spline_insert_point(void* value,
                                                 std::uint32_t idx,
                                                 const float* pos3) noexcept {
    auto* data = static_cast<Data*>(value);
    if (!data || !pos3 || data->ControlPoints.size() >= 4096u) return false;
    KiteSpline::SplineControlPoint cp{};
    std::memcpy(cp.Position.data(), pos3, sizeof(float) * 3u);
    cp.Width = data->Width;
    const std::size_t insertPos = std::min<std::size_t>(idx, data->ControlPoints.size());
    data->ControlPoints.insert(data->ControlPoints.begin() + static_cast<std::ptrdiff_t>(insertPos), cp);
    data->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_spline_remove_point(void* value, std::uint32_t idx) noexcept {
    auto* data = static_cast<Data*>(value);
    if (!data || data->ControlPoints.size() <= 2u || idx >= data->ControlPoints.size()) return false;
    data->ControlPoints.erase(data->ControlPoints.begin() + static_cast<std::ptrdiff_t>(idx));
    data->GeometryDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_mode(void* value) noexcept {
    const auto* data = static_cast<const Data*>(value);
    return data ? static_cast<std::uint32_t>(data->Mode) : 0u;
}
KITE_PLUGIN_EXPORT void kite_spline_set_mode(void* value, std::uint32_t mode) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        if (mode <= static_cast<std::uint32_t>(KiteSpline::SplineInterpolationMode::Hermite)) {
            data->Mode = static_cast<KiteSpline::SplineInterpolationMode>(mode);
            data->GeometryDirty = true;
        }
    }
}
KITE_PLUGIN_EXPORT bool kite_spline_get_closed(void* value) noexcept {
    const auto* data = static_cast<const Data*>(value);
    return data ? data->ClosedLoop : false;
}
KITE_PLUGIN_EXPORT void kite_spline_set_closed(void* value, bool closed) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        data->ClosedLoop = closed;
        data->GeometryDirty = true;
    }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_profile(void* value) noexcept {
    const auto* data = static_cast<const Data*>(value);
    return data ? static_cast<std::uint32_t>(data->ProfileKind) : 0u;
}
KITE_PLUGIN_EXPORT void kite_spline_set_profile(void* value, std::uint32_t profileKind) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        if (profileKind <= static_cast<std::uint32_t>(KiteSpline::SplineProfileKind::CustomPolyline)) {
            data->ProfileKind = static_cast<KiteSpline::SplineProfileKind>(profileKind);
            data->GeometryDirty = true;
        }
    }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_get_deformer_mesh(void* value, char* outBuf, std::uint32_t cap) noexcept {
    const auto* data = static_cast<const Data*>(value);
    if (!data) return 0u;
    if (outBuf && cap > 0u) {
        const std::uint32_t n = static_cast<std::uint32_t>(std::min<std::size_t>(data->DeformerMeshPath.size(), cap - 1u));
        if (n > 0u) std::memcpy(outBuf, data->DeformerMeshPath.data(), n);
        outBuf[n] = '\0';
    }
    return static_cast<std::uint32_t>(data->DeformerMeshPath.size());
}
KITE_PLUGIN_EXPORT void kite_spline_set_deformer_mesh(void* value, const char* path) noexcept {
    if (auto* data = static_cast<Data*>(value)) {
        data->DeformerMeshPath = path ? path : "";
        data->GeometryDirty = true;
    }
}
KITE_PLUGIN_EXPORT std::uint32_t kite_spline_serialize_snapshot(void* value, char* outBuf, std::uint32_t cap) noexcept {
    try {
        const auto* data = static_cast<const Data*>(value);
        if (!data) return 0u;
        const std::string text = data->Write();
        if (outBuf && cap > 0u) {
            const std::uint32_t n = static_cast<std::uint32_t>(std::min<std::size_t>(text.size(), cap - 1u));
            if (n > 0u) std::memcpy(outBuf, text.data(), n);
            outBuf[n] = '\0';
        }
        return static_cast<std::uint32_t>(text.size());
    } catch (...) {
        return 0u;
    }
}
KITE_PLUGIN_EXPORT bool kite_spline_apply_snapshot(void* value, const char* text, std::uint32_t len) noexcept {
    try {
        auto* data = static_cast<Data*>(value);
        if (!data || !text || len == 0u) return false;
        Data parsed;
        if (!parsed.Read(std::string(text, len))) return false;
        // Preserve live scene/proxy/physics ownership across snapshot restores.
        parsed.Running = data->Running;
        parsed.SceneId = data->SceneId;
        parsed.EntityId = data->EntityId;
        parsed.RenderProxyId = data->RenderProxyId;
        parsed.DeformerProxyId = data->DeformerProxyId;
        parsed.PhysicsBodyId = data->PhysicsBodyId;
        parsed.DeformerPhysicsBodyId = data->DeformerPhysicsBodyId;
        parsed.GeometryRevision = data->GeometryRevision;
        *data = std::move(parsed);
        NotifySplineModifiedImpl(*data);
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT bool kite_junction_set_topology(void* value, std::uint8_t topology) noexcept {
    auto* j = static_cast<JunctionData*>(value);
    if (!j || topology > 3u) return false;
    j->Topology = static_cast<KiteSpline::JunctionTopology>(topology);
    j->GeometryDirty = true;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_junction_add_arm(void* value,
                                              std::uint64_t splineEntityUUID,
                                              std::uint8_t attachEnd,
                                              float width,
                                              float fallbackAngleDeg,
                                              float rollDeg) noexcept {
    auto* j = static_cast<JunctionData*>(value);
    if (!j || j->Arms.size() >= 8u) return false;
    KiteSpline::JunctionArm arm{};
    arm.SplineEntityUUID = splineEntityUUID;
    arm.AttachEnd = attachEnd ? 1u : 0u;
    arm.Width = (std::isfinite(width) && width > 0.25f) ? width : j->DefaultWidth;
    arm.FallbackAngleDeg = std::isfinite(fallbackAngleDeg) ? fallbackAngleDeg : 0.0f;
    arm.RollDeg = std::isfinite(rollDeg) ? rollDeg : 0.0f;
    j->Arms.push_back(arm);
    j->GeometryDirty = true;
    return true;
}

KITE_PLUGIN_EXPORT bool kite_junction_set_fillet(void* value, float filletRadius, float innerIslandRadius) noexcept {
    auto* j = static_cast<JunctionData*>(value);
    if (!j || !std::isfinite(filletRadius) || filletRadius < 0.1f) return false;
    j->FilletRadius = filletRadius;
    if (std::isfinite(innerIslandRadius) && innerIslandRadius >= 0.0f) {
        j->InnerIslandRadius = innerIslandRadius;
    }
    j->GeometryDirty = true;
    return true;
}

KITE_PLUGIN_EXPORT void kite_junction_rebuild_now(void* value) noexcept {
    if (auto* j = static_cast<JunctionData*>(value)) {
        NotifyJunctionModifiedImpl(*j);
    }
}

KITE_PLUGIN_EXPORT std::uint32_t kite_junction_get_vertex_count(const void* value) noexcept {
    return value ? static_cast<const JunctionData*>(value)->CachedVertexCount : 0u;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_junction_get_index_count(const void* value) noexcept {
    return value ? static_cast<const JunctionData*>(value)->CachedIndexCount : 0u;
}

KITE_PLUGIN_EXPORT std::uint8_t kite_junction_get_topology(const void* value) noexcept {
    return value ? static_cast<std::uint8_t>(static_cast<const JunctionData*>(value)->Topology) : 0u;
}

KITE_PLUGIN_EXPORT float* kite_junction_fillet_ptr(void* value) noexcept {
    return value ? &static_cast<JunctionData*>(value)->FilletRadius : nullptr;
}

KITE_PLUGIN_EXPORT float* kite_junction_island_ptr(void* value) noexcept {
    return value ? &static_cast<JunctionData*>(value)->InnerIslandRadius : nullptr;
}

KITE_PLUGIN_EXPORT void kite_water_rebuild_now(void* value) noexcept {
    if (auto* w = static_cast<WaterRibbonData*>(value)) {
        RebuildWaterRibbonPresentation(*w);
    }
}

KITE_PLUGIN_EXPORT std::uint32_t kite_water_get_vertex_count(const void* value) noexcept {
    return value ? static_cast<const WaterRibbonData*>(value)->CachedVertexCount : 0u;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_water_get_index_count(const void* value) noexcept {
    return value ? static_cast<const WaterRibbonData*>(value)->CachedIndexCount : 0u;
}

KITE_PLUGIN_EXPORT float* kite_water_width_ptr(void* value) noexcept { return value ? &static_cast<WaterRibbonData*>(value)->Width : nullptr; }
KITE_PLUGIN_EXPORT float* kite_water_depth_ptr(void* value) noexcept { return value ? &static_cast<WaterRibbonData*>(value)->Depth : nullptr; }
KITE_PLUGIN_EXPORT float* kite_water_flow_speed_ptr(void* value) noexcept { return value ? &static_cast<WaterRibbonData*>(value)->FlowSpeed : nullptr; }
KITE_PLUGIN_EXPORT float* kite_water_buoyancy_ptr(void* value) noexcept { return value ? &static_cast<WaterRibbonData*>(value)->BuoyancyDensity : nullptr; }
KITE_PLUGIN_EXPORT float* kite_water_drag_ptr(void* value) noexcept { return value ? &static_cast<WaterRibbonData*>(value)->DragCoefficient : nullptr; }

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
        navService = static_cast<const Kite::SDK::NavigationService*>(
            host->get_service(host->user_data, Kite::SDK::NavigationServiceId, sizeof(Kite::SDK::NavigationService)));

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

        Kite::SDK::ComponentType junctionType{};
        junctionType.StructSize = sizeof(junctionType);
        junctionType.TypeId = "kite.spline/Junction";
        junctionType.Schema = 1;
        junctionType.Required = true;
        junctionType.ContainsEntityReferences = true;
        junctionType.Create = JunctionCreate;
        junctionType.Destroy = JunctionDestroy;
        junctionType.Serialize = JunctionSerialize;
        junctionType.Clone = JunctionClone;
        junctionType.Start = JunctionStart;
        junctionType.Stop = JunctionStop;
        junctionType.Update = JunctionUpdate;
        if (!services->RegisterComponent(services->User, owner, &junctionType)) return false;

        Kite::SDK::ComponentType waterType{};
        waterType.StructSize = sizeof(waterType);
        waterType.TypeId = "kite.spline/WaterRibbon";
        waterType.Schema = 1;
        waterType.Required = true;
        waterType.ContainsEntityReferences = true;
        waterType.Create = WaterRibbonCreate;
        waterType.Destroy = WaterRibbonDestroy;
        waterType.Serialize = WaterRibbonSerialize;
        waterType.Clone = WaterRibbonClone;
        waterType.Start = WaterRibbonStart;
        waterType.Stop = WaterRibbonStop;
        waterType.Update = WaterRibbonUpdate;
        if (!services->RegisterComponent(services->User, owner, &waterType)) return false;

        if (busService && busService->RegisterPluginInterface) {
            busService->RegisterPluginInterface(
                busService->User, owner,
                Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                &g_SplineBusVTable,
                sizeof(g_SplineBusVTable));
            busService->RegisterPluginInterface(
                busService->User, owner,
                Kite::SDK::Contracts::kSplineJunctionInterfaceV1,
                &g_JunctionBusVTable,
                sizeof(g_JunctionBusVTable));
        }
        if (worldQueryService && worldQueryService->RegisterSplineCurveProvider) {
            worldQueryService->RegisterSplineCurveProvider(
                worldQueryService->User, owner, kWorldQueryProviderId,
                &WorldQuerySplineAtDistance, &WorldQuerySplineClosest, nullptr);
        }
        if (navService && navService->RegisterWalkableGeometryProvider) {
            navService->RegisterWalkableGeometryProvider(
                navService->User, owner, kNavProviderId, &NavWalkableSplineProvider, nullptr);
        }
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    if (navService && navService->UnregisterWalkableGeometryProvider && owner != 0u) {
        navService->UnregisterWalkableGeometryProvider(navService->User, owner, kNavProviderId);
    }
    if (worldQueryService && worldQueryService->UnregisterSplineCurveProvider && owner != 0u) {
        worldQueryService->UnregisterSplineCurveProvider(worldQueryService->User, owner, kWorldQueryProviderId);
    }
    if (busService && busService->UnregisterPluginInterface && owner != 0u) {
        busService->UnregisterPluginInterface(busService->User, owner, Kite::SDK::Contracts::kSplineCurveInterfaceV1);
        busService->UnregisterPluginInterface(busService->User, owner, Kite::SDK::Contracts::kSplineJunctionInterfaceV1);
    }
    g_SceneWaterRibbons.clear();
    g_SceneJunctions.clear();
    g_SceneSplines.clear();
    scratchTransforms.clear();
    followerTransforms.clear();
    scratchLines.clear();
    scratchFrameLines.clear();
    navService = nullptr;
    worldQueryService = nullptr;
    assetIOService = nullptr;
    procGeoService = nullptr;
    physicsService = nullptr;
    busService = nullptr;
    services = nullptr;
    owner = 0u;
}
