#include "PhysicsSceneInternal.hpp"

#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/TaperedCylinderShape.h>
#include <Jolt/Physics/Collision/Shape/PlaneShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/MutableCompoundShape.h>
#include <Jolt/Physics/Body/BodyLock.h>

#include <algorithm>
#include <cmath>

namespace Kite {

    namespace PhysicsDetail {

        static JPH::ShapeRefC WrapShapeWithOffsetRotation(const JPH::Shape* innerShape,
                                                          const glm::vec3& rawOffset,
                                                          const glm::quat& rawRotation,
                                                          const char* shapeLabel) {
            if (!innerShape) return nullptr;
            const glm::vec3 offset = IsFiniteVec3Local(rawOffset) ? rawOffset : glm::vec3(0.0f);
            const glm::quat rot = SanitizeQuatLocal(rawRotation);
            const bool hasOffset = glm::dot(offset, offset) > 1e-10f;
            const bool hasRotation = std::abs(rot.w) < (1.0f - 1e-6f);
            if (!hasOffset && !hasRotation) {
                return JPH::ShapeRefC(innerShape);
            }

            JPH::RotatedTranslatedShapeSettings rtSettings(ToJolt(offset), ToJolt(rot), innerShape);
            JPH::ShapeSettings::ShapeResult rtResult = rtSettings.Create();
            if (rtResult.HasError()) {
                KITE_CORE_ERROR("Failed to apply offset/rotation to {0} shape: {1}",
                                shapeLabel, rtResult.GetError().c_str());
                return JPH::ShapeRefC(innerShape);
            }
            return rtResult.Get();
        }

        static const char* ShapeKindLabel(PhysicsShapeKind kind) {
            switch (kind) {
                case PhysicsShapeKind::Box: return "Box";
                case PhysicsShapeKind::Sphere: return "Sphere";
                case PhysicsShapeKind::Capsule: return "Capsule";
                case PhysicsShapeKind::Cylinder: return "Cylinder";
                case PhysicsShapeKind::Cone: return "Cone";
                case PhysicsShapeKind::Plane: return "Plane";
                case PhysicsShapeKind::ConvexHull: return "ConvexHull";
                case PhysicsShapeKind::Mesh: return "Mesh";
                case PhysicsShapeKind::HeightField: return "HeightField";
            }
            return "Shape";
        }

        static JPH::ShapeRefC WrapShapeWithScaleOffsetRotation(const JPH::Shape* innerShape,
                                                               const glm::vec3& rawScale,
                                                               const glm::vec3& rawOffset,
                                                               const glm::quat& rawRotation,
                                                               const char* shapeLabel) {
            if (!innerShape) return nullptr;
            JPH::ShapeRefC currentShape(innerShape);
            const glm::vec3 safeScale(
                std::max(0.005f, std::isfinite(rawScale.x) ? std::abs(rawScale.x) : 1.0f),
                std::max(0.005f, std::isfinite(rawScale.y) ? std::abs(rawScale.y) : 1.0f),
                std::max(0.005f, std::isfinite(rawScale.z) ? std::abs(rawScale.z) : 1.0f));
            if (glm::any(glm::greaterThan(glm::abs(safeScale - glm::vec3(1.0f)), glm::vec3(1e-4f)))) {
                JPH::ScaledShapeSettings scaledSettings(currentShape.GetPtr(), ToJolt(safeScale));
                JPH::ShapeSettings::ShapeResult scaledRes = scaledSettings.Create();
                if (scaledRes.HasError()) {
                    KITE_CORE_ERROR("Failed to scale {0} shape: {1}", shapeLabel, scaledRes.GetError().c_str());
                } else {
                    currentShape = scaledRes.Get();
                }
            }
            return WrapShapeWithOffsetRotation(currentShape.GetPtr(), rawOffset, rawRotation, shapeLabel);
        }

        static JPH::RefConst<KiteJoltMaterial> BuildJoltMaterialFromDesc(const ShapeDesc& s) {
            if (!s.HasCustomMaterial && !s.IsTrigger && std::abs(s.Density - 1000.0f) <= 1e-4f) {
                return nullptr;
            }
            PhysicsMaterial mat;
            std::string resolvedTag = SurfaceTagRegistry::Get().Resolve(s.SurfaceTagId);
            if (resolvedTag.empty()) {
                resolvedTag = "Default";
            }
            mat.Name = resolvedTag;
            mat.SurfaceTag = resolvedTag;
            mat.Friction = s.Friction;
            mat.Restitution = s.Restitution;
            mat.Density = s.Density;
            mat.FrictionCombine = s.FrictionCombine;
            mat.RestitutionCombine = s.RestitutionCombine;
            return new KiteJoltMaterial(mat, s.MaterialAssetID, s.SurfaceTagId, s.IsTrigger);
        }

        static const JPH::Shape* UnwrapDecoratedLeaf(const JPH::Shape* shape) {
            while (shape && shape->GetType() == JPH::EShapeType::Decorated) {
                shape = static_cast<const JPH::DecoratedShape*>(shape)->GetInnerShape();
            }
            return shape;
        }

        static void ApplyRuntimeMaterialToRestoredLeaf(const JPH::Shape* rootShape, const ShapeDesc& s) {
            const JPH::Shape* leafConst = UnwrapDecoratedLeaf(rootShape);
            if (!leafConst) return;
            const auto joltMat = BuildJoltMaterialFromDesc(s);
            if (!joltMat) return;
            JPH::PhysicsMaterialRefC matList[1] = { JPH::PhysicsMaterialRefC(joltMat.GetPtr()) };
            auto* leaf = const_cast<JPH::Shape*>(leafConst);
            if (leaf->GetType() == JPH::EShapeType::Convex || leaf->GetType() == JPH::EShapeType::Mesh) {
                leaf->RestoreMaterialState(matList, 1u);
            }
        }

        static JPH::ShapeRefC RestoreCookedShapeInternal(std::string_view vfsPath,
                                                         const ShapeDesc* overrideDesc,
                                                         std::string* outDiagnostic) {
            if (vfsPath.empty()) {
                if (outDiagnostic) *outDiagnostic = "Empty cooked physics shape path";
                return nullptr;
            }
            const std::filesystem::path fsPath = PathFromUtf8(std::string(vfsPath));
            const std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(fsPath);
            if (bytes.empty()) {
                if (outDiagnostic) *outDiagnostic = "Cooked physics shape file missing or empty: " + std::string(vfsPath);
                return nullptr;
            }
            CookedPhysicsShapeMetaV1 meta{};
            JPH::ShapeRefC restored = PhysicsShapeSerializer::DeserializeShapeFromKTDC(bytes, &meta, outDiagnostic);
            if (!restored) {
                return nullptr;
            }
            if (overrideDesc) {
                if (overrideDesc->Kind == PhysicsShapeKind::ConvexHull &&
                    meta.ShapeKind != static_cast<uint32_t>(PhysicsShapeKind::ConvexHull)) {
                    if (outDiagnostic) *outDiagnostic = "Cooked physics shape kind mismatch (expected ConvexHull)";
                    return nullptr;
                }
                if (overrideDesc->Kind == PhysicsShapeKind::Mesh &&
                    meta.ShapeKind != static_cast<uint32_t>(PhysicsShapeKind::Mesh)) {
                    if (outDiagnostic) *outDiagnostic = "Cooked physics shape kind mismatch (expected Mesh)";
                    return nullptr;
                }
                ApplyRuntimeMaterialToRestoredLeaf(restored.GetPtr(), *overrideDesc);
                const char* label = ShapeKindLabel(overrideDesc->Kind);
                return WrapShapeWithScaleOffsetRotation(
                    restored.GetPtr(), overrideDesc->Scale, overrideDesc->Offset, overrideDesc->Rotation, label);
            }
            return restored;
        }

        static JPH::ShapeRefC BuildShapeFromDesc(const ShapeDesc& s,
                                                 std::span<const glm::vec3> meshVertices = {},
                                                 std::span<const u32> meshIndices = {},
                                                 std::atomic<u64>* cookedRestoreCounter = nullptr) {
            const char* label = ShapeKindLabel(s.Kind);
            if (!s.CookedShapePath.empty() &&
                (s.Kind == PhysicsShapeKind::ConvexHull || s.Kind == PhysicsShapeKind::Mesh)) {
                std::string cookedDiag;
                if (JPH::ShapeRefC cooked = RestoreCookedShapeInternal(s.CookedShapePath, &s, &cookedDiag)) {
                    if (cookedRestoreCounter) {
                        cookedRestoreCounter->fetch_add(1, std::memory_order_relaxed);
                    }
                    return cooked;
                }
                if (FileSystem::IsStrictPackageMode()) {
                    KITE_CORE_ERROR("Strict package mode rejected invalid/missing cooked physics shape '{0}': {1}",
                                    s.CookedShapePath, cookedDiag);
                    return nullptr;
                }
                KITE_CORE_WARN("Cooked physics shape '{0}' fallback rebuild ({1})",
                               s.CookedShapePath, cookedDiag);
            }

            JPH::ShapeSettings::ShapeResult innerResult;
            glm::quat effectiveRotation = s.Rotation;

            JPH::RefConst<JPH::PhysicsMaterial> joltMaterial = BuildJoltMaterialFromDesc(s).GetPtr();

            const float safeDensity = (std::isfinite(s.Density) && s.Density > 0.0f) ? s.Density : 1000.0f;
            switch (s.Kind) {
                case PhysicsShapeKind::Box: {
                    const float minHalfExtent = std::min({ s.HalfExtent.x, s.HalfExtent.y, s.HalfExtent.z });
                    const float convexRadius = std::min(JPH::cDefaultConvexRadius, std::max(0.0f, minHalfExtent * 0.5f));
                    JPH::BoxShapeSettings settings(ToJolt(s.HalfExtent), convexRadius, joltMaterial.GetPtr());
                    settings.SetDensity(safeDensity);
                    innerResult = settings.Create();
                    break;
                }
                case PhysicsShapeKind::Sphere: {
                    JPH::SphereShapeSettings settings(s.Radius, joltMaterial.GetPtr());
                    settings.SetDensity(safeDensity);
                    innerResult = settings.Create();
                    break;
                }
                case PhysicsShapeKind::Capsule: {
                    JPH::CapsuleShapeSettings settings(s.HalfHeight, s.Radius, joltMaterial.GetPtr());
                    settings.SetDensity(safeDensity);
                    innerResult = settings.Create();
                    if (s.CapsuleAxis == 0) {
                        effectiveRotation = effectiveRotation * glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, -1.0f));
                    } else if (s.CapsuleAxis == 2) {
                        effectiveRotation = effectiveRotation * glm::angleAxis(glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));
                    }
                    break;
                }
                case PhysicsShapeKind::Cylinder: {
                    const float minDim = std::min(s.HalfHeight, s.Radius);
                    const float convexRadius = std::min(JPH::cDefaultConvexRadius, std::max(0.0f, minDim * 0.5f));
                    JPH::CylinderShapeSettings settings(
                        s.HalfHeight, s.Radius, convexRadius, joltMaterial.GetPtr());
                    settings.SetDensity(safeDensity);
                    innerResult = settings.Create();
                    break;
                }
                case PhysicsShapeKind::Cone: {
                    JPH::TaperedCylinderShapeSettings settings(
                        s.HalfHeight, 0.0f, s.Radius, 0.0f, joltMaterial.GetPtr());
                    settings.SetDensity(safeDensity);
                    innerResult = settings.Create();
                    break;
                }
                case PhysicsShapeKind::Plane:
                    innerResult = JPH::PlaneShapeSettings(
                        JPH::Plane(ToJolt(s.PlaneNormal), 0.0f), joltMaterial.GetPtr(), s.PlaneHalfExtent).Create();
                    break;
                case PhysicsShapeKind::ConvexHull:
                    innerResult = PhysicsShapeSerializer::BuildConvexHullResult(
                        meshVertices, s.MaxConvexRadius, s.HullTolerance, safeDensity, joltMaterial.GetPtr());
                    break;
                case PhysicsShapeKind::Mesh:
                    innerResult = PhysicsShapeSerializer::BuildMeshResult(meshVertices, meshIndices, joltMaterial.GetPtr());
                    break;
                default:
                    KITE_CORE_ERROR("PhysicsScene::CreateBody unsupported ShapeKind {0}", label);
                    return nullptr;
            }

            if (innerResult.HasError()) {
                KITE_CORE_ERROR("Failed to create {0} shape: {1}", label, innerResult.GetError().c_str());
                return nullptr;
            }

            if (s.Kind == PhysicsShapeKind::ConvexHull || s.Kind == PhysicsShapeKind::Mesh) {
                return WrapShapeWithScaleOffsetRotation(innerResult.Get(), s.Scale, s.Offset, effectiveRotation, label);
            }
            return WrapShapeWithOffsetRotation(innerResult.Get(), s.Offset, effectiveRotation, label);
        }

        BodyID CreateBodyFromShape(JPH::PhysicsSystem& system,
                                   const JPH::Shape* shape,
                                   const glm::dvec3& position,
                                   const glm::quat& rotation,
                                   bool isDynamic,
                                   bool isKinematic,
                                   f32 friction,
                                   f32 restitution,
                                   bool allowSleeping,
                                   f32 mass,
                                   bool autoMassFromDensity,
                                   f32 linearDamping,
                                   f32 angularDamping,
                                   f32 gravityFactor,
                                   CollisionDetectionMode collisionDetection,
                                   u8 allowedDOFs,
                                   const glm::vec3& centerOfMassOffset,
                                   f32 maxLinearVelocity,
                                   f32 maxAngularVelocity,
                                   u8 layerIndex,
                                   bool startInSimulation,
                                   bool isSensor,
                                   u64 userData,
                                   const char* shapeLabel,
                                   bool isDebris) {
            if (!shape || !IsFiniteDVec3Local(position)) {
                KITE_CORE_ERROR("Cannot create {0} body with invalid shape or non-finite position!", shapeLabel);
                return BodyID();
            }

            JPH::EAllowedDOFs joltDofs = ToJoltAllowedDOFs(allowedDOFs);
            JPH::EMotionType motionType = isKinematic
                ? JPH::EMotionType::Kinematic
                : (isDynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static);
            if (motionType != JPH::EMotionType::Static && joltDofs == JPH::EAllowedDOFs::None) {
                KITE_CORE_WARN("PhysicsScene: AllowedDOFs == None on Dynamic/Kinematic {0} body; coercing to Static to preserve Jolt stability.", shapeLabel);
                motionType = JPH::EMotionType::Static;
                joltDofs = JPH::EAllowedDOFs::All;
            }
            const JPH::ShapeRefC finalShape = WrapCenterOfMassShape(shape, centerOfMassOffset);
            if (!finalShape) {
                KITE_CORE_ERROR("Cannot create {0} body with null final shape!", shapeLabel);
                return BodyID();
            }
            const bool isMoving = (motionType != JPH::EMotionType::Static);
            const JPH::ObjectLayer layer = Layers::Make(isMoving, isSensor, isDebris, layerIndex);

            JPH::BodyCreationSettings bodySettings(finalShape.GetPtr(), ToJoltRVec3(position),
                                                   ToJolt(SanitizeQuatLocal(rotation)), motionType, layer);
            bodySettings.mFriction = std::max(0.0f, std::isfinite(friction) ? friction : 0.5f);
            bodySettings.mRestitution = std::clamp(std::isfinite(restitution) ? restitution : 0.0f, 0.0f, 1.0f);
            bodySettings.mLinearDamping = std::max(0.0f, std::isfinite(linearDamping) ? linearDamping : 0.05f);
            bodySettings.mAngularDamping = std::max(0.0f, std::isfinite(angularDamping) ? angularDamping : 0.05f);
            bodySettings.mGravityFactor = std::isfinite(gravityFactor) ? gravityFactor : 1.0f;
            bodySettings.mAllowSleeping = allowSleeping;
            bodySettings.mMotionQuality = (collisionDetection == CollisionDetectionMode::LinearCast)
                ? JPH::EMotionQuality::LinearCast
                : JPH::EMotionQuality::Discrete;
            bodySettings.mAllowedDOFs = joltDofs;
            bodySettings.mMaxLinearVelocity = ClampVelocityLimit(maxLinearVelocity, 500.0f);
            bodySettings.mMaxAngularVelocity = ClampVelocityLimit(maxAngularVelocity, 0.25f * 3.14159265359f * 60.0f);
            bodySettings.mIsSensor = isSensor;
            bodySettings.mUserData = userData;
            if (!autoMassFromDensity && mass > 0.0f && std::isfinite(mass) && motionType == JPH::EMotionType::Dynamic) {
                bodySettings.mMassPropertiesOverride.mMass = std::max(0.001f, mass);
                bodySettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            }

            auto& bi = system.GetBodyInterface();
            BodyID bodyID;
            if (startInSimulation) {
                const JPH::EActivation activation =
                    isMoving ? JPH::EActivation::Activate : JPH::EActivation::DontActivate;
                bodyID = bi.CreateAndAddBody(bodySettings, activation);
            } else {
                JPH::Body* created = bi.CreateBody(bodySettings);
                if (created) bodyID = created->GetID();
            }
            if (bodyID.IsInvalid()) {
                KITE_CORE_ERROR("Failed to create {0} body in physics system!", shapeLabel);
            }
            return bodyID;
        }

        static ShapeDesc PrepareShapeDesc(const ShapeDesc& rawShape,
                                          std::span<const glm::vec3> verts,
                                          std::span<const u32> indices,
                                          const std::string& surfaceTag,
                                          f32 fallbackFriction,
                                          f32 fallbackRestitution,
                                          bool isTrigger) {
            ShapeDesc shapeDesc = rawShape;
            shapeDesc.IsTrigger = shapeDesc.IsTrigger || isTrigger;
            if (!surfaceTag.empty()) {
                const u32 tagId = SurfaceTagRegistry::Get().Register(surfaceTag);
                if (!shapeDesc.HasCustomMaterial) {
                    shapeDesc.HasCustomMaterial = true;
                    shapeDesc.Friction = fallbackFriction;
                    shapeDesc.Restitution = fallbackRestitution;
                }
                if (shapeDesc.SurfaceTagId == 0u) {
                    shapeDesc.SurfaceTagId = tagId;
                }
            }
            if ((shapeDesc.Kind == PhysicsShapeKind::ConvexHull || shapeDesc.Kind == PhysicsShapeKind::Mesh) &&
                shapeDesc.GeometryHash == 0ull) {
                shapeDesc.GeometryHash = BodyDesc::ComputeGeometryHash(verts, indices);
            }
            return shapeDesc;
        }

        bool BuildCompoundLeafPoseAndShape(PhysicsShapeCache& cache,
                                           const CompoundSubShapeDesc& sub,
                                           f32 fallbackFriction,
                                           f32 fallbackRestitution,
                                           JPH::ShapeRefC& outLeafShape,
                                           glm::vec3& outOffset,
                                           glm::quat& outRotation,
                                           std::atomic<u64>* cookedRestoreCounter) {
            ShapeDesc leafDesc = PrepareShapeDesc(
                sub.Shape,
                sub.MeshVertices,
                sub.MeshIndices,
                sub.SurfaceTag,
                fallbackFriction,
                fallbackRestitution,
                sub.IsTrigger);
            outOffset = IsFiniteVec3Local(leafDesc.Offset) ? leafDesc.Offset : glm::vec3(0.0f);
            outRotation = SanitizeQuatLocal(leafDesc.Rotation);
            if (leafDesc.Kind == PhysicsShapeKind::Capsule) {
                if (leafDesc.CapsuleAxis == 0) {
                    outRotation = outRotation * glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, -1.0f));
                } else if (leafDesc.CapsuleAxis == 2) {
                    outRotation = outRotation * glm::angleAxis(glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));
                }
                leafDesc.CapsuleAxis = 1;
            }
            leafDesc.Offset = glm::vec3(0.0f);
            leafDesc.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

            outLeafShape = cache.GetOrCreate(leafDesc, [&](const ShapeDesc& s) {
                return BuildShapeFromDesc(s, sub.MeshVertices, sub.MeshIndices, cookedRestoreCounter);
            });
            return static_cast<bool>(outLeafShape);
        }

    } // namespace PhysicsDetail

    using namespace PhysicsDetail;

    u64 BodyDesc::ComputeGeometryHash(std::span<const glm::vec3> vertices, std::span<const u32> indices) {
        u64 h = 14695981039346656037ull;
        auto appendBytes = [&](const void* ptr, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(ptr);
            for (size_t i = 0; i < size; ++i) {
                h ^= bytes[i];
                h *= 1099511628211ull;
            }
        };
        const u64 vCount = static_cast<u64>(vertices.size());
        const u64 iCount = static_cast<u64>(indices.size());
        appendBytes(&vCount, sizeof(vCount));
        if (!vertices.empty()) {
            appendBytes(vertices.data(), vertices.size() * sizeof(glm::vec3));
        }
        appendBytes(&iCount, sizeof(iCount));
        if (!indices.empty()) {
            appendBytes(indices.data(), indices.size() * sizeof(u32));
        }
        return (h == 0ull) ? 1ull : h;
    }

    JPH::ShapeRefC PhysicsScene::RestoreCookedShape(std::string_view vfsPath,
                                                    const ShapeDesc* overrideDesc,
                                                    std::string* outDiagnostic) const {
        std::string localDiag;
        JPH::ShapeRefC restored = RestoreCookedShapeInternal(vfsPath, overrideDesc, &localDiag);
        if (!restored) {
            if (outDiagnostic) *outDiagnostic = localDiag;
            if (FileSystem::IsStrictPackageMode()) {
                KITE_CORE_ERROR("PhysicsScene::RestoreCookedShape failed in strict package mode for '{0}': {1}",
                                vfsPath, localDiag);
            } else {
                KITE_CORE_WARN("PhysicsScene::RestoreCookedShape failed for '{0}': {1}", vfsPath, localDiag);
            }
        } else {
            m_CookedShapeRestores.fetch_add(1, std::memory_order_relaxed);
            m_StepTelemetry.CookedShapeRestores = m_CookedShapeRestores.load(std::memory_order_relaxed);
        }
        return restored;
    }

    PhysicsBodyHandle PhysicsScene::CreateBody(const BodyDesc& desc) {
        const glm::dvec3 targetPosition = desc.UseDoublePosition ? desc.PositionD : glm::dvec3(desc.Position);
        if (!IsFiniteDVec3Local(targetPosition) ||
            !std::isfinite(desc.Rotation.w) || !std::isfinite(desc.Rotation.x) ||
            !std::isfinite(desc.Rotation.y) || !std::isfinite(desc.Rotation.z) ||
            glm::dot(desc.Rotation, desc.Rotation) <= 1e-12f) {
            KITE_CORE_ERROR("PhysicsScene::CreateBody rejected non-finite or degenerate transform.");
            return PhysicsBodyHandle{};
        }
        if (desc.CompoundSubShapes.empty()) {
            if ((desc.Shape.Kind == PhysicsShapeKind::Mesh || desc.Shape.Kind == PhysicsShapeKind::HeightField) &&
                (desc.IsDynamic || desc.IsKinematic)) {
                KITE_CORE_ERROR("PhysicsScene::CreateBody rejected Dynamic/Kinematic Mesh/HeightField collider; supports Static motion only.");
                return PhysicsBodyHandle{};
            }

            const ShapeDesc shapeDesc = PrepareShapeDesc(
                desc.Shape,
                desc.MeshVertices,
                desc.MeshIndices,
                desc.SurfaceTag,
                desc.Friction,
                desc.Restitution,
                desc.IsSensor);

            const JPH::ShapeRefC cachedShape = m_ShapeCache.GetOrCreate(shapeDesc, [&](const ShapeDesc& s) {
                return BuildShapeFromDesc(s, desc.MeshVertices, desc.MeshIndices, &m_CookedShapeRestores);
            });
            m_StepTelemetry.CookedShapeRestores = m_CookedShapeRestores.load(std::memory_order_relaxed);
            if (!cachedShape) {
                return PhysicsBodyHandle{};
            }

            const BodyID id = CreateBodyFromShape(
                m_PhysicsSystem,
                cachedShape.GetPtr(),
                targetPosition,
                desc.Rotation,
                desc.IsDynamic,
                desc.IsKinematic,
                desc.Friction,
                desc.Restitution,
                desc.AllowSleeping,
                desc.Mass,
                desc.AutoMassFromDensity,
                desc.LinearDamping,
                desc.AngularDamping,
                desc.GravityFactor,
                desc.CollisionDetection,
                desc.AllowedDOFs,
                desc.CenterOfMassOffset,
                desc.MaxLinearVelocity,
                desc.MaxAngularVelocity,
                desc.LayerIndex,
                desc.StartInSimulation,
                desc.IsSensor,
                desc.UserData,
                ShapeKindLabel(desc.Shape.Kind),
                desc.IsDebris);
            if (!id.IsInvalid()) {
                MarkBroadPhaseDirty();
            }
            return PhysicsBodyHandle{ id.GetIndexAndSequenceNumber() };
        }

        for (const auto& sub : desc.CompoundSubShapes) {
            if (sub.Shape.Kind == PhysicsShapeKind::Mesh && (desc.IsDynamic || desc.IsKinematic)) {
                KITE_CORE_ERROR("PhysicsScene::CreateBody rejected Dynamic/Kinematic compound containing a Mesh subshape; Mesh shapes support Static motion only.");
                return PhysicsBodyHandle{};
            }
        }

        JPH::MutableCompoundShapeSettings mutableSettings;
        JPH::StaticCompoundShapeSettings staticSettings;
        JPH::CompoundShapeSettings& activeSettings = desc.MutableCompound
            ? static_cast<JPH::CompoundShapeSettings&>(mutableSettings)
            : static_cast<JPH::CompoundShapeSettings&>(staticSettings);

        bool allSubShapesTrigger = true;
        size_t addedCount = 0;
        for (const auto& sub : desc.CompoundSubShapes) {
            JPH::ShapeRefC leafShape;
            glm::vec3 subPos(0.0f);
            glm::quat subRot(1.0f, 0.0f, 0.0f, 0.0f);
            if (!BuildCompoundLeafPoseAndShape(m_ShapeCache, sub, desc.Friction, desc.Restitution, leafShape, subPos, subRot, &m_CookedShapeRestores)) {
                continue;
            }
            allSubShapesTrigger = allSubShapesTrigger && (sub.IsTrigger || sub.Shape.IsTrigger);
            activeSettings.AddShape(ToJolt(subPos), ToJolt(subRot), leafShape.GetPtr(), sub.SubShapeUserData);
            ++addedCount;
        }
        if (addedCount == 0) {
            KITE_CORE_ERROR("PhysicsScene::CreateBody compound collider produced zero valid subshapes.");
            return PhysicsBodyHandle{};
        }

        const JPH::ShapeSettings::ShapeResult compoundRes = desc.MutableCompound
            ? mutableSettings.Create()
            : staticSettings.Create(*m_TempAllocator);
        if (compoundRes.HasError() || !compoundRes.IsValid()) {
            KITE_CORE_ERROR("Failed to create Compound shape: {0}", compoundRes.GetError().c_str());
            return PhysicsBodyHandle{};
        }

        const BodyID id = CreateBodyFromShape(
            m_PhysicsSystem,
            compoundRes.Get().GetPtr(),
            targetPosition,
            desc.Rotation,
            desc.IsDynamic,
            desc.IsKinematic,
            desc.Friction,
            desc.Restitution,
            desc.AllowSleeping,
            desc.Mass,
            desc.AutoMassFromDensity,
            desc.LinearDamping,
            desc.AngularDamping,
            desc.GravityFactor,
            desc.CollisionDetection,
            desc.AllowedDOFs,
            desc.CenterOfMassOffset,
            desc.MaxLinearVelocity,
            desc.MaxAngularVelocity,
            desc.LayerIndex,
            desc.StartInSimulation,
            desc.IsSensor || allSubShapesTrigger,
            desc.UserData,
            "Compound",
            desc.IsDebris);
        if (!id.IsInvalid()) {
            MarkBroadPhaseDirty();
        }
        return PhysicsBodyHandle{ id.GetIndexAndSequenceNumber() };
    }

    bool PhysicsScene::BatchReadBodyPoses(std::span<const PhysicsBodyHandle> bodies, std::span<BodyPoseResult> outPoses) const {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || m_IsStepping.load(std::memory_order_acquire)) {
            JPH_ASSERT(false && "PhysicsScene::BatchReadBodyPoses requires owner thread outside Step()");
            KITE_CORE_ERROR("PhysicsScene::BatchReadBodyPoses rejected outside owner-thread boundary or during Step");
            for (auto& p : outPoses) p = {};
            return false;
        }

        const JPH::BodyInterface& biNoLock = m_PhysicsSystem.GetBodyInterfaceNoLock();
        const size_t count = std::min(bodies.size(), outPoses.size());
        for (size_t i = 0; i < count; ++i) {
            outPoses[i] = {};
            const PhysicsBodyHandle handle = bodies[i];
            if (handle.IsInvalid()) continue;
            const JPH::BodyID jid(handle.Raw);
            if (!biNoLock.IsAdded(jid)) continue;
            JPH::RVec3 pos;
            JPH::Quat rot;
            biNoLock.GetPositionAndRotation(jid, pos, rot);
            outPoses[i].Position = ToGlm(pos);
            outPoses[i].PositionD = ToGlmDVec3(pos);
            outPoses[i].Rotation = ToGlm(rot);
            outPoses[i].Valid = true;
        }
        return true;
    }

    BodyID PhysicsScene::CreateBox(const BoxBodyProps& props) {
        BodyDesc desc;
        desc.Shape.Kind = PhysicsShapeKind::Box;
        desc.Shape.HalfExtent = props.HalfExtent;
        desc.Shape.Offset = props.ShapeOffset;
        desc.Shape.Rotation = props.ShapeRotation;
        desc.Position = props.Position;
        desc.Rotation = props.Rotation;
        desc.IsDynamic = props.IsDynamic;
        desc.IsKinematic = props.IsKinematic;
        desc.Friction = props.Friction;
        desc.Restitution = props.Restitution;
        desc.AllowSleeping = props.AllowSleeping;
        desc.Mass = props.Mass;
        desc.LinearDamping = props.LinearDamping;
        desc.AngularDamping = props.AngularDamping;
        desc.LayerIndex = props.LayerIndex;
        desc.StartInSimulation = props.StartInSimulation;
        desc.IsSensor = props.IsSensor;
        desc.IsDebris = props.IsDebris;
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreateBox(const glm::vec3& position, const glm::vec3& halfExtent, bool isDynamic,
                                   f32 friction, f32 restitution, f32 mass) {
        BoxBodyProps props;
        props.Position = position;
        props.HalfExtent = halfExtent;
        props.IsDynamic = isDynamic;
        props.Friction = friction;
        props.Restitution = restitution;
        props.Mass = mass;
        return CreateBox(props);
    }

    BodyID PhysicsScene::CreateSphere(const SphereBodyProps& props) {
        BodyDesc desc;
        desc.Shape.Kind = PhysicsShapeKind::Sphere;
        desc.Shape.Radius = props.Radius;
        desc.Shape.Offset = props.ShapeOffset;
        desc.Shape.Rotation = props.ShapeRotation;
        desc.Position = props.Position;
        desc.Rotation = props.Rotation;
        desc.IsDynamic = props.IsDynamic;
        desc.IsKinematic = props.IsKinematic;
        desc.Friction = props.Friction;
        desc.Restitution = props.Restitution;
        desc.AllowSleeping = props.AllowSleeping;
        desc.Mass = props.Mass;
        desc.LinearDamping = props.LinearDamping;
        desc.AngularDamping = props.AngularDamping;
        desc.LayerIndex = props.LayerIndex;
        desc.StartInSimulation = props.StartInSimulation;
        desc.IsSensor = props.IsSensor;
        desc.IsDebris = props.IsDebris;
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreateSphere(const glm::vec3& position, f32 radius, bool isDynamic, f32 friction,
                                      f32 restitution, f32 mass) {
        SphereBodyProps props;
        props.Position = position;
        props.Radius = radius;
        props.IsDynamic = isDynamic;
        props.Friction = friction;
        props.Restitution = restitution;
        props.Mass = mass;
        return CreateSphere(props);
    }

    BodyID PhysicsScene::CreateCylinder(const CylinderBodyProps& props) {
        BodyDesc desc;
        desc.Shape.Kind = PhysicsShapeKind::Cylinder;
        desc.Shape.HalfHeight = props.HalfHeight;
        desc.Shape.Radius = props.Radius;
        desc.Shape.Offset = props.ShapeOffset;
        desc.Shape.Rotation = props.ShapeRotation;
        desc.Position = props.Position;
        desc.Rotation = props.Rotation;
        desc.IsDynamic = props.IsDynamic;
        desc.IsKinematic = props.IsKinematic;
        desc.Friction = props.Friction;
        desc.Restitution = props.Restitution;
        desc.AllowSleeping = props.AllowSleeping;
        desc.Mass = props.Mass;
        desc.LinearDamping = props.LinearDamping;
        desc.AngularDamping = props.AngularDamping;
        desc.LayerIndex = props.LayerIndex;
        desc.StartInSimulation = props.StartInSimulation;
        desc.IsSensor = props.IsSensor;
        desc.IsDebris = props.IsDebris;
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreateCylinder(const glm::vec3& position, f32 halfHeight, f32 radius, bool isDynamic,
                                        f32 friction, f32 restitution, f32 mass) {
        CylinderBodyProps props;
        props.Position = position;
        props.HalfHeight = halfHeight;
        props.Radius = radius;
        props.IsDynamic = isDynamic;
        props.Friction = friction;
        props.Restitution = restitution;
        props.Mass = mass;
        return CreateCylinder(props);
    }

    BodyID PhysicsScene::CreateCone(const ConeBodyProps& props) {
        BodyDesc desc;
        desc.Shape.Kind = PhysicsShapeKind::Cone;
        desc.Shape.HalfHeight = props.HalfHeight;
        desc.Shape.Radius = props.Radius;
        desc.Shape.Offset = props.ShapeOffset;
        desc.Shape.Rotation = props.ShapeRotation;
        desc.Position = props.Position;
        desc.Rotation = props.Rotation;
        desc.IsDynamic = props.IsDynamic;
        desc.IsKinematic = props.IsKinematic;
        desc.Friction = props.Friction;
        desc.Restitution = props.Restitution;
        desc.AllowSleeping = props.AllowSleeping;
        desc.Mass = props.Mass;
        desc.LinearDamping = props.LinearDamping;
        desc.AngularDamping = props.AngularDamping;
        desc.LayerIndex = props.LayerIndex;
        desc.StartInSimulation = props.StartInSimulation;
        desc.IsSensor = props.IsSensor;
        desc.IsDebris = props.IsDebris;
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreateCone(const glm::vec3& position, f32 halfHeight, f32 radius, bool isDynamic,
                                    f32 friction, f32 restitution, f32 mass) {
        ConeBodyProps props;
        props.Position = position;
        props.HalfHeight = halfHeight;
        props.Radius = radius;
        props.IsDynamic = isDynamic;
        props.Friction = friction;
        props.Restitution = restitution;
        props.Mass = mass;
        return CreateCone(props);
    }

    BodyID PhysicsScene::CreatePlane(const PlaneBodyProps& props) {
        BodyDesc desc;
        desc.Shape.Kind = PhysicsShapeKind::Plane;
        desc.Shape.PlaneNormal = props.Normal;
        desc.Shape.PlaneHalfExtent = props.HalfExtent;
        desc.Shape.Offset = props.ShapeOffset;
        desc.Shape.Rotation = props.ShapeRotation;
        desc.Position = props.Position;
        desc.Rotation = props.Rotation;
        desc.IsDynamic = false;
        desc.IsKinematic = false;
        desc.Friction = props.Friction;
        desc.Restitution = props.Restitution;
        desc.AllowSleeping = true;
        desc.Mass = 0.0f;
        desc.LinearDamping = 0.05f;
        desc.AngularDamping = 0.05f;
        desc.LayerIndex = props.LayerIndex;
        desc.StartInSimulation = props.StartInSimulation;
        desc.IsSensor = props.IsSensor;
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreatePlane(const glm::vec3& position, const glm::vec3& normal, f32 halfExtent,
                                     f32 friction, f32 restitution) {
        PlaneBodyProps props;
        props.Position = position;
        props.Normal = normal;
        props.HalfExtent = halfExtent;
        props.Friction = friction;
        props.Restitution = restitution;
        return CreatePlane(props);
    }


} // namespace Kite
