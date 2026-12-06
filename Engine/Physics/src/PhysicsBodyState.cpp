#include "PhysicsSceneInternal.hpp"

#include <Jolt/Physics/Collision/Shape/DecoratedShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/MutableCompoundShape.h>
#include <Jolt/Physics/Body/BodyLock.h>

#include <algorithm>
#include <cmath>

namespace Kite {

    using namespace PhysicsDetail;

    void PhysicsScene::DestroyBody(BodyID bodyID) {
        if (bodyID.IsInvalid())
            return;
        ClearQueuedImpulses(bodyID);
        RemoveConstraintsReferencingBody(bodyID);
        m_ContactCollector.NotifyBodyRemoved(bodyID);
        if (!IsBodyAlive(bodyID))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (bi.IsAdded(bodyID)) {
            bi.RemoveBody(bodyID);
        }
        bi.DestroyBody(bodyID);
        MarkBroadPhaseDirty();
    }

    bool PhysicsScene::SetBodyInSimulation(BodyID bodyID, bool inSimulation, bool activate) {
        if (bodyID.IsInvalid() || !IsBodyAlive(bodyID))
            return false;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        const bool isAdded = bi.IsAdded(bodyID);
        if (inSimulation && !isAdded) {
            bi.AddBody(bodyID, activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
            MarkBroadPhaseDirty();
        } else if (!inSimulation && isAdded) {
            RemoveConstraintsReferencingBody(bodyID);
            m_ContactCollector.NotifyBodyRemoved(bodyID);
            bi.RemoveBody(bodyID);
            MarkBroadPhaseDirty();
        }
        return bi.IsAdded(bodyID) == inSimulation;
    }

    void PhysicsScene::SetBodyLayer(BodyID bodyID, u8 layerIndex, bool isDynamic) {
        if (bodyID.IsInvalid())
            return;
        bool isSensor = false;
        bool isDebris = false;
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded())
                return;
            const JPH::Body& body = lock.GetBody();
            isSensor = body.IsSensor();
            isDebris = Layers::IsDebris(body.GetObjectLayer());
        }
        m_PhysicsSystem.GetBodyInterface().SetObjectLayer(bodyID, Layers::Make(isDynamic, isSensor, isDebris, layerIndex));
        MarkBroadPhaseDirty();
    }

    bool PhysicsScene::UpdateBodyProperties(BodyID bodyID, const BodyPropertiesDesc& desc) {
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

        bi.SetObjectLayer(bodyID, Layers::Make(isMoving, desc.IsSensor, desc.IsDebris, desc.LayerIndex));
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
        MarkBroadPhaseDirty();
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
            layer = Layers::Make(isMoving, body.IsSensor(), Layers::IsDebris(body.GetObjectLayer()), Layers::GetGameLayer(body.GetObjectLayer()));
        }

        auto& bi = m_PhysicsSystem.GetBodyInterface();
        const JPH::EActivation act = (activate && isMoving && bi.IsAdded(bodyID))
            ? JPH::EActivation::Activate
            : JPH::EActivation::DontActivate;
        bi.SetMotionType(bodyID, targetMotion, act);
        bi.SetObjectLayer(bodyID, layer);
        MarkBroadPhaseDirty();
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

    glm::dvec3 PhysicsScene::GetBodyPositionD(BodyID bodyID) const {
        if (!IsBodyAlive(bodyID))
            return glm::dvec3(0.0);
        return ToGlmDVec3(m_PhysicsSystem.GetBodyInterface().GetPosition(bodyID));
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

    void PhysicsScene::SetBodyPositionAndRotation(BodyID bodyID, const glm::vec3& position,
                                                  const glm::quat& rotation, bool activate) {
        if (!IsBodyAlive(bodyID))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        const JPH::EActivation activationMode =
            (activate && bi.IsAdded(bodyID)) ? JPH::EActivation::Activate : JPH::EActivation::DontActivate;
        bi.SetPositionAndRotation(bodyID, ToJoltRVec3(position), ToJolt(rotation), activationMode);
    }

    void PhysicsScene::SetBodyPositionAndRotationD(BodyID bodyID, const glm::dvec3& position,
                                                   const glm::quat& rotation, bool activate) {
        if (!IsFiniteDVec3Local(position) || !IsBodyAlive(bodyID))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        const JPH::EActivation activationMode =
            (activate && bi.IsAdded(bodyID)) ? JPH::EActivation::Activate : JPH::EActivation::DontActivate;
        bi.SetPositionAndRotation(bodyID, ToJoltRVec3(position), ToJolt(rotation), activationMode);
    }

    void PhysicsScene::MoveKinematic(BodyID bodyID, const glm::vec3& targetPosition,
                                     const glm::quat& targetRotation, f32 deltaTime) {
        if (!IsBodyAlive(bodyID) || !IsFiniteVec3Local(targetPosition) || !std::isfinite(deltaTime) || deltaTime <= 0.0f)
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID))
            return;
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded() || lock.GetBody().IsStatic())
                return;
        }
        bi.MoveKinematic(bodyID, ToJoltRVec3(targetPosition), ToJolt(SanitizeQuatLocal(targetRotation)), deltaTime);
    }

    void PhysicsScene::MoveKinematicD(BodyID bodyID, const glm::dvec3& targetPosition,
                                      const glm::quat& targetRotation, f32 deltaTime) {
        if (!IsBodyAlive(bodyID) || !IsFiniteDVec3Local(targetPosition) || !std::isfinite(deltaTime) || deltaTime <= 0.0f)
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(bodyID))
            return;
        {
            JPH::BodyLockRead lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
            if (!lock.Succeeded() || lock.GetBody().IsStatic())
                return;
        }
        bi.MoveKinematic(bodyID, ToJoltRVec3(targetPosition), ToJolt(SanitizeQuatLocal(targetRotation)), deltaTime);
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
        return ToGlm(m_PhysicsSystem.GetBodyInterface().GetPointVelocity(bodyID, ToJoltRVec3(worldPosition)));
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
        bi.AddForce(bodyID, ToJolt(force), ToJoltRVec3(worldPosition));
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
        bi.AddImpulse(bodyID, ToJolt(impulse), ToJoltRVec3(worldPosition));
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

    void PhysicsScene::SetLinearVelocity(BodyID bodyID, const glm::vec3& velocity) {
        if (!IsFiniteVec3Local(velocity) || !IsBodyAlive(bodyID))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (bi.IsAdded(bodyID)) {
            bi.SetLinearVelocity(bodyID, ToJolt(velocity));
            return;
        }

        JPH::BodyLockWrite lock(m_PhysicsSystem.GetBodyLockInterface(), bodyID);
        if (lock.Succeeded() && !lock.GetBody().IsStatic())
            lock.GetBody().SetLinearVelocityClamped(ToJolt(velocity));
    }

    void PhysicsScene::SetAngularVelocity(BodyID bodyID, const glm::vec3& velocity) {
        if (!IsFiniteVec3Local(velocity) || !IsBodyAlive(bodyID))
            return;
        auto& bi = m_PhysicsSystem.GetBodyInterface();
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

    bool PhysicsScene::IsBodyDynamic(PhysicsBodyHandle handle) const { return IsBodyDynamic(JPH::BodyID(handle.Raw)); }
    bool PhysicsScene::SetBodyMotionType(PhysicsBodyHandle handle, bool isDynamic, bool isKinematic, bool activate) {
        return SetBodyMotionType(JPH::BodyID(handle.Raw), isDynamic, isKinematic, activate);
    }
    f32 PhysicsScene::GetBodyFriction(PhysicsBodyHandle handle) const { return GetBodyFriction(JPH::BodyID(handle.Raw)); }
    f32 PhysicsScene::GetBodyRestitution(PhysicsBodyHandle handle) const { return GetBodyRestitution(JPH::BodyID(handle.Raw)); }
    f32 PhysicsScene::GetBodyMass(PhysicsBodyHandle handle) const { return GetBodyMass(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::DestroyBody(PhysicsBodyHandle handle) { DestroyBody(JPH::BodyID(handle.Raw)); }
    glm::vec3 PhysicsScene::GetBodyPosition(PhysicsBodyHandle handle) const { return GetBodyPosition(JPH::BodyID(handle.Raw)); }
    glm::dvec3 PhysicsScene::GetBodyPositionD(PhysicsBodyHandle handle) const { return GetBodyPositionD(JPH::BodyID(handle.Raw)); }
    glm::vec3 PhysicsScene::GetCenterOfMassPosition(PhysicsBodyHandle handle) const { return GetCenterOfMassPosition(JPH::BodyID(handle.Raw)); }
    glm::quat PhysicsScene::GetBodyRotation(PhysicsBodyHandle handle) const { return GetBodyRotation(JPH::BodyID(handle.Raw)); }
    glm::mat4 PhysicsScene::GetBodyTransform(PhysicsBodyHandle handle) const { return GetBodyTransform(JPH::BodyID(handle.Raw)); }
    void PhysicsScene::SetBodyPositionAndRotation(PhysicsBodyHandle handle, const glm::vec3& position, const glm::quat& rotation, bool activate) {
        SetBodyPositionAndRotation(JPH::BodyID(handle.Raw), position, rotation, activate);
    }
    void PhysicsScene::SetBodyPositionAndRotationD(PhysicsBodyHandle handle, const glm::dvec3& position, const glm::quat& rotation, bool activate) {
        SetBodyPositionAndRotationD(JPH::BodyID(handle.Raw), position, rotation, activate);
    }
    void PhysicsScene::MoveKinematic(PhysicsBodyHandle handle, const glm::vec3& targetPosition, const glm::quat& targetRotation, f32 deltaTime) {
        MoveKinematic(JPH::BodyID(handle.Raw), targetPosition, targetRotation, deltaTime);
    }
    void PhysicsScene::MoveKinematicD(PhysicsBodyHandle handle, const glm::dvec3& targetPosition, const glm::quat& targetRotation, f32 deltaTime) {
        MoveKinematicD(JPH::BodyID(handle.Raw), targetPosition, targetRotation, deltaTime);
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

} // namespace Kite
