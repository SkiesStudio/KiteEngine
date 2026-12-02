#include <Kite/PhysicsRagdoll.hpp>

#include <Kite/KiteJoltMaterial.hpp>
#include <Kite/Log.hpp>
#include <Kite/PhysicsJoltInterop.hpp>
#include <Kite/PhysicsLayers.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/PhysicsMath.hpp>
#include <Kite/PhysicsScene.hpp>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLockMulti.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Skeleton/Skeleton.h>
#include <Jolt/Skeleton/SkeletonPose.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace Kite {
    namespace {

        bool IsFiniteVec3(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool IsFiniteQuat(const glm::quat& q) {
            return std::isfinite(q.w) && std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z);
        }

        bool IsFiniteMat4(const glm::mat4& m) {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    if (!std::isfinite(m[c][r])) return false;
                }
            }
            return true;
        }

        glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback) {
            if (!IsFiniteVec3(v)) return fallback;
            const float lenSq = glm::dot(v, v);
            if (lenSq <= 1e-10f) return fallback;
            return v * (1.0f / std::sqrt(lenSq));
        }

        void ExtractRigidTransform(const glm::mat4& mat, glm::vec3& outPos, glm::quat& outRot) {
            if (!IsFiniteMat4(mat)) {
                outPos = glm::vec3(0.0f);
                outRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                return;
            }
            outPos = glm::vec3(mat[3]);
            glm::mat3 axes(
                SafeNormalize(glm::vec3(mat[0]), glm::vec3(1.0f, 0.0f, 0.0f)),
                SafeNormalize(glm::vec3(mat[1]), glm::vec3(0.0f, 1.0f, 0.0f)),
                SafeNormalize(glm::vec3(mat[2]), glm::vec3(0.0f, 0.0f, 1.0f)));
            if (glm::determinant(axes) < 0.0f) {
                axes[0] = -axes[0];
            }
            outRot = glm::normalize(glm::quat_cast(axes));
            if (!IsFiniteQuat(outRot)) {
                outRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
        }

        glm::mat4 ComposeRigid(const glm::vec3& pos, const glm::quat& rot) {
            const glm::quat unit = IsFiniteQuat(rot) && glm::dot(rot, rot) > 1e-8f
                ? glm::normalize(rot)
                : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            return glm::translate(glm::mat4(1.0f), IsFiniteVec3(pos) ? pos : glm::vec3(0.0f)) * glm::mat4_cast(unit);
        }

        JPH::ShapeRefC CreatePartShape(const RagdollPartDesc& part) {
            PhysicsMaterial pm;
            pm.Friction = std::max(0.0f, part.Friction);
            pm.Restitution = std::clamp(part.Restitution, 0.0f, 1.0f);
            pm.SurfaceTag = part.SurfaceTag.empty() ? "Default" : part.SurfaceTag;
            JPH::RefConst<JoltDetail::KiteJoltMaterial> mat = JoltDetail::KiteJoltMaterial::CreateFrom(pm, 0ull, false);

            switch (part.Shape) {
                case RagdollColliderShape::Box: {
                    const glm::vec3 he = glm::max(part.HalfExtents, glm::vec3(0.01f));
                    JPH::BoxShapeSettings s(ToJolt(he), std::min(0.02f, std::min(he.x, std::min(he.y, he.z)) * 0.25f), mat.GetPtr());
                    auto res = s.Create();
                    return res.IsValid() ? res.Get() : nullptr;
                }
                case RagdollColliderShape::Sphere: {
                    const float r = std::max(0.01f, part.Radius);
                    JPH::SphereShapeSettings s(r, mat.GetPtr());
                    auto res = s.Create();
                    return res.IsValid() ? res.Get() : nullptr;
                }
                case RagdollColliderShape::Capsule:
                default: {
                    const float r = std::max(0.01f, part.Radius);
                    const float hh = std::max(0.01f, part.HalfHeight);
                    JPH::CapsuleShapeSettings s(hh, r, mat.GetPtr());
                    auto res = s.Create();
                    return res.IsValid() ? res.Get() : nullptr;
                }
            }
        }

        void OrthonormalizeBasis(const glm::vec3& twistIn, const glm::vec3& planeIn, glm::vec3& outTwist, glm::vec3& outPlane) {
            outTwist = SafeNormalize(twistIn, glm::vec3(0.0f, 1.0f, 0.0f));
            glm::vec3 proj = planeIn - outTwist * glm::dot(planeIn, outTwist);
            if (glm::dot(proj, proj) <= 1e-8f) {
                const glm::vec3 upFallback = (std::abs(outTwist.y) < 0.9f)
                    ? glm::vec3(0.0f, 1.0f, 0.0f)
                    : glm::vec3(1.0f, 0.0f, 0.0f);
                proj = glm::cross(upFallback, outTwist);
            }
            outPlane = SafeNormalize(proj, glm::vec3(1.0f, 0.0f, 0.0f));
        }

        struct PartRuntimeMeta {
            std::string BoneName;
            int32_t ParentPartIndex = -1;
            int32_t SkeletonBoneIndex = -1;
            glm::mat4 BodyFromBone{ 1.0f };
            glm::mat4 BoneFromBody{ 1.0f };
        };

    } // namespace

    struct PhysicsRagdoll::Impl {
        PhysicsScene* Scene = nullptr;
        std::weak_ptr<std::atomic<bool>> SceneAliveToken;
        JPH::Ref<JPH::RagdollSettings> Settings;
        JPH::Ref<JPH::Ragdoll> Ragdoll;
        std::vector<PartRuntimeMeta> Parts;
        std::unordered_map<uint32_t, int32_t> BodyToPartIndex;
        RagdollDriveMode DriveMode = RagdollDriveMode::Kinematic;
        uint8_t LayerIndex = 0;
        float MotorStiffnessHz = 12.0f;
        float MotorDamping = 0.85f;
        float MaxMotorTorque = 1500.0f;
        bool InSimulation = false;

        bool IsSceneAlive() const {
            auto token = SceneAliveToken.lock();
            return Scene != nullptr && token && token->load(std::memory_order_acquire);
        }

        void ComputeTargetMatrices(const glm::mat4& entityWorld,
                                   std::span<const glm::mat4> modelBoneMatrices,
                                   JPH::RVec3& outRootOffset,
                                   JPH::Array<JPH::Mat44>& outJointMatrices) const {
            glm::vec3 entityPos(0.0f);
            glm::quat entityRot(1.0f, 0.0f, 0.0f, 0.0f);
            ExtractRigidTransform(entityWorld, entityPos, entityRot);
            const glm::mat4 entityRigid = ComposeRigid(entityPos, entityRot);
            outRootOffset = ToJoltRVec3(entityPos);

            outJointMatrices.resize(Parts.size());
            for (size_t i = 0; i < Parts.size(); ++i) {
                const auto& meta = Parts[i];
                const glm::mat4 modelBone =
                    (meta.SkeletonBoneIndex >= 0 && static_cast<size_t>(meta.SkeletonBoneIndex) < modelBoneMatrices.size() &&
                     IsFiniteMat4(modelBoneMatrices[static_cast<size_t>(meta.SkeletonBoneIndex)]))
                    ? modelBoneMatrices[static_cast<size_t>(meta.SkeletonBoneIndex)]
                    : glm::mat4(1.0f);

                const glm::mat4 worldBone = entityRigid * modelBone;
                glm::vec3 boneWorldPos(0.0f);
                glm::quat boneWorldRot(1.0f, 0.0f, 0.0f, 0.0f);
                ExtractRigidTransform(worldBone, boneWorldPos, boneWorldRot);
                const glm::mat4 bodyWorld = ComposeRigid(boneWorldPos, boneWorldRot) * meta.BodyFromBone;

                glm::vec3 bodyPos(0.0f);
                glm::quat bodyRot(1.0f, 0.0f, 0.0f, 0.0f);
                ExtractRigidTransform(bodyWorld, bodyPos, bodyRot);

                const JPH::Vec3 relTranslation = ToJolt(bodyPos - entityPos);
                outJointMatrices[i] = JPH::Mat44::sRotationTranslation(ToJolt(bodyRot), relTranslation);
            }
        }
    };

    PhysicsRagdoll::~PhysicsRagdoll() {
        Destroy();
    }

    std::shared_ptr<PhysicsRagdoll> PhysicsRagdoll::Create(PhysicsScene& scene,
                                                           const RagdollCreateDesc& desc,
                                                           const glm::mat4& initialEntityWorld) {
        if (desc.Parts.empty()) {
            return nullptr;
        }

        for (size_t i = 0; i < desc.Parts.size(); ++i) {
            if (desc.Parts[i].ParentPartIndex >= static_cast<int32_t>(i)) {
                KITE_CORE_ERROR("PhysicsRagdoll::Create failed: part {} parent {} is not topologically ordered",
                                i, desc.Parts[i].ParentPartIndex);
                return nullptr;
            }
        }

        glm::vec3 entityPos(0.0f);
        glm::quat entityRot(1.0f, 0.0f, 0.0f, 0.0f);
        ExtractRigidTransform(initialEntityWorld, entityPos, entityRot);
        const glm::mat4 entityRigid = ComposeRigid(entityPos, entityRot);

        JPH::Ref<JPH::Skeleton> joltSkeleton = new JPH::Skeleton();
        JPH::Ref<JPH::RagdollSettings> settings = new JPH::RagdollSettings();
        settings->mSkeleton = joltSkeleton;
        settings->mParts.resize(desc.Parts.size());

        std::vector<PartRuntimeMeta> metas(desc.Parts.size());
        std::vector<JPH::Mat44> partBindMatrices(desc.Parts.size());
        const JPH::ObjectLayer layer = Layers::Make(true, desc.LayerIndex & 31u);

        for (size_t i = 0; i < desc.Parts.size(); ++i) {
            const RagdollPartDesc& partDesc = desc.Parts[i];
            JPH::ShapeRefC shape = CreatePartShape(partDesc);
            if (!shape) {
                KITE_CORE_ERROR("PhysicsRagdoll::Create failed to build shape for bone '{}'", partDesc.BoneName);
                return nullptr;
            }

            joltSkeleton->AddJoint(partDesc.BoneName, partDesc.ParentPartIndex);

            glm::vec3 boneModelPos(0.0f);
            glm::quat boneModelRot(1.0f, 0.0f, 0.0f, 0.0f);
            ExtractRigidTransform(partDesc.BindModelMatrix, boneModelPos, boneModelRot);
            const glm::mat4 boneModelRigid = ComposeRigid(boneModelPos, boneModelRot);

            const glm::mat4 bodyFromBone = ComposeRigid(partDesc.LocalOffset, partDesc.LocalRotation);
            metas[i].BoneName = partDesc.BoneName;
            metas[i].ParentPartIndex = partDesc.ParentPartIndex;
            metas[i].SkeletonBoneIndex = partDesc.SkeletonBoneIndex;
            metas[i].BodyFromBone = bodyFromBone;
            metas[i].BoneFromBody = glm::inverse(bodyFromBone);

            const glm::mat4 worldBody = entityRigid * boneModelRigid * bodyFromBone;
            glm::vec3 bodyWorldPos(0.0f);
            glm::quat bodyWorldRot(1.0f, 0.0f, 0.0f, 0.0f);
            ExtractRigidTransform(worldBody, bodyWorldPos, bodyWorldRot);
            partBindMatrices[i] = JPH::Mat44::sRotationTranslation(ToJolt(bodyWorldRot), ToJolt(bodyWorldPos));

            auto& part = settings->mParts[i];
            part.SetShape(shape);
            part.mPosition = ToJoltRVec3(bodyWorldPos);
            part.mRotation = ToJolt(bodyWorldRot);
            part.mMotionType = (desc.InitialDriveMode == RagdollDriveMode::Kinematic)
                ? JPH::EMotionType::Kinematic
                : JPH::EMotionType::Dynamic;
            part.mAllowDynamicOrKinematic = true;
            part.mObjectLayer = layer;
            part.mUserData = desc.UserData;
            part.mFriction = std::max(0.0f, partDesc.Friction);
            part.mRestitution = std::clamp(partDesc.Restitution, 0.0f, 1.0f);
            part.mLinearDamping = std::max(0.0f, desc.LinearDamping);
            part.mAngularDamping = std::max(0.0f, desc.AngularDamping);
            part.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            part.mMassPropertiesOverride.mMass = std::max(0.1f, partDesc.Mass);

            if (partDesc.ParentPartIndex >= 0) {
                glm::vec3 boneWorldPos(0.0f);
                glm::quat boneWorldRot(1.0f, 0.0f, 0.0f, 0.0f);
                ExtractRigidTransform(entityRigid * boneModelRigid, boneWorldPos, boneWorldRot);

                glm::vec3 localTwist(0.0f, 1.0f, 0.0f);
                glm::vec3 localPlane(1.0f, 0.0f, 0.0f);
                OrthonormalizeBasis(partDesc.ConstraintTwistAxis, partDesc.ConstraintPlaneAxis, localTwist, localPlane);

                const glm::vec3 worldTwist = boneWorldRot * localTwist;
                const glm::vec3 worldPlane = boneWorldRot * localPlane;

                JPH::Ref<JPH::SwingTwistConstraintSettings> st = new JPH::SwingTwistConstraintSettings();
                st->mSpace = JPH::EConstraintSpace::WorldSpace;
                st->mPosition1 = st->mPosition2 = ToJoltRVec3(boneWorldPos);
                st->mTwistAxis1 = st->mTwistAxis2 = ToJolt(worldTwist);
                st->mPlaneAxis1 = st->mPlaneAxis2 = ToJolt(worldPlane);
                st->mNormalHalfConeAngle = glm::radians(std::clamp(partDesc.NormalHalfConeDeg, 0.0f, 180.0f));
                st->mPlaneHalfConeAngle = glm::radians(std::clamp(partDesc.PlaneHalfConeDeg, 0.0f, 180.0f));
                st->mTwistMinAngle = glm::radians(std::clamp(partDesc.TwistMinDeg, -180.0f, 180.0f));
                st->mTwistMaxAngle = glm::radians(std::clamp(partDesc.TwistMaxDeg, partDesc.TwistMinDeg, 180.0f));

                const float freqHz = std::max(0.1f, desc.MotorStiffness);
                const float damping = std::clamp(desc.MotorDamping, 0.05f, 4.0f);
                const float maxTorque = std::max(0.0f, desc.MaxMotorTorque);
                st->mSwingMotorSettings.mSpringSettings.mMode = JPH::ESpringMode::FrequencyAndDamping;
                st->mSwingMotorSettings.mSpringSettings.mFrequency = freqHz;
                st->mSwingMotorSettings.mSpringSettings.mDamping = damping;
                st->mSwingMotorSettings.mMinTorqueLimit = -maxTorque;
                st->mSwingMotorSettings.mMaxTorqueLimit = maxTorque;
                st->mTwistMotorSettings.mSpringSettings = st->mSwingMotorSettings.mSpringSettings;
                st->mTwistMotorSettings.mMinTorqueLimit = -maxTorque;
                st->mTwistMotorSettings.mMaxTorqueLimit = maxTorque;
                part.mToParent = st;
            }
        }

        if (desc.Stabilize) {
            settings->Stabilize();
        }
        settings->DisableParentChildCollisions(partBindMatrices.data());
        settings->CalculateBodyIndexToConstraintIndex();
        settings->CalculateConstraintIndexToBodyIdxPair();

        const JPH::CollisionGroup::GroupID groupId = scene.AllocateCollisionGroupID();
        JPH::Ref<JPH::Ragdoll> ragdoll = settings->CreateRagdoll(groupId, desc.UserData, &scene.GetSystem());
        if (!ragdoll) {
            KITE_CORE_ERROR("PhysicsRagdoll::Create failed: JPH::RagdollSettings::CreateRagdoll returned null");
            return nullptr;
        }

        auto instance = std::make_shared<PhysicsRagdoll>();
        instance->m_Impl = std::make_unique<Impl>();
        instance->m_Impl->Scene = &scene;
        instance->m_Impl->SceneAliveToken = scene.GetAliveToken();
        instance->m_Impl->Settings = settings;
        instance->m_Impl->Ragdoll = ragdoll;
        instance->m_Impl->Parts = std::move(metas);
        instance->m_Impl->DriveMode = desc.InitialDriveMode;
        instance->m_Impl->LayerIndex = desc.LayerIndex & 31u;
        instance->m_Impl->MotorStiffnessHz = desc.MotorStiffness;
        instance->m_Impl->MotorDamping = desc.MotorDamping;
        instance->m_Impl->MaxMotorTorque = desc.MaxMotorTorque;

        for (size_t i = 0; i < ragdoll->GetBodyCount(); ++i) {
            const JPH::BodyID bid = ragdoll->GetBodyID(static_cast<int>(i));
            if (!bid.IsInvalid()) {
                instance->m_Impl->BodyToPartIndex[bid.GetIndexAndSequenceNumber()] = static_cast<int32_t>(i);
            }
        }

        instance->SetMotorParameters(desc.MotorStiffness, desc.MotorDamping, desc.MaxMotorTorque);
        if (desc.StartInSimulation) {
            instance->SetInSimulation(true, desc.InitialDriveMode != RagdollDriveMode::Kinematic);
        }

        return instance;
    }

    void PhysicsRagdoll::Destroy() {
        if (!m_Impl) return;
        if (m_Impl->InSimulation && m_Impl->Ragdoll && m_Impl->IsSceneAlive()) {
            m_Impl->Ragdoll->RemoveFromPhysicsSystem(true);
        }
        m_Impl->InSimulation = false;
        m_Impl->Ragdoll = nullptr;
        m_Impl->Settings = nullptr;
        m_Impl->Scene = nullptr;
        m_Impl.reset();
    }

    bool PhysicsRagdoll::IsValid() const {
        return m_Impl && m_Impl->Ragdoll != nullptr && m_Impl->IsSceneAlive();
    }

    void PhysicsRagdoll::SetInSimulation(bool inSimulation, bool activate) {
        if (!IsValid() || m_Impl->InSimulation == inSimulation) return;
        if (inSimulation) {
            m_Impl->Ragdoll->AddToPhysicsSystem(
                activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate, true);
            m_Impl->InSimulation = true;
        } else {
            m_Impl->Ragdoll->RemoveFromPhysicsSystem(true);
            m_Impl->InSimulation = false;
        }
    }

    bool PhysicsRagdoll::IsInSimulation() const {
        return IsValid() && m_Impl->InSimulation;
    }

    void PhysicsRagdoll::SetDriveMode(RagdollDriveMode mode, bool activate) {
        if (!IsValid()) return;
        m_Impl->DriveMode = mode;

        auto& bi = m_Impl->Scene->GetBodyInterface();
        const JPH::EMotionType targetMotion = (mode == RagdollDriveMode::Kinematic)
            ? JPH::EMotionType::Kinematic
            : JPH::EMotionType::Dynamic;
        const JPH::EActivation activation = activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate;

        for (const JPH::BodyID bid : m_Impl->Ragdoll->GetBodyIDs()) {
            if (!bid.IsInvalid() && bi.IsAdded(bid)) {
                bi.SetMotionType(bid, targetMotion, activation);
                if (targetMotion == JPH::EMotionType::Kinematic) {
                    bi.SetLinearAndAngularVelocity(bid, JPH::Vec3::sZero(), JPH::Vec3::sZero());
                }
            }
        }

        const bool enableMotors = (mode == RagdollDriveMode::ActiveMotor);
        const JPH::EMotorState motorState = enableMotors ? JPH::EMotorState::Position : JPH::EMotorState::Off;
        for (size_t c = 0; c < m_Impl->Ragdoll->GetConstraintCount(); ++c) {
            auto* baseConstraint = m_Impl->Ragdoll->GetConstraint(static_cast<int>(c));
            if (baseConstraint && baseConstraint->GetSubType() == JPH::EConstraintSubType::SwingTwist) {
                auto* st = static_cast<JPH::SwingTwistConstraint*>(baseConstraint);
                st->SetSwingMotorState(motorState);
                st->SetTwistMotorState(motorState);
            }
        }
        m_Impl->Ragdoll->ResetWarmStart();
    }

    RagdollDriveMode PhysicsRagdoll::GetDriveMode() const {
        return m_Impl ? m_Impl->DriveMode : RagdollDriveMode::Kinematic;
    }

    void PhysicsRagdoll::SetMotorParameters(float stiffnessHz, float dampingRatio, float maxTorque) {
        if (!IsValid()) return;
        m_Impl->MotorStiffnessHz = std::max(0.1f, stiffnessHz);
        m_Impl->MotorDamping = std::clamp(dampingRatio, 0.05f, 4.0f);
        m_Impl->MaxMotorTorque = std::max(0.0f, maxTorque);

        for (size_t c = 0; c < m_Impl->Ragdoll->GetConstraintCount(); ++c) {
            auto* baseConstraint = m_Impl->Ragdoll->GetConstraint(static_cast<int>(c));
            if (baseConstraint && baseConstraint->GetSubType() == JPH::EConstraintSubType::SwingTwist) {
                auto* st = static_cast<JPH::SwingTwistConstraint*>(baseConstraint);
                auto& swing = st->GetSwingMotorSettings();
                swing.mSpringSettings.mMode = JPH::ESpringMode::FrequencyAndDamping;
                swing.mSpringSettings.mFrequency = m_Impl->MotorStiffnessHz;
                swing.mSpringSettings.mDamping = m_Impl->MotorDamping;
                swing.mMinTorqueLimit = -m_Impl->MaxMotorTorque;
                swing.mMaxTorqueLimit = m_Impl->MaxMotorTorque;

                auto& twist = st->GetTwistMotorSettings();
                twist.mSpringSettings = swing.mSpringSettings;
                twist.mMinTorqueLimit = -m_Impl->MaxMotorTorque;
                twist.mMaxTorqueLimit = m_Impl->MaxMotorTorque;
            }
        }
    }

    void PhysicsRagdoll::SetLayerIndex(uint8_t layerIndex) {
        if (!IsValid()) return;
        m_Impl->LayerIndex = layerIndex & 31u;
        auto& bi = m_Impl->Scene->GetBodyInterface();
        const JPH::ObjectLayer layer = Layers::Make(true, m_Impl->LayerIndex);
        for (const JPH::BodyID bid : m_Impl->Ragdoll->GetBodyIDs()) {
            if (!bid.IsInvalid()) {
                bi.SetObjectLayer(bid, layer);
            }
        }
    }

    void PhysicsRagdoll::SetLinearAndAngularVelocity(const glm::vec3& linearVel, const glm::vec3& angularVel) {
        if (!IsValid()) return;
        m_Impl->Ragdoll->SetLinearAndAngularVelocity(
            ToJolt(IsFiniteVec3(linearVel) ? linearVel : glm::vec3(0.0f)),
            ToJolt(IsFiniteVec3(angularVel) ? angularVel : glm::vec3(0.0f)),
            true);
    }

    void PhysicsRagdoll::AddImpulse(const glm::vec3& impulse) {
        if (!IsValid() || !IsFiniteVec3(impulse)) return;
        m_Impl->Ragdoll->AddImpulse(ToJolt(impulse), true);
    }

    void PhysicsRagdoll::SetPoseFromModelBones(const glm::mat4& entityWorld, std::span<const glm::mat4> modelBoneMatrices) {
        if (!IsValid()) return;
        JPH::RVec3 rootOffset = JPH::RVec3::sZero();
        JPH::Array<JPH::Mat44> jointMatrices;
        m_Impl->ComputeTargetMatrices(entityWorld, modelBoneMatrices, rootOffset, jointMatrices);
        m_Impl->Ragdoll->SetPose(rootOffset, jointMatrices.data(), true);
    }

    void PhysicsRagdoll::DriveKinematicFromModelBones(const glm::mat4& entityWorld,
                                                      std::span<const glm::mat4> modelBoneMatrices,
                                                      float dt) {
        if (!IsValid() || !std::isfinite(dt) || dt <= 1e-6f) return;
        JPH::RVec3 rootOffset = JPH::RVec3::sZero();
        JPH::Array<JPH::Mat44> jointMatrices;
        m_Impl->ComputeTargetMatrices(entityWorld, modelBoneMatrices, rootOffset, jointMatrices);
        m_Impl->Ragdoll->DriveToPoseUsingKinematics(rootOffset, jointMatrices.data(), dt, true);
    }

    void PhysicsRagdoll::DriveMotorsFromModelBones(std::span<const glm::mat4> modelBoneMatrices) {
        if (!IsValid() || !m_Impl->Settings || !m_Impl->Settings->GetSkeleton()) return;

        JPH::SkeletonPose targetPose;
        targetPose.SetSkeleton(m_Impl->Settings->GetSkeleton());

        std::vector<glm::quat> targetModelBodyRots(m_Impl->Parts.size(), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        for (size_t i = 0; i < m_Impl->Parts.size(); ++i) {
            const auto& meta = m_Impl->Parts[i];
            const glm::mat4 modelBone =
                (meta.SkeletonBoneIndex >= 0 && static_cast<size_t>(meta.SkeletonBoneIndex) < modelBoneMatrices.size() &&
                 IsFiniteMat4(modelBoneMatrices[static_cast<size_t>(meta.SkeletonBoneIndex)]))
                ? modelBoneMatrices[static_cast<size_t>(meta.SkeletonBoneIndex)]
                : glm::mat4(1.0f);

            glm::vec3 bonePos(0.0f);
            glm::quat boneRot(1.0f, 0.0f, 0.0f, 0.0f);
            ExtractRigidTransform(modelBone, bonePos, boneRot);
            const glm::mat4 modelBody = ComposeRigid(bonePos, boneRot) * meta.BodyFromBone;
            glm::vec3 bodyPos(0.0f);
            ExtractRigidTransform(modelBody, bodyPos, targetModelBodyRots[i]);

            auto& joint = targetPose.GetJoint(static_cast<int>(i));
            if (meta.ParentPartIndex >= 0) {
                const glm::quat& parentRot = targetModelBodyRots[static_cast<size_t>(meta.ParentPartIndex)];
                const glm::quat relRot = glm::normalize(glm::inverse(parentRot) * targetModelBodyRots[i]);
                joint.mRotation = ToJolt(relRot);
            } else {
                joint.mRotation = ToJolt(targetModelBodyRots[i]);
            }
            joint.mTranslation = ToJolt(bodyPos);
        }

        targetPose.CalculateJointMatrices();
        m_Impl->Ragdoll->DriveToPoseUsingMotors(targetPose);
    }

    bool PhysicsRagdoll::ReadWorldBoneMatrices(std::vector<glm::mat4>& outWorldBoneMatrices) const {
        if (!IsValid()) {
            outWorldBoneMatrices.clear();
            return false;
        }
        const auto& bodyIDs = m_Impl->Ragdoll->GetBodyIDs();
        const int count = static_cast<int>(bodyIDs.size());
        outWorldBoneMatrices.resize(static_cast<size_t>(count), glm::mat4(1.0f));
        if (count == 0) return true;

        JPH::BodyLockMultiRead lock(m_Impl->Scene->GetSystem().GetBodyLockInterface(), bodyIDs.data(), count);
        for (int i = 0; i < count; ++i) {
            const JPH::Body* body = lock.GetBody(i);
            if (!body) continue;
            const glm::vec3 bodyPos = ToGlm(body->GetPosition());
            const glm::quat bodyRot = ToGlm(body->GetRotation());
            if (!IsFiniteVec3(bodyPos) || !IsFiniteQuat(bodyRot)) {
                return false;
            }
            const glm::mat4 bodyWorld = ComposeRigid(bodyPos, bodyRot);
            const glm::mat4 boneWorld = bodyWorld * m_Impl->Parts[static_cast<size_t>(i)].BoneFromBody;
            if (!IsFiniteMat4(boneWorld)) {
                return false;
            }
            outWorldBoneMatrices[static_cast<size_t>(i)] = boneWorld;
        }
        return true;
    }

    size_t PhysicsRagdoll::GetPartCount() const {
        return m_Impl ? m_Impl->Parts.size() : 0;
    }

    PhysicsBodyHandle PhysicsRagdoll::GetPartBodyHandle(size_t partIndex) const {
        if (!IsValid() || partIndex >= m_Impl->Ragdoll->GetBodyCount()) return {};
        return FromJoltBodyID(m_Impl->Ragdoll->GetBodyID(static_cast<int>(partIndex)));
    }

    int32_t PhysicsRagdoll::FindPartIndexByBody(PhysicsBodyHandle bodyHandle) const {
        if (!m_Impl || bodyHandle.IsInvalid()) return -1;
        const auto it = m_Impl->BodyToPartIndex.find(bodyHandle.Raw);
        return (it != m_Impl->BodyToPartIndex.end()) ? it->second : -1;
    }

    int32_t PhysicsRagdoll::GetSkeletonBoneIndex(size_t partIndex) const {
        if (!m_Impl || partIndex >= m_Impl->Parts.size()) return -1;
        return m_Impl->Parts[partIndex].SkeletonBoneIndex;
    }

    const std::string& PhysicsRagdoll::GetPartBoneName(size_t partIndex) const {
        static const std::string s_Empty;
        if (!m_Impl || partIndex >= m_Impl->Parts.size()) return s_Empty;
        return m_Impl->Parts[partIndex].BoneName;
    }

}
