#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneJointBridge.hpp>
#include <Kite/SceneAudioBridge.hpp>
#include <Kite/PhysicsJoltInterop.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/CookManifest.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneCharacterBridge.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/WindField.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace Kite {
    namespace {
        bool IsFiniteVec3(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool IsFiniteQuat(const glm::quat& q) {
            return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w) &&
                glm::dot(q, q) > 1e-8f;
        }

        bool IsFiniteMatrix(const glm::mat4& m) {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    if (!std::isfinite(m[c][r])) return false;
                }
            }
            return true;
        }

        struct SortedContactDispatch {
            u64 LowUUID = 0;
            u64 HighUUID = 0;
            u64 SenderUUID = 0;
            u64 ReceiverUUID = 0;
            glm::vec3 Point{ 0.0f };
            glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
            float RelativeImpactSpeed = 0.0f;
            float NormalImpulse = 0.0f;
            uint32_t SelfSurfaceTag = 0;
            uint32_t OtherSurfaceTag = 0;
            uint32_t SelfSubShapeIndex = 0;
            uint32_t OtherSubShapeIndex = 0;
            bool IsTrigger = false;
            PhysicsContactEventType Type = PhysicsContactEventType::Enter;
        };

        struct ScenePhysicsBridgeScratch {
            std::vector<PhysicsContactEvent> RawEvents;
            std::vector<SortedContactDispatch> Dispatches;
            std::vector<UUID> SlotIDs;
            std::vector<WindBodyForceEntry> WindEntries;
        };

        ScenePhysicsBridgeScratch& GetPhysicsBridgeScratch(SceneData& scene) {
            auto& registry = scene.GetRegistry();
            if (auto* existing = registry.ctx().find<ScenePhysicsBridgeScratch>()) {
                return *existing;
            }
            return registry.ctx().emplace<ScenePhysicsBridgeScratch>();
        }

        glm::quat ExtractRotationFromMatrix(const glm::mat4& m, glm::vec3* outAbsScale = nullptr) {
            auto axes = glm::mat3(m);
            glm::vec3 absScale(1.0f);
            for (int axis = 0; axis < 3; ++axis) {
                const float length = glm::length(axes[axis]);
                absScale[axis] = std::max(0.005f, std::isfinite(length) ? length : 1.0f);
                axes[axis] = length > 1e-6f ? axes[axis] / length : glm::vec3(axis == 0, axis == 1, axis == 2);
            }
            if (glm::determinant(axes) < 0.0f) {
                axes[0] = -axes[0];
            }
            if (outAbsScale) *outAbsScale = absScale;
            return glm::normalize(glm::quat_cast(axes));
        }

        bool ComputeEntityWorldPoseAndScale(SceneData& scene, entt::entity entityID,
                                            glm::vec3& outPos, glm::quat& outRot,
                                            glm::vec3* outAbsScale = nullptr) {
            const auto world = scene.RecomputeWorldTransform(entityID);
            if (!IsFiniteMatrix(world)) return false;
            outRot = ExtractRotationFromMatrix(world, outAbsScale);
            outPos = glm::vec3(world[3]);
            return IsFiniteVec3(outPos) && IsFiniteQuat(outRot);
        }

        bool ComputeEntityWorldPoseAndScaleD(SceneData& scene, entt::entity entityID,
                                             glm::dvec3& outPosD, glm::quat& outRot,
                                             glm::vec3* outAbsScale = nullptr) {
            const auto world = scene.RecomputeWorldTransform(entityID);
            if (!IsFiniteMatrix(world)) return false;
            outRot = ExtractRotationFromMatrix(world, outAbsScale);
            if (const auto* tc = scene.GetRegistry().try_get<TransformComponent>(entityID)) {
                outPosD = tc->GetWorldTranslationD();
            } else {
                outPosD = glm::dvec3(world[3]);
            }
            return std::isfinite(outPosD.x) && std::isfinite(outPosD.y) && std::isfinite(outPosD.z) && IsFiniteQuat(outRot);
        }

        bool ComputeEntityWorldPose(SceneData& scene, entt::entity entityID,
                                    glm::vec3& outPos, glm::quat& outRot) {
            return ComputeEntityWorldPoseAndScale(scene, entityID, outPos, outRot, nullptr);
        }

        PhysicsMaterial ResolveShapeMaterial(const CollisionShape3D& shape, u64& outAssetID) {
            PhysicsMaterial mat;
            mat.Friction = std::max(0.0f, std::isfinite(shape.Friction) ? shape.Friction : 0.5f);
            mat.Restitution = std::clamp(std::isfinite(shape.Restitution) ? shape.Restitution : 0.0f, 0.0f, 1.0f);
            mat.Density = (std::isfinite(shape.Density) && shape.Density > 0.0f) ? shape.Density : 1000.0f;
            mat.SurfaceTag = shape.SurfaceTag.empty() ? "Default" : shape.SurfaceTag;
            mat.FrictionCombine = shape.FrictionCombine;
            mat.RestitutionCombine = shape.RestitutionCombine;
            outAssetID = static_cast<u64>(shape.PhysicsMaterialAsset);

            std::filesystem::path resolvedPath;
            if (shape.PhysicsMaterialAsset != UUID(0)) {
                resolvedPath = AssetManager::GetAssetPath(shape.PhysicsMaterialAsset);
            }
            if (resolvedPath.empty() && !shape.PhysicsMaterialPath.empty()) {
                std::filesystem::path candidate(shape.PhysicsMaterialPath);
                if (FileSystem::Exists(candidate)) {
                    resolvedPath = candidate;
                } else if (candidate.is_relative() && !AssetManager::GetAssetDirectory().empty()) {
                    const std::filesystem::path inAssets = AssetManager::GetAssetDirectory() / candidate;
                    if (FileSystem::Exists(inAssets)) {
                        resolvedPath = inAssets;
                    }
                }
                if (outAssetID == 0 && !resolvedPath.empty()) {
                    outAssetID = static_cast<u64>(AssetManager::GetAssetUUID(resolvedPath));
                }
            }

            if (!resolvedPath.empty()) {
                PhysicsMaterial loaded;
                if (PhysicsMaterial::Load(resolvedPath, loaded)) {
                    loaded.Friction = std::max(0.0f, std::isfinite(loaded.Friction) ? loaded.Friction : mat.Friction);
                    loaded.Restitution = std::clamp(std::isfinite(loaded.Restitution) ? loaded.Restitution : mat.Restitution, 0.0f, 1.0f);
                    if (!std::isfinite(loaded.Density) || loaded.Density <= 0.0f) {
                        loaded.Density = mat.Density;
                    }
                    if (loaded.SurfaceTag.empty()) {
                        loaded.SurfaceTag = mat.SurfaceTag;
                    }
                    mat = std::move(loaded);
                }
            }
            return mat;
        }

        u32 ComputeSubShapeUserData(std::string_view tag, entt::entity fallbackEntity) {
            if (!tag.empty()) {
                return SurfaceTagRegistry::ComputeTagId(tag);
            }
            return static_cast<u32>(fallbackEntity);
        }

        struct BuiltSubShapeEntry {
            CompoundSubShapeDesc Desc;
            CollisionShapeType SourceType = CollisionShapeType::Box;
            PhysicsMaterial ResolvedMaterial;
            u64 ResolvedMaterialAssetID = 0;
            std::shared_ptr<const KiteMeshSource> OwnedMeshSource;
        };

        bool BuildSubShapeEntryFromCollider(SceneData& scene,
                                            entt::entity sourceEntity,
                                            const CollisionShape3D& rawShape,
                                            const glm::vec3& relPos,
                                            const glm::quat& relRot,
                                            const glm::vec3& absScale,
                                            std::string_view subShapeTag,
                                            BuiltSubShapeEntry& outEntry) {
            auto& registry = scene.GetRegistry();
            CollisionShape3D effectiveShape = rawShape;
            std::shared_ptr<const KiteMeshSource> resolvedMeshSource;
            if (effectiveShape.AutoFitToMesh &&
                effectiveShape.ShapeType != CollisionShapeType::ConvexHull &&
                effectiveShape.ShapeType != CollisionShapeType::Mesh &&
                effectiveShape.ShapeType != CollisionShapeType::Plane &&
                registry.all_of<MeshInstance3D>(sourceEntity)) {
                if (auto src = ResolveMeshSourceCPU(registry.get<MeshInstance3D>(sourceEntity))) {
                    FitColliderToMeshSource(*src, effectiveShape);
                }
            }

            u64 resolvedMaterialAssetID = 0;
            const PhysicsMaterial resolvedMat = ResolveShapeMaterial(effectiveShape, resolvedMaterialAssetID);
            outEntry.SourceType = effectiveShape.ShapeType;
            outEntry.ResolvedMaterial = resolvedMat;
            outEntry.ResolvedMaterialAssetID = resolvedMaterialAssetID;
            outEntry.Desc.IsTrigger = effectiveShape.IsTrigger;
            outEntry.Desc.SurfaceTag = resolvedMat.SurfaceTag;
            outEntry.Desc.SubShapeUserData = ComputeSubShapeUserData(subShapeTag, sourceEntity);

            auto& shapeDesc = outEntry.Desc.Shape;
            shapeDesc.HasCustomMaterial = true;
            shapeDesc.IsTrigger = effectiveShape.IsTrigger;
            shapeDesc.MaterialAssetID = resolvedMaterialAssetID;
            shapeDesc.SurfaceTagId = SurfaceTagRegistry::ComputeTagId(resolvedMat.SurfaceTag);
            shapeDesc.Friction = resolvedMat.Friction;
            shapeDesc.Restitution = resolvedMat.Restitution;
            shapeDesc.Density = resolvedMat.Density;
            shapeDesc.FrictionCombine = resolvedMat.FrictionCombine;
            shapeDesc.RestitutionCombine = resolvedMat.RestitutionCombine;

            const glm::vec3 safeLocalOff = IsFiniteVec3(effectiveShape.Offset) ? effectiveShape.Offset : glm::vec3(0.0f);
            const glm::quat safeLocalRot = IsFiniteQuat(effectiveShape.Rotation)
                ? glm::normalize(effectiveShape.Rotation)
                : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            shapeDesc.Offset = relPos + relRot * (safeLocalOff * absScale);
            shapeDesc.Rotation = glm::normalize(relRot * safeLocalRot);

            switch (effectiveShape.ShapeType) {
                case CollisionShapeType::Box: {
                    shapeDesc.Kind = PhysicsShapeKind::Box;
                    const glm::vec3 safeExtent = IsFiniteVec3(effectiveShape.HalfExtent) ? glm::abs(effectiveShape.HalfExtent) : glm::vec3(0.5f);
                    shapeDesc.HalfExtent = glm::max(safeExtent * absScale, glm::vec3(0.005f));
                    return true;
                }
                case CollisionShapeType::Sphere: {
                    shapeDesc.Kind = PhysicsShapeKind::Sphere;
                    const f32 safeRadius = std::isfinite(effectiveShape.Radius) ? std::abs(effectiveShape.Radius) : 0.5f;
                    const f32 uniformScale = std::max({ absScale.x, absScale.y, absScale.z });
                    shapeDesc.Radius = std::max(0.005f, safeRadius * uniformScale);
                    return true;
                }
                case CollisionShapeType::Capsule: {
                    shapeDesc.Kind = PhysicsShapeKind::Capsule;
                    const u8 axis = (effectiveShape.CapsuleAxis <= 2u) ? effectiveShape.CapsuleAxis : 1u;
                    shapeDesc.CapsuleAxis = axis;
                    const f32 safeHalfHeight = std::isfinite(effectiveShape.HalfHeight) ? std::abs(effectiveShape.HalfHeight) : 0.5f;
                    const f32 safeRadius = std::isfinite(effectiveShape.Radius) ? std::abs(effectiveShape.Radius) : 0.5f;
                    const f32 axisScale = (axis == 0u) ? absScale.x : ((axis == 2u) ? absScale.z : absScale.y);
                    const f32 radScale = (axis == 0u)
                        ? std::max(absScale.y, absScale.z)
                        : ((axis == 2u) ? std::max(absScale.x, absScale.y) : std::max(absScale.x, absScale.z));
                    shapeDesc.HalfHeight = std::max(0.005f, safeHalfHeight * axisScale);
                    shapeDesc.Radius = std::max(0.005f, safeRadius * radScale);
                    return true;
                }
                case CollisionShapeType::Cylinder: {
                    shapeDesc.Kind = PhysicsShapeKind::Cylinder;
                    const f32 safeHalfHeight = std::isfinite(effectiveShape.HalfHeight) ? std::abs(effectiveShape.HalfHeight) : 0.5f;
                    const f32 safeRadius = std::isfinite(effectiveShape.Radius) ? std::abs(effectiveShape.Radius) : 0.5f;
                    shapeDesc.HalfHeight = std::max(0.005f, safeHalfHeight * absScale.y);
                    shapeDesc.Radius = std::max(0.005f, safeRadius * std::max(absScale.x, absScale.z));
                    return true;
                }
                case CollisionShapeType::Plane: {
                    shapeDesc.Kind = PhysicsShapeKind::Plane;
                    shapeDesc.PlaneNormal = glm::vec3(0.0f, 1.0f, 0.0f);
                    const f32 rawHalfExtent = (std::isfinite(effectiveShape.HalfExtent.x) && effectiveShape.HalfExtent.x > 0.0f)
                        ? effectiveShape.HalfExtent.x
                        : 100.0f;
                    shapeDesc.PlaneHalfExtent = std::max(0.005f, rawHalfExtent * std::max(absScale.x, absScale.z));
                    return true;
                }
                case CollisionShapeType::Cone: {
                    shapeDesc.Kind = PhysicsShapeKind::Cone;
                    const f32 safeHalfHeight = std::isfinite(effectiveShape.HalfHeight) ? std::abs(effectiveShape.HalfHeight) : 0.5f;
                    const f32 safeRadius = std::isfinite(effectiveShape.Radius) ? std::abs(effectiveShape.Radius) : 0.5f;
                    shapeDesc.HalfHeight = std::max(0.005f, safeHalfHeight * absScale.y);
                    shapeDesc.Radius = std::max(0.005f, safeRadius * std::max(absScale.x, absScale.z));
                    return true;
                }
                case CollisionShapeType::ConvexHull:
                case CollisionShapeType::Mesh: {
                    shapeDesc.Kind = (effectiveShape.ShapeType == CollisionShapeType::ConvexHull)
                        ? PhysicsShapeKind::ConvexHull
                        : PhysicsShapeKind::Mesh;
                    shapeDesc.Scale = absScale;
                    shapeDesc.CookedShapePath = effectiveShape.CookedShapePath;
                    if (shapeDesc.CookedShapePath.empty()) {
                        if (const auto manifest = CookManifest::GetMounted()) {
                            std::string authoredMeshRef;
                            if (registry.all_of<MeshInstance3D>(sourceEntity)) {
                                const auto& mi = registry.get<MeshInstance3D>(sourceEntity);
                                if (!mi.AssetPath.empty()) {
                                    authoredMeshRef = CookManifest::NormalizeRef(mi.AssetPath);
                                }
                            }
                            if (!authoredMeshRef.empty()) {
                                const char* kindTag = (shapeDesc.Kind == PhysicsShapeKind::ConvexHull)
                                    ? "ConvexHull"
                                    : "Mesh";
                                if (const auto* physEntry = manifest->FindPhysicsShape(authoredMeshRef, kindTag)) {
                                    shapeDesc.CookedShapePath = physEntry->DerivedPath;
                                }
                            }
                        }
                    }
                    const bool hasCooked = !shapeDesc.CookedShapePath.empty();
                    if (!hasCooked || !FileSystem::IsStrictPackageMode()) {
                        if (registry.all_of<MeshInstance3D>(sourceEntity)) {
                            resolvedMeshSource = ResolveMeshSourceCPU(registry.get<MeshInstance3D>(sourceEntity));
                        }
                    }
                    if (!hasCooked) {
                        if (!registry.all_of<MeshInstance3D>(sourceEntity)) {
                            KITE_CORE_WARN("ScenePhysicsBridge: entity {0} requires MeshInstance3D or CookedShapePath for ConvexHull/Mesh collider",
                                           static_cast<u32>(sourceEntity));
                            return false;
                        }
                        if (!resolvedMeshSource || resolvedMeshSource->Vertices.empty()) {
                            KITE_CORE_WARN("ScenePhysicsBridge: entity {0} has no valid MeshSourceData for ConvexHull/Mesh collider",
                                           static_cast<u32>(sourceEntity));
                            return false;
                        }
                        if (effectiveShape.ShapeType == CollisionShapeType::Mesh && resolvedMeshSource->Indices.size() < 3) {
                            KITE_CORE_WARN("ScenePhysicsBridge: entity {0} Mesh collider requires triangle indices",
                                           static_cast<u32>(sourceEntity));
                            return false;
                        }
                    }
                    if (resolvedMeshSource && !resolvedMeshSource->Vertices.empty()) {
                        if (effectiveShape.ShapeType != CollisionShapeType::Mesh || resolvedMeshSource->Indices.size() >= 3) {
                            shapeDesc.GeometryHash = MeshSourceRevision(*resolvedMeshSource);
                            outEntry.OwnedMeshSource = std::move(resolvedMeshSource);
                            outEntry.Desc.MeshVertices = outEntry.OwnedMeshSource->Vertices;
                            outEntry.Desc.MeshIndices = outEntry.OwnedMeshSource->Indices;
                        }
                    }
                    return true;
                }
                default:
                    return false;
            }
        }

        void AppendEntitySubShapes(SceneData& scene,
                                   entt::entity sourceEntity,
                                   const glm::vec3& relPos,
                                   const glm::quat& relRot,
                                   const glm::vec3& absScale,
                                   std::vector<BuiltSubShapeEntry>& outEntries) {
            const auto& registry = scene.GetRegistry();
            if (const auto* cs = registry.try_get<CollisionShape3D>(sourceEntity)) {
                BuiltSubShapeEntry entry;
                if (BuildSubShapeEntryFromCollider(scene, sourceEntity, *cs, relPos, relRot, absScale, {}, entry)) {
                    outEntries.push_back(std::move(entry));
                }
            }
            if (const auto* cc = registry.try_get<CompoundCollider3D>(sourceEntity)) {
                for (const auto& sub : cc->SubShapes) {
                    BuiltSubShapeEntry entry;
                    if (BuildSubShapeEntryFromCollider(
                            scene, sourceEntity, sub.ToCollisionShape3D(), relPos, relRot, absScale, sub.SubShapeTag, entry)) {
                        outEntries.push_back(std::move(entry));
                    }
                }
            }
        }

        void CollectDescendantSubShapes(SceneData& scene,
                                        entt::entity currentParent,
                                        const glm::mat4& rootRigidInv,
                                        bool isRuntime,
                                        std::unordered_set<entt::entity>& visited,
                                        std::vector<BuiltSubShapeEntry>& outEntries,
                                        bool& outHasChildShapes) {
            const auto& registry = scene.GetRegistry();
            const auto* hc = registry.try_get<HierarchyComponent>(currentParent);
            if (!hc) return;

            for (const entt::entity childID : hc->Children) {
                if (childID == entt::null || !registry.valid(childID) || !visited.insert(childID).second) {
                    continue;
                }
                // Stop traversal cleanly at nested RigidBody3D boundaries.
                if (registry.all_of<RigidBody3D>(childID)) {
                    continue;
                }
                if (IsEntityActive(registry, childID, isRuntime) &&
                    registry.all_of<TransformComponent>(childID) &&
                    (registry.all_of<CollisionShape3D>(childID) || registry.all_of<CompoundCollider3D>(childID))) {
                    const glm::mat4 childWorld = scene.RecomputeWorldTransform(childID);
                    if (IsFiniteMatrix(childWorld)) {
                        const glm::mat4 relMatrix = rootRigidInv * childWorld;
                        glm::vec3 childScale(1.0f);
                        const glm::quat relRot = ExtractRotationFromMatrix(relMatrix, &childScale);
                        const glm::vec3 relPos = glm::vec3(relMatrix[3]);
                        if (IsFiniteVec3(relPos) && IsFiniteQuat(relRot)) {
                            const size_t beforeCount = outEntries.size();
                            AppendEntitySubShapes(scene, childID, relPos, relRot, childScale, outEntries);
                            if (outEntries.size() > beforeCount) {
                                outHasChildShapes = true;
                            }
                        }
                    }
                }
                CollectDescendantSubShapes(scene, childID, rootRigidInv, isRuntime, visited, outEntries, outHasChildShapes);
            }
        }

        bool SubtreeContainsCollider(const entt::registry& registry,
                                     entt::entity entityID,
                                     bool stopAtRigidBody,
                                     std::unordered_set<entt::entity>& visited) {
            if (entityID == entt::null || !registry.valid(entityID) || !visited.insert(entityID).second) {
                return false;
            }
            if (stopAtRigidBody && registry.all_of<RigidBody3D>(entityID)) {
                return false;
            }
            if (registry.all_of<CollisionShape3D>(entityID)) {
                return true;
            }
            if (const auto* cc = registry.try_get<CompoundCollider3D>(entityID); cc && !cc->SubShapes.empty()) {
                return true;
            }
            const auto* hc = registry.try_get<HierarchyComponent>(entityID);
            if (!hc) return false;
            for (const entt::entity ch : hc->Children) {
                if (SubtreeContainsCollider(registry, ch, true, visited)) {
                    return true;
                }
            }
            return false;
        }

        bool SubtreeContainsMeshShape(const entt::registry& registry,
                                      entt::entity entityID,
                                      bool stopAtRigidBody,
                                      std::unordered_set<entt::entity>& visited) {
            if (entityID == entt::null || !registry.valid(entityID) || !visited.insert(entityID).second) {
                return false;
            }
            if (stopAtRigidBody && registry.all_of<RigidBody3D>(entityID)) {
                return false;
            }
            if (const auto* cs = registry.try_get<CollisionShape3D>(entityID);
                cs && cs->ShapeType == CollisionShapeType::Mesh) {
                return true;
            }
            if (const auto* cc = registry.try_get<CompoundCollider3D>(entityID)) {
                for (const auto& sub : cc->SubShapes) {
                    if (sub.ShapeType == CollisionShapeType::Mesh) return true;
                }
            }
            const auto* hc = registry.try_get<HierarchyComponent>(entityID);
            if (!hc) return false;
            for (const entt::entity ch : hc->Children) {
                if (SubtreeContainsMeshShape(registry, ch, true, visited)) {
                    return true;
                }
            }
            return false;
        }

        void SyncTeleportedRuntimePose(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene,
                                       const glm::vec3& originWorldPos, const glm::quat& originWorldRot,
                                       bool resetVelocity) {
            auto& registry = scene.GetRegistry();
            const bool isRuntime = scene.IsRuntimeSimulationActive();
            const bool entityActive = IsEntityActive(registry, entityID, isRuntime);

            if (physicsScene && registry.all_of<RigidBody3D>(entityID)) {
                const auto& rb = registry.get<RigidBody3D>(entityID);
                if (!rb.RuntimeBodyID.IsInvalid() && physicsScene->IsBodyAlive(rb.RuntimeBodyID)) {
                    const bool activate = (rb.MotionType != BodyMotionType::Static) &&
                        entityActive && physicsScene->IsBodyInSimulation(rb.RuntimeBodyID);
                    physicsScene->SetBodyPositionAndRotation(rb.RuntimeBodyID, originWorldPos, originWorldRot, activate);
                    if (resetVelocity) {
                        physicsScene->ClearQueuedImpulses(rb.RuntimeBodyID);
                        if (rb.MotionType != BodyMotionType::Static) {
                            physicsScene->SetLinearVelocity(rb.RuntimeBodyID, glm::vec3(0.0f));
                            physicsScene->SetAngularVelocity(rb.RuntimeBodyID, glm::vec3(0.0f));
                        }
                    }
                }
            }

            if (registry.all_of<CharacterControllerComponent>(entityID)) {
                auto& ccc = registry.get<CharacterControllerComponent>(entityID);
                if (ccc.RuntimeController) {
                    ccc.RuntimeController->SetPosition(originWorldPos);
                    ccc.RuntimeController->SetRotation(originWorldRot);
                    if (resetVelocity) {
                        ccc.RuntimeController->SetLinearVelocity(glm::vec3(0.0f));
                        ccc.Velocity = glm::vec3(0.0f);
                        ccc.VerticalVelocity = 0.0f;
                        ccc.CurrentSpeed = 0.0f;
                        ccc.JumpRequested = false;
                    }
                }
                SceneCharacterBridge::NotifyCharacterTeleported(scene, entityID);
            }

            if (auto* rtScene = scene.GetRuntimeScene()) {
                rtScene->NotifyTransformDiscontinuity(entityID);
            }
        }

        struct BodyEntityIndex {
            struct PoseSlot {
                uint32_t Epoch = 0;
                uint32_t Index = 0;
            };

            std::unordered_map<PhysicsBodyHandle, entt::entity> Entities;
            std::unordered_map<entt::entity, PhysicsBodyHandle> Bodies;
            entt::sparse_set KinematicEntities;
            std::vector<BodyID> ActiveBodyScratch;
            std::vector<BodyID> JustDeactivatedScratch;
            std::vector<PhysicsBodyHandle> DirtyDynamicBodiesScratch;
            std::vector<BodyPoseResult> DirtyDynamicPosesScratch;
            std::vector<PoseSlot> DirtyPoseEntitySlots;
            uint32_t SyncPoseEpoch = 0;
            PhysicsSyncStats LastStats;

            static void Unbind(entt::registry& registry, entt::entity entity) {
                auto& index = registry.ctx().get<BodyEntityIndex>();
                index.KinematicEntities.remove(entity);
                const auto body = index.Bodies.find(entity);
                if (body == index.Bodies.end()) return;
                const auto owner = index.Entities.find(body->second);
                if (owner != index.Entities.end() && owner->second == entity) index.Entities.erase(owner);
                index.Bodies.erase(body);
            }

            static void Bind(entt::registry& registry, entt::entity entity) {
                Unbind(registry, entity);
                const auto& rb = registry.get<RigidBody3D>(entity);
                const auto body = rb.RuntimeBodyID;
                if (body.IsInvalid()) return;
                auto& index = registry.ctx().get<BodyEntityIndex>();
                index.Entities.insert_or_assign(body, entity);
                index.Bodies.emplace(entity, body);
                if (rb.MotionType == BodyMotionType::Kinematic &&
                    !registry.all_of<CharacterControllerComponent>(entity)) {
                    index.KinematicEntities.push(entity);
                }
            }
        };
    }

    void ScenePhysicsBridge::InitializeBodyIndex(SceneData& scene) {
        auto& registry = scene.GetRegistry();
        if (registry.ctx().contains<BodyEntityIndex>()) return;
        registry.ctx().emplace<BodyEntityIndex>();
        registry.on_construct<RigidBody3D>().connect<&BodyEntityIndex::Bind>();
        registry.on_update<RigidBody3D>().connect<&BodyEntityIndex::Bind>();
        registry.on_destroy<RigidBody3D>().connect<&BodyEntityIndex::Unbind>();
    }

    PhysicsSyncStats ScenePhysicsBridge::GetLastSyncStats(const SceneData& scene) {
        const auto* index = scene.GetRegistry().ctx().find<BodyEntityIndex>();
        return index ? index->LastStats : PhysicsSyncStats{};
    }

    void ScenePhysicsBridge::SyncKinematicBodies(SceneData& scene, PhysicsScene* physicsScene, float fixedDt) {
        if (!physicsScene || !scene.CanMutate() || !std::isfinite(fixedDt) || fixedDt <= 0.0f) return;
        InitializeBodyIndex(scene);
        auto& registry = scene.GetRegistry();
        auto& bodyIndex = registry.ctx().get<BodyEntityIndex>();
        if (bodyIndex.KinematicEntities.empty()) return;

        constexpr float kTeleportThresholdSq = 25.0f; // > 5m in a single fixed tick snaps cleanly instead of extreme velocity
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        std::vector<entt::entity> sortedKinematics;
        sortedKinematics.reserve(bodyIndex.KinematicEntities.size());
        for (const entt::entity entity : bodyIndex.KinematicEntities) {
            sortedKinematics.push_back(entity);
        }
        std::sort(sortedKinematics.begin(), sortedKinematics.end(), [&](entt::entity a, entt::entity b) {
            const u64 ua = registry.all_of<IDComponent>(a) ? static_cast<u64>(registry.get<IDComponent>(a).ID) : 0ull;
            const u64 ub = registry.all_of<IDComponent>(b) ? static_cast<u64>(registry.get<IDComponent>(b).ID) : 0ull;
            if (ua != ub) return ua < ub;
            return entt::to_entity(a) < entt::to_entity(b);
        });
        for (const entt::entity entity : sortedKinematics) {
            if (!registry.valid(entity) || !registry.all_of<RigidBody3D, TransformComponent>(entity)) continue;
            if (registry.all_of<CharacterControllerComponent>(entity)) continue;
            const auto& rb = registry.get<RigidBody3D>(entity);
            if (rb.MotionType != BodyMotionType::Kinematic || rb.RuntimeBodyID.IsInvalid()) continue;
            if (!IsEntityActive(registry, entity, isRuntime) || !physicsScene->IsBodyInSimulation(rb.RuntimeBodyID)) continue;

            glm::dvec3 targetPosD(0.0);
            glm::quat targetRot(1.0f, 0.0f, 0.0f, 0.0f);
            if (!ComputeEntityWorldPoseAndScaleD(scene, entity, targetPosD, targetRot)) continue;

            const glm::dvec3 currentPosD = physicsScene->GetBodyPositionD(rb.RuntimeBodyID);
            const glm::quat currentRot = glm::normalize(physicsScene->GetBodyRotation(rb.RuntimeBodyID));
            const glm::dvec3 posDeltaD = targetPosD - currentPosD;
            const double posDeltaSq = glm::dot(posDeltaD, posDeltaD);
            const float rotDot = std::abs(glm::dot(targetRot, currentRot));

            if (posDeltaSq > static_cast<double>(kTeleportThresholdSq)) {
                physicsScene->SetBodyPositionAndRotationD(rb.RuntimeBodyID, targetPosD, targetRot, true);
                physicsScene->SetLinearVelocity(rb.RuntimeBodyID, glm::vec3(0.0f));
                physicsScene->SetAngularVelocity(rb.RuntimeBodyID, glm::vec3(0.0f));
            } else if (posDeltaSq > 1e-10 || rotDot < (1.0f - 1e-6f)) {
                physicsScene->MoveKinematicD(rb.RuntimeBodyID, targetPosD, targetRot, fixedDt);
            } else {
                const glm::vec3 curLinVel = physicsScene->GetLinearVelocity(rb.RuntimeBodyID);
                const glm::vec3 curAngVel = physicsScene->GetAngularVelocity(rb.RuntimeBodyID);
                if (glm::dot(curLinVel, curLinVel) > 1e-8f || glm::dot(curAngVel, curAngVel) > 1e-8f) {
                    physicsScene->SetLinearVelocity(rb.RuntimeBodyID, glm::vec3(0.0f));
                    physicsScene->SetAngularVelocity(rb.RuntimeBodyID, glm::vec3(0.0f));
                }
            }
        }
    }

    void ScenePhysicsBridge::SynchronizeTransforms(SceneData& scene, PhysicsScene* physicsScene) {
        if (!physicsScene || !scene.CanMutate()) return;
        InitializeBodyIndex(scene);
        auto& registry = scene.GetRegistry();
        auto& bodyIndex = registry.ctx().get<BodyEntityIndex>();
        uint32_t justDeactivatedSynced = 0;
        uint32_t activeBodiesSynced = 0;

        ++bodyIndex.SyncPoseEpoch;
        if (bodyIndex.SyncPoseEpoch == 0) {
            for (auto& slot : bodyIndex.DirtyPoseEntitySlots) {
                slot.Epoch = 0;
            }
            bodyIndex.SyncPoseEpoch = 1;
        }
        const uint32_t epoch = bodyIndex.SyncPoseEpoch;
        bodyIndex.DirtyDynamicBodiesScratch.clear();

        auto queueDynamicEntity = [&](BodyID bodyID, uint32_t& statCounter) {
            const auto entity = FindEntityByBodyID(scene, bodyID);
            if (!entity) return;
            const entt::entity handle = static_cast<entt::entity>(entity);
            if (registry.all_of<CharacterControllerComponent>(handle)) return;
            const auto* body = registry.try_get<RigidBody3D>(handle);
            if (!body || body->MotionType != BodyMotionType::Dynamic || body->RuntimeBodyID.IsInvalid()) return;

            scene.MarkTransformDirty(handle);
            ++statCounter;

            const uint32_t entitySlot = static_cast<uint32_t>(entt::to_entity(handle));
            if (entitySlot >= bodyIndex.DirtyPoseEntitySlots.size()) {
                bodyIndex.DirtyPoseEntitySlots.resize(static_cast<size_t>(entitySlot) + 1u);
            }
            auto& slot = bodyIndex.DirtyPoseEntitySlots[entitySlot];
            if (slot.Epoch != epoch) {
                slot.Epoch = epoch;
                slot.Index = static_cast<uint32_t>(bodyIndex.DirtyDynamicBodiesScratch.size());
                bodyIndex.DirtyDynamicBodiesScratch.push_back(body->RuntimeBodyID);
            }
        };

        bodyIndex.JustDeactivatedScratch.clear();
        physicsScene->DrainJustDeactivatedBodies(bodyIndex.JustDeactivatedScratch);
        for (const auto bodyID : bodyIndex.JustDeactivatedScratch) {
            queueDynamicEntity(bodyID, justDeactivatedSynced);
        }

        physicsScene->GetActiveBodyIDs(bodyIndex.ActiveBodyScratch);
        for (const auto bodyID : bodyIndex.ActiveBodyScratch) {
            queueDynamicEntity(bodyID, activeBodiesSynced);
        }

        bodyIndex.LastStats.ActiveBodiesSynced = activeBodiesSynced;
        bodyIndex.LastStats.JustDeactivatedSynced = justDeactivatedSynced;
        bodyIndex.LastStats.TotalRegisteredBodies = static_cast<uint32_t>(bodyIndex.Bodies.size());

        bodyIndex.DirtyDynamicPosesScratch.resize(bodyIndex.DirtyDynamicBodiesScratch.size());
        if (!bodyIndex.DirtyDynamicBodiesScratch.empty()) {
            physicsScene->BatchReadBodyPoses(bodyIndex.DirtyDynamicBodiesScratch, bodyIndex.DirtyDynamicPosesScratch);
        }

        // Update each dynamic body pose before propagating its world pose to children.
        scene.UpdateWorldTransformsWithLocalEdits([&](entt::entity entity, const glm::mat4& inherited) {
            const auto* body = registry.try_get<RigidBody3D>(entity);
            if (!body || body->MotionType != BodyMotionType::Dynamic ||
                registry.all_of<CharacterControllerComponent>(entity) ||
                body->RuntimeBodyID.IsInvalid()) {
                return;
            }

            BodyPoseResult pose{};
            const uint32_t entitySlot = static_cast<uint32_t>(entt::to_entity(entity));
            if (entitySlot < bodyIndex.DirtyPoseEntitySlots.size() &&
                bodyIndex.DirtyPoseEntitySlots[entitySlot].Epoch == epoch) {
                pose = bodyIndex.DirtyDynamicPosesScratch[bodyIndex.DirtyPoseEntitySlots[entitySlot].Index];
            } else {
                const PhysicsBodyHandle h = body->RuntimeBodyID;
                physicsScene->BatchReadBodyPoses({ &h, 1 }, { &pose, 1 });
            }
            if (!pose.Valid) return;

            const auto local = glm::inverse(inherited) *
                (glm::translate(glm::mat4(1.0f), pose.Position) * glm::mat4_cast(pose.Rotation));
            auto& transform = registry.get<TransformComponent>(entity);
            glm::dvec3 parentWorldPosD(inherited[3]);
            if (const auto* hc = registry.try_get<HierarchyComponent>(entity);
                hc && hc->Parent != entt::null && registry.valid(hc->Parent) && hc->InheritTransform) {
                if (const auto* ptc = registry.try_get<TransformComponent>(hc->Parent)) {
                    parentWorldPosD = ptc->GetWorldTranslationD();
                }
            }
            const glm::dmat3 invInheritedRotScale = glm::inverse(glm::dmat3(inherited));
            const glm::dvec3 localPosD = invInheritedRotScale * (pose.PositionD - parentWorldPosD);
            if (transform.UseDoubleTranslation || glm::length(localPosD) > 2048.0) {
                transform.SetTranslationD(localPosD);
            } else {
                transform.Translation = glm::vec3(localPosD);
                transform.TranslationD = localPosD;
            }
            transform.Rotation = ExtractRotationFromMatrix(local);
        });
    }

    void ScenePhysicsBridge::RestoreBodies(SceneData& scene, PhysicsScene* physicsScene) {
        if (!physicsScene) return;

        auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        std::vector<entt::entity> entities;
        entities.reserve(registry.storage<RigidBody3D>().size());
        auto view = registry.view<RigidBody3D, TransformComponent>();
        for (auto entity : view) {
            entities.push_back(entity);
        }
        std::sort(entities.begin(), entities.end(), [&](entt::entity a, entt::entity b) {
            const u64 ua = registry.all_of<IDComponent>(a) ? static_cast<u64>(registry.get<IDComponent>(a).ID) : 0ull;
            const u64 ub = registry.all_of<IDComponent>(b) ? static_cast<u64>(registry.get<IDComponent>(b).ID) : 0ull;
            if (ua != ub) return ua < ub;
            return entt::to_entity(a) < entt::to_entity(b);
        });
        for (auto entity : entities) {
            const auto& rb = view.get<RigidBody3D>(entity);
            if (!rb.RuntimeBodyID.IsInvalid() && physicsScene->IsBodyAlive(rb.RuntimeBodyID)) {
                glm::dvec3 worldPosD(0.0);
                glm::quat worldRot(1.0f, 0.0f, 0.0f, 0.0f);
                if (!ComputeEntityWorldPoseAndScaleD(scene, entity, worldPosD, worldRot)) continue;
                const bool activate = (rb.MotionType != BodyMotionType::Static) &&
                    IsEntityActive(registry, entity, isRuntime) &&
                    physicsScene->IsBodyInSimulation(rb.RuntimeBodyID);
                physicsScene->SetBodyPositionAndRotationD(rb.RuntimeBodyID, worldPosD, worldRot, activate);
                physicsScene->ClearQueuedImpulses(rb.RuntimeBodyID);
                if (rb.MotionType != BodyMotionType::Static) {
                    physicsScene->SetLinearVelocity(rb.RuntimeBodyID, glm::vec3(0.0f));
                    physicsScene->SetAngularVelocity(rb.RuntimeBodyID, glm::vec3(0.0f));
                }
            }
        }
    }

    bool ScenePhysicsBridge::TeleportEntity(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene,
                                            const glm::vec3& worldPosition, const glm::quat& worldRotation,
                                            bool resetVelocity) {
        if (!scene.CanMutate()) return false;
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !registry.all_of<TransformComponent>(entityID)) return false;
        if (!IsFiniteVec3(worldPosition) || !IsFiniteQuat(worldRotation)) return false;

        const glm::quat normWorldRot = glm::normalize(worldRotation);
        const auto& tc = registry.get<TransformComponent>(entityID);
        glm::vec3 localPos = worldPosition;
        glm::quat localRot = normWorldRot;
        const glm::vec3 localScale = tc.Scale;

        if (registry.all_of<HierarchyComponent>(entityID)) {
            const auto& hc = registry.get<HierarchyComponent>(entityID);
            if (hc.Parent != entt::null && registry.valid(hc.Parent) && hc.InheritTransform) {
                const glm::mat4 parentWorld = scene.RecomputeWorldTransform(hc.Parent);
                const glm::mat4 inherited = InheritedParentTransform(parentWorld, hc);
                const float det = glm::determinant(inherited);
                if (std::abs(det) > 1e-8f) {
                    const glm::mat4 worldPose = glm::translate(glm::mat4(1.0f), worldPosition) *
                        glm::mat4_cast(normWorldRot);
                    const glm::mat4 localPose = glm::inverse(inherited) * worldPose;
                    localPos = glm::vec3(localPose[3]);
                    localRot = ExtractRotationFromMatrix(localPose);
                }
            }
        }

        if (!scene.SetLocalTransform(entityID, localPos, localRot, localScale)) return false;
        scene.RecomputeWorldTransform(entityID);
        SyncTeleportedRuntimePose(scene, entityID, physicsScene, worldPosition, normWorldRot, resetVelocity);
        return true;
    }

    bool ScenePhysicsBridge::TeleportEntityLocal(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene,
                                                 const glm::vec3& localTranslation, const glm::quat& localRotation,
                                                 const glm::vec3& localScale, bool resetVelocity) {
        if (!scene.CanMutate()) return false;
        if (!IsFiniteVec3(localTranslation) || !IsFiniteQuat(localRotation) || !IsFiniteVec3(localScale)) return false;
        const glm::quat normLocalRot = glm::normalize(localRotation);
        if (!scene.SetLocalTransform(entityID, localTranslation, normLocalRot, localScale)) return false;
        glm::vec3 worldPos(0.0f);
        glm::quat worldRot(1.0f, 0.0f, 0.0f, 0.0f);
        if (!ComputeEntityWorldPose(scene, entityID, worldPos, worldRot)) return false;
        SyncTeleportedRuntimePose(scene, entityID, physicsScene, worldPos, worldRot, resetVelocity);
        return true;
    }

    void ScenePhysicsBridge::TeardownEntityPhysics(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID)) return;

        SceneJointBridge::TeardownEntityJoints(scene, entityID, physicsScene);
        if (physicsScene) {
            if (registry.all_of<RigidBody3D>(entityID)) {
                auto& rb = registry.get<RigidBody3D>(entityID);
                if (!rb.RuntimeBodyID.IsInvalid()) {
                    physicsScene->DestroyBody(rb.RuntimeBodyID);
                    SetRuntimeBody(scene, entityID, PhysicsBodyHandle{});
                }
            }
        }
    }

    entt::entity ScenePhysicsBridge::FindEntityHandleByBodyID(const SceneData& scene, PhysicsBodyHandle handle) {
        if (handle.IsInvalid()) return entt::null;

        const auto& registry = scene.GetRegistry();
        const auto* index = registry.ctx().find<BodyEntityIndex>();
        if (!index) return entt::null;
        const auto it = index->Entities.find(handle);
        if (it == index->Entities.end()) return entt::null;
        const auto* body = registry.try_get<RigidBody3D>(it->second);
        return (body && body->RuntimeBodyID == handle) ? it->second : entt::null;
    }

    Entity ScenePhysicsBridge::FindEntityByBodyID(SceneData& scene, PhysicsBodyHandle handle) {
        const entt::entity entityID = FindEntityHandleByBodyID(scene, handle);
        return entityID != entt::null ? Entity{entityID, &scene} : Entity{};
    }

    Entity ScenePhysicsBridge::FindEntityByBodyID(SceneData& scene, BodyID bodyID) {
        return FindEntityByBodyID(scene, FromJoltBodyID(bodyID));
    }

    void ScenePhysicsBridge::SetRuntimeBody(SceneData& scene, entt::entity entityID, PhysicsBodyHandle handle) {
        InitializeBodyIndex(scene);
        scene.GetRegistry().patch<RigidBody3D>(entityID, [handle](RigidBody3D& body) {
            body.RuntimeBodyID = handle;
        });
    }

    void ScenePhysicsBridge::SetRuntimeBody(SceneData& scene, entt::entity entityID, BodyID bodyID) {
        SetRuntimeBody(scene, entityID, FromJoltBodyID(bodyID));
    }

    entt::entity ScenePhysicsBridge::FindOwningRigidBodyEntity(const SceneData& scene, entt::entity entityID) {
        const auto& registry = scene.GetRegistry();
        std::unordered_set<entt::entity> visited;
        entt::entity current = entityID;
        while (current != entt::null && registry.valid(current) && visited.insert(current).second) {
            if (registry.all_of<RigidBody3D>(current)) {
                return current;
            }
            const auto* hc = registry.try_get<HierarchyComponent>(current);
            if (!hc) break;
            current = hc->Parent;
        }
        return entt::null;
    }

    bool ScenePhysicsBridge::HasAnyColliderShape(const SceneData& scene, entt::entity entityID) {
        const auto& registry = scene.GetRegistry();
        if (entityID == entt::null || !registry.valid(entityID)) return false;
        std::unordered_set<entt::entity> visited;
        return SubtreeContainsCollider(registry, entityID, false, visited);
    }

    void ScenePhysicsBridge::CreateBodyForEntity(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene) {
        if (!physicsScene) return;

        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID)) return;

        if (!registry.all_of<RigidBody3D, TransformComponent>(entityID)) return;
        if (registry.all_of<CharacterControllerComponent>(entityID)) return;

        auto& rb = registry.get<RigidBody3D>(entityID);
        rb.IsDynamic = (rb.MotionType == BodyMotionType::Dynamic);
        if (!rb.RuntimeBodyID.IsInvalid() && physicsScene->IsBodyAlive(rb.RuntimeBodyID)) return;

        glm::dvec3 positionD(0.0);
        glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
        glm::vec3 absScale(1.0f);
        if (!ComputeEntityWorldPoseAndScaleD(scene, entityID, positionD, rotation, &absScale)) {
            KITE_CORE_WARN("ScenePhysicsBridge: skipping physics body creation for entity {0} with non-finite transform",
                           static_cast<u32>(entityID));
            return;
        }
        const glm::vec3 position(positionD);

        const bool isRuntime = scene.IsRuntimeSimulationActive();
        const auto* runtimeScene = scene.GetRuntimeScene();
        const auto* policy = registry.try_get<SimulationPolicyComponent>(entityID);
        const bool detachForDormancy = policy && policy->AllowPhysicsDetachment &&
            runtimeScene && runtimeScene->IsSimulationDormant(entityID);
        const bool startInSim = IsEntityActive(registry, entityID, isRuntime) && !detachForDormancy;
        const u8 layerIndex = GetEntityLayerIndex(registry, entityID);
        const u64 entityUserData = registry.all_of<IDComponent>(entityID)
            ? static_cast<u64>(registry.get<IDComponent>(entityID).ID)
            : 0;

        std::vector<BuiltSubShapeEntry> collected;
        AppendEntitySubShapes(
            scene,
            entityID,
            glm::vec3(0.0f),
            glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
            absScale,
            collected);

        const glm::mat4 rootRigidMatrix = glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation);
        const glm::mat4 rootRigidInv = glm::inverse(rootRigidMatrix);
        std::unordered_set<entt::entity> visitedChildren{ entityID };
        bool hasChildShapes = false;
        CollectDescendantSubShapes(scene, entityID, rootRigidInv, isRuntime, visitedChildren, collected, hasChildShapes);

        if (collected.empty()) return;

        bool hasPlaneShape = false;
        bool hasMeshShape = false;
        for (const auto& item : collected) {
            if (item.SourceType == CollisionShapeType::Plane) hasPlaneShape = true;
            if (item.SourceType == CollisionShapeType::Mesh) hasMeshShape = true;
        }
        if (hasPlaneShape && rb.MotionType != BodyMotionType::Static) {
            KITE_CORE_WARN("ScenePhysicsBridge: Plane collider on entity {0} supports Static motion only; coercing to Static",
                           static_cast<u32>(entityID));
            rb.MotionType = BodyMotionType::Static;
            rb.IsDynamic = false;
        }
        if (hasMeshShape && rb.MotionType != BodyMotionType::Static) {
            KITE_CORE_ERROR("ScenePhysicsBridge: Mesh collider on entity {0} supports Static motion only; rejecting Dynamic/Kinematic body creation.",
                            static_cast<u32>(entityID));
            TeardownEntityPhysics(scene, entityID, physicsScene);
            physicsScene->MarkBroadPhaseDirty();
            return;
        }

        const auto* explicitCompound = registry.try_get<CompoundCollider3D>(entityID);
        const bool useCompound = (explicitCompound != nullptr && !explicitCompound->SubShapes.empty()) ||
                                 hasChildShapes ||
                                 collected.size() > 1;

        BodyDesc bodyDesc;
        bodyDesc.Position = position;
        bodyDesc.PositionD = positionD;
        bodyDesc.UseDoublePosition = true;
        bodyDesc.Rotation = rotation;
        bodyDesc.IsDynamic = (rb.MotionType == BodyMotionType::Dynamic);
        bodyDesc.IsKinematic = (rb.MotionType == BodyMotionType::Kinematic);
        bodyDesc.IsDebris = rb.IsDebris;
        bodyDesc.ApplyMaterial(collected[0].ResolvedMaterial, collected[0].ResolvedMaterialAssetID);
        bodyDesc.Mass = (hasPlaneShape || hasMeshShape)
            ? 0.0f
            : ((rb.Mass > 0.0f && std::isfinite(rb.Mass)) ? std::max(0.001f, rb.Mass) : 0.0f);
        bodyDesc.AutoMassFromDensity = rb.AutoMassFromDensity;
        bodyDesc.LinearDamping = hasPlaneShape ? 0.05f : std::max(0.0f, std::isfinite(rb.LinearDamping) ? rb.LinearDamping : 0.05f);
        bodyDesc.AngularDamping = hasPlaneShape ? 0.05f : std::max(0.0f, std::isfinite(rb.AngularDamping) ? rb.AngularDamping : 0.05f);
        bodyDesc.GravityFactor = std::isfinite(rb.GravityFactor) ? rb.GravityFactor : 1.0f;
        bodyDesc.AllowSleeping = rb.AllowSleeping;
        bodyDesc.CollisionDetection = rb.CollisionDetection;
        bodyDesc.AllowedDOFs = rb.AllowedDOFs;
        bodyDesc.CenterOfMassOffset = rb.CenterOfMassOffset;
        bodyDesc.MaxLinearVelocity = rb.MaxLinearVelocity;
        bodyDesc.MaxAngularVelocity = rb.MaxAngularVelocity;
        bodyDesc.LayerIndex = layerIndex;
        bodyDesc.StartInSimulation = startInSim;
        bodyDesc.UserData = entityUserData;

        if (!useCompound) {
            bodyDesc.Shape = collected[0].Desc.Shape;
            bodyDesc.IsSensor = collected[0].Desc.IsTrigger;
            bodyDesc.MeshVertices = collected[0].Desc.MeshVertices;
            bodyDesc.MeshIndices = collected[0].Desc.MeshIndices;
        } else {
            bodyDesc.MutableCompound = (explicitCompound != nullptr && explicitCompound->AllowRuntimeShapeMutation);
            bool allTrigger = true;
            bodyDesc.CompoundSubShapes.reserve(collected.size());
            for (const auto& entry : collected) {
                allTrigger = allTrigger && entry.Desc.IsTrigger;
                bodyDesc.CompoundSubShapes.push_back(entry.Desc);
            }
            bodyDesc.IsSensor = allTrigger;
        }

        const PhysicsBodyHandle newBodyHandle = physicsScene->CreateBody(bodyDesc);
        if (!newBodyHandle.IsInvalid()) {
            SetRuntimeBody(scene, entityID, newBodyHandle);
            if (rb.AutoMassFromDensity && rb.MotionType == BodyMotionType::Dynamic) {
                const float computedMass = physicsScene->GetBodyMass(newBodyHandle);
                if (computedMass > 0.0f) {
                    registry.patch<RigidBody3D>(entityID, [computedMass](RigidBody3D& body) {
                        body.Mass = computedMass;
                    });
                }
            }
        }
    }

    void ScenePhysicsBridge::RebuildBodyForEntity(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene) {
        if (!physicsScene) return;
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID)) return;

        TeardownEntityPhysics(scene, entityID, physicsScene);
        if (registry.all_of<RigidBody3D, TransformComponent>(entityID) && HasAnyColliderShape(scene, entityID)) {
            CreateBodyForEntity(scene, entityID, physicsScene);
            SceneJointBridge::SyncEntityJoints(scene, entityID, physicsScene);
        }
        physicsScene->MarkBroadPhaseDirty();
    }

    void ScenePhysicsBridge::SyncBodyProperties(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene) {
        if (!physicsScene) return;
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !registry.all_of<RigidBody3D>(entityID)) return;

        auto& rb = registry.get<RigidBody3D>(entityID);
        rb.IsDynamic = (rb.MotionType == BodyMotionType::Dynamic);

        if (!HasAnyColliderShape(scene, entityID)) {
            TeardownEntityPhysics(scene, entityID, physicsScene);
            physicsScene->MarkBroadPhaseDirty();
            return;
        }

        const auto* shape = registry.try_get<CollisionShape3D>(entityID);
        if (shape && shape->ShapeType == CollisionShapeType::Plane && rb.MotionType != BodyMotionType::Static) {
            KITE_CORE_WARN("ScenePhysicsBridge: Plane collider on entity {0} supports Static motion only; coercing to Static",
                           static_cast<u32>(entityID));
            rb.MotionType = BodyMotionType::Static;
            rb.IsDynamic = false;
        }
        std::unordered_set<entt::entity> meshVisited;
        if (SubtreeContainsMeshShape(registry, entityID, false, meshVisited) && rb.MotionType != BodyMotionType::Static) {
            KITE_CORE_ERROR("ScenePhysicsBridge: Mesh collider on entity {0} supports Static motion only; tearing down invalid body.",
                            static_cast<u32>(entityID));
            TeardownEntityPhysics(scene, entityID, physicsScene);
            physicsScene->MarkBroadPhaseDirty();
            return;
        }

        if (rb.RuntimeBodyID.IsInvalid() || !physicsScene->IsBodyAlive(rb.RuntimeBodyID)) {
            CreateBodyForEntity(scene, entityID, physicsScene);
            physicsScene->MarkBroadPhaseDirty();
            return;
        }

        u64 resolvedMaterialAssetID = 0;
        PhysicsMaterial resolvedMat;
        bool rootIsSensor = false;
        if (shape) {
            resolvedMat = ResolveShapeMaterial(*shape, resolvedMaterialAssetID);
            rootIsSensor = shape->IsTrigger;
        } else if (const auto* cc = registry.try_get<CompoundCollider3D>(entityID); cc && !cc->SubShapes.empty()) {
            resolvedMat = ResolveShapeMaterial(cc->SubShapes.front().ToCollisionShape3D(), resolvedMaterialAssetID);
            rootIsSensor = std::all_of(cc->SubShapes.begin(), cc->SubShapes.end(), [](const auto& s) { return s.IsTrigger; });
        }

        if (!physicsScene->IsCompoundBody(rb.RuntimeBodyID) &&
            !physicsScene->DoesBodyMaterialMatch(rb.RuntimeBodyID, resolvedMat, resolvedMaterialAssetID)) {
            RebuildBodyForEntity(scene, entityID, physicsScene);
            return;
        }

        BodyPropertiesDesc desc;
        desc.IsDynamic = (rb.MotionType == BodyMotionType::Dynamic);
        desc.IsKinematic = (rb.MotionType == BodyMotionType::Kinematic);
        desc.LayerIndex = GetEntityLayerIndex(registry, entityID);
        desc.Friction = resolvedMat.Friction;
        desc.Restitution = resolvedMat.Restitution;
        desc.Mass = rb.Mass;
        desc.AutoMassFromDensity = rb.AutoMassFromDensity;
        desc.Density = resolvedMat.Density;
        desc.LinearDamping = rb.LinearDamping;
        desc.AngularDamping = rb.AngularDamping;
        desc.GravityFactor = rb.GravityFactor;
        desc.AllowSleeping = rb.AllowSleeping;
        desc.CollisionDetection = rb.CollisionDetection;
        desc.AllowedDOFs = rb.AllowedDOFs;
        desc.CenterOfMassOffset = rb.CenterOfMassOffset;
        desc.MaxLinearVelocity = rb.MaxLinearVelocity;
        desc.MaxAngularVelocity = rb.MaxAngularVelocity;
        desc.IsSensor = physicsScene->IsCompoundBody(rb.RuntimeBodyID)
            ? physicsScene->IsBodyValid(rb.RuntimeBodyID) && rootIsSensor
            : rootIsSensor;
        desc.IsDebris = rb.IsDebris;

        if (!physicsScene->UpdateBodyProperties(rb.RuntimeBodyID, desc)) {
            RebuildBodyForEntity(scene, entityID, physicsScene);
            return;
        }

        if (rb.AutoMassFromDensity && rb.MotionType == BodyMotionType::Dynamic) {
            const float computedMass = physicsScene->GetBodyMass(rb.RuntimeBodyID);
            if (computedMass > 0.0f) {
                rb.Mass = computedMass;
            }
        }

        InitializeBodyIndex(scene);
        registry.patch<RigidBody3D>(entityID);
        physicsScene->MarkBroadPhaseDirty();
    }

    void ScenePhysicsBridge::SyncBodyTransformFromECS(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene) {
        if (!physicsScene) return;
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !registry.all_of<RigidBody3D, TransformComponent>(entityID)) return;

        const auto& rb = registry.get<RigidBody3D>(entityID);
        if (rb.RuntimeBodyID.IsInvalid() || !physicsScene->IsBodyAlive(rb.RuntimeBodyID)) return;

        glm::vec3 worldPos(0.0f);
        glm::quat worldRot(1.0f, 0.0f, 0.0f, 0.0f);
        if (!ComputeEntityWorldPose(scene, entityID, worldPos, worldRot)) return;

        const bool activate = (rb.MotionType != BodyMotionType::Static) &&
            IsEntityActive(registry, entityID, scene.IsRuntimeSimulationActive()) &&
            physicsScene->IsBodyInSimulation(rb.RuntimeBodyID);
        physicsScene->SetBodyPositionAndRotation(rb.RuntimeBodyID, worldPos, worldRot, activate);
    }

    void ScenePhysicsBridge::SyncEntityState(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene) {
        if (!physicsScene) return;
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !registry.all_of<RigidBody3D>(entityID)) return;

        auto& rb = registry.get<RigidBody3D>(entityID);
        if (rb.RuntimeBodyID.IsInvalid()) return;

        const bool isRuntime = scene.IsRuntimeSimulationActive();
        const auto* runtimeScene = scene.GetRuntimeScene();
        const auto* policy = registry.try_get<SimulationPolicyComponent>(entityID);
        const bool detachForDormancy = policy && policy->AllowPhysicsDetachment &&
            runtimeScene && runtimeScene->IsSimulationDormant(entityID);
        const bool active = IsEntityActive(registry, entityID, isRuntime) && !detachForDormancy;
        const bool inSimulation = physicsScene->IsBodyInSimulation(rb.RuntimeBodyID);
        if (active && !physicsScene->IsBodyAlive(rb.RuntimeBodyID)) {
            KITE_CORE_WARN("ScenePhysicsBridge: cannot wake entity {0}; runtime body is no longer alive",
                           static_cast<u32>(entityID));
            return;
        }
        if (active && !inSimulation && registry.all_of<TransformComponent>(entityID)) {
            glm::vec3 position(0.0f);
            glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
            if (!ComputeEntityWorldPose(scene, entityID, position, rotation)) {
                KITE_CORE_WARN("ScenePhysicsBridge: refusing to attach body for entity {0} with non-finite transform",
                               static_cast<u32>(entityID));
                return;
            }
            // Prepare restored pose and velocities while detached so broad-phase insertion uses valid state.
            physicsScene->SetBodyPositionAndRotation(rb.RuntimeBodyID, position, rotation, false);
            const auto linearVel = physicsScene->GetLinearVelocity(rb.RuntimeBodyID);
            const auto angularVel = physicsScene->GetAngularVelocity(rb.RuntimeBodyID);
            if (IsFiniteVec3(linearVel)) physicsScene->SetLinearVelocity(rb.RuntimeBodyID, linearVel);
            if (IsFiniteVec3(angularVel)) physicsScene->SetAngularVelocity(rb.RuntimeBodyID, angularVel);
            if (!physicsScene->SetBodyInSimulation(rb.RuntimeBodyID, true, rb.MotionType != BodyMotionType::Static)) {
                KITE_CORE_WARN("ScenePhysicsBridge: failed to add detached body for entity {0}",
                               static_cast<u32>(entityID));
            } else {
                SceneJointBridge::SyncEntityJoints(scene, entityID, physicsScene);
            }
            return;
        }
        if (!active && inSimulation) {
            SceneJointBridge::TeardownEntityJoints(scene, entityID, physicsScene);
        }
        const bool changed = physicsScene->SetBodyInSimulation(rb.RuntimeBodyID, active, true);
        if (active && !inSimulation && changed) {
            SceneJointBridge::SyncEntityJoints(scene, entityID, physicsScene);
        }
        if ((active || detachForDormancy) && !changed) {
            KITE_CORE_WARN("ScenePhysicsBridge: failed to synchronize body state for entity {0}",
                           static_cast<u32>(entityID));
        }
    }

    void ScenePhysicsBridge::SyncEntityLayer(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene, u8 newLayer) {
        if (!physicsScene) return;
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !registry.all_of<RigidBody3D>(entityID)) return;
        const auto& rb = registry.get<RigidBody3D>(entityID);
        if (rb.RuntimeBodyID.IsInvalid()) return;
        physicsScene->SetBodyLayer(rb.RuntimeBodyID, newLayer, rb.MotionType != BodyMotionType::Static);
    }

    void ScenePhysicsBridge::DispatchContactEvents(SceneData& scene, PhysicsScene* physicsScene) {
        if (!physicsScene || !scene.CanMutate()) return;

        auto& scratch = GetPhysicsBridgeScratch(scene);
        scratch.RawEvents.clear();
        physicsScene->DrainContactEvents(scratch.RawEvents);
        if (scratch.RawEvents.empty()) return;

        auto resolveEntity = [&](u64 userData, BodyID bodyID) -> Entity {
            if (userData != 0) {
                Entity found = scene.GetEntityByUUID(UUID(userData));
                if (found) return found;
            }
            return FindEntityByBodyID(scene, bodyID);
        };

        scratch.Dispatches.clear();
        for (const auto& ev : scratch.RawEvents) {
            Entity entA = resolveEntity(ev.UserDataA, ev.BodyA);
            Entity entB = resolveEntity(ev.UserDataB, ev.BodyB);
            const u64 uuidA = entA ? static_cast<u64>(entA.GetUUID()) : ev.UserDataA;
            const u64 uuidB = entB ? static_cast<u64>(entB.GetUUID()) : ev.UserDataB;
            if (uuidA == 0 || uuidB == 0 || uuidA == uuidB) continue;

            const u64 low = std::min(uuidA, uuidB);
            const u64 high = std::max(uuidA, uuidB);

            if (entA) {
                scratch.Dispatches.push_back(SortedContactDispatch{
                    low,
                    high,
                    uuidA,
                    uuidB,
                    ev.ContactPoint,
                    ev.ContactNormal,
                    ev.RelativeImpactSpeed,
                    ev.NormalImpulse,
                    ev.SurfaceTagA,
                    ev.SurfaceTagB,
                    ev.SubShapeIndexA,
                    ev.SubShapeIndexB,
                    ev.IsTrigger,
                    ev.Type
                });
            }
            if (entB) {
                scratch.Dispatches.push_back(SortedContactDispatch{
                    low,
                    high,
                    uuidB,
                    uuidA,
                    ev.ContactPoint,
                    -ev.ContactNormal,
                    ev.RelativeImpactSpeed,
                    ev.NormalImpulse,
                    ev.SurfaceTagB,
                    ev.SurfaceTagA,
                    ev.SubShapeIndexB,
                    ev.SubShapeIndexA,
                    ev.IsTrigger,
                    ev.Type
                });
            }
        }

        std::sort(scratch.Dispatches.begin(), scratch.Dispatches.end(), [](const SortedContactDispatch& a, const SortedContactDispatch& b) {
            const auto ta = static_cast<u8>(a.Type);
            const auto tb = static_cast<u8>(b.Type);
            if (std::tie(a.LowUUID, a.HighUUID, a.SenderUUID, a.IsTrigger, ta) !=
                std::tie(b.LowUUID, b.HighUUID, b.SenderUUID, b.IsTrigger, tb)) {
                return std::tie(a.LowUUID, a.HighUUID, a.SenderUUID, a.IsTrigger, ta) <
                       std::tie(b.LowUUID, b.HighUUID, b.SenderUUID, b.IsTrigger, tb);
            }
            if (a.NormalImpulse != b.NormalImpulse) return a.NormalImpulse > b.NormalImpulse;
            return a.RelativeImpactSpeed > b.RelativeImpactSpeed;
        });
        scratch.Dispatches.erase(
            std::unique(scratch.Dispatches.begin(), scratch.Dispatches.end(), [](const SortedContactDispatch& a, const SortedContactDispatch& b) {
                return a.LowUUID == b.LowUUID &&
                       a.HighUUID == b.HighUUID &&
                       a.SenderUUID == b.SenderUUID &&
                       a.IsTrigger == b.IsTrigger &&
                       a.Type == b.Type;
            }),
            scratch.Dispatches.end());

        SceneData::IterationScope iteration(scene);
        auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        auto* runtimeScene = scene.GetRuntimeScene();

        for (const auto& d : scratch.Dispatches) {
            Entity selfEntity = scene.GetEntityByUUID(UUID(d.SenderUUID));
            if (!selfEntity) continue;
            const entt::entity handle = static_cast<entt::entity>(selfEntity);
            if (!IsEntityActive(registry, handle, isRuntime)) continue;
            if (runtimeScene && runtimeScene->IsSimulationDormant(handle)) continue;

            if (!d.IsTrigger && (d.Type == PhysicsContactEventType::Enter || d.Type == PhysicsContactEventType::Stay)) {
                SceneAudioBridge::OnPhysicsContact(
                    scene,
                    handle,
                    d.ReceiverUUID,
                    d.RelativeImpactSpeed,
                    d.NormalImpulse,
                    d.OtherSurfaceTag,
                    d.Point,
                    d.IsTrigger);
            }

            if (!registry.all_of<ScriptStackComponent>(handle)) continue;

            Entity otherEntity = scene.GetEntityByUUID(UUID(d.ReceiverUUID));
            scratch.SlotIDs.clear();
            {
                const auto& stack = registry.get<ScriptStackComponent>(handle);
                for (const auto& s : stack.Slots) scratch.SlotIDs.push_back(s.SlotID);
            }

            CollisionDetail detail;
            detail.OtherEntity = otherEntity;
            detail.ContactPoint = d.Point;
            detail.Normal = d.Normal;
            detail.RelativeImpactSpeed = d.RelativeImpactSpeed;
            detail.NormalImpulse = d.NormalImpulse;
            detail.SurfaceTagId = d.OtherSurfaceTag;
            detail.SelfSurfaceTagId = d.SelfSurfaceTag;
            detail.SubShapeIndex = d.OtherSubShapeIndex;
            detail.SelfSubShapeIndex = d.SelfSubShapeIndex;
            detail.IsTrigger = d.IsTrigger;

            for (const UUID slotID : scratch.SlotIDs) {
                if (!registry.valid(handle) || !registry.all_of<ScriptStackComponent>(handle)) break;
                auto* slot = registry.get<ScriptStackComponent>(handle).FindSlot(slotID);
                if (!slot || !slot->Enabled) continue;
                auto* instance = slot->GetInstance();
                if (!instance) continue;

                const CollisionDetail* prevDetail = runtimeScene ? runtimeScene->GetActiveCollisionDetail() : nullptr;
                struct CollisionDetailScope {
                    Scene* RuntimeScene = nullptr;
                    const CollisionDetail* Previous = nullptr;
                    ~CollisionDetailScope() {
                        if (RuntimeScene) {
                            RuntimeScene->SetActiveCollisionDetail(Previous);
                        }
                    }
                } detailScope{ runtimeScene, prevDetail };
                if (runtimeScene) {
                    runtimeScene->SetActiveCollisionDetail(&detail);
                }

                if (d.IsTrigger) {
                    switch (d.Type) {
                        case PhysicsContactEventType::Enter: instance->OnTriggerEnter(otherEntity); break;
                        case PhysicsContactEventType::Stay:  instance->OnTriggerStay(otherEntity); break;
                        case PhysicsContactEventType::Exit:  instance->OnTriggerExit(otherEntity); break;
                    }
                } else {
                    CollisionInfo info{ otherEntity, d.Point, d.Normal, d.NormalImpulse };
                    switch (d.Type) {
                        case PhysicsContactEventType::Enter: instance->OnCollisionEnter(info); break;
                        case PhysicsContactEventType::Stay:  instance->OnCollisionStay(info); break;
                        case PhysicsContactEventType::Exit:  instance->OnCollisionExit(info); break;
                    }
                }
            }
        }
    }

    void ScenePhysicsBridge::ApplyWindForces(SceneData& scene, PhysicsScene* physicsScene) {
        if (!physicsScene) return;
        const Scene* runtimeScene = scene.GetRuntimeScene();
        if (!runtimeScene) return;

        auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        const WindField& windField = runtimeScene->GetWindField();
        const double simTime = runtimeScene->GetDeterministicSimTimeSeconds();

        auto& scratch = GetPhysicsBridgeScratch(scene);
        scratch.WindEntries.clear();

        for (auto entityID : registry.view<RigidBody3D>()) {
            const auto& rb = registry.get<RigidBody3D>(entityID);
            if (!(rb.WindDragCoefficient > 0.0f) || !std::isfinite(rb.WindDragCoefficient)) continue;
            if (rb.MotionType != BodyMotionType::Dynamic) continue;
            if (!IsEntityActive(registry, entityID, isRuntime)) continue;
            if (runtimeScene->IsSimulationDormant(entityID)) continue;
            if (rb.RuntimeBodyID.IsInvalid()) continue;
            scratch.WindEntries.push_back(WindBodyForceEntry{ rb.RuntimeBodyID, rb.WindDragCoefficient });
        }

        if (!scratch.WindEntries.empty()) {
            physicsScene->ApplyWindForcesBatch(
                scratch.WindEntries,
                [&windField, simTime](const glm::vec3& com) {
                    return windField.Sample(com, simTime, 0xFFFFFFFFu).Velocity;
                },
                0.5f,
                1.0e5f);
        }
    }

}
