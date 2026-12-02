#include <Kite/SceneJointBridge.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/JointComponents.hpp>
#include <Kite/SceneEventBus.hpp>
#include <Kite/Log.hpp>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <vector>

namespace Kite {

    namespace {
        template <typename Fn>
        void ForEachJointType(Fn&& fn) {
            fn.template operator()<FixedJoint3D>("FixedJoint3D");
            fn.template operator()<HingeJoint3D>("HingeJoint3D");
            fn.template operator()<SliderJoint3D>("SliderJoint3D");
            fn.template operator()<DistanceJoint3D>("DistanceJoint3D");
            fn.template operator()<ConeTwistJoint3D>("ConeTwistJoint3D");
            fn.template operator()<SixDOFJoint3D>("SixDOFJoint3D");
        }

        template <typename JointT>
        bool HasAnyJointOf(const entt::registry& registry) {
            return !registry.view<JointT>().empty();
        }

        bool HasAnyJointsInScene(const entt::registry& registry) {
            return HasAnyJointOf<FixedJoint3D>(registry) ||
                   HasAnyJointOf<HingeJoint3D>(registry) ||
                   HasAnyJointOf<SliderJoint3D>(registry) ||
                   HasAnyJointOf<DistanceJoint3D>(registry) ||
                   HasAnyJointOf<ConeTwistJoint3D>(registry) ||
                   HasAnyJointOf<SixDOFJoint3D>(registry);
        }

        uint64_t GetEntityUUIDOrFallback(const entt::registry& registry, entt::entity entity) {
            if (registry.valid(entity) && registry.all_of<IDComponent>(entity)) {
                return static_cast<uint64_t>(registry.get<IDComponent>(entity).ID);
            }
            return static_cast<uint64_t>(entt::to_integral(entity));
        }

        bool ComputeWorldPose(SceneData& scene, entt::entity entityID, glm::vec3& outPos, glm::quat& outRot) {
            auto& registry = scene.GetRegistry();
            if (!registry.valid(entityID) || !registry.all_of<TransformComponent>(entityID)) {
                return false;
            }
            const glm::mat4 world = scene.RecomputeWorldTransform(entityID);
            const glm::vec3 pos(world[3]);
            if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) {
                return false;
            }
            glm::vec3 c0(world[0]);
            glm::vec3 c1(world[1]);
            glm::vec3 c2(world[2]);
            const float l0 = glm::length(c0);
            const float l1 = glm::length(c1);
            const float l2 = glm::length(c2);
            glm::mat3 rotMat(1.0f);
            if (l0 > 1e-6f && l1 > 1e-6f && l2 > 1e-6f) {
                rotMat[0] = c0 / l0;
                rotMat[1] = c1 / l1;
                rotMat[2] = c2 / l2;
                if (glm::determinant(rotMat) < 0.0f) {
                    rotMat[0] = -rotMat[0];
                }
            }
            glm::quat rot = glm::quat_cast(rotMat);
            const float qLen = glm::length(rot);
            if (!std::isfinite(qLen) || qLen <= 1e-6f) {
                rot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            } else {
                rot /= qLen;
            }
            outPos = pos;
            outRot = rot;
            return true;
        }

        bool IsEntityActiveForJoint(const SceneData& scene, entt::entity entityID) {
            const auto& registry = scene.GetRegistry();
            if (!registry.valid(entityID)) return false;
            const bool isRuntime = scene.IsRuntimeSimulationActive();
            if (!IsEntityActive(registry, entityID, isRuntime)) {
                return false;
            }
            if (const auto* runtimeScene = const_cast<SceneData&>(scene).GetRuntimeScene()) {
                if (const auto* policy = registry.try_get<SimulationPolicyComponent>(entityID);
                    policy && policy->AllowPhysicsDetachment && runtimeScene->IsSimulationDormant(entityID)) {
                    return false;
                }
            }
            return true;
        }

        bool ResolveEndpointBody(const SceneData& scene,
                                 entt::entity entityID,
                                 PhysicsScene* physicsScene,
                                 PhysicsBodyHandle& outHandle,
                                 bool& outIsStatic) {
            outHandle = {};
            outIsStatic = true;
            if (!physicsScene || !IsEntityActiveForJoint(scene, entityID)) return false;
            const auto& registry = scene.GetRegistry();
            const auto* rb = registry.try_get<RigidBody3D>(entityID);
            if (!rb || rb->RuntimeBodyID.IsInvalid()) return false;
            if (!physicsScene->IsBodyInSimulation(rb->RuntimeBodyID)) return false;
            outHandle = rb->RuntimeBodyID;
            outIsStatic = (rb->MotionType == BodyMotionType::Static);
            return true;
        }

        struct ResolvedJointEndpoints {
            PhysicsBodyHandle BodyA{};
            PhysicsBodyHandle BodyB{};
            glm::vec3 WorldAnchorA{ 0.0f };
            glm::vec3 WorldAnchorB{ 0.0f };
            glm::quat WorldRotA{ 1.0f, 0.0f, 0.0f, 0.0f };
            glm::quat WorldRotB{ 1.0f, 0.0f, 0.0f, 0.0f };
            bool HasEntityB = false;
        };

        bool ResolveJointEndpoints(SceneData& scene,
                                   entt::entity ownerEntity,
                                   const JointCommonSettings& common,
                                   PhysicsScene* physicsScene,
                                   ResolvedJointEndpoints& out) {
            if (!physicsScene || common.Broken) return false;
            bool staticA = true;
            if (!ResolveEndpointBody(scene, ownerEntity, physicsScene, out.BodyA, staticA)) {
                return false;
            }
            glm::vec3 posA(0.0f);
            if (!ComputeWorldPose(scene, ownerEntity, posA, out.WorldRotA)) return false;
            out.WorldAnchorA = posA + out.WorldRotA * common.LocalAnchorA;

            const u64 connectedRaw = static_cast<u64>(common.ConnectedEntityUUID);
            if (connectedRaw != 0) {
                const entt::entity entB = scene.FindEntityHandleByUUID(common.ConnectedEntityUUID);
                if (entB == entt::null || entB == ownerEntity) return false;
                bool staticB = true;
                if (!ResolveEndpointBody(scene, entB, physicsScene, out.BodyB, staticB)) {
                    return false;
                }
                if (staticA && staticB) return false;
                glm::vec3 posB(0.0f);
                if (!ComputeWorldPose(scene, entB, posB, out.WorldRotB)) return false;
                out.HasEntityB = true;
                out.WorldAnchorB = common.AutoConfigureConnectedAnchor
                    ? out.WorldAnchorA
                    : (posB + out.WorldRotB * common.LocalAnchorB);
            } else {
                if (staticA) return false;
                out.BodyB = PhysicsBodyHandle{};
                out.HasEntityB = false;
                out.WorldRotB = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                out.WorldAnchorB = common.AutoConfigureConnectedAnchor ? out.WorldAnchorA : common.LocalAnchorB;
            }
            return true;
        }

        PhysicsConstraintHandle CreateJointConstraintFor(SceneData& scene, entt::entity entity, FixedJoint3D& j, PhysicsScene* ps) {
            ResolvedJointEndpoints ep;
            if (!ResolveJointEndpoints(scene, entity, j, ps, ep)) return {};
            FixedConstraintDesc desc;
            desc.BodyA = ep.BodyA;
            desc.BodyB = ep.BodyB;
            desc.CollideConnected = j.CollideConnected;
            desc.WorldAnchorA = ep.WorldAnchorA;
            desc.WorldAnchorB = ep.WorldAnchorB;
            desc.WorldAxisX1 = ep.WorldRotA * j.LocalAxisA;
            desc.WorldAxisY1 = ep.WorldRotA * glm::vec3(0.0f, 1.0f, 0.0f);
            if (j.AutoConfigureConnectedAnchor) {
                desc.WorldAxisX2 = desc.WorldAxisX1;
                desc.WorldAxisY2 = desc.WorldAxisY1;
            } else {
                desc.WorldAxisX2 = ep.WorldRotB * j.LocalAxisB;
                desc.WorldAxisY2 = ep.WorldRotB * glm::vec3(0.0f, 1.0f, 0.0f);
            }
            return ps->CreateFixedConstraint(desc);
        }

        PhysicsConstraintHandle CreateJointConstraintFor(SceneData& scene, entt::entity entity, HingeJoint3D& j, PhysicsScene* ps) {
            ResolvedJointEndpoints ep;
            if (!ResolveJointEndpoints(scene, entity, j, ps, ep)) return {};
            HingeConstraintDesc desc;
            desc.BodyA = ep.BodyA;
            desc.BodyB = ep.BodyB;
            desc.CollideConnected = j.CollideConnected;
            desc.WorldAnchorA = ep.WorldAnchorA;
            desc.WorldAnchorB = ep.WorldAnchorB;
            desc.WorldHingeAxisA = ep.WorldRotA * j.LocalAxisA;
            desc.WorldNormalAxisA = ep.WorldRotA * j.LocalNormalA;
            if (j.AutoConfigureConnectedAnchor) {
                desc.WorldHingeAxisB = desc.WorldHingeAxisA;
                desc.WorldNormalAxisB = desc.WorldNormalAxisA;
            } else {
                desc.WorldHingeAxisB = ep.WorldRotB * j.LocalAxisB;
                desc.WorldNormalAxisB = ep.WorldRotB * j.LocalNormalB;
            }
            desc.UseLimits = j.UseLimits;
            desc.LimitsMinRad = glm::radians(j.LimitsMinDeg);
            desc.LimitsMaxRad = glm::radians(j.LimitsMaxDeg);
            desc.MaxFrictionTorque = j.MaxFrictionTorque;
            desc.MotorMode = static_cast<u8>(j.MotorMode);
            desc.TargetVelocityRadPerSec = glm::radians(j.TargetVelocityDegPerSec);
            desc.TargetAngleRad = glm::radians(j.TargetAngleDeg);
            desc.SpringFrequency = j.SpringFrequency;
            desc.SpringDamping = j.SpringDamping;
            desc.MaxMotorTorque = j.MaxMotorTorque;
            return ps->CreateHingeConstraint(desc);
        }

        PhysicsConstraintHandle CreateJointConstraintFor(SceneData& scene, entt::entity entity, SliderJoint3D& j, PhysicsScene* ps) {
            ResolvedJointEndpoints ep;
            if (!ResolveJointEndpoints(scene, entity, j, ps, ep)) return {};
            SliderConstraintDesc desc;
            desc.BodyA = ep.BodyA;
            desc.BodyB = ep.BodyB;
            desc.CollideConnected = j.CollideConnected;
            desc.WorldAnchorA = ep.WorldAnchorA;
            desc.WorldAnchorB = ep.WorldAnchorB;
            desc.WorldSliderAxisA = ep.WorldRotA * j.LocalAxisA;
            desc.WorldNormalAxisA = ep.WorldRotA * j.LocalNormalA;
            if (j.AutoConfigureConnectedAnchor) {
                desc.WorldSliderAxisB = desc.WorldSliderAxisA;
                desc.WorldNormalAxisB = desc.WorldNormalAxisA;
            } else {
                desc.WorldSliderAxisB = ep.WorldRotB * j.LocalAxisB;
                desc.WorldNormalAxisB = ep.WorldRotB * j.LocalNormalB;
            }
            desc.UseLimits = j.UseLimits;
            desc.LimitsMin = j.LimitsMin;
            desc.LimitsMax = j.LimitsMax;
            desc.MaxFrictionForce = j.MaxFrictionForce;
            desc.MotorEnabled = j.MotorEnabled;
            desc.MotorPositionMode = j.MotorPositionMode;
            desc.TargetVelocity = j.TargetVelocity;
            desc.TargetPosition = j.TargetPosition;
            desc.SpringFrequency = j.SpringFrequency;
            desc.SpringDamping = j.SpringDamping;
            desc.MaxMotorForce = j.MaxMotorForce;
            return ps->CreateSliderConstraint(desc);
        }

        PhysicsConstraintHandle CreateJointConstraintFor(SceneData& scene, entt::entity entity, DistanceJoint3D& j, PhysicsScene* ps) {
            ResolvedJointEndpoints ep;
            if (!ResolveJointEndpoints(scene, entity, j, ps, ep)) return {};
            DistanceConstraintDesc desc;
            desc.BodyA = ep.BodyA;
            desc.BodyB = ep.BodyB;
            desc.CollideConnected = j.CollideConnected;
            desc.WorldAnchorA = ep.WorldAnchorA;
            desc.WorldAnchorB = ep.WorldAnchorB;
            desc.MinDistance = j.MinDistance;
            desc.MaxDistance = j.MaxDistance;
            desc.SpringFrequency = j.SpringFrequency;
            desc.SpringDamping = j.SpringDamping;
            return ps->CreateDistanceConstraint(desc);
        }

        PhysicsConstraintHandle CreateJointConstraintFor(SceneData& scene, entt::entity entity, ConeTwistJoint3D& j, PhysicsScene* ps) {
            ResolvedJointEndpoints ep;
            if (!ResolveJointEndpoints(scene, entity, j, ps, ep)) return {};
            ConeTwistConstraintDesc desc;
            desc.BodyA = ep.BodyA;
            desc.BodyB = ep.BodyB;
            desc.CollideConnected = j.CollideConnected;
            desc.WorldAnchorA = ep.WorldAnchorA;
            desc.WorldAnchorB = ep.WorldAnchorB;
            desc.WorldTwistAxisA = ep.WorldRotA * j.LocalTwistAxisA;
            desc.WorldPlaneAxisA = ep.WorldRotA * j.LocalPlaneAxisA;
            if (j.AutoConfigureConnectedAnchor) {
                desc.WorldTwistAxisB = desc.WorldTwistAxisA;
                desc.WorldPlaneAxisB = desc.WorldPlaneAxisA;
            } else {
                desc.WorldTwistAxisB = ep.WorldRotB * j.LocalTwistAxisB;
                desc.WorldPlaneAxisB = ep.WorldRotB * j.LocalPlaneAxisB;
            }
            desc.HalfConeAngleRad = glm::radians(j.HalfConeAngleDeg);
            desc.PlaneHalfConeAngleRad = glm::radians(j.PlaneHalfConeAngleDeg);
            desc.TwistMinRad = glm::radians(j.TwistMinDeg);
            desc.TwistMaxRad = glm::radians(j.TwistMaxDeg);
            desc.MaxFrictionTorque = j.MaxFrictionTorque;
            return ps->CreateConeTwistConstraint(desc);
        }

        PhysicsConstraintHandle CreateJointConstraintFor(SceneData& scene, entt::entity entity, SixDOFJoint3D& j, PhysicsScene* ps) {
            ResolvedJointEndpoints ep;
            if (!ResolveJointEndpoints(scene, entity, j, ps, ep)) return {};
            SixDOFConstraintDesc desc;
            desc.BodyA = ep.BodyA;
            desc.BodyB = ep.BodyB;
            desc.CollideConnected = j.CollideConnected;
            desc.WorldAnchorA = ep.WorldAnchorA;
            desc.WorldAnchorB = ep.WorldAnchorB;
            desc.WorldAxisX1 = ep.WorldRotA * j.LocalAxisXA;
            desc.WorldAxisY1 = ep.WorldRotA * j.LocalAxisYA;
            if (j.AutoConfigureConnectedAnchor) {
                desc.WorldAxisX2 = desc.WorldAxisX1;
                desc.WorldAxisY2 = desc.WorldAxisY1;
            } else {
                desc.WorldAxisX2 = ep.WorldRotB * j.LocalAxisXB;
                desc.WorldAxisY2 = ep.WorldRotB * j.LocalAxisYB;
            }
            for (int a = 0; a < 3; ++a) {
                desc.LinearMotion[a] = static_cast<u8>(j.LinearMotion[a]);
                desc.AngularMotion[a] = static_cast<u8>(j.AngularMotion[a]);
            }
            desc.LinearLimitMin = j.LinearLimitMin;
            desc.LinearLimitMax = j.LinearLimitMax;
            desc.AngularLimitMinRad = glm::radians(j.AngularLimitMinDeg);
            desc.AngularLimitMaxRad = glm::radians(j.AngularLimitMaxDeg);
            return ps->CreateSixDOFConstraint(desc);
        }

        template <typename JointT>
        void DestroyJointRuntimeHandle(JointT& joint, PhysicsScene* physicsScene) {
            if (joint.RuntimeHandle.IsValid()) {
                if (physicsScene) {
                    physicsScene->DestroyConstraint(joint.RuntimeHandle);
                }
                joint.RuntimeHandle = {};
            }
        }

        template <typename JointT>
        void SyncSingleJointState(SceneData& scene, entt::entity entity, JointT& joint, PhysicsScene* physicsScene) {
            if (!physicsScene) {
                joint.RuntimeHandle = {};
                return;
            }
            if (joint.Broken) {
                DestroyJointRuntimeHandle(joint, physicsScene);
                return;
            }
            if (joint.RuntimeHandle.IsValid() && physicsScene->IsConstraintValid(joint.RuntimeHandle)) {
                return;
            }
            joint.RuntimeHandle = CreateJointConstraintFor(scene, entity, joint, physicsScene);
        }
    } // namespace

    void SceneJointBridge::InitializeSceneJoints(SceneData& scene, PhysicsScene* physicsScene, bool resetRuntimeState) {
        auto& registry = scene.GetRegistry();
        if (!HasAnyJointsInScene(registry)) return;

        std::vector<entt::entity> entities;
        auto collect = [&](auto typeTag) {
            using JointT = typename decltype(typeTag)::type;
            for (auto entity : registry.view<JointT>()) {
                auto& j = registry.get<JointT>(entity);
                if (resetRuntimeState) {
                    DestroyJointRuntimeHandle(j, physicsScene);
                    j.Broken = false;
                }
                entities.push_back(entity);
            }
        };
        collect(entt::type_identity<FixedJoint3D>{});
        collect(entt::type_identity<HingeJoint3D>{});
        collect(entt::type_identity<SliderJoint3D>{});
        collect(entt::type_identity<DistanceJoint3D>{});
        collect(entt::type_identity<ConeTwistJoint3D>{});
        collect(entt::type_identity<SixDOFJoint3D>{});

        std::sort(entities.begin(), entities.end(), [&](entt::entity a, entt::entity b) {
            return GetEntityUUIDOrFallback(registry, a) < GetEntityUUIDOrFallback(registry, b);
        });
        entities.erase(std::unique(entities.begin(), entities.end()), entities.end());

        if (!physicsScene) return;
        for (entt::entity entity : entities) {
            ForEachJointType([&]<typename JointT>(const char*) {
                if (auto* j = registry.try_get<JointT>(entity)) {
                    SyncSingleJointState(scene, entity, *j, physicsScene);
                }
            });
        }
    }

    void SceneJointBridge::SyncEntityJoints(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !HasAnyJointsInScene(registry)) return;

        const uint64_t targetUUID = GetEntityUUIDOrFallback(registry, entityID);
        ForEachJointType([&]<typename JointT>(const char*) {
            if (auto* owned = registry.try_get<JointT>(entityID)) {
                SyncSingleJointState(scene, entityID, *owned, physicsScene);
            }
            if (targetUUID != 0) {
                auto view = registry.view<JointT>();
                for (auto other : view) {
                    if (other == entityID) continue;
                    auto& j = view.template get<JointT>(other);
                    if (static_cast<uint64_t>(j.ConnectedEntityUUID) == targetUUID) {
                        SyncSingleJointState(scene, other, j, physicsScene);
                    }
                }
            }
        });
    }

    void SceneJointBridge::SyncJointsBeforeStep(SceneData& scene, PhysicsScene* physicsScene) {
        if (!physicsScene) return;
        auto& registry = scene.GetRegistry();
        if (!HasAnyJointsInScene(registry)) return;

        ForEachJointType([&]<typename JointT>(const char*) {
            auto view = registry.view<JointT>();
            for (auto entity : view) {
                SyncSingleJointState(scene, entity, view.template get<JointT>(entity), physicsScene);
            }
        });

        for (auto entity : registry.view<HingeJoint3D>()) {
            const auto& h = registry.get<HingeJoint3D>(entity);
            if (!h.RuntimeHandle.IsValid()) continue;
            physicsScene->SetHingeConstraintMotor(
                h.RuntimeHandle,
                static_cast<u8>(h.MotorMode),
                glm::radians(h.TargetVelocityDegPerSec),
                glm::radians(h.TargetAngleDeg),
                h.SpringFrequency,
                h.SpringDamping,
                h.MaxMotorTorque);
        }

        for (auto entity : registry.view<SliderJoint3D>()) {
            const auto& s = registry.get<SliderJoint3D>(entity);
            if (!s.RuntimeHandle.IsValid()) continue;
            physicsScene->SetSliderConstraintMotor(
                s.RuntimeHandle,
                s.MotorEnabled,
                s.MotorPositionMode,
                s.TargetVelocity,
                s.TargetPosition,
                s.SpringFrequency,
                s.SpringDamping,
                s.MaxMotorForce);
        }
    }

    void SceneJointBridge::EvaluateBreakageAndSync(SceneData& scene, PhysicsScene* physicsScene, float fixedDt) {
        if (!physicsScene) return;
        auto& registry = scene.GetRegistry();
        if (!HasAnyJointsInScene(registry)) return;

        struct BrokenNotification {
            uint64_t SortUUID = 0;
            uint32_t KindOrder = 0;
            UUID OwnerUUID{ 0 };
            UUID ConnectedUUID{ 0 };
            std::string JointTypeName;
        };
        std::vector<BrokenNotification> brokenEvents;

        uint32_t kindOrder = 0;
        ForEachJointType([&]<typename JointT>(const char* typeName) {
            auto view = registry.view<JointT>();
            for (auto entity : view) {
                auto& j = view.template get<JointT>(entity);
                if (!j.RuntimeHandle.IsValid()) continue;
                if (!physicsScene->IsConstraintValid(j.RuntimeHandle)) {
                    j.RuntimeHandle = {};
                    continue;
                }
                if (j.BreakForce <= 0.0f && j.BreakTorque <= 0.0f) continue;

                const ConstraintImpulseInfo imp = physicsScene->GetConstraintImpulse(j.RuntimeHandle, fixedDt);
                if (!imp.Valid) continue;

                const bool forceExceeded = (j.BreakForce > 0.0f && imp.LinearForceN > j.BreakForce);
                const bool torqueExceeded = (j.BreakTorque > 0.0f && imp.AngularTorqueNm > j.BreakTorque);
                if (!forceExceeded && !torqueExceeded) continue;

                DestroyJointRuntimeHandle(j, physicsScene);
                j.Broken = true;

                if (const auto* rbA = registry.try_get<RigidBody3D>(entity); rbA && !rbA->RuntimeBodyID.IsInvalid()) {
                    physicsScene->ActivateBody(rbA->RuntimeBodyID);
                }
                if (static_cast<u64>(j.ConnectedEntityUUID) != 0) {
                    const entt::entity entB = scene.FindEntityHandleByUUID(j.ConnectedEntityUUID);
                    if (entB != entt::null) {
                        if (const auto* rbB = registry.try_get<RigidBody3D>(entB); rbB && !rbB->RuntimeBodyID.IsInvalid()) {
                            physicsScene->ActivateBody(rbB->RuntimeBodyID);
                        }
                    }
                }

                const UUID ownerUUID = registry.all_of<IDComponent>(entity)
                    ? registry.get<IDComponent>(entity).ID
                    : UUID(0);
                brokenEvents.push_back(BrokenNotification{
                    GetEntityUUIDOrFallback(registry, entity),
                    kindOrder,
                    ownerUUID,
                    j.ConnectedEntityUUID,
                    std::string(typeName)
                });
            }
            ++kindOrder;
        });

        if (brokenEvents.empty()) return;

        std::sort(brokenEvents.begin(), brokenEvents.end(), [](const BrokenNotification& a, const BrokenNotification& b) {
            if (a.SortUUID != b.SortUUID) return a.SortUUID < b.SortUUID;
            return a.KindOrder < b.KindOrder;
        });

        if (auto* runtimeScene = scene.GetRuntimeScene()) {
            auto& bus = runtimeScene->GetEventBus();
            for (const auto& ev : brokenEvents) {
                bus.Publish("Physics.JointBroken", ev.OwnerUUID, ev.ConnectedUUID, ev.JointTypeName);
            }
        }
    }

    void SceneJointBridge::TeardownEntityJoints(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID) || !HasAnyJointsInScene(registry)) return;

        const uint64_t targetUUID = GetEntityUUIDOrFallback(registry, entityID);
        ForEachJointType([&]<typename JointT>(const char*) {
            if (auto* owned = registry.try_get<JointT>(entityID)) {
                DestroyJointRuntimeHandle(*owned, physicsScene);
            }
            if (targetUUID != 0) {
                auto view = registry.view<JointT>();
                for (auto other : view) {
                    if (other == entityID) continue;
                    auto& j = view.template get<JointT>(other);
                    if (static_cast<uint64_t>(j.ConnectedEntityUUID) == targetUUID) {
                        DestroyJointRuntimeHandle(j, physicsScene);
                    }
                }
            }
        });
    }

    void SceneJointBridge::TeardownJointComponent(SceneData& scene, entt::entity entityID, PhysicsScene* physicsScene, entt::id_type componentType) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entityID)) return;

        ForEachJointType([&]<typename JointT>(const char*) {
            if (componentType == entt::type_hash<JointT>::value()) {
                if (auto* j = registry.try_get<JointT>(entityID)) {
                    DestroyJointRuntimeHandle(*j, physicsScene);
                }
            }
        });
    }

    void SceneJointBridge::TeardownAllJoints(SceneData& scene, PhysicsScene* physicsScene, bool resetBrokenState) {
        auto& registry = scene.GetRegistry();
        if (!HasAnyJointsInScene(registry)) return;

        ForEachJointType([&]<typename JointT>(const char*) {
            auto view = registry.view<JointT>();
            for (auto entity : view) {
                auto& j = view.template get<JointT>(entity);
                DestroyJointRuntimeHandle(j, physicsScene);
                if (resetBrokenState) {
                    j.Broken = false;
                }
            }
        });
    }

}
