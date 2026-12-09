#include "PluginServicesInternal.hpp"
#include <Kite/CookManifest.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace Kite::PluginServicesDetail {

namespace {

SDK::PhysicsStatus ValidateStaticPhysicsScene(void* user,
                                              std::uint64_t owner,
                                              std::uint64_t sceneId,
                                              PluginServiceSession::State*& outState,
                                              PhysicsScene*& outPhysics) {
    outState = nullptr;
    outPhysics = nullptr;
    auto* state = static_cast<PluginServiceSession::State*>(user);
    if (!state) return SDK::PhysicsStatus::InactiveScope;
    if (state->Thread != std::this_thread::get_id() || JobSystem::GetActiveTaskDepth() != 0)
        return SDK::PhysicsStatus::WrongThread;
    if (!state->Access(owner)) return SDK::PhysicsStatus::InactiveScope;
    SceneData* sd = SceneData::FindInstance(sceneId);
    if (!sd) return SDK::PhysicsStatus::SceneMismatchOrReloaded;
    Scene* rt = sd->GetRuntimeScene();
    if (!rt) return SDK::PhysicsStatus::NoBody;
    PhysicsScene* physics = rt->GetPhysicsScene();
    if (!physics) return SDK::PhysicsStatus::NoBody;
    outState = state;
    outPhysics = physics;
    return SDK::PhysicsStatus::Ok;
}

bool PopulateHeightFieldDesc(const SDK::StaticHeightFieldBodyDescPOD& src, StaticHeightFieldBodyDesc& dst) {
    if (src.StructSize != sizeof(SDK::StaticHeightFieldBodyDescPOD) || src.Version != SDK::Version) {
        return false;
    }
    if (!IsFiniteFloat3(src.Position) || !IsFiniteFloat3(src.Scale) ||
        src.Scale[0] <= 1e-4f || src.Scale[1] <= 1e-4f || src.Scale[2] <= 1e-4f ||
        src.SampleCount < 2u || !src.Heights ||
        src.HeightSampleCount < static_cast<std::uint64_t>(src.SampleCount) * src.SampleCount ||
        !std::isfinite(src.MinHeight) || !std::isfinite(src.MaxHeight)) {
        return false;
    }
    dst.Position = { src.Position[0], src.Position[1], src.Position[2] };
    dst.Scale = { src.Scale[0], src.Scale[1], src.Scale[2] };
    dst.SampleCount = src.SampleCount;
    dst.MinHeight = src.MinHeight;
    dst.MaxHeight = src.MaxHeight;
    dst.ActiveEdgeCosThreshold = std::isfinite(src.ActiveEdgeCosThreshold) ? src.ActiveEdgeCosThreshold : 0.9659258f;
    dst.Heights = std::span<const f32>(src.Heights, src.HeightSampleCount);
    if (src.HoleMask && src.HoleQuadCount > 0u) {
        dst.HoleMask = std::span<const u8>(src.HoleMask, src.HoleQuadCount);
    }
    if (src.MaterialIndices && src.MaterialQuadCount > 0u) {
        dst.MaterialIndices = std::span<const u8>(src.MaterialIndices, src.MaterialQuadCount);
    }
    if (src.SurfaceTagIds && src.SurfaceTagCount > 0u) {
        dst.SurfaceTagIds = std::span<const u32>(src.SurfaceTagIds, src.SurfaceTagCount);
    }
    dst.Friction = std::isfinite(src.Friction) ? src.Friction : 0.6f;
    dst.Restitution = std::isfinite(src.Restitution) ? src.Restitution : 0.0f;
    dst.LayerIndex = src.LayerIndex;
    dst.UserData = src.UserData;
    return true;
}

} // namespace

void DestroyOwnerPluginPhysicsBodies(PluginServiceSession::State& state, std::uint64_t owner) {
    const auto ownerIt = state.PluginPhysicsBodies.find(owner);
    if (ownerIt == state.PluginPhysicsBodies.end()) return;
    for (const auto& [bodyId, entry] : ownerIt->second) {
        (void)bodyId;
        if (entry.Handle.IsInvalid()) continue;
        if (SceneData* sd = SceneData::FindInstance(entry.SceneId)) {
            if (Scene* rt = sd->GetRuntimeScene()) {
                if (PhysicsScene* phys = rt->GetPhysicsScene()) {
                    phys->DestroyBody(entry.Handle);
                }
            }
        }
    }
    state.PluginPhysicsBodies.erase(ownerIt);
}

void InitPhysicsServiceExtensions(PluginServiceSession::State& state) {
    state.PhysicsApi.CreateStaticHeightFieldBody = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                       const SDK::StaticHeightFieldBodyDescPOD* desc,
                                                       std::uint64_t* outBodyId) -> SDK::PhysicsStatus {
        PluginServiceSession::State* st = nullptr;
        PhysicsScene* physics = nullptr;
        if (const auto s = ValidateStaticPhysicsScene(user, owner, sceneId, st, physics); s != SDK::PhysicsStatus::Ok)
            return s;
        if (!desc || !outBodyId) return SDK::PhysicsStatus::InvalidArgument;
        if (desc->StructSize != sizeof(SDK::StaticHeightFieldBodyDescPOD)) return SDK::PhysicsStatus::InvalidArgument;
        if (desc->Version != SDK::Version) return SDK::PhysicsStatus::UnsupportedVersion;

        StaticHeightFieldBodyDesc nativeDesc{};
        if (!PopulateHeightFieldDesc(*desc, nativeDesc)) return SDK::PhysicsStatus::InvalidArgument;
        if (!st->EnsureOwner(owner)) return SDK::PhysicsStatus::InactiveScope;

        const PhysicsBodyHandle handle = physics->CreateStaticHeightFieldBody(nativeDesc);
        if (handle.IsInvalid()) return SDK::PhysicsStatus::InvalidArgument;

        const std::uint64_t id = st->NextPluginPhysicsBodyId++;
        st->PluginPhysicsBodies[owner].emplace(id, PluginOwnedPhysicsBody{ sceneId, handle });
        *outBodyId = id;
        return SDK::PhysicsStatus::Ok;
    };

    state.PhysicsApi.UpdateStaticHeightFieldRegion = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                         std::uint64_t bodyId, const SDK::StaticHeightFieldBodyDescPOD* desc,
                                                         std::uint32_t startX, std::uint32_t startZ,
                                                         std::uint32_t sizeX, std::uint32_t sizeZ) -> SDK::PhysicsStatus {
        PluginServiceSession::State* st = nullptr;
        PhysicsScene* physics = nullptr;
        if (const auto s = ValidateStaticPhysicsScene(user, owner, sceneId, st, physics); s != SDK::PhysicsStatus::Ok)
            return s;
        if (!desc) return SDK::PhysicsStatus::InvalidArgument;
        if (desc->StructSize != sizeof(SDK::StaticHeightFieldBodyDescPOD)) return SDK::PhysicsStatus::InvalidArgument;
        if (desc->Version != SDK::Version) return SDK::PhysicsStatus::UnsupportedVersion;

        StaticHeightFieldBodyDesc nativeDesc{};
        if (!PopulateHeightFieldDesc(*desc, nativeDesc)) return SDK::PhysicsStatus::InvalidArgument;

        const auto oIt = st->PluginPhysicsBodies.find(owner);
        if (oIt == st->PluginPhysicsBodies.end()) return SDK::PhysicsStatus::NoBody;
        const auto bIt = oIt->second.find(bodyId);
        if (bIt == oIt->second.end() || bIt->second.SceneId != sceneId) return SDK::PhysicsStatus::NoBody;

        return physics->UpdateStaticHeightFieldRegion(bIt->second.Handle, nativeDesc, startX, startZ, sizeX, sizeZ)
            ? SDK::PhysicsStatus::Ok
            : SDK::PhysicsStatus::NoBody;
    };

    state.PhysicsApi.CreateStaticMeshBody = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                 const SDK::StaticMeshBodyDescPOD* desc,
                                                 std::uint64_t* outBodyId) -> SDK::PhysicsStatus {
        PluginServiceSession::State* st = nullptr;
        PhysicsScene* physics = nullptr;
        if (const auto s = ValidateStaticPhysicsScene(user, owner, sceneId, st, physics); s != SDK::PhysicsStatus::Ok)
            return s;
        if (!desc || !outBodyId) return SDK::PhysicsStatus::InvalidArgument;
        if (desc->StructSize != sizeof(SDK::StaticMeshBodyDescPOD)) return SDK::PhysicsStatus::InvalidArgument;
        if (desc->Version != SDK::Version) return SDK::PhysicsStatus::UnsupportedVersion;
        if (!IsFiniteFloat3(desc->Position) || !IsFiniteQuat4(desc->RotationWxyz) ||
            !desc->VerticesXYZ || desc->VertexCount == 0u || !desc->Indices || desc->IndexCount < 3u) {
            return SDK::PhysicsStatus::InvalidArgument;
        }
        if (!st->EnsureOwner(owner)) return SDK::PhysicsStatus::InactiveScope;

        std::vector<glm::vec3> verts(desc->VertexCount);
        for (std::uint32_t i = 0; i < desc->VertexCount; ++i) {
            verts[i] = glm::vec3(desc->VerticesXYZ[i * 3u], desc->VerticesXYZ[i * 3u + 1u], desc->VerticesXYZ[i * 3u + 2u]);
        }

        StaticMeshBodyDesc nativeDesc{};
        nativeDesc.Position = { desc->Position[0], desc->Position[1], desc->Position[2] };
        nativeDesc.Rotation = glm::normalize(glm::quat(
            desc->RotationWxyz[0], desc->RotationWxyz[1], desc->RotationWxyz[2], desc->RotationWxyz[3]));
        nativeDesc.Vertices = verts;
        nativeDesc.Indices = std::span<const u32>(desc->Indices, desc->IndexCount);
        if (desc->PerTriangleSurfaceTagIds && desc->TriangleTagCount > 0u) {
            nativeDesc.PerTriangleSurfaceTagIds = std::span<const u32>(desc->PerTriangleSurfaceTagIds, desc->TriangleTagCount);
        }
        nativeDesc.ActiveEdgeCosThreshold = std::isfinite(desc->ActiveEdgeCosThreshold) ? desc->ActiveEdgeCosThreshold : 0.9659258f;
        nativeDesc.Friction = std::isfinite(desc->Friction) ? desc->Friction : 0.6f;
        nativeDesc.Restitution = std::isfinite(desc->Restitution) ? desc->Restitution : 0.0f;
        nativeDesc.LayerIndex = desc->LayerIndex;
        nativeDesc.IsTrigger = (desc->IsTrigger != 0u);
        nativeDesc.UserData = desc->UserData;

        if (!nativeDesc.IsTrigger && desc->UserData != 0u) {
            if (const auto manifest = CookManifest::GetMounted()) {
                const std::string suffix = "#" + std::to_string(desc->UserData);
                for (const auto& entry : manifest->GetSortedPhysicsEntries()) {
                    if (entry.ShapeKindTag == "SplineRoadMesh" &&
                        !entry.DerivedPath.empty() &&
                        entry.AuthoredMeshRef.size() >= suffix.size() &&
                        entry.AuthoredMeshRef.compare(
                            entry.AuthoredMeshRef.size() - suffix.size(), suffix.size(), suffix) == 0) {
                        BodyDesc bodyDesc{};
                        bodyDesc.Shape.Kind = PhysicsShapeKind::Mesh;
                        bodyDesc.Shape.CookedShapePath = entry.DerivedPath;
                        bodyDesc.Shape.Scale = glm::vec3{1.0f};
                        bodyDesc.Position = nativeDesc.Position;
                        bodyDesc.Rotation = nativeDesc.Rotation;
                        bodyDesc.IsDynamic = false;
                        bodyDesc.IsKinematic = false;
                        bodyDesc.Friction = nativeDesc.Friction;
                        bodyDesc.Restitution = nativeDesc.Restitution;
                        bodyDesc.LayerIndex = nativeDesc.LayerIndex;
                        bodyDesc.IsSensor = false;
                        bodyDesc.UserData = desc->UserData;
                        const PhysicsBodyHandle cookedHandle = physics->CreateBody(bodyDesc);
                        if (!cookedHandle.IsInvalid()) {
                            const std::uint64_t id = st->NextPluginPhysicsBodyId++;
                            st->PluginPhysicsBodies[owner].emplace(id, PluginOwnedPhysicsBody{ sceneId, cookedHandle });
                            *outBodyId = id;
                            return SDK::PhysicsStatus::Ok;
                        }
                        break;
                    }
                }
            }
        }

        const PhysicsBodyHandle handle = physics->CreateStaticMeshBody(nativeDesc);
        if (handle.IsInvalid()) return SDK::PhysicsStatus::InvalidArgument;

        const std::uint64_t id = st->NextPluginPhysicsBodyId++;
        st->PluginPhysicsBodies[owner].emplace(id, PluginOwnedPhysicsBody{ sceneId, handle });
        *outBodyId = id;
        return SDK::PhysicsStatus::Ok;
    };

    state.PhysicsApi.DestroyPluginBody = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                            std::uint64_t bodyId) -> SDK::PhysicsStatus {
        PluginServiceSession::State* st = nullptr;
        PhysicsScene* physics = nullptr;
        if (const auto s = ValidateStaticPhysicsScene(user, owner, sceneId, st, physics); s != SDK::PhysicsStatus::Ok)
            return s;
        const auto oIt = st->PluginPhysicsBodies.find(owner);
        if (oIt == st->PluginPhysicsBodies.end()) return SDK::PhysicsStatus::NoBody;
        const auto bIt = oIt->second.find(bodyId);
        if (bIt == oIt->second.end() || bIt->second.SceneId != sceneId) return SDK::PhysicsStatus::NoBody;

        physics->DestroyBody(bIt->second.Handle);
        oIt->second.erase(bIt);
        return SDK::PhysicsStatus::Ok;
    };

    state.PhysicsApi.CreateStaticPrimitiveBody = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                      const SDK::StaticPrimitiveBodyDescPOD* desc,
                                                      std::uint64_t* outBodyId) -> SDK::PhysicsStatus {
        PluginServiceSession::State* st = nullptr;
        PhysicsScene* physics = nullptr;
        if (const auto s = ValidateStaticPhysicsScene(user, owner, sceneId, st, physics); s != SDK::PhysicsStatus::Ok)
            return s;
        if (!desc || !outBodyId) return SDK::PhysicsStatus::InvalidArgument;
        if (desc->StructSize != sizeof(SDK::StaticPrimitiveBodyDescPOD)) return SDK::PhysicsStatus::InvalidArgument;
        if (desc->Version != SDK::Version) return SDK::PhysicsStatus::UnsupportedVersion;
        if (!IsFiniteFloat3(desc->Position) || !IsFiniteQuat4(desc->RotationWxyz) ||
            !std::isfinite(desc->Radius) || desc->Radius <= 1e-4f ||
            !std::isfinite(desc->HalfHeight) || desc->HalfHeight <= 1e-4f) {
            return SDK::PhysicsStatus::InvalidArgument;
        }
        if (!st->EnsureOwner(owner)) return SDK::PhysicsStatus::InactiveScope;

        BodyDesc bodyDesc{};
        bodyDesc.Shape.Kind = (desc->Shape == SDK::StaticPrimitiveShape::Cylinder)
            ? PhysicsShapeKind::Cylinder
            : PhysicsShapeKind::Capsule;
        bodyDesc.Shape.Radius = desc->Radius;
        bodyDesc.Shape.HalfHeight = desc->HalfHeight;
        bodyDesc.Shape.CapsuleAxis = 1u;
        bodyDesc.Shape.IsTrigger = (desc->IsTrigger != 0u);
        bodyDesc.Position = { desc->Position[0], desc->Position[1], desc->Position[2] };
        bodyDesc.Rotation = glm::normalize(glm::quat(
            desc->RotationWxyz[0], desc->RotationWxyz[1], desc->RotationWxyz[2], desc->RotationWxyz[3]));
        bodyDesc.IsDynamic = false;
        bodyDesc.Friction = std::isfinite(desc->Friction) ? desc->Friction : 0.6f;
        bodyDesc.Restitution = std::isfinite(desc->Restitution) ? desc->Restitution : 0.0f;
        bodyDesc.LayerIndex = desc->LayerIndex;
        bodyDesc.IsSensor = (desc->IsTrigger != 0u);
        bodyDesc.UserData = desc->UserData;

        const PhysicsBodyHandle handle = physics->CreateBody(bodyDesc);
        if (handle.IsInvalid()) return SDK::PhysicsStatus::InvalidArgument;

        const std::uint64_t id = st->NextPluginPhysicsBodyId++;
        st->PluginPhysicsBodies[owner].emplace(id, PluginOwnedPhysicsBody{ sceneId, handle });
        *outBodyId = id;
        return SDK::PhysicsStatus::Ok;
    };

    state.PhysicsApi.CreateCookedStaticBody = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                 const SDK::CookedStaticBodyDescPOD* desc,
                                                 std::uint64_t* outBodyId) -> SDK::PhysicsStatus {
        PluginServiceSession::State* st = nullptr;
        PhysicsScene* physics = nullptr;
        if (const auto s = ValidateStaticPhysicsScene(user, owner, sceneId, st, physics); s != SDK::PhysicsStatus::Ok)
            return s;
        if (!desc || !outBodyId || !desc->AuthoredRef || desc->AuthoredRef[0] == '\0' ||
            !desc->ShapeKindTag || desc->ShapeKindTag[0] == '\0') {
            return SDK::PhysicsStatus::InvalidArgument;
        }
        if (desc->StructSize != sizeof(SDK::CookedStaticBodyDescPOD)) return SDK::PhysicsStatus::InvalidArgument;
        if (desc->Version != SDK::Version) return SDK::PhysicsStatus::UnsupportedVersion;
        if (!IsFiniteFloat3(desc->Position) || !IsFiniteQuat4(desc->RotationWxyz) ||
            !IsFiniteFloat3(desc->Scale) || desc->Scale[0] <= 1e-4f || desc->Scale[1] <= 1e-4f || desc->Scale[2] <= 1e-4f) {
            return SDK::PhysicsStatus::InvalidArgument;
        }
        if (!st->EnsureOwner(owner)) return SDK::PhysicsStatus::InactiveScope;

        std::string cookedPath;
        if (const auto manifest = CookManifest::GetMounted()) {
            if (const auto* entry = manifest->FindPhysicsShape(desc->AuthoredRef, desc->ShapeKindTag)) {
                if (!entry->DerivedPath.empty()) {
                    cookedPath = entry->DerivedPath;
                }
            }
        }
        if (cookedPath.empty()) {
            std::filesystem::path sidecar = PathFromUtf8(desc->AuthoredRef);
            sidecar.replace_extension(".kitephys");
            const std::filesystem::path appended = PathFromUtf8(std::string(desc->AuthoredRef) + ".kitephys");
            if (FileSystem::Exists(sidecar)) {
                cookedPath = PathToUtf8(sidecar);
            } else if (FileSystem::Exists(appended)) {
                cookedPath = PathToUtf8(appended);
            }
        }
        if (cookedPath.empty()) {
            return SDK::PhysicsStatus::NoBody;
        }

        BodyDesc bodyDesc{};
        bodyDesc.Shape.Kind = PhysicsShapeKind::Mesh;
        bodyDesc.Shape.CookedShapePath = cookedPath;
        bodyDesc.Shape.Scale = { desc->Scale[0], desc->Scale[1], desc->Scale[2] };
        bodyDesc.Position = { desc->Position[0], desc->Position[1], desc->Position[2] };
        bodyDesc.Rotation = glm::normalize(glm::quat(
            desc->RotationWxyz[0], desc->RotationWxyz[1], desc->RotationWxyz[2], desc->RotationWxyz[3]));
        bodyDesc.IsDynamic = false;
        bodyDesc.IsKinematic = false;
        bodyDesc.Friction = std::isfinite(desc->Friction) ? desc->Friction : 0.85f;
        bodyDesc.Restitution = std::isfinite(desc->Restitution) ? desc->Restitution : 0.05f;
        bodyDesc.LayerIndex = desc->LayerIndex;
        bodyDesc.IsSensor = false;
        bodyDesc.UserData = desc->UserData;

        const PhysicsBodyHandle handle = physics->CreateBody(bodyDesc);
        if (handle.IsInvalid()) return SDK::PhysicsStatus::NoBody;

        const std::uint64_t id = st->NextPluginPhysicsBodyId++;
        st->PluginPhysicsBodies[owner].emplace(id, PluginOwnedPhysicsBody{ sceneId, handle });
        *outBodyId = id;
        return SDK::PhysicsStatus::Ok;
    };

    state.PhysicsApi.QueueAsyncStaticHeightFieldRegion = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                               std::uint64_t bodyId, const SDK::StaticHeightFieldBodyDescPOD* desc,
                                                               std::uint32_t startX, std::uint32_t startZ,
                                                               std::uint32_t sizeX, std::uint32_t sizeZ) -> SDK::PhysicsStatus {
        PluginServiceSession::State* st = nullptr;
        PhysicsScene* physics = nullptr;
        if (const auto s = ValidateStaticPhysicsScene(user, owner, sceneId, st, physics); s != SDK::PhysicsStatus::Ok)
            return s;
        if (!desc) return SDK::PhysicsStatus::InvalidArgument;
        if (desc->StructSize != sizeof(SDK::StaticHeightFieldBodyDescPOD)) return SDK::PhysicsStatus::InvalidArgument;
        if (desc->Version != SDK::Version) return SDK::PhysicsStatus::UnsupportedVersion;

        StaticHeightFieldBodyDesc nativeDesc{};
        if (!PopulateHeightFieldDesc(*desc, nativeDesc)) return SDK::PhysicsStatus::InvalidArgument;

        const auto oIt = st->PluginPhysicsBodies.find(owner);
        if (oIt == st->PluginPhysicsBodies.end()) return SDK::PhysicsStatus::NoBody;
        const auto bIt = oIt->second.find(bodyId);
        if (bIt == oIt->second.end() || bIt->second.SceneId != sceneId) return SDK::PhysicsStatus::NoBody;

        return physics->QueueAsyncStaticHeightFieldRegion(bIt->second.Handle, nativeDesc, startX, startZ, sizeX, sizeZ)
            ? SDK::PhysicsStatus::Ok
            : SDK::PhysicsStatus::NoBody;
    };

    state.PhysicsApi.PumpAsyncHeightFieldPatches = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                        std::uint32_t maxApplyPerStep, bool waitForInFlight,
                                                        std::uint32_t* outAppliedCount, std::uint32_t* outPendingCount) -> SDK::PhysicsStatus {
        PluginServiceSession::State* st = nullptr;
        PhysicsScene* physics = nullptr;
        if (const auto s = ValidateStaticPhysicsScene(user, owner, sceneId, st, physics); s != SDK::PhysicsStatus::Ok)
            return s;
        const u32 applied = waitForInFlight
            ? physics->WaitForAsyncHeightFieldPatches()
            : physics->PumpAsyncStaticHeightFieldPatches(maxApplyPerStep);
        if (outAppliedCount) *outAppliedCount = applied;
        if (outPendingCount) *outPendingCount = physics->GetPendingAsyncHeightFieldPatchCount();
        return SDK::PhysicsStatus::Ok;
    };
}

} // namespace Kite::PluginServicesDetail
