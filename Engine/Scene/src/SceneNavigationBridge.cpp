#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSignificance.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/BuiltinMesh.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Navigation/NavMeshBaker.hpp>
#include <Kite/Navigation/NavMeshSerializer.hpp>
#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/Profiler.hpp>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <unordered_map>

namespace Kite {

    namespace {

        struct ProviderEntry {
            uint64_t OwnerId = 0;
            uint64_t ProviderId = 0;
            SceneNavigationBridge::WalkableProviderFn Fn;
        };

        std::mutex g_ProviderMutex;
        std::vector<ProviderEntry> g_WalkableProviders;

        [[nodiscard]] bool IsEntityIncludedInNavBake(const entt::registry& reg, entt::entity ent) {
            entt::entity cur = ent;
            for (int depth = 0; depth < 128 && cur != entt::null && reg.valid(cur); ++depth) {
                if (const auto* st = reg.try_get<EntityStateComponent>(cur)) {
                    if (st->EditorOnly || !st->EnabledSelf || !st->EnabledInHierarchy) {
                        return false;
                    }
                }
                const auto* hc = reg.try_get<HierarchyComponent>(cur);
                if (!hc) {
                    break;
                }
                cur = hc->Parent;
            }
            return true;
        }

        [[nodiscard]] float ExtractYawFromWorldMatrix(const glm::mat4& world) noexcept {
            glm::vec3 col0{world[0][0], world[0][1], world[0][2]};
            const float len = glm::length(col0);
            if (len > 1e-5f) {
                col0 /= len;
            } else {
                col0 = glm::vec3{1.0f, 0.0f, 0.0f};
            }
            return std::atan2(-col0.z, col0.x);
        }

        [[nodiscard]] glm::vec3 ExtractScaleFromWorldMatrix(const glm::mat4& world) noexcept {
            return glm::vec3{
                glm::length(glm::vec3{world[0][0], world[0][1], world[0][2]}),
                glm::length(glm::vec3{world[1][0], world[1][1], world[1][2]}),
                glm::length(glm::vec3{world[2][0], world[2][1], world[2][2]})
            };
        }

        [[nodiscard]] uint32_t ResolveColliderSurfaceTagId(const std::string& surfaceTag,
                                                           const std::string& physicsMaterialPath,
                                                           std::unordered_map<std::string, uint32_t>& matCache) {
            if (!surfaceTag.empty() && surfaceTag != "Default" && surfaceTag != "default") {
                return Navigation::ComputeNavSurfaceTagId(surfaceTag);
            }
            if (!physicsMaterialPath.empty()) {
                if (const auto it = matCache.find(physicsMaterialPath); it != matCache.end()) {
                    return it->second;
                }
                uint32_t tagId = 0u;
                const std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(physicsMaterialPath));
                KitePhysicsMaterialAsset mat{};
                if (FileSystem::Exists(resolved) && AssetSerializer::LoadPhysicsMaterial(resolved, mat)) {
                    tagId = Navigation::ComputeNavSurfaceTagId(mat.SurfaceTag);
                }
                matCache.emplace(physicsMaterialPath, tagId);
                return tagId;
            }
            return 0u;
        }

        bool TryLoadMeshDataForNav(const std::filesystem::path& resolvedPath,
                                   std::vector<glm::vec3>& outVerts,
                                   std::vector<uint32_t>& outIndices) {
            outVerts.clear();
            outIndices.clear();
            if (!FileSystem::Exists(resolvedPath)) {
                return false;
            }

            KiteMeshSource singleMesh;
            const std::string ext = PathToUtf8(resolvedPath.extension());
            if (ext == ".kitebin") {
                if (AssetSerializer::LoadFromKiteBinary(resolvedPath, singleMesh) &&
                    !singleMesh.Vertices.empty() && !singleMesh.Indices.empty()) {
                    outVerts = std::move(singleMesh.Vertices);
                    outIndices = std::move(singleMesh.Indices);
                    return true;
                }
            }

            const KiteLoadedPackage pkg = AssetSerializer::LoadPackage(resolvedPath);
            if (pkg.Success && !pkg.Parts.empty()) {
                uint32_t baseVertex = 0;
                for (const auto& part : pkg.Parts) {
                    const auto& mesh = part.LoadedMesh.SourceData;
                    if (!part.LoadedMesh.Success || mesh.Vertices.empty() || mesh.Indices.empty()) {
                        continue;
                    }
                    const glm::mat4 localXf =
                        glm::translate(glm::mat4(1.0f), part.LocalTranslation) *
                        glm::mat4_cast(part.LocalRotation) *
                        glm::scale(glm::mat4(1.0f), part.LocalScale);
                    for (const auto& v : mesh.Vertices) {
                        const glm::vec4 tv = localXf * glm::vec4(v, 1.0f);
                        outVerts.emplace_back(tv.x, tv.y, tv.z);
                    }
                    for (const uint32_t idx : mesh.Indices) {
                        outIndices.push_back(baseVertex + idx);
                    }
                    baseVertex += static_cast<uint32_t>(mesh.Vertices.size());
                }
                if (!outVerts.empty() && !outIndices.empty()) {
                    return true;
                }
            }

            const KiteLoadedMesh loaded = AssetSerializer::LoadMesh(resolvedPath);
            if (loaded.Success && !loaded.SourceData.Vertices.empty() && !loaded.SourceData.Indices.empty()) {
                outVerts = loaded.SourceData.Vertices;
                outIndices = loaded.SourceData.Indices;
                return true;
            }
            return false;
        }

        void AppendColliderShape(Navigation::NavGeometryBuilder& builder,
                                 CollisionShapeType shapeType,
                                 const glm::vec3& halfExtent,
                                 float radius,
                                 float halfHeight,
                                 uint8_t capsuleAxis,
                                 const glm::vec3& offset,
                                 const glm::quat& rotation,
                                 const glm::mat4& entityWorld,
                                 uint32_t surfaceTagId,
                                 const MeshInstance3D* optionalMesh) {
            const glm::mat4 shapeWorld =
                entityWorld *
                glm::translate(glm::mat4(1.0f), offset) *
                glm::mat4_cast(rotation);

            switch (shapeType) {
                case CollisionShapeType::Box:
                    builder.AppendBox(halfExtent, shapeWorld, surfaceTagId);
                    break;
                case CollisionShapeType::Sphere:
                    builder.AppendSphere(radius, 12u, 16u, shapeWorld, surfaceTagId);
                    break;
                case CollisionShapeType::Capsule: {
                    glm::mat4 axisWorld = shapeWorld;
                    if (capsuleAxis == 0) {
                        axisWorld = axisWorld * glm::rotate(glm::mat4(1.0f), glm::half_pi<float>(), glm::vec3{0.0f, 0.0f, 1.0f});
                    } else if (capsuleAxis == 2) {
                        axisWorld = axisWorld * glm::rotate(glm::mat4(1.0f), glm::half_pi<float>(), glm::vec3{1.0f, 0.0f, 0.0f});
                    }
                    builder.AppendCapsule(radius, halfHeight, 16u, axisWorld, surfaceTagId);
                    break;
                }
                case CollisionShapeType::Cylinder:
                    builder.AppendCylinder(radius, halfHeight * 2.0f, 16u, shapeWorld, surfaceTagId);
                    break;
                case CollisionShapeType::Cone:
                    builder.AppendCone(radius, halfHeight * 2.0f, 16u, shapeWorld, surfaceTagId);
                    break;
                case CollisionShapeType::Plane:
                    builder.AppendPlane(halfExtent.x * 2.0f, halfExtent.z * 2.0f, shapeWorld, surfaceTagId);
                    break;
                case CollisionShapeType::ConvexHull:
                case CollisionShapeType::Mesh: {
                    if (optionalMesh) {
                        if (const auto builtin = ParseBuiltinMesh(optionalMesh->AssetPath)) {
                            builder.AppendBuiltinMesh(*builtin, shapeWorld, surfaceTagId);
                        } else if (optionalMesh->Source &&
                                   !optionalMesh->Source->Vertices.empty() &&
                                   !optionalMesh->Source->Indices.empty()) {
                            builder.AppendTriangleSoup(
                                optionalMesh->Source->Vertices,
                                optionalMesh->Source->Indices,
                                shapeWorld,
                                surfaceTagId);
                        } else if (!optionalMesh->AssetPath.empty()) {
                            std::vector<glm::vec3> verts;
                            std::vector<uint32_t> indices;
                            if (TryLoadMeshDataForNav(
                                    FileSystem::ResolveAssetPath(PathFromUtf8(optionalMesh->AssetPath)),
                                    verts, indices)) {
                                builder.AppendTriangleSoup(verts, indices, shapeWorld, surfaceTagId);
                            }
                        }
                    }
                    break;
                }
                default:
                    break;
            }
        }

        bool MountVolumeBytesIntoWorld(Navigation::NavigationWorld& world,
                                       uint64_t volumeUuid,
                                       NavMeshVolumeComponent& vol,
                                       const glm::vec3& boundsMin,
                                       const glm::vec3& boundsMax,
                                       std::span<const uint8_t> ktdcBytes,
                                       std::string* outError) {
            Navigation::NavMeshAssetData asset;
            if (!Navigation::NavMeshSerializer::DeserializeFromKTDC(ktdcBytes, asset, outError)) {
                return false;
            }
            vol.LastLoadedSceneHash = asset.Meta.SceneGeometryHash;
            vol.LastLoadedExternalHash = asset.Meta.ExternalProviderHash;
            vol.LastLoadedConfigHash = asset.Meta.ConfigAndLinksHash;
            Navigation::NavVolumeMountDesc mountDesc;
            mountDesc.VolumeId = volumeUuid;
            mountDesc.Priority = vol.Priority;
            mountDesc.BoundsMin = boundsMin;
            mountDesc.BoundsMax = boundsMax;
            return world.MountVolume(mountDesc, asset, outError);
        }

    } // namespace

    bool SceneNavigationBridge::RegisterWalkableProvider(uint64_t ownerId, uint64_t providerId, WalkableProviderFn fn) {
        if (!fn) {
            return false;
        }
        std::lock_guard lock(g_ProviderMutex);
        for (auto& entry : g_WalkableProviders) {
            if (entry.OwnerId == ownerId && entry.ProviderId == providerId) {
                entry.Fn = std::move(fn);
                return true;
            }
        }
        g_WalkableProviders.push_back(ProviderEntry{ownerId, providerId, std::move(fn)});
        return true;
    }

    bool SceneNavigationBridge::UnregisterWalkableProvider(uint64_t ownerId, uint64_t providerId) {
        std::lock_guard lock(g_ProviderMutex);
        const auto oldSize = g_WalkableProviders.size();
        g_WalkableProviders.erase(
            std::remove_if(g_WalkableProviders.begin(), g_WalkableProviders.end(),
                [ownerId, providerId](const ProviderEntry& e) {
                    return e.OwnerId == ownerId && e.ProviderId == providerId;
                }),
            g_WalkableProviders.end());
        return g_WalkableProviders.size() != oldSize;
    }

    void SceneNavigationBridge::UnregisterAllProvidersForOwner(uint64_t ownerId) {
        std::lock_guard lock(g_ProviderMutex);
        g_WalkableProviders.erase(
            std::remove_if(g_WalkableProviders.begin(), g_WalkableProviders.end(),
                [ownerId](const ProviderEntry& e) {
                    return e.OwnerId == ownerId;
                }),
            g_WalkableProviders.end());
    }

    size_t SceneNavigationBridge::GetRegisteredWalkableProviderCount() {
        std::lock_guard lock(g_ProviderMutex);
        return g_WalkableProviders.size();
    }

    bool SceneNavigationBridge::ComputeVolumeWorldBounds(const SceneData& scene,
                                                         entt::entity volumeEntity,
                                                         const NavMeshVolumeComponent& volume,
                                                         glm::vec3& outMin,
                                                         glm::vec3& outMax) {
        const auto& reg = scene.GetRegistry();
        if (!reg.valid(volumeEntity)) {
            return false;
        }
        const glm::mat4 world = scene.GetWorldTransform(volumeEntity);
        const glm::vec3 he = glm::abs(volume.HalfExtents);
        glm::vec3 bmin{std::numeric_limits<float>::max()};
        glm::vec3 bmax{std::numeric_limits<float>::lowest()};
        for (int ix = 0; ix < 2; ++ix) {
            for (int iy = 0; iy < 2; ++iy) {
                for (int iz = 0; iz < 2; ++iz) {
                    const glm::vec3 local{
                        ix ? +he.x : -he.x,
                        iy ? +he.y : -he.y,
                        iz ? +he.z : -he.z
                    };
                    const glm::vec4 wp = world * glm::vec4(local, 1.0f);
                    const glm::vec3 p{wp.x, wp.y, wp.z};
                    bmin = glm::min(bmin, p);
                    bmax = glm::max(bmax, p);
                }
            }
        }
        outMin = bmin;
        outMax = bmax;
        return true;
    }

    bool SceneNavigationBridge::ExtractVolumeGeometry(const Scene& scene,
                                                      entt::entity volumeEntity,
                                                      Navigation::NavGeometryInput& outInput,
                                                      std::string* outError) {
        const auto& reg = scene.GetRegistry();
        if (!reg.valid(volumeEntity) || !reg.all_of<NavMeshVolumeComponent>(volumeEntity)) {
            if (outError) *outError = "Volume entity is missing NavMeshVolumeComponent";
            return false;
        }

        const auto& vol = reg.get<NavMeshVolumeComponent>(volumeEntity);
        glm::vec3 clipMin{0.0f};
        glm::vec3 clipMax{0.0f};
        ComputeVolumeWorldBounds(scene, volumeEntity, vol, clipMin, clipMax);

        Navigation::NavGeometryBuilder builder;
        builder.SetClipBounds(clipMin, clipMax);
        builder.SetSurfaceAreaRules(vol.ResolveSurfaceAreaRules());

        std::unordered_map<std::string, uint32_t> matTagCache;
        std::unordered_map<std::string, std::pair<std::vector<glm::vec3>, std::vector<uint32_t>>> meshCache;

        // Gather entities in deterministic ascending UUID order.
        std::vector<std::pair<uint64_t, entt::entity>> orderedEntities;
        auto idView = reg.view<IDComponent>();
        orderedEntities.reserve(idView.size());
        for (auto ent : idView) {
            orderedEntities.emplace_back(static_cast<uint64_t>(idView.get<IDComponent>(ent).ID), ent);
        }
        std::sort(orderedEntities.begin(), orderedEntities.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

        for (const auto& [_, ent] : orderedEntities) {
            if (!IsEntityIncludedInNavBake(reg, ent)) {
                continue;
            }

            const glm::mat4 worldXf = scene.GetWorldTransform(ent);

            bool hasDynamicOrKinematicBody = false;
            if (const auto* rb = reg.try_get<RigidBody3D>(ent)) {
                if (rb->MotionType != BodyMotionType::Static) {
                    hasDynamicOrKinematicBody = true;
                }
            }

            const auto* meshComp = reg.try_get<MeshInstance3D>(ent);
            if (!hasDynamicOrKinematicBody) {
                if ((vol.GeometrySourceMask & NavGeoSource_Meshes) != 0u && meshComp) {
                    if (const auto builtin = ParseBuiltinMesh(meshComp->AssetPath)) {
                        builder.AppendBuiltinMesh(*builtin, worldXf, 0u, std::nullopt, Navigation::NavGeometrySourceKind::Scene);
                    } else if (meshComp->Source &&
                               !meshComp->Source->Vertices.empty() &&
                               !meshComp->Source->Indices.empty()) {
                        builder.AppendTriangleSoup(
                            meshComp->Source->Vertices,
                            meshComp->Source->Indices,
                            worldXf,
                            0u,
                            std::nullopt,
                            Navigation::NavGeometrySourceKind::Scene);
                    } else if (!meshComp->AssetPath.empty()) {
                        auto it = meshCache.find(meshComp->AssetPath);
                        if (it == meshCache.end()) {
                            std::vector<glm::vec3> verts;
                            std::vector<uint32_t> indices;
                            TryLoadMeshDataForNav(
                                FileSystem::ResolveAssetPath(PathFromUtf8(meshComp->AssetPath)),
                                verts, indices);
                            it = meshCache.emplace(meshComp->AssetPath, std::make_pair(std::move(verts), std::move(indices))).first;
                        }
                        if (!it->second.first.empty() && !it->second.second.empty()) {
                            builder.AppendTriangleSoup(
                                it->second.first,
                                it->second.second,
                                worldXf,
                                0u,
                                std::nullopt,
                                Navigation::NavGeometrySourceKind::Scene);
                        }
                    }
                }

                if ((vol.GeometrySourceMask & NavGeoSource_Colliders) != 0u) {
                    if (const auto* cs = reg.try_get<CollisionShape3D>(ent); cs && !cs->IsTrigger) {
                        const uint32_t tagId = ResolveColliderSurfaceTagId(cs->SurfaceTag, cs->PhysicsMaterialPath, matTagCache);
                        AppendColliderShape(
                            builder,
                            cs->ShapeType,
                            cs->HalfExtent,
                            cs->Radius,
                            cs->HalfHeight,
                            cs->CapsuleAxis,
                            cs->Offset,
                            cs->Rotation,
                            worldXf,
                            tagId,
                            meshComp);
                    }
                    if (const auto* cc = reg.try_get<CompoundCollider3D>(ent)) {
                        for (const auto& sub : cc->SubShapes) {
                            if (sub.IsTrigger) {
                                continue;
                            }
                            const uint32_t tagId = ResolveColliderSurfaceTagId(sub.SurfaceTag, sub.PhysicsMaterialPath, matTagCache);
                            AppendColliderShape(
                                builder,
                                sub.ShapeType,
                                sub.HalfExtent,
                                sub.Radius,
                                sub.HalfHeight,
                                sub.CapsuleAxis,
                                sub.Offset,
                                sub.Rotation,
                                worldXf,
                                tagId,
                                meshComp);
                        }
                    }
                }
            }

            if (const auto* mod = reg.try_get<NavModifierVolumeComponent>(ent)) {
                const glm::vec3 wScale = ExtractScaleFromWorldMatrix(worldXf);
                Navigation::NavModifierInput mi;
                mi.Shape = (mod->Shape == static_cast<uint32_t>(Navigation::NavModifierShape::Cylinder))
                    ? Navigation::NavModifierShape::Cylinder
                    : Navigation::NavModifierShape::Box;
                mi.Center = glm::vec3{worldXf[3][0], worldXf[3][1], worldXf[3][2]};
                mi.HalfExtents = mod->HalfExtents * wScale;
                mi.YawRadians = ExtractYawFromWorldMatrix(worldXf);
                mi.Radius = mod->Radius * std::max(wScale.x, wScale.z);
                mi.Height = mod->Height * wScale.y;
                mi.AreaId = static_cast<Navigation::NavAreaId>(
                    mod->AreaId < 64u ? mod->AreaId : static_cast<uint32_t>(Navigation::NavAreaId::Null));
                mi.Priority = mod->Priority;
                mi.AgentTypeMask = mod->AgentTypeMask;
                mi.FromExternalProvider = false;
                builder.AppendModifier(mi);
            }

            if (const auto* lnk = reg.try_get<NavLinkComponent>(ent)) {
                const glm::vec4 s4 = worldXf * glm::vec4(lnk->StartOffset, 1.0f);
                const glm::vec4 e4 = worldXf * glm::vec4(lnk->EndOffset, 1.0f);
                Navigation::NavOffMeshLinkInput li;
                li.Start = glm::vec3{s4.x, s4.y, s4.z};
                li.End = glm::vec3{e4.x, e4.y, e4.z};
                li.Radius = lnk->Radius;
                li.Bidirectional = lnk->Bidirectional;
                li.AreaId = static_cast<Navigation::NavAreaId>(
                    lnk->AreaId < 64u ? lnk->AreaId : static_cast<uint32_t>(Navigation::NavAreaId::Jump));
                li.UserId = lnk->UserId;
                li.AgentTypeMask = lnk->AgentTypeMask;
                builder.AppendOffMeshLink(li);
            }
        }

        if ((vol.GeometrySourceMask & NavGeoSource_ExternalProviders) != 0u) {
            std::vector<ProviderEntry> providersCopy;
            {
                std::lock_guard lock(g_ProviderMutex);
                providersCopy = g_WalkableProviders;
            }
            std::sort(providersCopy.begin(), providersCopy.end(),
                [](const ProviderEntry& a, const ProviderEntry& b) {
                    if (a.OwnerId != b.OwnerId) return a.OwnerId < b.OwnerId;
                    return a.ProviderId < b.ProviderId;
                });
            for (const auto& provider : providersCopy) {
                if (!provider.Fn) {
                    continue;
                }
                std::vector<NavExternalGeometryChunk> chunks;
                provider.Fn(scene.GetInstanceId(), clipMin, clipMax, chunks);
                for (const auto& chunk : chunks) {
                    if (!chunk.Vertices.empty() && !chunk.Indices.empty()) {
                        if (!chunk.PerTriangleSurfaceTags.empty() || !chunk.PerTriangleAreaOverrides.empty()) {
                            builder.AppendTriangleSoup(
                                chunk.Vertices,
                                chunk.Indices,
                                glm::mat4(1.0f),
                                chunk.PerTriangleSurfaceTags,
                                chunk.PerTriangleAreaOverrides,
                                Navigation::NavGeometrySourceKind::ExternalProvider);
                        } else {
                            builder.AppendTriangleSoup(
                                chunk.Vertices,
                                chunk.Indices,
                                glm::mat4(1.0f),
                                0u,
                                std::nullopt,
                                Navigation::NavGeometrySourceKind::ExternalProvider);
                        }
                    }
                    for (auto mod : chunk.Modifiers) {
                        mod.FromExternalProvider = true;
                        builder.AppendModifier(mod);
                    }
                }
            }
        }

        outInput = builder.Finalize(vol.AgentProfiles, vol.AreaCosts);
        return true;
    }

    bool SceneNavigationBridge::BakeVolumeSync(Scene& scene, entt::entity volumeEntity, std::string* outError) {
        auto& reg = scene.GetRegistry();
        if (!reg.valid(volumeEntity) || !reg.all_of<NavMeshVolumeComponent, IDComponent>(volumeEntity)) {
            if (outError) *outError = "Volume entity is invalid or missing NavMeshVolumeComponent";
            return false;
        }

        Navigation::NavGeometryInput geomInput;
        if (!ExtractVolumeGeometry(scene, volumeEntity, geomInput, outError)) {
            return false;
        }

        auto& vol = reg.get<NavMeshVolumeComponent>(volumeEntity);
        Navigation::NavBakeOptions opts;
        opts.EnableDynamicObstacles = vol.EnableDynamicObstacles;
        opts.DefaultAreaCosts = vol.AreaCosts;
        opts.SurfaceRules = vol.ResolveSurfaceAreaRules();

        const Navigation::NavBakeResult bakeRes = Navigation::NavMeshBaker::BakeSync(geomInput, vol.AgentProfiles, opts);
        if (!bakeRes.Succeeded) {
            if (outError) *outError = bakeRes.ErrorMessage;
            return false;
        }

        std::vector<uint8_t> ktdcBytes;
        if (!Navigation::NavMeshSerializer::SerializeToKTDC(bakeRes.AssetData, ktdcBytes, outError)) {
            return false;
        }

        vol.BakedNavBytes = std::make_shared<const std::vector<uint8_t>>(std::move(ktdcBytes));
        vol.LastLoadedSceneHash = bakeRes.AssetData.Meta.SceneGeometryHash;
        vol.LastLoadedExternalHash = bakeRes.AssetData.Meta.ExternalProviderHash;
        vol.LastLoadedConfigHash = bakeRes.AssetData.Meta.ConfigAndLinksHash;

        if (Navigation::NavigationWorld* world = scene.GetNavigationWorld()) {
            glm::vec3 bmin{0.0f};
            glm::vec3 bmax{0.0f};
            ComputeVolumeWorldBounds(scene, volumeEntity, vol, bmin, bmax);
            const uint64_t volUuid = static_cast<uint64_t>(reg.get<IDComponent>(volumeEntity).ID);
            Navigation::NavVolumeMountDesc mountDesc{volUuid, vol.Priority, bmin, bmax};
            if (!world->MountVolume(mountDesc, bakeRes.AssetData, outError)) {
                return false;
            }
            vol.RuntimeMounted = true;
        }

        return true;
    }

    bool SceneNavigationBridge::StartAsyncBakeForVolume(
        Scene& scene,
        entt::entity volumeEntity,
        std::function<void(bool succeeded, const std::string& message)> onComplete) {
        auto& reg = scene.GetRegistry();
        if (!reg.valid(volumeEntity) || !reg.all_of<NavMeshVolumeComponent, IDComponent>(volumeEntity)) {
            if (onComplete) onComplete(false, "Volume entity invalid");
            return false;
        }

        scene.CancelActiveNavMeshBake();

        Navigation::NavGeometryInput geomInput;
        std::string extractErr;
        if (!ExtractVolumeGeometry(scene, volumeEntity, geomInput, &extractErr)) {
            if (onComplete) onComplete(false, extractErr);
            return false;
        }

        const auto& vol = reg.get<NavMeshVolumeComponent>(volumeEntity);
        const uint64_t volumeUuid = static_cast<uint64_t>(reg.get<IDComponent>(volumeEntity).ID);
        const uint64_t sceneInstanceId = scene.GetInstanceId();

        Navigation::NavBakeOptions opts;
        opts.EnableDynamicObstacles = vol.EnableDynamicObstacles;
        opts.DefaultAreaCosts = vol.AreaCosts;
        opts.SurfaceRules = vol.ResolveSurfaceAreaRules();
        std::vector<Navigation::NavAgentProfile> profiles = vol.AgentProfiles;

        scene.m_NavBakeOwner.Reset();
        scene.m_NavBakeRunning = true;

        auto handle = Navigation::NavMeshBaker::BakeAsync(
            std::move(geomInput),
            std::move(profiles),
            std::move(opts),
            scene.m_NavBakeOwner.GetToken(),
            [sceneInstanceId, volumeUuid, onComplete = std::move(onComplete)](Navigation::NavBakeResult res) {
                SceneData* sd = SceneData::FindInstance(sceneInstanceId);
                Scene* targetScene = sd ? sd->GetRuntimeScene() : nullptr;
                // Fallback: when called on an Edit scene (GetRuntimeScene() may return null on non-runtime or scene pointer),
                // resolve directly if alive; notice Scene inherits SceneData cleanly.
                if (!targetScene && sd) {
                    targetScene = dynamic_cast<Scene*>(sd);
                }
                if (!targetScene) {
                    if (onComplete) onComplete(false, "Scene destroyed before async bake completion");
                    return;
                }
                targetScene->m_NavBakeRunning = false;

                if (!res.Succeeded) {
                    if (onComplete) onComplete(false, res.ErrorMessage);
                    return;
                }

                std::vector<uint8_t> ktdcBytes;
                std::string serErr;
                if (!Navigation::NavMeshSerializer::SerializeToKTDC(res.AssetData, ktdcBytes, &serErr)) {
                    if (onComplete) onComplete(false, serErr);
                    return;
                }

                const entt::entity ent = targetScene->FindEntityHandleByUUID(UUID(volumeUuid));
                if (ent != entt::null && targetScene->GetRegistry().all_of<NavMeshVolumeComponent>(ent)) {
                    auto& v = targetScene->GetRegistry().get<NavMeshVolumeComponent>(ent);
                    v.BakedNavBytes = std::make_shared<const std::vector<uint8_t>>(std::move(ktdcBytes));
                    v.LastLoadedSceneHash = res.AssetData.Meta.SceneGeometryHash;
                    v.LastLoadedExternalHash = res.AssetData.Meta.ExternalProviderHash;
                    v.LastLoadedConfigHash = res.AssetData.Meta.ConfigAndLinksHash;

                    if (Navigation::NavigationWorld* world = targetScene->GetNavigationWorld()) {
                        glm::vec3 bmin{0.0f}, bmax{0.0f};
                        ComputeVolumeWorldBounds(*targetScene, ent, v, bmin, bmax);
                        std::string mErr;
                        v.RuntimeMounted = world->MountVolume(
                            Navigation::NavVolumeMountDesc{volumeUuid, v.Priority, bmin, bmax},
                            res.AssetData,
                            &mErr);
                    }
                }
                if (onComplete) onComplete(true, "NavMesh bake complete");
            });

        scene.m_ActiveNavBakeProgress = handle.Progress;
        scene.m_NavBakeJob = std::move(handle.Job);
        return true;
    }

    bool SceneNavigationBridge::RebuildDirtyVolumeTiles(Scene& scene, entt::entity volumeEntity, std::string* outError) {
        auto& reg = scene.GetRegistry();
        if (!reg.valid(volumeEntity) || !reg.all_of<NavMeshVolumeComponent, IDComponent>(volumeEntity)) {
            if (outError) *outError = "Volume entity is invalid or missing NavMeshVolumeComponent";
            return false;
        }

        auto& vol = reg.get<NavMeshVolumeComponent>(volumeEntity);
        if (!vol.HasDirtyBounds) {
            return true;
        }

        const glm::vec3 dirtyMin = vol.DirtyBoundsMin;
        const glm::vec3 dirtyMax = vol.DirtyBoundsMax;
        Navigation::NavigationWorld* world = scene.GetNavigationWorld();
        if (!world || !vol.RuntimeMounted) {
            vol.HasDirtyBounds = false;
            vol.DirtyDebounceTimer = 0.0f;
            if (!BakeVolumeSync(scene, volumeEntity, outError)) {
                return false;
            }
            ++reg.get<NavMeshVolumeComponent>(volumeEntity).DirtyRebuildCount;
            return true;
        }

        Navigation::NavGeometryInput geomInput;
        if (!ExtractVolumeGeometry(scene, volumeEntity, geomInput, outError)) {
            return false;
        }

        Navigation::NavBakeOptions opts;
        opts.EnableDynamicObstacles = vol.EnableDynamicObstacles;
        opts.DefaultAreaCosts = vol.AreaCosts;
        opts.SurfaceRules = vol.ResolveSurfaceAreaRules();
        const uint64_t volUuid = static_cast<uint64_t>(reg.get<IDComponent>(volumeEntity).ID);

        for (const auto& profile : vol.AgentProfiles) {
            std::vector<Navigation::NavBakeTileData> rebuiltTiles;
            if (!Navigation::NavMeshBaker::RebuildDirtyTiles(
                    geomInput, profile, opts, dirtyMin, dirtyMax, rebuiltTiles, outError)) {
                return false;
            }
            if (!rebuiltTiles.empty() &&
                !world->ReplaceVolumeLayerTiles(volUuid, profile.AgentTypeId, rebuiltTiles, outError)) {
                return false;
            }
        }

        auto& updatedVol = reg.get<NavMeshVolumeComponent>(volumeEntity);
        updatedVol.HasDirtyBounds = false;
        updatedVol.DirtyDebounceTimer = 0.0f;
        ++updatedVol.DirtyRebuildCount;
        return true;
    }

    uint32_t SceneNavigationBridge::InvalidateWalkableBounds(Scene& scene,
                                                             const glm::vec3& boundsMin,
                                                             const glm::vec3& boundsMax) {
        if (!std::isfinite(boundsMin.x) || !std::isfinite(boundsMin.y) || !std::isfinite(boundsMin.z) ||
            !std::isfinite(boundsMax.x) || !std::isfinite(boundsMax.y) || !std::isfinite(boundsMax.z)) {
            return 0u;
        }
        const glm::vec3 bmin = glm::min(boundsMin, boundsMax);
        const glm::vec3 bmax = glm::max(boundsMin, boundsMax);
        auto& reg = scene.GetRegistry();
        uint32_t flagged = 0u;
        for (auto ent : reg.view<NavMeshVolumeComponent>()) {
            auto& vol = reg.get<NavMeshVolumeComponent>(ent);
            glm::vec3 volMin{0.0f}, volMax{0.0f};
            ComputeVolumeWorldBounds(scene, ent, vol, volMin, volMax);
            if (volMax.x < bmin.x || volMin.x > bmax.x ||
                volMax.y < bmin.y || volMin.y > bmax.y ||
                volMax.z < bmin.z || volMin.z > bmax.z) {
                continue;
            }
            const glm::vec3 clippedMin = glm::max(volMin, bmin);
            const glm::vec3 clippedMax = glm::min(volMax, bmax);
            if (!vol.HasDirtyBounds) {
                vol.DirtyBoundsMin = clippedMin;
                vol.DirtyBoundsMax = clippedMax;
                vol.HasDirtyBounds = true;
            } else {
                vol.DirtyBoundsMin = glm::min(vol.DirtyBoundsMin, clippedMin);
                vol.DirtyBoundsMax = glm::max(vol.DirtyBoundsMax, clippedMax);
            }
            vol.DirtyDebounceTimer = 0.08f;
            ++flagged;
        }
        return flagged;
    }

    bool SceneNavigationBridge::SaveVolumeBakedAsset(const Scene& scene,
                                                     entt::entity volumeEntity,
                                                     const std::filesystem::path& outputPath,
                                                     std::string* outError) {
        const auto& reg = scene.GetRegistry();
        if (!reg.valid(volumeEntity) || !reg.all_of<NavMeshVolumeComponent>(volumeEntity)) {
            if (outError) *outError = "Volume entity is missing NavMeshVolumeComponent";
            return false;
        }
        const auto& vol = reg.get<NavMeshVolumeComponent>(volumeEntity);
        if (!vol.BakedNavBytes || vol.BakedNavBytes->empty()) {
            if (outError) *outError = "Volume has no baked NavMesh bytes to save";
            return false;
        }
        return FileSystem::WriteBinaryFileAtomically(
            outputPath,
            vol.BakedNavBytes->data(),
            vol.BakedNavBytes->size(),
            outError);
    }

    void SceneNavigationBridge::OnRuntimeStart(Scene& scene) {
        scene.CancelActiveNavMeshBake();
        Navigation::NavigationWorld* world = scene.GetNavigationWorld();
        if (!world) {
            return;
        }
        world->Clear();

        auto& reg = scene.GetRegistry();
        std::vector<std::pair<uint64_t, entt::entity>> volumes;
        auto view = reg.view<IDComponent, NavMeshVolumeComponent>();
        for (auto ent : view) {
            volumes.emplace_back(static_cast<uint64_t>(view.get<IDComponent>(ent).ID), ent);
        }
        std::sort(volumes.begin(), volumes.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

        const bool strictVfs = FileSystem::IsStrictPackageMode();
        for (const auto& [volUuid, ent] : volumes) {
            auto& vol = reg.get<NavMeshVolumeComponent>(ent);
            vol.RuntimeMounted = false;
            if (!IsEntityIncludedInNavBake(reg, ent)) {
                continue;
            }

            std::vector<uint8_t> loadedBytes;
            std::span<const uint8_t> sourceSpan;

            if (strictVfs) {
                // Strict VFS mode must load pre-cooked .kitenav directly; runtime Recast baking is strictly forbidden.
                std::string cleanRel = vol.BakedAssetPath;
                for (char& ch : cleanRel) {
                    if (ch == '\\') ch = '/';
                }
                while (cleanRel.rfind("./", 0) == 0) cleanRel.erase(0, 2);
                while (!cleanRel.empty() && cleanRel.front() == '/') cleanRel.erase(0, 1);
                if (cleanRel.rfind("Assets/", 0) == 0 || cleanRel.rfind("assets/", 0) == 0) {
                    cleanRel.erase(0, 7);
                }
                const std::filesystem::path vfsPath = !cleanRel.empty()
                    ? PathFromUtf8(cleanRel)
                    : std::filesystem::path("derived/nav/" + std::to_string(volUuid) + ".kitenav");
                loadedBytes = FileSystem::ReadBinaryFile(vfsPath);
                if (loadedBytes.empty() && !vol.BakedAssetPath.empty()) {
                    loadedBytes = FileSystem::ReadBinaryFile(PathFromUtf8(vol.BakedAssetPath));
                }
                if (loadedBytes.empty() && !vol.BakedAssetPath.empty()) {
                    const std::filesystem::path fallbackVfs("derived/nav/" + std::to_string(volUuid) + ".kitenav");
                    loadedBytes = FileSystem::ReadBinaryFile(fallbackVfs);
                }
                if (loadedBytes.empty()) {
                    KITE_CORE_ERROR("Navigation: missing cooked .kitenav '{}' in Strict Package Mode for volume {}",
                                    vol.BakedAssetPath, volUuid);
                    continue;
                }
                sourceSpan = loadedBytes;
            } else {
                if (vol.BakedNavBytes && !vol.BakedNavBytes->empty()) {
                    sourceSpan = *vol.BakedNavBytes;
                } else if (!vol.BakedAssetPath.empty()) {
                    loadedBytes = FileSystem::ReadBinaryFile(FileSystem::ResolveAssetPath(PathFromUtf8(vol.BakedAssetPath)));
                    if (!loadedBytes.empty()) {
                        sourceSpan = loadedBytes;
                    }
                }
            }

            if (sourceSpan.empty()) {
                continue;
            }

            glm::vec3 bmin{0.0f}, bmax{0.0f};
            ComputeVolumeWorldBounds(scene, ent, vol, bmin, bmax);
            std::string err;
            if (MountVolumeBytesIntoWorld(*world, volUuid, vol, bmin, bmax, sourceSpan, &err)) {
                vol.RuntimeMounted = true;
            } else {
                KITE_CORE_ERROR("Navigation: failed mounting NavMesh volume {}: {}", volUuid, err);
            }
        }
    }

    void SceneNavigationBridge::OnRuntimeStop(Scene& scene) {
        scene.CancelActiveNavMeshBake();
        if (Navigation::NavigationWorld* world = scene.GetNavigationWorld()) {
            world->Clear();
        }
        auto& reg = scene.GetRegistry();
        for (auto ent : reg.view<NavMeshVolumeComponent>()) {
            reg.get<NavMeshVolumeComponent>(ent).RuntimeMounted = false;
        }
        for (auto ent : reg.view<NavAgentComponent>()) {
            auto& ag = reg.get<NavAgentComponent>(ent);
            ag.CrowdHandle = Navigation::kInvalidCrowdAgentHandle;
            ag.HasSubmittedDestination = false;
            ag.DormantDetached = false;
            ag.LastState = {};
            ag.WasOnOffMeshLink = false;
            ag.PathCompleteEmitted = false;
            ag.PathFailedEmitted = false;
        }
        for (auto ent : reg.view<NavObstacleComponent>()) {
            reg.get<NavObstacleComponent>(ent).RegisteredInWorld = false;
        }
    }

    void SceneNavigationBridge::TeardownEntity(Scene& scene, entt::entity entity) {
        auto& reg = scene.GetRegistry();
        OnEntityDormancyChanged(scene, entity, true);
        if (auto* obstacle = reg.try_get<NavObstacleComponent>(entity);
            obstacle && obstacle->RegisteredInWorld && reg.all_of<IDComponent>(entity)) {
            if (auto* world = scene.GetNavigationWorld())
                world->RemoveObstacle(uint64_t(reg.get<IDComponent>(entity).ID));
            obstacle->RegisteredInWorld = false;
        }
    }

    void SceneNavigationBridge::SyncDynamicObstacles(Scene& scene, float dt) {
        KITE_PROFILE_SCOPE_CAT("Navigation::SyncDynamicObstacles", "Navigation");
        Navigation::NavigationWorld* world = scene.GetNavigationWorld();
        if (!world || world->GetMountedVolumeCount() == 0u) {
            return;
        }

        auto& reg = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();

        uint32_t maxTileRebuilds = 4u;
        for (auto volEnt : reg.view<NavMeshVolumeComponent>()) {
            auto& v = reg.get<NavMeshVolumeComponent>(volEnt);
            if (v.RuntimeMounted) {
                maxTileRebuilds = std::max(maxTileRebuilds, std::clamp(v.MaxTileRebuildsPerTick, 1u, 64u));
                if (v.HasDirtyBounds) {
                    v.DirtyDebounceTimer -= dt;
                    if (v.DirtyDebounceTimer <= 0.0f) {
                        std::string dirtyErr;
                        (void)RebuildDirtyVolumeTiles(scene, volEnt, &dirtyErr);
                    }
                }
            }
        }

        std::vector<std::pair<uint64_t, entt::entity>> orderedObstacles;
        auto obsView = reg.view<NavObstacleComponent, IDComponent>();
        orderedObstacles.reserve(obsView.size_hint());
        for (auto ent : obsView) {
            orderedObstacles.emplace_back(static_cast<uint64_t>(obsView.get<IDComponent>(ent).ID), ent);
        }
        std::sort(orderedObstacles.begin(), orderedObstacles.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

        for (const auto& [obsUuid, ent] : orderedObstacles) {
            auto& obs = reg.get<NavObstacleComponent>(ent);
            const bool shouldCarve = obs.CarveEnabled && IsEntityActive(reg, ent, isRuntime);
            if (!shouldCarve) {
                if (obs.RegisteredInWorld) {
                    world->RemoveObstacle(obsUuid);
                    obs.RegisteredInWorld = false;
                }
                continue;
            }

            const glm::mat4 worldXf = scene.GetWorldTransform(ent);
            const glm::vec3 pos{ worldXf[3][0], worldXf[3][1], worldXf[3][2] };
            const glm::vec3 scale = ExtractScaleFromWorldMatrix(worldXf);
            const float yaw = ExtractYawFromWorldMatrix(worldXf);

            const bool needsUpdate = !obs.RegisteredInWorld ||
                glm::distance(pos, obs.LastSyncedPos) >= obs.MoveThreshold ||
                std::abs(yaw - obs.LastSyncedYaw) >= 0.05f;

            if (needsUpdate) {
                Navigation::NavObstacleDesc desc;
                desc.Shape = (obs.Shape == static_cast<uint32_t>(Navigation::NavObstacleShape::OrientedBox))
                    ? Navigation::NavObstacleShape::OrientedBox
                    : Navigation::NavObstacleShape::Cylinder;
                desc.Position = pos;
                desc.HalfExtents = glm::max(obs.HalfExtents * scale, glm::vec3{ 0.05f });
                desc.YawRadians = yaw;
                desc.Radius = std::max(0.05f, obs.Radius * std::max(scale.x, scale.z));
                desc.Height = std::max(0.1f, obs.Height * scale.y);

                world->AddOrUpdateObstacle(obsUuid, desc);
                obs.LastSyncedPos = pos;
                obs.LastSyncedYaw = yaw;
                obs.RegisteredInWorld = true;
            }
        }

        (void)world->TickTileUpdates(dt, maxTileRebuilds);
    }

    void SceneNavigationBridge::UpdateCrowdAndAgents(Scene& scene, float dt) {
        KITE_PROFILE_SCOPE_CAT("Navigation::UpdateCrowdAndAgents", "Navigation");
        Navigation::NavigationWorld* world = scene.GetNavigationWorld();
        if (!world || world->GetMountedVolumeCount() == 0u || dt <= 1e-6f) {
            return;
        }

        auto& reg = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();

        std::vector<std::pair<uint64_t, entt::entity>> orderedAgents;
        auto agView = reg.view<NavAgentComponent, TransformComponent, IDComponent>();
        orderedAgents.reserve(agView.size_hint());
        for (auto ent : agView) {
            orderedAgents.emplace_back(static_cast<uint64_t>(agView.get<IDComponent>(ent).ID), ent);
        }
        std::sort(orderedAgents.begin(), orderedAgents.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

        auto buildCrowdParams = [](const NavAgentComponent& ag) {
            Navigation::NavCrowdAgentParams p;
            p.Radius = std::max(0.05f, ag.Radius);
            p.Height = std::max(0.1f, ag.Height);
            p.MaxSpeed = std::max(0.0f, ag.Speed);
            p.MaxAcceleration = std::max(0.1f, ag.Acceleration);
            p.ObstacleAvoidance = (ag.ObstacleAvoidanceQuality > 0u);
            p.ObstacleAvoidanceType = static_cast<uint8_t>(std::min<uint32_t>(ag.ObstacleAvoidanceQuality, 3u));
            p.Separation = (ag.SeparationWeight > 0.0f);
            p.SeparationWeight = ag.SeparationWeight;
            p.CollisionQueryRange = p.Radius * 12.0f;
            p.PathOptimizationRange = p.Radius * 30.0f;
            return p;
        };

        const uint64_t tickIndex = scene.GetFixedTickIndex();

        for (const auto& [entUuid, ent] : orderedAgents) {
            auto& ag = reg.get<NavAgentComponent>(ent);
            if (!IsEntityActive(reg, ent, isRuntime)) {
                if (ag.CrowdHandle != Navigation::kInvalidCrowdAgentHandle) {
                    world->RemoveAgent(ag.CrowdHandle);
                    ag.CrowdHandle = Navigation::kInvalidCrowdAgentHandle;
                    ag.HasSubmittedDestination = false;
                }
                continue;
            }
            if (scene.IsSimulationDormant(ent) || ag.DormantDetached) {
                continue;
            }

            const glm::mat4 worldXf = scene.GetWorldTransform(ent);
            const glm::vec3 worldPos{ worldXf[3][0], worldXf[3][1], worldXf[3][2] };
            const Navigation::NavCrowdAgentParams cp = buildCrowdParams(ag);
            const SimulationDecision simDec = scene.GetSimulationDecision(ent);
            const uint32_t repathInterval = std::max<uint32_t>(1u, simDec.IntervalTicks);

            if (ag.CrowdHandle == Navigation::kInvalidCrowdAgentHandle) {
                ag.CrowdHandle = world->AddAgent(ag.AgentTypeId, worldPos, cp);
                if (ag.CrowdHandle == Navigation::kInvalidCrowdAgentHandle) {
                    continue;
                }
                if (ag.HasDestination) {
                    ag.LastRepathTick = tickIndex;
                    ag.HasSubmittedDestination = true;
                    ag.LastSubmittedDestination = ag.Destination;
                    ag.PathCompleteEmitted = false;
                    ag.PathFailedEmitted = false;
                    if (!world->RequestMoveTarget(ag.CrowdHandle, ag.Destination)) {
                        ag.PathFailedEmitted = true;
                        scene.GetEventBus().Publish(SceneEvent{
                            "Navigation.PathFailed",
                            UUID(entUuid),
                            UUID(0),
                            ag.Destination
                        });
                    }
                }
            } else {
                (void)world->UpdateAgentParams(ag.CrowdHandle, cp);
                Navigation::NavCrowdAgentState curSt;
                if (world->GetAgentState(ag.CrowdHandle, curSt)) {
                    if (ag.HasDestination) {
                        const bool targetChanged = !ag.HasSubmittedDestination ||
                            glm::distance(ag.LastSubmittedDestination, ag.Destination) > 1e-2f;
                        const bool throttledRefreshDue = (repathInterval > 1u) &&
                            (tickIndex >= ag.LastRepathTick) &&
                            ((tickIndex - ag.LastRepathTick) >= repathInterval);
                        if (targetChanged || throttledRefreshDue) {
                            ag.LastRepathTick = tickIndex;
                            ag.HasSubmittedDestination = true;
                            ag.LastSubmittedDestination = ag.Destination;
                            if (targetChanged) {
                                ag.PathCompleteEmitted = false;
                                ag.PathFailedEmitted = false;
                            }
                            if (!world->RequestMoveTarget(ag.CrowdHandle, ag.Destination) && !ag.PathFailedEmitted) {
                                ag.PathFailedEmitted = true;
                                scene.GetEventBus().Publish(SceneEvent{
                                    "Navigation.PathFailed",
                                    UUID(entUuid),
                                    UUID(0),
                                    ag.Destination
                                });
                            }
                        }
                    } else if (curSt.HasTarget || ag.HasSubmittedDestination) {
                        ag.HasSubmittedDestination = false;
                        (void)world->ResetMoveTarget(ag.CrowdHandle);
                    }
                }
            }
        }

        world->TickCrowd(dt);

        for (const auto& [entUuid, ent] : orderedAgents) {
            auto& ag = reg.get<NavAgentComponent>(ent);
            if (!IsEntityActive(reg, ent, isRuntime) || scene.IsSimulationDormant(ent) || ag.DormantDetached) {
                continue;
            }
            if (ag.CrowdHandle == Navigation::kInvalidCrowdAgentHandle) {
                continue;
            }

            Navigation::NavCrowdAgentState st;
            if (!world->GetAgentState(ag.CrowdHandle, st) || !st.Active) {
                continue;
            }
            ag.LastState = st;

            if (st.OnOffMeshLink && !ag.WasOnOffMeshLink) {
                scene.GetEventBus().Publish(SceneEvent{
                    "Navigation.OffMeshLinkEntered",
                    UUID(entUuid),
                    UUID(0),
                    st.Position
                });
            }
            ag.WasOnOffMeshLink = st.OnOffMeshLink;

            const glm::vec3 horizDiff{
                ag.Destination.x - st.Position.x,
                0.0f,
                ag.Destination.z - st.Position.z
            };
            const bool arrived = ag.HasDestination &&
                (glm::length(horizDiff) <= std::max(0.01f, ag.StoppingDistance));
            if (arrived) {
                if (!ag.PathCompleteEmitted) {
                    ag.PathCompleteEmitted = true;
                    scene.GetEventBus().Publish(SceneEvent{
                        "Navigation.PathComplete",
                        UUID(entUuid),
                        UUID(0),
                        st.Position
                    });
                }
                if (ag.AutoBrake) {
                    ag.HasDestination = false;
                    ag.HasSubmittedDestination = false;
                    (void)world->ResetMoveTarget(ag.CrowdHandle);
                }
            } else if (ag.HasDestination && (st.TargetState == 6u || (!st.HasTarget && !ag.PathFailedEmitted))) {
                // DT_CROWDAGENT_TARGET_FAILED == 6 or failed off-mesh/unreachable request
                if (!ag.PathFailedEmitted) {
                    ag.PathFailedEmitted = true;
                    scene.GetEventBus().Publish(SceneEvent{
                        "Navigation.PathFailed",
                        UUID(entUuid),
                        UUID(0),
                        ag.Destination
                    });
                }
            }

            const NavAgentDriveMode driveMode = (ag.DriveMode <= 2u)
                ? static_cast<NavAgentDriveMode>(ag.DriveMode)
                : NavAgentDriveMode::CharacterControllerInput;

            if (driveMode == NavAgentDriveMode::TransformOnly) {
                auto& tc = reg.get<TransformComponent>(ent);
                glm::vec3 localPos = st.Position;
                if (const auto* hc = reg.try_get<HierarchyComponent>(ent);
                    hc && hc->Parent != entt::null && reg.valid(hc->Parent)) {
                    const glm::mat4 invParent = glm::inverse(scene.GetWorldTransform(hc->Parent));
                    const glm::vec4 lp4 = invParent * glm::vec4(st.Position, 1.0f);
                    localPos = glm::vec3{ lp4.x, lp4.y, lp4.z };
                }
                glm::quat rot = tc.Rotation;
                const glm::vec3 velHoriz{ st.Velocity.x, 0.0f, st.Velocity.z };
                if (glm::length(velHoriz) > 1e-3f) {
                    const glm::quat targetRot = glm::angleAxis(std::atan2(velHoriz.x, velHoriz.z), glm::vec3{ 0.0f, 1.0f, 0.0f });
                    rot = glm::slerp(rot, targetRot, std::min(1.0f, dt * 10.0f));
                }
                scene.SetLocalTransform(ent, localPos, rot, tc.Scale);
            } else if (driveMode == NavAgentDriveMode::CharacterControllerInput) {
                if (auto* ccc = reg.try_get<CharacterControllerComponent>(ent)) {
                    const auto* pi = reg.try_get<PawnControlInputComponent>(ent);
                    const bool pawnActive = pi && ((glm::length(pi->MoveAxis) > 1e-3f) || pi->JumpRequested);
                    if (!ag.YieldToPawnInput || !pawnActive) {
                        if (!ag.HasDestination || arrived) {
                            if (ag.HasDestination || !pi) {
                                ccc->MoveDirection = glm::vec3{ 0.0f };
                                ccc->DesiredSpeedOverride = 0.0f;
                                ccc->BypassLocomotionRamp = true;
                            }
                        } else {
                            glm::vec3 wishVel{ st.DesiredVelocity.x, 0.0f, st.DesiredVelocity.z };
                            if (glm::length(wishVel) < 1e-4f) {
                                wishVel = glm::vec3{ st.Velocity.x, 0.0f, st.Velocity.z };
                            }
                            const float speed = glm::length(wishVel);
                            if (speed > 1e-4f) {
                                ccc->MoveDirection = wishVel / speed;
                                ccc->DesiredSpeedOverride = std::min(speed, std::max(0.0f, ag.Speed));
                                ccc->BypassLocomotionRamp = true;
                            } else {
                                ccc->MoveDirection = glm::vec3{ 0.0f };
                                ccc->DesiredSpeedOverride = 0.0f;
                                ccc->BypassLocomotionRamp = true;
                            }
                        }
                    }
                }
            }
            // NavAgentDriveMode::RootMotion leaves CharacterController velocity to AnimatorComponent.
        }
    }

    void SceneNavigationBridge::SyncAgentsFromPhysics(Scene& scene) {
        KITE_PROFILE_SCOPE_CAT("Navigation::SyncAgentsFromPhysics", "Navigation");
        Navigation::NavigationWorld* world = scene.GetNavigationWorld();
        if (!world || world->GetMountedVolumeCount() == 0u) {
            return;
        }

        auto& reg = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();

        auto agView = reg.view<NavAgentComponent, TransformComponent>();
        for (auto ent : agView) {
            auto& ag = agView.get<NavAgentComponent>(ent);
            if (!IsEntityActive(reg, ent, isRuntime) ||
                scene.IsSimulationDormant(ent) ||
                ag.DormantDetached ||
                ag.CrowdHandle == Navigation::kInvalidCrowdAgentHandle) {
                continue;
            }

            glm::vec3 worldPos = glm::vec3(scene.GetWorldTransform(ent)[3]);
            glm::vec3 vel = ag.LastState.Velocity;
            if (const auto* ccc = reg.try_get<CharacterControllerComponent>(ent)) {
                if (ccc->RuntimeController) {
                    worldPos = ccc->RuntimeController->GetPosition();
                    vel = ccc->RuntimeController->GetLinearVelocity();
                } else {
                    vel = ccc->Velocity;
                }
            }

            (void)world->SyncAgentPositionAndVelocity(
                ag.CrowdHandle,
                worldPos,
                vel,
                std::max(0.05f, ag.RepathDeviationThreshold));
        }
    }

    void SceneNavigationBridge::OnEntityDormancyChanged(Scene& scene, entt::entity entity, bool dormant) {
        auto& reg = scene.GetRegistry();
        if (!reg.valid(entity) || !reg.all_of<NavAgentComponent>(entity)) {
            return;
        }
        auto& ag = reg.get<NavAgentComponent>(entity);
        Navigation::NavigationWorld* world = scene.GetNavigationWorld();

        if (dormant) {
            if (ag.CrowdHandle != Navigation::kInvalidCrowdAgentHandle) {
                if (world) {
                    world->RemoveAgent(ag.CrowdHandle);
                }
                ag.CrowdHandle = Navigation::kInvalidCrowdAgentHandle;
            }
            ag.HasSubmittedDestination = false;
            ag.DormantDetached = true;
            ag.LastState.Active = false;
            ag.LastState.Velocity = glm::vec3{ 0.0f };
            ag.LastState.DesiredVelocity = glm::vec3{ 0.0f };
            return;
        }

        ag.DormantDetached = false;
        if (!world || world->GetMountedVolumeCount() == 0u ||
            !IsEntityActive(reg, entity, scene.IsRuntimeSimulationActive())) {
            return;
        }

        const glm::mat4 worldXf = scene.GetWorldTransform(entity);
        const glm::vec3 worldPos{ worldXf[3][0], worldXf[3][1], worldXf[3][2] };
        Navigation::NavCrowdAgentParams cp;
        cp.Radius = std::max(0.05f, ag.Radius);
        cp.Height = std::max(0.1f, ag.Height);
        cp.MaxSpeed = std::max(0.0f, ag.Speed);
        cp.MaxAcceleration = std::max(0.1f, ag.Acceleration);
        cp.ObstacleAvoidance = (ag.ObstacleAvoidanceQuality > 0u);
        cp.ObstacleAvoidanceType = static_cast<uint8_t>(std::min<uint32_t>(ag.ObstacleAvoidanceQuality, 3u));
        cp.Separation = (ag.SeparationWeight > 0.0f);
        cp.SeparationWeight = ag.SeparationWeight;
        cp.CollisionQueryRange = cp.Radius * 12.0f;
        cp.PathOptimizationRange = cp.Radius * 30.0f;

        if (ag.CrowdHandle == Navigation::kInvalidCrowdAgentHandle) {
            ag.CrowdHandle = world->AddAgent(ag.AgentTypeId, worldPos, cp);
        }
        if (ag.CrowdHandle != Navigation::kInvalidCrowdAgentHandle && ag.HasDestination) {
            ag.LastRepathTick = scene.GetFixedTickIndex();
            ag.HasSubmittedDestination = true;
            ag.LastSubmittedDestination = ag.Destination;
            ag.PathCompleteEmitted = false;
            ag.PathFailedEmitted = false;
            (void)world->RequestMoveTarget(ag.CrowdHandle, ag.Destination);
        }
    }

} // namespace Kite
