#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/KiteJoltMaterial.hpp>
#include <Kite/PhysicsShapeSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Jolt/Renderer/DebugRenderer.h>
#include <Kite/Log.hpp>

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
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/MutableCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/DecoratedShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexShape.h>
#include <Jolt/Physics/Collision/ShapeFilter.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/TransformedShape.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>

#include <thread>
#include <algorithm>
#include <chrono>
#include <exception>
#include <cmath>

namespace Kite {

    PhysicsScene::PhysicsScene(const PhysicsSettings &settings)
        : m_Settings(settings), m_ObjectLayerFilter(&m_LayerMatrix) {

        // Ensure core Jolt physics engine is initialized
        if (!PhysicsEngine::IsInitialized()) {
            PhysicsEngine::Init();
        }

        // 1. Allocate temporary buffer for physics updates with safe malloc fallback on overflow
        const size_t initialTempBytes = (settings.TempAllocatorSizeMB > 0)
            ? static_cast<size_t>(settings.TempAllocatorSizeMB) * 1024ull * 1024ull
            : 1024ull;
        m_TempAllocator =
            std::make_unique<JPH::TempAllocatorImplWithMallocFallback>(static_cast<JPH::uint>(initialTempBytes));

        // 2. Initialize multithreaded job system bridged to Kite::JobSystem (enkiTS)
        m_JobSystem = std::make_unique<JobSystemEnkiTS>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers);

        // 3. Initialize Jolt PhysicsSystem
        m_PhysicsSystem.Init(settings.MaxBodies, settings.NumBodyMutexes, settings.MaxBodyPairs,
                             settings.MaxContactConstraints, m_BPLayerInterface, m_ObjectVsBPFilter,
                             m_ObjectLayerFilter);
        m_PhysicsSystem.SetContactListener(&m_ContactCollector);
        m_PhysicsSystem.SetBodyActivationListener(&m_ActivationListener);

        JPH::PhysicsSettings joltSettings = m_PhysicsSystem.GetPhysicsSettings();
        joltSettings.mNumVelocitySteps = std::clamp(settings.NumVelocitySteps, 2u, 64u);
        joltSettings.mNumPositionSteps = std::clamp(settings.NumPositionSteps, 1u, 32u);
        joltSettings.mMinVelocityForRestitution = std::max(0.0f, settings.BounceVelocityThreshold);
        joltSettings.mPenetrationSlop = std::clamp(settings.PenetrationSlop, 1.0e-4f, 0.5f);
        joltSettings.mAllowSleeping = settings.AllowSleepingByDefault;
        joltSettings.mDeterministicSimulation = settings.DeterministicSimulation;
        m_PhysicsSystem.SetPhysicsSettings(joltSettings);

        SetGravity(settings.Gravity);

        KITE_CORE_INFO("PhysicsScene initialized with JobSystemEnkiTS (Concurrency: {0}, MaxBodies: {1})",
                       m_JobSystem->GetMaxConcurrency(), settings.MaxBodies);
    }

    PhysicsScene::~PhysicsScene() {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0) {
            KITE_CORE_ERROR("PhysicsScene destruction requires an owner-thread boundary");
            std::terminate();
        }
        m_PhysicsSystem.SetContactListener(nullptr);
        m_PhysicsSystem.SetBodyActivationListener(nullptr);
        m_ContactCollector.Clear();
        if (m_JobSystem) {
            m_JobSystem->Shutdown();
        }
        JPH::BodyIDVector bodyIDs;
        m_PhysicsSystem.GetBodies(bodyIDs);
        if (!bodyIDs.empty()) {
            auto &bi = m_PhysicsSystem.GetBodyInterface();
            JPH::BodyIDVector addedIDs;
            addedIDs.reserve(bodyIDs.size());
            for (const auto &id : bodyIDs) {
                if (bi.IsAdded(id)) {
                    addedIDs.push_back(id);
                }
            }
            if (!addedIDs.empty()) {
                bi.RemoveBodies(addedIDs.data(), static_cast<int>(addedIDs.size()));
            }
            bi.DestroyBodies(bodyIDs.data(), static_cast<int>(bodyIDs.size()));
        }
        m_ShapeCache.Clear();
        KITE_CORE_INFO("PhysicsScene destroyed");
    }

    void PhysicsScene::Step(Timestep ts, i32 collisionSteps) {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0) {
            KITE_CORE_ERROR("PhysicsScene::Step rejected outside an owner-thread boundary");
            return;
        }
        const f32 dt = ts.GetSeconds();
        const i32 effectiveCollisionSteps = (collisionSteps < 0)
            ? std::clamp(m_Settings.DefaultCollisionSteps, 1, 4)
            : collisionSteps;
        if (!std::isfinite(dt) || dt <= 0.0f || effectiveCollisionSteps <= 0)
            return;

        ApplyQueuedImpulses();

        struct SteppingGuard {
            std::atomic<bool>& Flag;
            explicit SteppingGuard(std::atomic<bool>& flag) : Flag(flag) {
                Flag.store(true, std::memory_order_release);
            }
            ~SteppingGuard() {
                Flag.store(false, std::memory_order_release);
            }
        } steppingGuard(m_IsStepping);

        // Jolt physics simulation update
        const auto stepStart = std::chrono::steady_clock::now();
        const JPH::EPhysicsUpdateError updateErr =
            m_PhysicsSystem.Update(dt, effectiveCollisionSteps, m_TempAllocator.get(), m_JobSystem.get());
        const auto stepEnd = std::chrono::steady_clock::now();

        ++m_StepTelemetry.TotalSteps;
        m_StepTelemetry.LastStepTimeMs = std::chrono::duration<f32, std::milli>(stepEnd - stepStart).count();
        m_StepTelemetry.LastActiveBodies = GetNumActiveBodies();
        m_StepTelemetry.LastTotalBodies = GetNumBodies();
        m_StepTelemetry.CookedShapeRestores = m_CookedShapeRestores.load(std::memory_order_relaxed);
        m_StepTelemetry.LastUpdateErrorFlags = static_cast<u32>(updateErr);

        if (updateErr != JPH::EPhysicsUpdateError::None) {
            constexpr u64 kWarningThrottleSteps = 120;
            const u64 stepIdx = m_StepTelemetry.TotalSteps;
            auto shouldLog = [&](size_t slot) {
                if (m_LastErrorLogStep[slot] == 0 || (stepIdx - m_LastErrorLogStep[slot]) >= kWarningThrottleSteps) {
                    m_LastErrorLogStep[slot] = stepIdx;
                    return true;
                }
                return false;
            };
            if ((updateErr & JPH::EPhysicsUpdateError::ManifoldCacheFull) != JPH::EPhysicsUpdateError::None) {
                ++m_StepTelemetry.ManifoldCacheFullCount;
                if (shouldLog(0)) {
                    KITE_CORE_WARN("PhysicsScene::Step [step={0}]: ManifoldCacheFull (increase MaxContactConstraints, currently {1})",
                                   stepIdx, m_Settings.MaxContactConstraints);
                }
            }
            if ((updateErr & JPH::EPhysicsUpdateError::BodyPairCacheFull) != JPH::EPhysicsUpdateError::None) {
                ++m_StepTelemetry.BodyPairCacheFullCount;
                if (shouldLog(1)) {
                    KITE_CORE_WARN("PhysicsScene::Step [step={0}]: BodyPairCacheFull (increase MaxBodyPairs, currently {1})",
                                   stepIdx, m_Settings.MaxBodyPairs);
                }
            }
            if ((updateErr & JPH::EPhysicsUpdateError::ContactConstraintsFull) != JPH::EPhysicsUpdateError::None) {
                ++m_StepTelemetry.ContactConstraintsFullCount;
                if (shouldLog(2)) {
                    KITE_CORE_WARN("PhysicsScene::Step [step={0}]: ContactConstraintsFull (increase MaxContactConstraints, currently {1})",
                                   stepIdx, m_Settings.MaxContactConstraints);
                }
            }
        }
    }

    void PhysicsScene::DrawDebug(JPH::DebugRenderer &renderer, const PhysicsDrawSettings &settings) {
        JPH::DebugRenderer::sInstance = &renderer;

        JPH::BodyManager::DrawSettings joltSettings;
        joltSettings.mDrawShape = settings.DrawShapes;
        joltSettings.mDrawShapeWireframe = settings.DrawWireframe;
        joltSettings.mDrawBoundingBox = settings.DrawBoundingBoxes;
        joltSettings.mDrawVelocity = settings.DrawVelocity;
        joltSettings.mDrawCenterOfMassTransform = settings.DrawCenterOfMass;

        if (settings.DrawShapes || settings.DrawWireframe || settings.DrawBoundingBoxes ||
            settings.DrawVelocity || settings.DrawCenterOfMass) {
            m_PhysicsSystem.DrawBodies(joltSettings, &renderer);
        }

        m_PhysicsSystem.DrawConstraints(&renderer);
        m_PhysicsSystem.DrawConstraintLimits(&renderer);
    }

    namespace {
        bool IsFiniteVec3Local(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        glm::quat SanitizeQuatLocal(const glm::quat& q) {
            if (!std::isfinite(q.w) || !std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z)) {
                return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            const f32 lenSq = glm::dot(q, q);
            return (lenSq > 1e-8f) ? (q / std::sqrt(lenSq)) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        }

        JPH::ShapeRefC WrapShapeWithOffsetRotation(const JPH::Shape* innerShape,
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

        const char* ShapeKindLabel(PhysicsShapeKind kind) {
            switch (kind) {
                case PhysicsShapeKind::Box: return "Box";
                case PhysicsShapeKind::Sphere: return "Sphere";
                case PhysicsShapeKind::Capsule: return "Capsule";
                case PhysicsShapeKind::Cylinder: return "Cylinder";
                case PhysicsShapeKind::Cone: return "Cone";
                case PhysicsShapeKind::Plane: return "Plane";
                case PhysicsShapeKind::ConvexHull: return "ConvexHull";
                case PhysicsShapeKind::Mesh: return "Mesh";
            }
            return "Shape";
        }

        JPH::ShapeRefC WrapShapeWithScaleOffsetRotation(const JPH::Shape* innerShape,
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

        JPH::RefConst<KiteJoltMaterial> BuildJoltMaterialFromDesc(const ShapeDesc& s) {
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

        const JPH::Shape* UnwrapDecoratedLeaf(const JPH::Shape* shape) {
            while (shape && shape->GetType() == JPH::EShapeType::Decorated) {
                shape = static_cast<const JPH::DecoratedShape*>(shape)->GetInnerShape();
            }
            return shape;
        }

        void ApplyRuntimeMaterialToRestoredLeaf(const JPH::Shape* rootShape, const ShapeDesc& s) {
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

        JPH::ShapeRefC RestoreCookedShapeInternal(std::string_view vfsPath,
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

        JPH::ShapeRefC BuildShapeFromDesc(const ShapeDesc& s,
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

        JPH::EAllowedDOFs ToJoltAllowedDOFs(u8 flags) {
            JPH::EAllowedDOFs dofs = JPH::EAllowedDOFs::None;
            if ((flags & DOF_TranslationX) != 0) dofs |= JPH::EAllowedDOFs::TranslationX;
            if ((flags & DOF_TranslationY) != 0) dofs |= JPH::EAllowedDOFs::TranslationY;
            if ((flags & DOF_TranslationZ) != 0) dofs |= JPH::EAllowedDOFs::TranslationZ;
            if ((flags & DOF_RotationX) != 0) dofs |= JPH::EAllowedDOFs::RotationX;
            if ((flags & DOF_RotationY) != 0) dofs |= JPH::EAllowedDOFs::RotationY;
            if ((flags & DOF_RotationZ) != 0) dofs |= JPH::EAllowedDOFs::RotationZ;
            return dofs;
        }

        glm::vec3 SanitizeCenterOfMassOffset(const glm::vec3& offset) {
            return IsFiniteVec3Local(offset) ? offset : glm::vec3(0.0f);
        }

        const JPH::Shape* UnwrapCenterOfMassShape(const JPH::Shape* shape, glm::vec3* outOffset = nullptr) {
            if (!shape) {
                if (outOffset) *outOffset = glm::vec3(0.0f);
                return nullptr;
            }
            if (shape->GetSubType() == JPH::EShapeSubType::OffsetCenterOfMass) {
                const auto* ocom = static_cast<const JPH::OffsetCenterOfMassShape*>(shape);
                if (outOffset) *outOffset = ToGlm(ocom->GetOffset());
                return ocom->GetInnerShape();
            }
            if (outOffset) *outOffset = glm::vec3(0.0f);
            return shape;
        }

        JPH::ShapeRefC WrapCenterOfMassShape(const JPH::Shape* shape, const glm::vec3& comOffset) {
            const JPH::Shape* baseShape = UnwrapCenterOfMassShape(shape);
            if (!baseShape) {
                return nullptr;
            }
            const glm::vec3 safeOffset = SanitizeCenterOfMassOffset(comOffset);
            if (glm::length(safeOffset) <= 1e-6f) {
                return JPH::ShapeRefC(baseShape);
            }
            const JPH::ShapeSettings::ShapeResult res =
                JPH::OffsetCenterOfMassShapeSettings(ToJolt(safeOffset), baseShape).Create();
            if (res.HasError() || !res.IsValid()) {
                KITE_CORE_ERROR("Failed to apply CenterOfMassOffset: {0}", res.GetError().c_str());
                return JPH::ShapeRefC(baseShape);
            }
            return res.Get();
        }

        f32 ClampVelocityLimit(f32 limit, f32 fallback) {
            return (std::isfinite(limit) && limit >= 0.0f) ? limit : fallback;
        }

        BodyID CreateBodyFromShape(JPH::PhysicsSystem& system,
                                   const JPH::Shape* shape,
                                   const glm::vec3& position,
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
                                   const char* shapeLabel) {
            if (!shape || !IsFiniteVec3Local(position)) {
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
            const JPH::ObjectLayer layer = Layers::Make(isMoving, layerIndex);

            JPH::BodyCreationSettings bodySettings(finalShape.GetPtr(), ToJolt(position),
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
    } // namespace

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

    namespace {
        ShapeDesc PrepareShapeDesc(const ShapeDesc& rawShape,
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
                                             std::atomic<u64>* cookedRestoreCounter = nullptr) {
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
    } // namespace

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
        if (desc.CompoundSubShapes.empty()) {
            if (desc.Shape.Kind == PhysicsShapeKind::Mesh && (desc.IsDynamic || desc.IsKinematic)) {
                KITE_CORE_ERROR("PhysicsScene::CreateBody rejected Dynamic/Kinematic Mesh collider; Mesh shapes support Static motion only.");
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
                desc.Position,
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
                ShapeKindLabel(desc.Shape.Kind));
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
            desc.Position,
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
            "Compound");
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
            outPoses[i].Rotation = ToGlm(rot);
            outPoses[i].Valid = true;
        }
        return true;
    }

    BodyID PhysicsScene::CreateBox(const BoxBodyProps &props) {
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
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreateBox(const glm::vec3 &position, const glm::vec3 &halfExtent, bool isDynamic,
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

    BodyID PhysicsScene::CreateSphere(const SphereBodyProps &props) {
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
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreateSphere(const glm::vec3 &position, f32 radius, bool isDynamic, f32 friction,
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

    BodyID PhysicsScene::CreateCylinder(const CylinderBodyProps &props) {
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
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreateCylinder(const glm::vec3 &position, f32 halfHeight, f32 radius, bool isDynamic,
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

    BodyID PhysicsScene::CreateCone(const ConeBodyProps &props) {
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
        desc.UserData = props.UserData;
        return BodyID(CreateBody(desc).Raw);
    }

    BodyID PhysicsScene::CreateCone(const glm::vec3 &position, f32 halfHeight, f32 radius, bool isDynamic,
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

    BodyID PhysicsScene::CreatePlane(const PlaneBodyProps &props) {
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

    BodyID PhysicsScene::CreatePlane(const glm::vec3 &position, const glm::vec3 &normal, f32 halfExtent,
                                     f32 friction, f32 restitution) {
        PlaneBodyProps props;
        props.Position = position;
        props.Normal = normal;
        props.HalfExtent = halfExtent;
        props.Friction = friction;
        props.Restitution = restitution;
        return CreatePlane(props);
    }

    void PhysicsScene::DestroyBody(BodyID bodyID) {
        if (bodyID.IsInvalid())
            return;
        ClearQueuedImpulses(bodyID);
        m_ContactCollector.NotifyBodyRemoved(bodyID);
        if (!IsBodyAlive(bodyID))
            return;
        auto &bi = m_PhysicsSystem.GetBodyInterface();
        if (bi.IsAdded(bodyID)) {
            bi.RemoveBody(bodyID);
        }
        bi.DestroyBody(bodyID);
    }

    bool PhysicsScene::SetBodyInSimulation(BodyID bodyID, bool inSimulation, bool activate) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID))
            return false;
        auto &bi = m_PhysicsSystem.GetBodyInterface();
        const bool isAdded = bi.IsAdded(bodyID);
        if (inSimulation && !isAdded) {
            bi.AddBody(bodyID, activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        } else if (!inSimulation && isAdded) {
            m_ContactCollector.NotifyBodyRemoved(bodyID);
            bi.RemoveBody(bodyID);
        }
        return bi.IsAdded(bodyID) == inSimulation;
    }

    void PhysicsScene::EnqueueAction(BodyID bodyID,
                                     PendingActionKind kind,
                                     const glm::vec3& value,
                                     const glm::vec3& worldPosition) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) ||
            !IsFiniteVec3Local(value) || !IsFiniteVec3Local(worldPosition))
            return;
        std::lock_guard<std::mutex> lock(m_ImpulseMutex);
        m_PendingImpulses.push_back(PendingImpulse{ bodyID, value, worldPosition, kind });
    }

    void PhysicsScene::QueueForce(BodyID bodyID, const glm::vec3& force) {
        EnqueueAction(bodyID, PendingActionKind::Force, force);
    }

    void PhysicsScene::QueueForceAtPosition(BodyID bodyID, const glm::vec3& force, const glm::vec3& worldPosition) {
        EnqueueAction(bodyID, PendingActionKind::ForceAtPosition, force, worldPosition);
    }

    void PhysicsScene::QueueTorque(BodyID bodyID, const glm::vec3& torque) {
        EnqueueAction(bodyID, PendingActionKind::Torque, torque);
    }

    void PhysicsScene::QueueLinearImpulse(BodyID bodyID, const glm::vec3& impulse) {
        EnqueueAction(bodyID, PendingActionKind::LinearImpulse, impulse);
    }

    void PhysicsScene::QueueImpulseAtPosition(BodyID bodyID, const glm::vec3& impulse, const glm::vec3& worldPosition) {
        EnqueueAction(bodyID, PendingActionKind::ImpulseAtPosition, impulse, worldPosition);
    }

    void PhysicsScene::QueueAngularImpulse(BodyID bodyID, const glm::vec3& angularImpulse) {
        EnqueueAction(bodyID, PendingActionKind::AngularImpulse, angularImpulse);
    }

    void PhysicsScene::ClearQueuedImpulses(BodyID bodyID) {
        if (bodyID.IsInvalid()) return;
        std::lock_guard<std::mutex> lock(m_ImpulseMutex);
        std::erase_if(m_PendingImpulses, [bodyID](const PendingImpulse& pending) {
            return pending.Body == bodyID;
        });
    }

    size_t PhysicsScene::GetPendingImpulseCount() const {
        std::lock_guard<std::mutex> lock(m_ImpulseMutex);
        return m_PendingImpulses.size();
    }

    void PhysicsScene::ApplyQueuedImpulses() {
        std::vector<PendingImpulse> pending;
        {
            std::lock_guard<std::mutex> lock(m_ImpulseMutex);
            pending.swap(m_PendingImpulses);
        }

        if (pending.empty()) return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        std::vector<PendingImpulse> deferred;
        deferred.reserve(pending.size());
        for (const auto& request : pending) {
            if (!IsBodyAlive(request.Body)) continue;
            if (!bi.IsAdded(request.Body)) {
                deferred.push_back(request);
                continue;
            }
            switch (request.Kind) {
                case PendingActionKind::Force:
                    bi.AddForce(request.Body, ToJolt(request.Impulse));
                    break;
                case PendingActionKind::ForceAtPosition:
                    bi.AddForce(request.Body, ToJolt(request.Impulse), ToJolt(request.WorldPosition));
                    break;
                case PendingActionKind::Torque:
                    bi.AddTorque(request.Body, ToJolt(request.Impulse));
                    break;
                case PendingActionKind::LinearImpulse:
                    bi.AddImpulse(request.Body, ToJolt(request.Impulse));
                    break;
                case PendingActionKind::ImpulseAtPosition:
                    bi.AddImpulse(request.Body, ToJolt(request.Impulse), ToJolt(request.WorldPosition));
                    break;
                case PendingActionKind::AngularImpulse:
                    bi.AddAngularImpulse(request.Body, ToJolt(request.Impulse));
                    break;
            }
        }
        if (!deferred.empty()) {
            std::lock_guard<std::mutex> lock(m_ImpulseMutex);
            m_PendingImpulses.insert(m_PendingImpulses.end(), deferred.begin(), deferred.end());
        }
    }

    void PhysicsScene::DrainContactEvents(std::vector<PhysicsContactEvent> &outEvents) {
        m_ContactCollector.DrainAndReconcile(m_PhysicsSystem, outEvents);
    }

    void PhysicsScene::SetContactValidateCallback(ContactValidateCallback callback) {
        m_ContactCollector.SetContactValidateCallback(std::move(callback));
    }

    void PhysicsScene::ClearContactValidateCallback() {
        m_ContactCollector.ClearContactValidateCallback();
    }

    JPH::ValidateResult PhysicsScene::ValidateContact(const PhysicsContactValidateQuery &query) const {
        return m_ContactCollector.ValidateContact(query);
    }

    void PhysicsScene::SetBodyLayer(BodyID bodyID, u8 layerIndex, bool isDynamic) {
        if (bodyID.IsInvalid())
            return;
        m_PhysicsSystem.GetBodyInterface().SetObjectLayer(bodyID, Layers::Make(isDynamic, layerIndex));
    }

    bool PhysicsScene::UpdateBodyProperties(BodyID bodyID, const BodyPropertiesDesc &desc) {
        if (bodyID.IsInvalid())
            return false;

        JPH::EAllowedDOFs joltDofs = ToJoltAllowedDOFs(desc.AllowedDOFs);
        JPH::EMotionType targetMotion = desc.IsKinematic
            ? JPH::EMotionType::Kinematic
            : (desc.IsDynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static);
        if (targetMotion != JPH::EMotionType::Static && joltDofs == JPH::EAllowedDOFs::None) {
            KITE_CORE_WARN("PhysicsScene::UpdateBodyProperties: AllowedDOFs == None on Dynamic/Kinematic body; coercing to Static.");
            targetMotion = JPH::EMotionType::Static;
            joltDofs = JPH::EAllowedDOFs::All;
        }
        const bool isMoving = (targetMotion != JPH::EMotionType::Static);
        const glm::vec3 safeComOffset = SanitizeCenterOfMassOffset(desc.CenterOfMassOffset);

        JPH::EMotionType prevMotion = JPH::EMotionType::Static;
        bool canBeDynamicOrKinematic = false;
        const JPH::Shape* currentBaseShape = nullptr;
        glm::vec3 currentComOffset(0.0f);
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded())
                return false;
            const JPH::Body& body = lock.GetBody();
            prevMotion = body.GetMotionType();
            canBeDynamicOrKinematic = body.CanBeKinematicOrDynamic();
            currentBaseShape = UnwrapCenterOfMassShape(body.GetShape(), &currentComOffset);
        }

        if (isMoving && !canBeDynamicOrKinematic) {
            return false;
        }

        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (currentBaseShape && glm::length(safeComOffset - currentComOffset) > 1e-5f) {
            const JPH::ShapeRefC updatedShape = WrapCenterOfMassShape(currentBaseShape, safeComOffset);
            if (updatedShape) {
                bi.SetShape(bodyID, updatedShape.GetPtr(), false, JPH::EActivation::DontActivate);
            }
        }

        const bool isAdded = bi.IsAdded(bodyID);
        if (prevMotion != targetMotion) {
            const JPH::EActivation act = (isMoving && isAdded)
                ? JPH::EActivation::Activate
                : JPH::EActivation::DontActivate;
            bi.SetMotionType(bodyID, targetMotion, act);
        }

        bi.SetObjectLayer(bodyID, Layers::Make(isMoving, desc.LayerIndex));
        if (isMoving) {
            const JPH::EMotionQuality targetQuality = (desc.CollisionDetection == CollisionDetectionMode::LinearCast)
                ? JPH::EMotionQuality::LinearCast
                : JPH::EMotionQuality::Discrete;
            bi.SetMotionQuality(bodyID, targetQuality);
        }

        const f32 safeMaxLin = ClampVelocityLimit(desc.MaxLinearVelocity, 500.0f);
        const f32 safeMaxAng = ClampVelocityLimit(desc.MaxAngularVelocity, 0.25f * 3.14159265359f * 60.0f);

        {
            JPH::BodyLockWrite lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded())
                return false;
            JPH::Body& body = lock.GetBody();
            body.SetFriction(std::max(0.0f, std::isfinite(desc.Friction) ? desc.Friction : 0.5f));
            body.SetRestitution(std::clamp(std::isfinite(desc.Restitution) ? desc.Restitution : 0.0f, 0.0f, 1.0f));
            body.SetIsSensor(desc.IsSensor);

            if (!body.IsStatic()) {
                body.SetAllowSleeping(desc.AllowSleeping);
                if (auto* mp = body.GetMotionPropertiesUnchecked()) {
                    mp->SetGravityFactor(std::isfinite(desc.GravityFactor) ? desc.GravityFactor : 1.0f);
                    mp->SetLinearDamping(std::max(0.0f, std::isfinite(desc.LinearDamping) ? desc.LinearDamping : 0.05f));
                    mp->SetAngularDamping(std::max(0.0f, std::isfinite(desc.AngularDamping) ? desc.AngularDamping : 0.05f));
                    mp->SetMaxLinearVelocity(safeMaxLin);
                    mp->SetMaxAngularVelocity(safeMaxAng);
                    body.SetLinearVelocityClamped(body.GetLinearVelocity());
                    body.SetAngularVelocityClamped(body.GetAngularVelocity());

                    const JPH::Shape* rootShape = body.GetShape();
                    const JPH::Shape* leafShape = rootShape;
                    while (leafShape && leafShape->GetType() == JPH::EShapeType::Decorated) {
                        leafShape = static_cast<const JPH::DecoratedShape*>(leafShape)->GetInnerShape();
                    }
                    JPH::MassProperties mprops = rootShape ? rootShape->GetMassProperties() : JPH::MassProperties{};
                    if (targetMotion == JPH::EMotionType::Dynamic) {
                        if (desc.AutoMassFromDensity) {
                            if (mprops.mMass > 1e-6f) {
                                float shapeDensity = 1000.0f;
                                if (leafShape && leafShape->GetType() == JPH::EShapeType::Convex) {
                                    shapeDensity = std::max(1e-3f, static_cast<const JPH::ConvexShape*>(leafShape)->GetDensity());
                                }
                                const float targetDensity = (std::isfinite(desc.Density) && desc.Density > 0.0f)
                                    ? desc.Density
                                    : shapeDensity;
                                const float scaledMass = mprops.mMass * (targetDensity / shapeDensity);
                                mprops.ScaleToMass(std::max(0.001f, scaledMass));
                            }
                        } else if (desc.Mass > 0.0f && std::isfinite(desc.Mass) && mprops.mMass > 1e-6f) {
                            mprops.ScaleToMass(std::max(0.001f, desc.Mass));
                        }
                        if (mprops.mMass > 1e-6f) {
                            mp->SetMassProperties(joltDofs, mprops);
                        }
                    } else if (mp->GetAllowedDOFs() != joltDofs) {
                        if (mprops.mMass <= 1e-6f) {
                            mprops.mMass = 1.0f;
                        }
                        mp->SetMassProperties(joltDofs, mprops);
                    }
                }
            } else if (auto* mp = body.GetMotionPropertiesUnchecked()) {
                mp->SetLinearVelocity(JPH::Vec3::sZero());
                mp->SetAngularVelocity(JPH::Vec3::sZero());
            }
        }

        if (isMoving && isAdded) {
            bi.ActivateBody(bodyID);
        }
        return true;
    }

    void PhysicsScene::SetBodyGravityFactor(BodyID bodyID, f32 gravityFactor) {
        if (!IsBodyAlive(bodyID))
            return;
        m_PhysicsSystem.GetBodyInterface().SetGravityFactor(
            bodyID, std::isfinite(gravityFactor) ? gravityFactor : 1.0f);
    }

    bool PhysicsScene::GetBodyAllowSleeping(BodyID bodyID) const {
        if (bodyID.IsInvalid())
            return true;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded() || lock.GetBody().IsStatic() || !lock.GetBody().GetMotionPropertiesUnchecked())
            return true;
        return lock.GetBody().GetAllowSleeping();
    }

    void PhysicsScene::SetBodyAllowSleeping(BodyID bodyID, bool allowSleeping) {
        if (bodyID.IsInvalid())
            return;
        JPH::BodyLockWrite lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded() || lock.GetBody().IsStatic() || !lock.GetBody().GetMotionPropertiesUnchecked())
            return;
        lock.GetBody().SetAllowSleeping(allowSleeping);
    }

    bool PhysicsScene::IsBodyDynamic(BodyID bodyID) const {
        if (bodyID.IsInvalid())
            return false;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded())
            return false;
        return lock.GetBody().GetMotionType() == JPH::EMotionType::Dynamic;
    }

    bool PhysicsScene::SetBodyMotionType(BodyID bodyID, bool isDynamic, bool isKinematic, bool activate) {
        if (bodyID.IsInvalid())
            return false;
        const JPH::EMotionType targetMotion = isKinematic
            ? JPH::EMotionType::Kinematic
            : (isDynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static);
        const bool isMoving = (targetMotion != JPH::EMotionType::Static);

        JPH::ObjectLayer layer = Layers::Make(isMoving, 0);
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded())
                return false;
            const JPH::Body& body = lock.GetBody();
            if (isMoving && !body.CanBeKinematicOrDynamic())
                return false;
            layer = Layers::Make(isMoving, Layers::GetGameLayer(body.GetObjectLayer()));
        }

        auto& bi = m_PhysicsSystem.GetBodyInterface();
        const JPH::EActivation act = (activate && isMoving && bi.IsAdded(bodyID))
            ? JPH::EActivation::Activate
            : JPH::EActivation::DontActivate;
        bi.SetMotionType(bodyID, targetMotion, act);
        bi.SetObjectLayer(bodyID, layer);
        return true;
    }

    f32 PhysicsScene::GetBodyFriction(BodyID bodyID) const {
        if (bodyID.IsInvalid())
            return 0.5f;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded())
            return 0.5f;
        return lock.GetBody().GetFriction();
    }

    f32 PhysicsScene::GetBodyRestitution(BodyID bodyID) const {
        if (bodyID.IsInvalid())
            return 0.0f;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded())
            return 0.0f;
        return lock.GetBody().GetRestitution();
    }

    f32 PhysicsScene::GetBodyMass(BodyID bodyID) const {
        if (bodyID.IsInvalid())
            return 0.0f;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded())
            return 0.0f;
        const JPH::Body& body = lock.GetBody();
        if (!body.IsDynamic())
            return 0.0f;
        const auto* mp = body.GetMotionPropertiesUnchecked();
        if (!mp)
            return 0.0f;
        const float invMass = mp->GetInverseMass();
        return (invMass > 1e-9f) ? (1.0f / invMass) : 0.0f;
    }

    bool PhysicsScene::DoesBodyMaterialMatch(PhysicsBodyHandle handle, const PhysicsMaterial& mat, u64 assetID) const {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid())
            return false;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded())
            return false;
        const JPH::Shape* shape = lock.GetBody().GetShape();
        if (!shape)
            return false;
        const JPH::Shape* leafShape = shape;
        while (leafShape && leafShape->GetType() == JPH::EShapeType::Decorated) {
            leafShape = static_cast<const JPH::DecoratedShape*>(leafShape)->GetInnerShape();
        }
        const KiteJoltMaterial* km = nullptr;
        if (leafShape && (leafShape->GetType() == JPH::EShapeType::Convex || leafShape->GetType() == JPH::EShapeType::Plane)) {
            km = JPH::DynamicCast<KiteJoltMaterial>(leafShape->GetMaterial(JPH::SubShapeID()));
        } else if (leafShape && leafShape->GetType() == JPH::EShapeType::Mesh) {
            const auto& mats = static_cast<const JPH::MeshShape*>(leafShape)->GetMaterialList();
            if (!mats.empty()) {
                km = JPH::DynamicCast<KiteJoltMaterial>(mats.front().GetPtr());
            }
        }
        const u32 targetTagId = SurfaceTagRegistry::Get().Find(mat.SurfaceTag);
        const float safeDensity = (std::isfinite(mat.Density) && mat.Density > 0.0f) ? mat.Density : 1000.0f;
        const float safeFriction = std::max(0.0f, std::isfinite(mat.Friction) ? mat.Friction : 0.5f);
        const float safeRestitution = std::clamp(std::isfinite(mat.Restitution) ? mat.Restitution : 0.0f, 0.0f, 1.0f);
        if (!km) {
            return assetID == 0 && targetTagId == 0 &&
                mat.FrictionCombine == PhysicsCombineMode::Average &&
                mat.RestitutionCombine == PhysicsCombineMode::Max &&
                std::abs(safeDensity - 1000.0f) <= 1e-3f;
        }
        return km->GetAssetID() == assetID &&
            km->GetSurfaceTagId() == targetTagId &&
            km->GetFrictionCombine() == mat.FrictionCombine &&
            km->GetRestitutionCombine() == mat.RestitutionCombine &&
            std::abs(km->GetDensity() - safeDensity) <= 1e-2f &&
            std::abs(km->GetFriction() - safeFriction) <= 1e-4f &&
            std::abs(km->GetRestitution() - safeRestitution) <= 1e-4f;
    }

    bool PhysicsScene::IsCompoundBody(PhysicsBodyHandle handle) const {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid()) return false;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded()) return false;
        const JPH::Shape* shape = lock.GetBody().GetShape();
        return shape && shape->GetType() == JPH::EShapeType::Compound;
    }

    u32 PhysicsScene::GetCompoundSubShapeCount(PhysicsBodyHandle handle) const {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid()) return 0u;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded()) return 0u;
        const JPH::Shape* shape = lock.GetBody().GetShape();
        if (!shape || shape->GetType() != JPH::EShapeType::Compound) return 0u;
        return static_cast<u32>(static_cast<const JPH::CompoundShape*>(shape)->GetNumSubShapes());
    }

    u32 PhysicsScene::GetCompoundSubShapeUserData(PhysicsBodyHandle handle, u32 subShapeIndex) const {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid()) return 0u;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (!lock.Succeeded()) return 0u;
        const JPH::Shape* shape = lock.GetBody().GetShape();
        if (!shape || shape->GetType() != JPH::EShapeType::Compound) return 0u;
        const auto* comp = static_cast<const JPH::CompoundShape*>(shape);
        if (subShapeIndex >= comp->GetNumSubShapes()) return 0u;
        return comp->GetCompoundUserData(subShapeIndex);
    }

    bool PhysicsScene::AddCompoundSubShape(PhysicsBodyHandle handle, const CompoundSubShapeDesc& subShape) {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid()) return false;

        JPH::Ref<JPH::MutableCompoundShape> cloned;
        bool isDynamicOrKinematic = false;
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded()) return false;
            const JPH::Body& body = lock.GetBody();
            isDynamicOrKinematic = !body.IsStatic();
            const JPH::Shape* shape = body.GetShape();
            if (!shape || shape->GetType() != JPH::EShapeType::Compound ||
                shape->GetSubType() != JPH::EShapeSubType::MutableCompound) {
                return false;
            }
            if (subShape.Shape.Kind == PhysicsShapeKind::Mesh && isDynamicOrKinematic) {
                KITE_CORE_ERROR("PhysicsScene::AddCompoundSubShape rejected Mesh subshape on Dynamic/Kinematic body.");
                return false;
            }
            cloned = static_cast<const JPH::MutableCompoundShape*>(shape)->Clone();
        }
        if (!cloned) return false;

        JPH::ShapeRefC leafShape;
        glm::vec3 subPos(0.0f);
        glm::quat subRot(1.0f, 0.0f, 0.0f, 0.0f);
        if (!BuildCompoundLeafPoseAndShape(
                m_ShapeCache, subShape, subShape.Shape.Friction, subShape.Shape.Restitution,
                leafShape, subPos, subRot)) {
            return false;
        }
        cloned->AddShape(ToJolt(subPos), ToJolt(subRot), leafShape.GetPtr(), subShape.SubShapeUserData);
        cloned->AdjustCenterOfMass();
        m_PhysicsSystem.GetBodyInterface().SetShape(
            bodyID, cloned.GetPtr(), true,
            isDynamicOrKinematic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        return true;
    }

    bool PhysicsScene::RemoveCompoundSubShape(PhysicsBodyHandle handle, u32 subShapeIndex) {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid()) return false;

        JPH::Ref<JPH::MutableCompoundShape> cloned;
        bool isDynamicOrKinematic = false;
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded()) return false;
            const JPH::Body& body = lock.GetBody();
            isDynamicOrKinematic = !body.IsStatic();
            const JPH::Shape* shape = body.GetShape();
            if (!shape || shape->GetType() != JPH::EShapeType::Compound ||
                shape->GetSubType() != JPH::EShapeSubType::MutableCompound) {
                return false;
            }
            const auto* mutComp = static_cast<const JPH::MutableCompoundShape*>(shape);
            if (subShapeIndex >= mutComp->GetNumSubShapes() || mutComp->GetNumSubShapes() <= 1u) {
                return false;
            }
            cloned = mutComp->Clone();
        }
        if (!cloned) return false;

        cloned->RemoveShape(subShapeIndex);
        cloned->AdjustCenterOfMass();
        m_PhysicsSystem.GetBodyInterface().SetShape(
            bodyID, cloned.GetPtr(), true,
            isDynamicOrKinematic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        return true;
    }

    bool PhysicsScene::UpdateCompoundSubShapeTransform(PhysicsBodyHandle handle,
                                                       u32 subShapeIndex,
                                                       const glm::vec3& offset,
                                                       const glm::quat& rotation) {
        const JPH::BodyID bodyID(handle.Raw);
        if (bodyID.IsInvalid() || !IsFiniteVec3Local(offset)) return false;

        JPH::Ref<JPH::MutableCompoundShape> cloned;
        bool isDynamicOrKinematic = false;
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded()) return false;
            const JPH::Body& body = lock.GetBody();
            isDynamicOrKinematic = !body.IsStatic();
            const JPH::Shape* shape = body.GetShape();
            if (!shape || shape->GetType() != JPH::EShapeType::Compound ||
                shape->GetSubType() != JPH::EShapeSubType::MutableCompound) {
                return false;
            }
            const auto* mutComp = static_cast<const JPH::MutableCompoundShape*>(shape);
            if (subShapeIndex >= mutComp->GetNumSubShapes()) return false;
            cloned = mutComp->Clone();
        }
        if (!cloned) return false;

        cloned->ModifyShape(subShapeIndex, ToJolt(offset), ToJolt(SanitizeQuatLocal(rotation)));
        cloned->AdjustCenterOfMass();
        m_PhysicsSystem.GetBodyInterface().SetShape(
            bodyID, cloned.GetPtr(), true,
            isDynamicOrKinematic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        return true;
    }

    bool PhysicsScene::IsBodyDynamic(PhysicsBodyHandle handle) const { return IsBodyDynamic(JPH::BodyID(handle.Raw)); }
    bool PhysicsScene::SetBodyMotionType(PhysicsBodyHandle handle, bool isDynamic, bool isKinematic, bool activate) {
        return SetBodyMotionType(JPH::BodyID(handle.Raw), isDynamic, isKinematic, activate);
    }
    f32 PhysicsScene::GetBodyFriction(PhysicsBodyHandle handle) const { return GetBodyFriction(JPH::BodyID(handle.Raw)); }
    f32 PhysicsScene::GetBodyRestitution(PhysicsBodyHandle handle) const { return GetBodyRestitution(JPH::BodyID(handle.Raw)); }
    f32 PhysicsScene::GetBodyMass(PhysicsBodyHandle handle) const { return GetBodyMass(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::DestroyBody(PhysicsBodyHandle handle) { DestroyBody(JPH::BodyID(handle.Raw)); }
    glm::vec3 PhysicsScene::GetBodyPosition(PhysicsBodyHandle handle) const { return GetBodyPosition(JPH::BodyID(handle.Raw)); }
    glm::vec3 PhysicsScene::GetCenterOfMassPosition(PhysicsBodyHandle handle) const { return GetCenterOfMassPosition(JPH::BodyID(handle.Raw)); }
    glm::quat PhysicsScene::GetBodyRotation(PhysicsBodyHandle handle) const { return GetBodyRotation(JPH::BodyID(handle.Raw)); }
    glm::mat4 PhysicsScene::GetBodyTransform(PhysicsBodyHandle handle) const { return GetBodyTransform(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::SetBodyPositionAndRotation(PhysicsBodyHandle handle, const glm::vec3& position, const glm::quat& rotation, bool activate) {
        SetBodyPositionAndRotation(JPH::BodyID(handle.Raw), position, rotation, activate);
    }
    void PhysicsScene::MoveKinematic(PhysicsBodyHandle handle, const glm::vec3& targetPosition, const glm::quat& targetRotation, f32 deltaTime) {
        MoveKinematic(JPH::BodyID(handle.Raw), targetPosition, targetRotation, deltaTime);
    }
    glm::vec3 PhysicsScene::GetLinearVelocity(PhysicsBodyHandle handle) const { return GetLinearVelocity(JPH::BodyID(handle.Raw)); }
    glm::vec3 PhysicsScene::GetAngularVelocity(PhysicsBodyHandle handle) const { return GetAngularVelocity(JPH::BodyID(handle.Raw)); }
    glm::vec3 PhysicsScene::GetPointVelocity(PhysicsBodyHandle handle, const glm::vec3& worldPosition) const {
        return GetPointVelocity(JPH::BodyID(handle.Raw), worldPosition);
    }
    void PhysicsScene::SetLinearVelocity(PhysicsBodyHandle handle, const glm::vec3& velocity) { SetLinearVelocity(JPH::BodyID(handle.Raw), velocity); }
    void PhysicsScene::SetAngularVelocity(PhysicsBodyHandle handle, const glm::vec3& velocity) { SetAngularVelocity(JPH::BodyID(handle.Raw), velocity); }
    void PhysicsScene::AddForce(PhysicsBodyHandle handle, const glm::vec3& force) { AddForce(JPH::BodyID(handle.Raw), force); }
    void PhysicsScene::AddForceAtPosition(PhysicsBodyHandle handle, const glm::vec3& force, const glm::vec3& worldPosition) {
        AddForceAtPosition(JPH::BodyID(handle.Raw), force, worldPosition);
    }
    void PhysicsScene::AddTorque(PhysicsBodyHandle handle, const glm::vec3& torque) { AddTorque(JPH::BodyID(handle.Raw), torque); }
    void PhysicsScene::AddLinearImpulse(PhysicsBodyHandle handle, const glm::vec3& impulse) { AddLinearImpulse(JPH::BodyID(handle.Raw), impulse); }
    void PhysicsScene::AddImpulseAtPosition(PhysicsBodyHandle handle, const glm::vec3& impulse, const glm::vec3& worldPosition) {
        AddImpulseAtPosition(JPH::BodyID(handle.Raw), impulse, worldPosition);
    }
    void PhysicsScene::AddAngularImpulse(PhysicsBodyHandle handle, const glm::vec3& angularImpulse) {
        AddAngularImpulse(JPH::BodyID(handle.Raw), angularImpulse);
    }
    bool PhysicsScene::IsBodyAlive(PhysicsBodyHandle handle) const { return IsBodyAlive(JPH::BodyID(handle.Raw)); }
    bool PhysicsScene::IsBodyValid(PhysicsBodyHandle handle) const { return IsBodyValid(JPH::BodyID(handle.Raw)); }
    bool PhysicsScene::IsBodyInSimulation(PhysicsBodyHandle handle) const { return IsBodyInSimulation(JPH::BodyID(handle.Raw)); }
    bool PhysicsScene::SetBodyInSimulation(PhysicsBodyHandle handle, bool inSimulation, bool activate) {
        return SetBodyInSimulation(JPH::BodyID(handle.Raw), inSimulation, activate);
    }
    void PhysicsScene::QueueForce(PhysicsBodyHandle handle, const glm::vec3& force) { QueueForce(JPH::BodyID(handle.Raw), force); }
    void PhysicsScene::QueueForceAtPosition(PhysicsBodyHandle handle, const glm::vec3& force, const glm::vec3& worldPosition) {
        QueueForceAtPosition(JPH::BodyID(handle.Raw), force, worldPosition);
    }
    void PhysicsScene::QueueTorque(PhysicsBodyHandle handle, const glm::vec3& torque) { QueueTorque(JPH::BodyID(handle.Raw), torque); }
    void PhysicsScene::QueueLinearImpulse(PhysicsBodyHandle handle, const glm::vec3& impulse) { QueueLinearImpulse(JPH::BodyID(handle.Raw), impulse); }
    void PhysicsScene::QueueImpulseAtPosition(PhysicsBodyHandle handle, const glm::vec3& impulse, const glm::vec3& worldPosition) {
        QueueImpulseAtPosition(JPH::BodyID(handle.Raw), impulse, worldPosition);
    }
    void PhysicsScene::QueueAngularImpulse(PhysicsBodyHandle handle, const glm::vec3& angularImpulse) {
        QueueAngularImpulse(JPH::BodyID(handle.Raw), angularImpulse);
    }
    void PhysicsScene::ClearQueuedImpulses(PhysicsBodyHandle handle) { ClearQueuedImpulses(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::SetBodyLayer(PhysicsBodyHandle handle, u8 layerIndex, bool isDynamic) { SetBodyLayer(JPH::BodyID(handle.Raw), layerIndex, isDynamic); }
    bool PhysicsScene::UpdateBodyProperties(PhysicsBodyHandle handle, const BodyPropertiesDesc& desc) { return UpdateBodyProperties(JPH::BodyID(handle.Raw), desc); }
    void PhysicsScene::SetBodyGravityFactor(PhysicsBodyHandle handle, f32 gravityFactor) { SetBodyGravityFactor(JPH::BodyID(handle.Raw), gravityFactor); }
    bool PhysicsScene::GetBodyAllowSleeping(PhysicsBodyHandle handle) const { return GetBodyAllowSleeping(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::SetBodyAllowSleeping(PhysicsBodyHandle handle, bool allowSleeping) { SetBodyAllowSleeping(JPH::BodyID(handle.Raw), allowSleeping); }
    bool PhysicsScene::IsActive(PhysicsBodyHandle handle) const { return IsActive(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::ActivateBody(PhysicsBodyHandle handle) { ActivateBody(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::DeactivateBody(PhysicsBodyHandle handle) { DeactivateBody(JPH::BodyID(handle.Raw)); }

    void PhysicsScene::SetLayerCollisionMatrix(const LayerCollisionMatrix &matrix) {
        m_LayerMatrix = matrix;
        m_PhysicsSystem.OptimizeBroadPhase();
    }

    void PhysicsScene::OptimizeBroadPhase() {
        m_PhysicsSystem.OptimizeBroadPhase();
    }

    bool PhysicsScene::IsBodyAlive(BodyID bodyID) const {
        if (bodyID.IsInvalid())
            return false;
        JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        return lock.Succeeded();
    }

    bool PhysicsScene::IsBodyInSimulation(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID)) return false;
        return m_PhysicsSystem.GetBodyInterface().IsAdded(bodyID);
    }

    void PhysicsScene::GetActiveBodyIDs(std::vector<BodyID>& outBodies) const {
        m_ActiveBodyIDs.clear();
        m_PhysicsSystem.GetActiveBodies(JPH::EBodyType::RigidBody, m_ActiveBodyIDs);
        outBodies.assign(m_ActiveBodyIDs.begin(), m_ActiveBodyIDs.end());
    }

    void PhysicsScene::DrainJustDeactivatedBodies(std::vector<BodyID>& outBodies) {
        m_ActivationListener.Drain(outBodies);
    }

    glm::vec3 PhysicsScene::GetBodyPosition(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::vec3(0.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetPosition(bodyID));
    }

    glm::vec3 PhysicsScene::GetCenterOfMassPosition(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::vec3(0.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetCenterOfMassPosition(bodyID));
    }

    glm::quat PhysicsScene::GetBodyRotation(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetRotation(bodyID));
    }

    glm::mat4 PhysicsScene::GetBodyTransform(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::mat4(1.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetWorldTransform(bodyID));
    }

    void PhysicsScene::SetBodyPositionAndRotation(BodyID bodyID, const glm::vec3 &position,
                                                  const glm::quat &rotation, bool activate) {
        if (!IsBodyAlive(bodyID))
            return;
        auto &bi = m_PhysicsSystem.GetBodyInterface();
        const JPH::EActivation activationMode =
            (activate && bi.IsAdded(bodyID)) ? JPH::EActivation::Activate : JPH::EActivation::DontActivate;
        bi.SetPositionAndRotation(bodyID, ToJolt(position), ToJolt(rotation), activationMode);
    }

    void PhysicsScene::MoveKinematic(BodyID bodyID, const glm::vec3 &targetPosition,
                                     const glm::quat &targetRotation, f32 deltaTime) {
        if (!IsBodyAlive(bodyID) || !IsFiniteVec3Local(targetPosition) || !std::isfinite(deltaTime) || deltaTime <= 0.0f)
            return;
        auto &bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID))
            return;
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded() || lock.GetBody().IsStatic())
                return;
        }
        bi.MoveKinematic(bodyID, ToJolt(targetPosition), ToJolt(SanitizeQuatLocal(targetRotation)), deltaTime);
    }

    glm::vec3 PhysicsScene::GetLinearVelocity(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::vec3(0.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetLinearVelocity(bodyID));
    }

    glm::vec3 PhysicsScene::GetAngularVelocity(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::vec3(0.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetAngularVelocity(bodyID));
    }

    glm::vec3 PhysicsScene::GetPointVelocity(BodyID bodyID, const glm::vec3& worldPosition) const {
        if (!IsBodyAlive(bodyID) || !IsFiniteVec3Local(worldPosition))
            return glm::vec3(0.0f);
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetPointVelocity(bodyID, ToJolt(worldPosition)));
    }

    void PhysicsScene::AddForce(BodyID bodyID, const glm::vec3& force) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) || !IsFiniteVec3Local(force))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID)) {
            EnqueueAction(bodyID, PendingActionKind::Force, force);
            return;
        }
        bi.AddForce(bodyID, ToJolt(force));
    }

    void PhysicsScene::AddForceAtPosition(BodyID bodyID, const glm::vec3& force, const glm::vec3& worldPosition) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) || !IsFiniteVec3Local(force) || !IsFiniteVec3Local(worldPosition))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID)) {
            EnqueueAction(bodyID, PendingActionKind::ForceAtPosition, force, worldPosition);
            return;
        }
        bi.AddForce(bodyID, ToJolt(force), ToJolt(worldPosition));
    }

    void PhysicsScene::AddTorque(BodyID bodyID, const glm::vec3& torque) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) || !IsFiniteVec3Local(torque))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID)) {
            EnqueueAction(bodyID, PendingActionKind::Torque, torque);
            return;
        }
        bi.AddTorque(bodyID, ToJolt(torque));
    }

    void PhysicsScene::AddLinearImpulse(BodyID bodyID, const glm::vec3& impulse) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) || !IsFiniteVec3Local(impulse))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID)) {
            EnqueueAction(bodyID, PendingActionKind::LinearImpulse, impulse);
            return;
        }
        bi.AddImpulse(bodyID, ToJolt(impulse));
    }

    void PhysicsScene::AddImpulseAtPosition(BodyID bodyID, const glm::vec3& impulse, const glm::vec3& worldPosition) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) || !IsFiniteVec3Local(impulse) || !IsFiniteVec3Local(worldPosition))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID)) {
            EnqueueAction(bodyID, PendingActionKind::ImpulseAtPosition, impulse, worldPosition);
            return;
        }
        bi.AddImpulse(bodyID, ToJolt(impulse), ToJolt(worldPosition));
    }

    void PhysicsScene::AddAngularImpulse(BodyID bodyID, const glm::vec3& angularImpulse) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID) || !IsFiniteVec3Local(angularImpulse))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID)) {
            EnqueueAction(bodyID, PendingActionKind::AngularImpulse, angularImpulse);
            return;
        }
        bi.AddAngularImpulse(bodyID, ToJolt(angularImpulse));
    }

    void PhysicsScene::SetLinearVelocity(BodyID bodyID, const glm::vec3 &velocity) {
        if (!IsBodyAlive(bodyID))
            return;
        auto &bi = m_PhysicsSystem.GetBodyInterface();
        if (bi.IsAdded(bodyID)) {
            bi.SetLinearVelocity(bodyID, ToJolt(velocity));
            return;
        }

        // A detached body has no broad-phase entry, so Jolt's BodyInterface
        // activation path cannot be used. Mutate its motion properties while
        // holding the body lock and defer activation until AddBody.
        JPH::BodyLockWrite lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (lock.Succeeded() && !lock.GetBody().IsStatic())
            lock.GetBody().SetLinearVelocityClamped(ToJolt(velocity));
    }

    void PhysicsScene::SetAngularVelocity(BodyID bodyID, const glm::vec3 &velocity) {
        if (!IsBodyAlive(bodyID))
            return;
        auto &bi = m_PhysicsSystem.GetBodyInterface();
        if (bi.IsAdded(bodyID)) {
            bi.SetAngularVelocity(bodyID, ToJolt(velocity));
            return;
        }

        JPH::BodyLockWrite lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (lock.Succeeded() && !lock.GetBody().IsStatic())
            lock.GetBody().SetAngularVelocityClamped(ToJolt(velocity));
    }

    bool PhysicsScene::IsActive(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return false;
        return m_PhysicsSystem.GetBodyInterface().IsActive(bodyID);
    }

    void PhysicsScene::ActivateBody(BodyID bodyID) {
        if (!IsBodyValid(bodyID))
            return;
        m_PhysicsSystem.GetBodyInterface().ActivateBody(bodyID);
    }

    void PhysicsScene::DeactivateBody(BodyID bodyID) {
        if (!IsBodyValid(bodyID))
            return;
        m_PhysicsSystem.GetBodyInterface().DeactivateBody(bodyID);
    }

    u32 PhysicsScene::GetNumBodies() const {
        return m_PhysicsSystem.GetNumBodies();
    }

    u32 PhysicsScene::GetNumActiveBodies() const {
        return m_PhysicsSystem.GetNumActiveBodies(JPH::EBodyType::RigidBody);
    }

    void PhysicsScene::SetGravity(const glm::vec3 &gravity) {
        m_Settings.Gravity = gravity;
        m_PhysicsSystem.SetGravity(JPH::Vec3(gravity.x, gravity.y, gravity.z));
    }

    glm::vec3 PhysicsScene::GetGravity() const {
        const JPH::Vec3 g = m_PhysicsSystem.GetGravity();
        return {g.GetX(), g.GetY(), g.GetZ()};
    }

    void PhysicsScene::AddConstraint(JPH::Constraint *constraint) {
        if (constraint) {
            m_PhysicsSystem.AddConstraint(constraint);
        }
    }

    void PhysicsScene::RemoveConstraint(JPH::Constraint *constraint) {
        if (constraint) {
            m_PhysicsSystem.RemoveConstraint(constraint);
        }
    }

    void PhysicsScene::AddStepListener(JPH::PhysicsStepListener *listener) {
        if (listener) {
            m_PhysicsSystem.AddStepListener(listener);
        }
    }

    void PhysicsScene::RemoveStepListener(JPH::PhysicsStepListener *listener) {
        if (listener) {
            m_PhysicsSystem.RemoveStepListener(listener);
        }
    }

    namespace {
        class GameLayerMaskFilter final : public JPH::ObjectLayerFilter {
        public:
            explicit GameLayerMaskFilter(u32 layerMask) : m_LayerMask(layerMask) {}

            bool ShouldCollide(JPH::ObjectLayer inLayer) const override {
                const u8 gameLayer = Layers::GetGameLayer(inLayer);
                return (m_LayerMask & (1u << gameLayer)) != 0u;
            }

        private:
            u32 m_LayerMask = 0xFFFFFFFFu;
        };

        class QueryBodyFilter final : public JPH::BodyFilter {
        public:
            QueryBodyFilter(bool ignoreTriggers,
                            BodyID ignoreBody,
                            std::span<const BodyID> additionalIgnoredBodies = {})
                : m_IgnoreTriggers(ignoreTriggers),
                  m_IgnoreBody(ignoreBody),
                  m_AdditionalIgnoredBodies(additionalIgnoredBodies) {}

            bool ShouldCollide(const JPH::BodyID& inBodyID) const override {
                return !IsIgnoredBody(inBodyID);
            }

            bool ShouldCollideLocked(const JPH::Body& inBody) const override {
                if (m_IgnoreTriggers && inBody.IsSensor()) return false;
                return !IsIgnoredBody(inBody.GetID());
            }

        private:
            bool IsIgnoredBody(const JPH::BodyID& id) const {
                if (!m_IgnoreBody.IsInvalid() && id == m_IgnoreBody) return true;
                for (const BodyID& ignored : m_AdditionalIgnoredBodies) {
                    if (!ignored.IsInvalid() && id == ignored) return true;
                }
                return false;
            }

            bool m_IgnoreTriggers = true;
            BodyID m_IgnoreBody{};
            std::span<const BodyID> m_AdditionalIgnoredBodies;
        };

        class QueryShapeFilter final : public JPH::ShapeFilter {
        public:
            explicit QueryShapeFilter(bool ignoreTriggers) : m_IgnoreTriggers(ignoreTriggers) {}

            bool ShouldCollide(const JPH::Shape* inShape2, const JPH::SubShapeID&) const override {
                if (!m_IgnoreTriggers || !inShape2) return true;
                const JPH::Shape* leaf = inShape2;
                while (leaf && leaf->GetType() == JPH::EShapeType::Decorated) {
                    leaf = static_cast<const JPH::DecoratedShape*>(leaf)->GetInnerShape();
                }
                if (!leaf) return true;
                if (leaf->GetType() != JPH::EShapeType::Convex && leaf->GetType() != JPH::EShapeType::Plane) {
                    return true;
                }
                const auto* kiteMat = JPH::DynamicCast<KiteJoltMaterial>(leaf->GetMaterial(JPH::SubShapeID()));
                return !(kiteMat && kiteMat->IsTrigger());
            }

            bool ShouldCollide(const JPH::Shape* inShape1,
                               const JPH::SubShapeID& inSubShapeIDOfShape1,
                               const JPH::Shape* inShape2,
                               const JPH::SubShapeID& inSubShapeIDOfShape2) const override {
                (void)inShape1;
                (void)inSubShapeIDOfShape1;
                return ShouldCollide(inShape2, inSubShapeIDOfShape2);
            }

        private:
            bool m_IgnoreTriggers = true;
        };
    }

    bool PhysicsScene::CastRay(const glm::vec3 &origin,
                               const glm::vec3 &direction,
                               f32 maxDistance,
                               RayCastHit &outHit,
                               u32 layerMask,
                               bool ignoreTriggers,
                               BodyID ignoreBody,
                               std::span<const BodyID> additionalIgnoredBodies) const {
        if (maxDistance <= 0.0f) return false;
        const glm::vec3 normDir =
            (glm::length(direction) > 0.0001f) ? glm::normalize(direction) : glm::vec3(0.0f, -1.0f, 0.0f);
        JPH::RRayCast ray(ToJolt(origin), ToJolt(normDir * maxDistance));
        JPH::RayCastSettings raySettings;
        raySettings.SetBackFaceMode(JPH::EBackFaceMode::CollideWithBackFaces);
        raySettings.mTreatConvexAsSolid = true;
        JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> collector;
        const GameLayerMaskFilter layerFilter(layerMask);
        const QueryBodyFilter bodyFilter(ignoreTriggers, ignoreBody, additionalIgnoredBodies);
        const QueryShapeFilter shapeFilter(ignoreTriggers);

        m_PhysicsSystem.GetNarrowPhaseQuery().CastRay(
            ray, raySettings, collector, {}, layerFilter, bodyFilter, shapeFilter);

        if (collector.HadHit()) {
            const JPH::RayCastResult& hit = collector.mHit;
            outHit.HitBodyID = hit.mBodyID;
            outHit.Fraction = std::clamp(hit.mFraction, 0.0f, 1.0f);
            outHit.Distance = maxDistance * outHit.Fraction;
            outHit.Position = origin + normDir * outHit.Distance;
            outHit.SubShapeIndex = hit.mSubShapeID2.GetValue();
            outHit.SurfaceTagId = 0;
            outHit.IsTrigger = false;

            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), hit.mBodyID);
            if (lock.Succeeded()) {
                const JPH::Body& body = lock.GetBody();
                outHit.IsTrigger = body.IsSensor();
                outHit.Normal = ToGlm(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, ray.GetPointOnRay(hit.mFraction)));
                if (const JPH::Shape* shape = body.GetShape()) {
                    if (const auto* kiteMat = JPH::DynamicCast<KiteJoltMaterial>(shape->GetMaterial(hit.mSubShapeID2))) {
                        outHit.SurfaceTagId = kiteMat->GetSurfaceTagId();
                        outHit.IsTrigger = outHit.IsTrigger || kiteMat->IsTrigger();
                    }
                }
            } else {
                outHit.Normal = ToGlm(
                    m_PhysicsSystem.GetBodyInterface()
                        .GetTransformedShape(hit.mBodyID)
                        .GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, ray.GetPointOnRay(hit.mFraction)));
            }
            return true;
        }
        return false;
    }

    bool PhysicsScene::SphereCast(const glm::vec3& origin,
                                  f32 radius,
                                  const glm::vec3& direction,
                                  f32 maxDistance,
                                  RayCastHit& outHit,
                                  u32 layerMask,
                                  bool ignoreTriggers,
                                  BodyID ignoreBody,
                                  std::span<const BodyID> additionalIgnoredBodies) const {
        if (maxDistance <= 0.0f) return false;
        const float dirLen = glm::length(direction);
        if (!std::isfinite(dirLen) || dirLen <= 1e-4f) return false;
        const glm::vec3 normDir = direction / dirLen;
        const float clampedRadius = std::clamp(std::isfinite(radius) ? radius : 0.25f, 0.01f, 50.0f);

        const JPH::SphereShape sphere(clampedRadius);
        const JPH::RVec3 baseOffset = ToJolt(origin);
        const JPH::RMat44 startTransform = JPH::RMat44::sTranslation(baseOffset);
        const JPH::RShapeCast shapeCast = JPH::RShapeCast::sFromWorldTransform(
            &sphere, JPH::Vec3::sReplicate(1.0f), startTransform, ToJolt(normDir * maxDistance));

        JPH::ShapeCastSettings settings;
        settings.mBackFaceModeTriangles = JPH::EBackFaceMode::IgnoreBackFaces;
        settings.mBackFaceModeConvex = JPH::EBackFaceMode::IgnoreBackFaces;
        settings.mReturnDeepestPoint = true;

        JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
        const GameLayerMaskFilter layerFilter(layerMask);
        const QueryBodyFilter bodyFilter(ignoreTriggers, ignoreBody, additionalIgnoredBodies);
        const QueryShapeFilter shapeFilter(ignoreTriggers);

        m_PhysicsSystem.GetNarrowPhaseQuery().CastShape(
            shapeCast, settings, baseOffset, collector, {}, layerFilter, bodyFilter, shapeFilter);

        if (!collector.HadHit()) return false;

        const JPH::ShapeCastResult& hit = collector.mHit;
        outHit.HitBodyID = hit.mBodyID2;
        outHit.Fraction = std::clamp(hit.mFraction, 0.0f, 1.0f);
        outHit.Distance = maxDistance * outHit.Fraction;
        outHit.Position = origin + ToGlm(hit.mContactPointOn2);
        outHit.SubShapeIndex = hit.mSubShapeID2.GetValue();
        outHit.SurfaceTagId = 0;
        outHit.IsTrigger = false;
        const float penLenSq = hit.mPenetrationAxis.LengthSq();
        if (penLenSq > 1e-12f) {
            outHit.Normal = glm::normalize(-ToGlm(hit.mPenetrationAxis));
        } else {
            outHit.Normal = -normDir;
        }
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), hit.mBodyID2);
            if (lock.Succeeded()) {
                const JPH::Body& body = lock.GetBody();
                outHit.IsTrigger = body.IsSensor();
                if (const JPH::Shape* shape = body.GetShape()) {
                    if (const auto* kiteMat = JPH::DynamicCast<KiteJoltMaterial>(shape->GetMaterial(hit.mSubShapeID2))) {
                        outHit.SurfaceTagId = kiteMat->GetSurfaceTagId();
                        outHit.IsTrigger = outHit.IsTrigger || kiteMat->IsTrigger();
                    }
                }
            }
        }
        return true;
    }

    bool PhysicsScene::OverlapSphere(const glm::vec3& center,
                                     f32 radius,
                                     std::vector<BodyID>& outBodies,
                                     u32 layerMask,
                                     bool ignoreTriggers,
                                     BodyID ignoreBody,
                                     std::span<const BodyID> additionalIgnoredBodies) const {
        outBodies.clear();
        if (!IsFiniteVec3Local(center) || !std::isfinite(radius) || radius <= 0.0f) {
            return false;
        }
        const float clampedRadius = std::clamp(radius, 0.005f, 100.0f);
        const JPH::SphereShape sphere(clampedRadius);
        const JPH::RVec3 baseOffset = ToJolt(center);
        const JPH::RMat44 transform = JPH::RMat44::sTranslation(baseOffset);
        JPH::CollideShapeSettings settings;
        settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;

        JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
        const GameLayerMaskFilter layerFilter(layerMask);
        const QueryBodyFilter bodyFilter(ignoreTriggers, ignoreBody, additionalIgnoredBodies);
        const QueryShapeFilter shapeFilter(ignoreTriggers);

        m_PhysicsSystem.GetNarrowPhaseQuery().CollideShape(
            &sphere, JPH::Vec3::sReplicate(1.0f), transform, settings, baseOffset,
            collector, {}, layerFilter, bodyFilter, shapeFilter);

        if (collector.mHits.empty()) {
            return false;
        }
        outBodies.reserve(collector.mHits.size());
        for (const auto& hit : collector.mHits) {
            outBodies.push_back(hit.mBodyID2);
        }
        std::sort(outBodies.begin(), outBodies.end(), [](const BodyID& a, const BodyID& b) {
            return a.GetIndexAndSequenceNumber() < b.GetIndexAndSequenceNumber();
        });
        outBodies.erase(std::unique(outBodies.begin(), outBodies.end()), outBodies.end());
        return !outBodies.empty();
    }

} // namespace Kite
