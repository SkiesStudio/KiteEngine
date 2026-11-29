#include <Axle/CameraDirector.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Entity.hpp>
#include <Axle/PhysicsScene.hpp>
#include <Axle/CharacterController.hpp>
#include <Axle/RenderService.hpp>
#include <Axle/RuntimeRenderTargetRegistry.hpp>

#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <Axle/PhysicsComponents.hpp>
#include <Axle/CameraComponents.hpp>
#include <Axle/AnimationComponents.hpp>

namespace Axle {

    namespace {
        glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback) {
            const float lenSq = glm::dot(v, v);
            if (!std::isfinite(lenSq) || lenSq <= 1e-8f) return fallback;
            return v * (1.0f / std::sqrt(lenSq));
        }

        glm::quat ExtractWorldRotation(const glm::mat4& worldMat) {
            const glm::vec3 col0 = SafeNormalize(glm::vec3(worldMat[0]), glm::vec3(1.0f, 0.0f, 0.0f));
            glm::vec3 col1 = SafeNormalize(glm::vec3(worldMat[1]), glm::vec3(0.0f, 1.0f, 0.0f));
            glm::vec3 col2 = glm::cross(col0, col1);
            if (glm::dot(col2, col2) <= 1e-8f) {
                return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            col2 = glm::normalize(col2);
            col1 = glm::normalize(glm::cross(col2, col0));
            const glm::mat3 basis(col0, col1, col2);
            return glm::normalize(glm::quat_cast(basis));
        }

        glm::vec3 ExtractYXZEulerDegrees(const glm::quat& orientation) {
            const glm::mat3 rot(glm::normalize(orientation));
            const glm::vec3 forward = SafeNormalize(-rot[2], glm::vec3(0.0f, 0.0f, -1.0f));
            const glm::vec3 right = SafeNormalize(rot[0], glm::vec3(1.0f, 0.0f, 0.0f));
            const glm::vec3 up = SafeNormalize(rot[1], glm::vec3(0.0f, 1.0f, 0.0f));

            const float sinPitch = std::clamp(forward.y, -1.0f, 1.0f);
            const float pitchRad = std::asin(sinPitch);
            const float yawRad = std::atan2(-forward.x, -forward.z);

            const glm::vec3 baseRight(std::cos(yawRad), 0.0f, -std::sin(yawRad));
            const glm::vec3 baseUp = SafeNormalize(glm::cross(baseRight, forward), glm::vec3(0.0f, 1.0f, 0.0f));
            const float rollRad = std::atan2(glm::dot(right, baseUp), glm::dot(right, baseRight));

            return glm::degrees(glm::vec3(pitchRad, yawRad, rollRad));
        }

        glm::quat OrientationFromYXZDegrees(const glm::vec3& eulerDeg) {
            const glm::vec3 rad = glm::radians(eulerDeg);
            const glm::quat qYaw = glm::angleAxis(rad.y, glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::quat qPitch = glm::angleAxis(rad.x, glm::vec3(1.0f, 0.0f, 0.0f));
            const glm::quat qRoll = glm::angleAxis(rad.z, glm::vec3(0.0f, 0.0f, 1.0f));
            return glm::normalize(qYaw * qPitch * qRoll);
        }

        glm::quat BuildLookAtOrientation(const glm::vec3& eye, const glm::vec3& target) {
            const glm::vec3 forward = SafeNormalize(target - eye, glm::vec3(0.0f, 0.0f, -1.0f));
            glm::vec3 worldUp(0.0f, 1.0f, 0.0f);
            if (std::abs(glm::dot(forward, worldUp)) > 0.995f) {
                worldUp = glm::vec3(0.0f, 0.0f, -1.0f);
            }
            const glm::vec3 right = SafeNormalize(glm::cross(forward, worldUp), glm::vec3(1.0f, 0.0f, 0.0f));
            const glm::vec3 up = SafeNormalize(glm::cross(right, forward), glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::mat3 basis(right, up, -forward);
            return glm::normalize(glm::quat_cast(basis));
        }

        BodyID FindIgnoreBodyInHierarchy(Scene& scene, entt::entity startEntity) {
            auto& reg = scene.GetRegistry();
            entt::entity cur = startEntity;
            for (int depth = 0; depth < 32 && cur != entt::null && reg.valid(cur); ++depth) {
                if (reg.all_of<CharacterControllerComponent>(cur)) {
                    const auto& ccc = reg.get<CharacterControllerComponent>(cur);
                    if (ccc.RuntimeController && ccc.RuntimeController->GetJoltCharacter()) {
                        const BodyID inner = ccc.RuntimeController->GetJoltCharacter()->GetInnerBodyID();
                        if (!inner.IsInvalid()) return inner;
                    }
                }
                if (reg.all_of<RigidBody3D>(cur)) {
                    const auto& rb = reg.get<RigidBody3D>(cur);
                    if (!rb.RuntimeBodyID.IsInvalid()) return rb.RuntimeBodyID;
                }
                if (!reg.all_of<HierarchyComponent>(cur)) break;
                cur = reg.get<HierarchyComponent>(cur).Parent;
            }
            return BodyID{};
        }

        bool FindPawnControlEulerDeg(Scene& scene, entt::entity startEntity, glm::vec3& outControlEulerDeg) {
            auto& reg = scene.GetRegistry();
            entt::entity cur = startEntity;
            for (int depth = 0; depth < 32 && cur != entt::null && reg.valid(cur); ++depth) {
                if (reg.all_of<PlayerControllerComponent>(cur)) {
                    outControlEulerDeg = reg.get<PlayerControllerComponent>(cur).ControlEulerDeg;
                    return true;
                }
                if (reg.all_of<PawnControlInputComponent>(cur)) {
                    outControlEulerDeg = reg.get<PawnControlInputComponent>(cur).ControlEulerDeg;
                    return true;
                }
                if (!reg.all_of<HierarchyComponent>(cur)) break;
                cur = reg.get<HierarchyComponent>(cur).Parent;
            }
            return false;
        }

        void GatherHierarchyShake(Scene& scene,
                                  entt::entity cameraEntity,
                                  bool isRuntime,
                                  glm::vec3& outOffset,
                                  glm::vec3& outRotationDeg,
                                  float& outFovDelta) {
            outOffset = glm::vec3(0.0f);
            outRotationDeg = glm::vec3(0.0f);
            outFovDelta = 0.0f;

            auto& reg = scene.GetRegistry();
            entt::entity cur = cameraEntity;
            for (int depth = 0; depth < 8 && cur != entt::null && reg.valid(cur); ++depth) {
                if (reg.all_of<CameraShakeComponent>(cur) && IsEntityActive(reg, cur, isRuntime)) {
                    const auto& shake = reg.get<CameraShakeComponent>(cur);
                    outOffset += shake.CurrentOffset;
                    outRotationDeg += shake.CurrentRotationDeg;
                    outFovDelta += shake.CurrentFovDelta;
                }
                if (!reg.all_of<HierarchyComponent>(cur)) break;
                cur = reg.get<HierarchyComponent>(cur).Parent;
            }
        }

        bool IsFullViewportRect(const glm::vec4& r) {
            return std::abs(r.x) <= 1e-4f &&
                   std::abs(r.y) <= 1e-4f &&
                   std::abs(r.z - 1.0f) <= 1e-4f &&
                   std::abs(r.w - 1.0f) <= 1e-4f;
        }

        float EvaluateBlendCurve(CameraBlendCurve curve, float t) {
            const float x = std::clamp(t, 0.0f, 1.0f);
            switch (curve) {
                case CameraBlendCurve::Linear:
                    return x;
                case CameraBlendCurve::EaseInOut:
                    return (x < 0.5f)
                        ? (4.0f * x * x * x)
                        : (1.0f - std::pow(-2.0f * x + 2.0f, 3.0f) * 0.5f);
                case CameraBlendCurve::SmoothStep:
                default:
                    return x * x * (3.0f - 2.0f * x);
            }
        }

        void UpdateFollowComponents(Scene& scene, float dt, bool isRuntime) {
            auto& reg = scene.GetRegistry();
            auto view = reg.view<CameraFollowComponent, TransformComponent>();
            for (auto entity : view) {
                if (!IsEntityActive(reg, entity, isRuntime)) continue;
                auto& follow = view.get<CameraFollowComponent>(entity);
                auto& tc = view.get<TransformComponent>(entity);
                const auto originalTranslation = tc.Translation;
                const auto originalRotation = tc.Rotation;

                const glm::mat4 currentWorld = scene.GetWorldTransform(entity);
                const glm::vec3 currentWorldPos = glm::vec3(currentWorld[3]);
                const glm::quat currentWorldRot = ExtractWorldRotation(currentWorld);

                glm::vec3 targetWorldPos = currentWorldPos;
                glm::quat targetWorldRot = currentWorldRot;
                bool hasFollowTarget = false;

                if (static_cast<uint64_t>(follow.FollowTarget) != 0) {
                    Entity targetEnt = scene.GetEntityByUUID(follow.FollowTarget);
                    if (targetEnt && static_cast<entt::entity>(targetEnt) != entity && targetEnt.HasComponent<TransformComponent>()) {
                        const glm::mat4 targetWorld = scene.GetWorldTransform(static_cast<entt::entity>(targetEnt));
                        targetWorldPos = glm::vec3(targetWorld[3]);
                        targetWorldRot = ExtractWorldRotation(targetWorld);
                        hasFollowTarget = true;
                    }
                }

                if (hasFollowTarget) {
                    if (!follow.HasFocusState) {
                        follow.CurrentFocusPoint = targetWorldPos;
                        follow.HasFocusState = true;
                    } else {
                        const glm::vec3 delta = targetWorldPos - follow.CurrentFocusPoint;
                        const glm::vec3 dead = glm::max(follow.DeadzoneExtents, glm::vec3(0.0f));
                        for (int axis = 0; axis < 3; ++axis) {
                            if (dead[axis] <= 1e-5f) {
                                follow.CurrentFocusPoint[axis] = targetWorldPos[axis];
                            } else if (delta[axis] > dead[axis]) {
                                follow.CurrentFocusPoint[axis] = targetWorldPos[axis] - dead[axis];
                            } else if (delta[axis] < -dead[axis]) {
                                follow.CurrentFocusPoint[axis] = targetWorldPos[axis] + dead[axis];
                            }
                        }
                    }

                    const glm::vec3 offset = follow.OffsetInTargetSpace ? (targetWorldRot * follow.Offset) : follow.Offset;
                    const glm::vec3 desiredPos = follow.CurrentFocusPoint + offset;
                    glm::vec3 nextWorldPos = currentWorldPos;
                    if (follow.FollowDamping <= 0.0f) {
                        nextWorldPos = desiredPos;
                    } else if (dt > 0.0f) {
                        const float alpha = 1.0f - std::exp(-follow.FollowDamping * dt);
                        nextWorldPos = glm::mix(currentWorldPos, desiredPos, std::clamp(alpha, 0.0f, 1.0f));
                    }

                    // Convert desired world position back into local TransformComponent
                    if (reg.all_of<HierarchyComponent>(entity)) {
                        const auto& hc = reg.get<HierarchyComponent>(entity);
                        if (hc.InheritTransform && hc.Parent != entt::null && reg.valid(hc.Parent)) {
                            const glm::mat4 parentWorld = scene.GetWorldTransform(hc.Parent);
                            const glm::mat4 invParent = glm::inverse(parentWorld);
                            tc.Translation = glm::vec3(invParent * glm::vec4(nextWorldPos, 1.0f));
                        } else {
                            tc.Translation = nextWorldPos;
                        }
                    } else {
                        tc.Translation = nextWorldPos;
                    }
                }

                if (static_cast<uint64_t>(follow.LookAtTarget) != 0) {
                    Entity lookEnt = scene.GetEntityByUUID(follow.LookAtTarget);
                    if (lookEnt && static_cast<entt::entity>(lookEnt) != entity && lookEnt.HasComponent<TransformComponent>()) {
                        const glm::mat4 lookWorld = scene.GetWorldTransform(static_cast<entt::entity>(lookEnt));
                        const glm::vec3 lookPos = glm::vec3(lookWorld[3]) + follow.LookAtOffset;

                        glm::vec3 eyePos = tc.Translation;
                        glm::quat parentWorldRot(1.0f, 0.0f, 0.0f, 0.0f);
                        bool hasParent = false;
                        if (reg.all_of<HierarchyComponent>(entity)) {
                            const auto& hc = reg.get<HierarchyComponent>(entity);
                            if (hc.InheritTransform && hc.Parent != entt::null && reg.valid(hc.Parent)) {
                                const glm::mat4 parentWorld = scene.GetWorldTransform(hc.Parent);
                                eyePos = glm::vec3(parentWorld * glm::vec4(tc.Translation, 1.0f));
                                parentWorldRot = ExtractWorldRotation(parentWorld);
                                hasParent = true;
                            }
                        }

                        const glm::quat desiredWorldRot = BuildLookAtOrientation(eyePos, lookPos);
                        glm::quat nextWorldRot = currentWorldRot;
                        if (follow.LookAtDamping <= 0.0f) {
                            nextWorldRot = desiredWorldRot;
                        } else if (dt > 0.0f) {
                            const float alpha = 1.0f - std::exp(-follow.LookAtDamping * dt);
                            nextWorldRot = glm::normalize(glm::slerp(currentWorldRot, desiredWorldRot, std::clamp(alpha, 0.0f, 1.0f)));
                        }
                        tc.Rotation = hasParent ? glm::normalize(glm::inverse(parentWorldRot) * nextWorldRot) : nextWorldRot;
                    }
                }
                if (tc.Translation != originalTranslation || tc.Rotation != originalRotation) {
                    scene.MarkTransformDirty(entity);
                }
            }
        }

        void UpdateSpringArmComponents(Scene& scene, float dt, PhysicsScene* physicsScene, bool isRuntime) {
            auto& reg = scene.GetRegistry();
            auto view = reg.view<SpringArmComponent, TransformComponent>();
            for (auto entity : view) {
                if (!IsEntityActive(reg, entity, isRuntime)) continue;
                auto& arm = view.get<SpringArmComponent>(entity);
                auto& tc = view.get<TransformComponent>(entity);

                arm.TargetLength = std::max(0.0f, std::isfinite(arm.TargetLength) ? arm.TargetLength : 5.0f);
                arm.MinLength = std::clamp(std::isfinite(arm.MinLength) ? arm.MinLength : 0.0f, 0.0f, arm.TargetLength);
                arm.ProbeRadius = std::clamp(std::isfinite(arm.ProbeRadius) ? arm.ProbeRadius : 0.25f, 0.01f, 50.0f);
                arm.ExtendRate = std::max(0.0f, std::isfinite(arm.ExtendRate) ? arm.ExtendRate : 4.0f);

                glm::vec3 parentWorldPos(0.0f);
                glm::quat parentWorldRot(1.0f, 0.0f, 0.0f, 0.0f);
                glm::vec3 armWorldScale = glm::max(glm::abs(tc.Scale), glm::vec3(1e-4f));
                bool hasParent = false;
                if (reg.all_of<HierarchyComponent>(entity)) {
                    const auto& hc = reg.get<HierarchyComponent>(entity);
                    if (hc.InheritTransform && hc.Parent != entt::null && reg.valid(hc.Parent)) {
                        const glm::mat4 parentWorld = scene.GetWorldTransform(hc.Parent);
                        parentWorldPos = glm::vec3(parentWorld[3]);
                        parentWorldRot = ExtractWorldRotation(parentWorld);
                        hasParent = true;
                        if (hc.InheritScale) {
                            const glm::vec3 pScale(
                                glm::length(glm::vec3(parentWorld[0])),
                                glm::length(glm::vec3(parentWorld[1])),
                                glm::length(glm::vec3(parentWorld[2])));
                            armWorldScale *= glm::max(pScale, glm::vec3(1e-4f));
                        }
                    }
                }

                // Compute desired arm orientation without reading back our own lagged rotation
                glm::vec3 desiredEulerDeg(0.0f);
                bool hasControlEuler = false;
                if (arm.UsePawnControlRotation) {
                    hasControlEuler = FindPawnControlEulerDeg(scene, entity, desiredEulerDeg);
                }
                if (!hasControlEuler) {
                    const glm::quat sourceRot = hasParent ? parentWorldRot : tc.Rotation;
                    desiredEulerDeg = ExtractYXZEulerDegrees(sourceRot);
                }
                const glm::vec3 maskedEuler(
                    arm.InheritPitch ? desiredEulerDeg.x : 0.0f,
                    arm.InheritYaw ? desiredEulerDeg.y : 0.0f,
                    arm.InheritRoll ? desiredEulerDeg.z : 0.0f);
                const glm::quat desiredWorldRot = OrientationFromYXZDegrees(maskedEuler);

                // Compute anchor origin cleanly from parent (or own local pos when unparented) + TargetOffset
                const glm::vec3 baseWorldPos = hasParent
                    ? glm::vec3(scene.GetWorldTransform(reg.get<HierarchyComponent>(entity).Parent) * glm::vec4(tc.Translation, 1.0f))
                    : tc.Translation;
                const glm::vec3 targetOriginWorld = baseWorldPos + arm.TargetOffset;

                const bool firstFrame = !arm.HasSmoothedState;
                if (firstFrame) {
                    arm.SmoothedWorldOrigin = targetOriginWorld;
                    arm.SmoothedWorldRotation = desiredWorldRot;
                    arm.EffectiveLength = arm.TargetLength;
                    arm.HasSmoothedState = true;
                } else if (dt > 0.0f) {
                    if (arm.PositionLagSpeed <= 0.0f) {
                        arm.SmoothedWorldOrigin = targetOriginWorld;
                    } else {
                        const float posAlpha = 1.0f - std::exp(-arm.PositionLagSpeed * dt);
                        arm.SmoothedWorldOrigin = glm::mix(arm.SmoothedWorldOrigin, targetOriginWorld, std::clamp(posAlpha, 0.0f, 1.0f));
                    }
                    if (arm.RotationLagSpeed <= 0.0f) {
                        arm.SmoothedWorldRotation = desiredWorldRot;
                    } else {
                        const float rotAlpha = 1.0f - std::exp(-arm.RotationLagSpeed * dt);
                        arm.SmoothedWorldRotation = glm::normalize(
                            glm::slerp(arm.SmoothedWorldRotation, desiredWorldRot, std::clamp(rotAlpha, 0.0f, 1.0f)));
                    }
                }

                // Apply desired arm orientation to arm TransformComponent (preserving non-drifting translation)
                if (arm.UsePawnControlRotation || hasParent) {
                    const auto rotation = hasParent
                        ? glm::normalize(glm::inverse(parentWorldRot) * arm.SmoothedWorldRotation)
                        : arm.SmoothedWorldRotation;
                    scene.SetLocalTransform(entity, tc.Translation, rotation, tc.Scale);
                }

                // Collision probe backwards along local +Z (since Axle cameras look down -Z)
                float desiredLength = arm.TargetLength;
                if (arm.DoCollisionTest && physicsScene && arm.TargetLength > 1e-4f) {
                    const glm::vec3 backDir = SafeNormalize(arm.SmoothedWorldRotation * glm::vec3(0.0f, 0.0f, 1.0f),
                                                            glm::vec3(0.0f, 0.0f, 1.0f));
                    const BodyID ignoreBody = FindIgnoreBodyInHierarchy(scene, entity);
                    RayCastHit hit;
                    if (physicsScene->SphereCast(arm.SmoothedWorldOrigin,
                                                 arm.ProbeRadius,
                                                 backDir,
                                                 arm.TargetLength,
                                                 hit,
                                                 arm.CollisionLayerMask,
                                                 /*ignoreTriggers=*/true,
                                                 ignoreBody)) {
                        desiredLength = std::clamp(hit.Distance, arm.MinLength, arm.TargetLength);
                    }
                }

                if (firstFrame || desiredLength <= arm.EffectiveLength) {
                    // Instant pull-in to prevent wall clipping
                    arm.EffectiveLength = desiredLength;
                } else if (dt > 0.0f) {
                    // Smooth camera boom release when obstruction clears
                    arm.EffectiveLength = std::min(desiredLength, arm.EffectiveLength + arm.ExtendRate * dt);
                }

                // Drive direct child sockets along local +Z (+ world lag offset expressed in arm-local coordinates)
                if (reg.all_of<HierarchyComponent>(entity)) {
                    const glm::vec3 localLagDelta =
                        (glm::inverse(arm.SmoothedWorldRotation) * (arm.SmoothedWorldOrigin - baseWorldPos)) / armWorldScale;
                    const glm::vec3 socketLocal = localLagDelta + glm::vec3(0.0f, 0.0f, arm.EffectiveLength) + arm.SocketOffset;
                    const auto& children = reg.get<HierarchyComponent>(entity).Children;
                    for (entt::entity childID : children) {
                        if (const auto* child = reg.try_get<TransformComponent>(childID)) {
                            scene.SetLocalTransform(childID, socketLocal, child->Rotation, child->Scale);
                        }
                    }
                }
            }
        }

        void UpdateCameraShakeComponents(Scene& scene, float dt, bool isRuntime) {
            auto& reg = scene.GetRegistry();
            auto view = reg.view<CameraShakeComponent>();
            for (auto entity : view) {
                if (!IsEntityActive(reg, entity, isRuntime)) continue;
                auto& shake = view.get<CameraShakeComponent>(entity);

                if (dt > 0.0f && shake.Trauma > 0.0f) {
                    constexpr float kTwoPi = 6.283185307179586f;
                    shake.Phase += dt * std::max(0.1f, shake.Frequency) * kTwoPi;
                    if (shake.Phase > 1e6f) {
                        shake.Phase = std::fmod(shake.Phase, kTwoPi);
                    }
                    shake.Trauma = std::max(0.0f, shake.Trauma - std::max(0.0f, shake.DecayRate) * dt);
                }

                const float t = std::clamp(shake.Trauma, 0.0f, 1.0f);
                const float strength = t * t;
                if (strength <= 1e-6f) {
                    shake.CurrentOffset = glm::vec3(0.0f);
                    shake.CurrentRotationDeg = glm::vec3(0.0f);
                    shake.CurrentFovDelta = 0.0f;
                    continue;
                }

                const float p = shake.Phase;
                const glm::vec3 transWave(
                    std::sin(p * 1.13f + 0.7f) * 0.6f + std::sin(p * 2.31f + 1.9f) * 0.4f,
                    std::sin(p * 1.37f + 2.1f) * 0.6f + std::cos(p * 2.07f + 0.4f) * 0.4f,
                    std::sin(p * 0.91f + 3.4f) * 0.6f + std::sin(p * 1.83f + 1.1f) * 0.4f);
                const glm::vec3 rotWave(
                    std::cos(p * 1.29f + 1.3f) * 0.65f + std::sin(p * 2.17f + 2.8f) * 0.35f,
                    std::sin(p * 1.07f + 2.5f) * 0.65f + std::cos(p * 2.43f + 0.9f) * 0.35f,
                    std::sin(p * 1.53f + 0.2f) * 0.65f + std::sin(p * 2.61f + 1.6f) * 0.35f);

                shake.CurrentOffset = transWave * (shake.MaxTranslation * strength);
                shake.CurrentRotationDeg = rotWave * (shake.MaxRotationDeg * strength);
                shake.CurrentFovDelta = (std::sin(p * 0.85f + 0.5f) * shake.MaxFovDelta) * strength;
            }
        }
    }

    void CameraRigSystem::Update(Scene& scene, float dt, PhysicsScene* physicsScene) {
        const float safeDt = (std::isfinite(dt) && dt > 0.0f) ? dt : 0.0f;
        const bool isRuntime = scene.IsRuntimeSimulationActive();

        UpdateFollowComponents(scene, safeDt, isRuntime);
        if (safeDt > 0.0f) {
            scene.UpdateWorldTransformsParallel(64);
        }
        UpdateSpringArmComponents(scene, safeDt, physicsScene, isRuntime);
        UpdateCameraShakeComponents(scene, safeDt, isRuntime);
    }

    void CameraRigSystem::ResetState(Scene& scene) {
        auto& reg = scene.GetRegistry();
        for (auto entity : reg.view<SpringArmComponent>()) {
            auto& arm = reg.get<SpringArmComponent>(entity);
            arm.EffectiveLength = arm.TargetLength;
            arm.SmoothedWorldOrigin = glm::vec3(0.0f);
            arm.SmoothedWorldRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            arm.HasSmoothedState = false;
        }
        for (auto entity : reg.view<CameraFollowComponent>()) {
            auto& follow = reg.get<CameraFollowComponent>(entity);
            follow.CurrentFocusPoint = glm::vec3(0.0f);
            follow.HasFocusState = false;
        }
        for (auto entity : reg.view<CameraShakeComponent>()) {
            auto& shake = reg.get<CameraShakeComponent>(entity);
            shake.Phase = 0.0f;
            shake.CurrentOffset = glm::vec3(0.0f);
            shake.CurrentRotationDeg = glm::vec3(0.0f);
            shake.CurrentFovDelta = 0.0f;
        }
    }

    void CameraDirector::Reset() {
        m_ActiveCameraUUID = UUID(0);
        m_HasActiveCamera = false;
        m_ActivePose = {};
        m_BlendedCamera = PerspectiveCamera();
        m_LastSnapshot = {};
        m_FromSnapshot = {};
        m_Blending = false;
        m_BlendElapsed = 0.0f;
        m_BlendDuration = 0.0f;
        m_BlendCurve = CameraBlendCurve::SmoothStep;
        m_PendingCameraCut = true;
        m_MainCullingMask = 0xFFFFFFFFu;
        m_MainViewportRect = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
        m_MainClearMode = ViewClearMode::ClearColorAndDepth;
        m_HasMainPostProcess = false;
        m_MainPostProcess = {};
        m_TargetTextureViews.clear();
        m_ViewportOverlayViews.clear();
    }

    bool CameraDirector::ConsumeCameraCut() {
        const bool cut = m_PendingCameraCut;
        m_PendingCameraCut = false;
        return cut;
    }

    void CameraDirector::Evaluate(Scene& scene, float dt, float defaultViewportAspect) {
        const float safeDt = (std::isfinite(dt) && dt > 0.0f) ? dt : 0.0f;
        const float candidateAspect = (defaultViewportAspect > 0.01f) ? defaultViewportAspect : m_DefaultViewportAspect;
        const float safeViewportAspect = (std::isfinite(candidateAspect) && candidateAspect > 0.01f)
            ? candidateAspect
            : 16.0f / 9.0f;
        m_LastViewportAspect = safeViewportAspect;

        m_TargetTextureViews.clear();
        m_ViewportOverlayViews.clear();

        auto& reg = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        auto camView = reg.view<TransformComponent, CameraComponent>();

        struct Candidate {
            entt::entity Handle = entt::null;
            UUID ID{ 0 };
            CameraComponent Comp;
        };

        std::vector<Candidate> screenCandidates;
        std::unordered_map<std::string, Candidate> targetWinners;

        auto betterCandidate = [](const Candidate& a, const Candidate& b) {
            if (a.Comp.Priority != b.Comp.Priority) return a.Comp.Priority > b.Comp.Priority;
            if (a.Comp.Primary != b.Comp.Primary) return a.Comp.Primary;
            return static_cast<uint64_t>(a.ID) < static_cast<uint64_t>(b.ID);
        };

        for (auto entity : camView) {
            if (!IsEntityActive(reg, entity, isRuntime)) continue;
            const auto& cam = camView.get<CameraComponent>(entity);
            const UUID uuid = reg.all_of<IDComponent>(entity)
                ? reg.get<IDComponent>(entity).ID
                : UUID(static_cast<uint64_t>(static_cast<uint32_t>(entity)));

            if (!cam.TargetTextureId.empty()) {
                const std::string normId = RuntimeRenderTargetRegistry::NormalizeTargetId(cam.TargetTextureId);
                if (normId.empty()) continue;
                Candidate cand{ entity, uuid, cam };
                cand.Comp.TargetTextureId = normId;
                auto it = targetWinners.find(normId);
                if (it == targetWinners.end() || betterCandidate(cand, it->second)) {
                    targetWinners[normId] = std::move(cand);
                }
            } else {
                screenCandidates.push_back(Candidate{ entity, uuid, cam });
            }
        }

        // Helper to resolve camera pose + shake
        auto buildPoseAndCamera = [&](entt::entity ent,
                                      const CameraComponent& cam,
                                      float baseAspect,
                                      glm::vec3& outUnshakenPos,
                                      glm::quat& outUnshakenRot,
                                      float& outShakeFovDelta,
                                      PerspectiveCamera& outShakenCam,
                                      glm::vec3& outShakenPos,
                                      glm::quat& outShakenRot) {
            const glm::mat4 worldMat = scene.GetWorldTransform(ent);
            outUnshakenPos = glm::vec3(worldMat[3]);
            outUnshakenRot = ExtractWorldRotation(worldMat);

            glm::vec3 shakeOffset(0.0f), shakeRotDeg(0.0f);
            outShakeFovDelta = 0.0f;
            GatherHierarchyShake(scene, ent, isRuntime, shakeOffset, shakeRotDeg, outShakeFovDelta);

            const glm::quat shakeQuat = OrientationFromYXZDegrees(shakeRotDeg);
            outShakenPos = outUnshakenPos + outUnshakenRot * shakeOffset;
            outShakenRot = glm::normalize(outUnshakenRot * shakeQuat);

            CameraComponent effectiveCam = cam;
            if (effectiveCam.Projection == CameraProjectionType::Perspective) {
                effectiveCam.FOV = std::clamp(effectiveCam.FOV + outShakeFovDelta, 5.0f, 165.0f);
            }
            effectiveCam.ApplyToCamera(outShakenCam, baseAspect);
            outShakenCam.SetPosition(outShakenPos);
            outShakenCam.SetOrientation(outShakenRot);
        };

        // 1. Build ordered offscreen RenderTarget views (executed before Main)
        std::vector<Candidate> sortedTargets;
        sortedTargets.reserve(targetWinners.size());
        for (auto& [id, cand] : targetWinners) {
            (void)id;
            sortedTargets.push_back(cand);
        }
        std::sort(sortedTargets.begin(), sortedTargets.end(), [](const Candidate& a, const Candidate& b) {
            if (a.Comp.Priority != b.Comp.Priority) return a.Comp.Priority < b.Comp.Priority;
            return static_cast<uint64_t>(a.ID) < static_cast<uint64_t>(b.ID);
        });
        for (const auto& t : sortedTargets) {
            const uint32_t rtW = std::clamp<uint32_t>(t.Comp.TargetTextureWidth, 16u, 4096u);
            const uint32_t rtH = std::clamp<uint32_t>(t.Comp.TargetTextureHeight, 16u, 4096u);
            const float rtAspect = static_cast<float>(rtW) / static_cast<float>(rtH);
            glm::vec3 uPos, sPos;
            glm::quat uRot, sRot;
            float sFov = 0.0f;
            PerspectiveCamera camObj;
            buildPoseAndCamera(t.Handle, t.Comp, rtAspect, uPos, uRot, sFov, camObj, sPos, sRot);

            DirectedCameraView view{};
            view.CameraUUID = t.ID;
            view.Priority = t.Comp.Priority;
            view.Primary = t.Comp.Primary;
            view.Camera = camObj;
            view.CullingMask = t.Comp.CullingMask;
            view.ViewportRect = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
            view.ClearMode = CameraComponent::ToViewClearMode(t.Comp.ClearMode);
            view.TargetTextureId = t.Comp.TargetTextureId;
            view.TargetTextureWidth = rtW;
            view.TargetTextureHeight = rtH;
            view.OverridePostProcess = t.Comp.OverridePostProcess;
            view.PostProcess = t.Comp.PostProcess;
            m_TargetTextureViews.push_back(std::move(view));
        }

        // 2. Select Main view winner + any secondary sub-rect ViewportRect overlays
        int mainIdx = -1;
        for (int i = 0; i < static_cast<int>(screenCandidates.size()); ++i) {
            const auto& c = screenCandidates[i];
            const bool isMainEligible = c.Comp.Primary || IsFullViewportRect(c.Comp.ViewportRect);
            if (!isMainEligible) continue;
            if (mainIdx < 0 || betterCandidate(c, screenCandidates[mainIdx])) {
                mainIdx = i;
            }
        }
        if (mainIdx < 0) {
            for (int i = 0; i < static_cast<int>(screenCandidates.size()); ++i) {
                if (mainIdx < 0 || betterCandidate(screenCandidates[i], screenCandidates[mainIdx])) {
                    mainIdx = i;
                }
            }
        }

        if (mainIdx < 0) {
            if (m_HasActiveCamera) {
                m_PendingCameraCut = true;
            }
            m_ActiveCameraUUID = UUID(0);
            m_HasActiveCamera = false;
            m_ActivePose = {};
            m_LastSnapshot = {};
            m_FromSnapshot = {};
            m_Blending = false;
            m_MainCullingMask = 0xFFFFFFFFu;
            m_MainViewportRect = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
            m_MainClearMode = ViewClearMode::ClearColorAndDepth;
            m_HasMainPostProcess = false;
            return;
        }

        const Candidate& mainCand = screenCandidates[mainIdx];
        const glm::vec4 normRect(
            std::clamp(mainCand.Comp.ViewportRect.x, 0.0f, 1.0f),
            std::clamp(mainCand.Comp.ViewportRect.y, 0.0f, 1.0f),
            std::clamp(mainCand.Comp.ViewportRect.z, 0.0f, 1.0f - std::clamp(mainCand.Comp.ViewportRect.x, 0.0f, 1.0f)),
            std::clamp(mainCand.Comp.ViewportRect.w, 0.0f, 1.0f - std::clamp(mainCand.Comp.ViewportRect.y, 0.0f, 1.0f)));
        const float mainRectAspect = (normRect.w > 1e-4f && normRect.z > 1e-4f)
            ? (safeViewportAspect * (normRect.z / normRect.w))
            : safeViewportAspect;
        const float toAspect = mainCand.Comp.ResolveAspectRatio(mainRectAspect);
        const float toNear = std::clamp(std::isfinite(mainCand.Comp.NearClip) ? mainCand.Comp.NearClip : 0.1f, 0.001f, 1000.0f);
        const float toFar = std::max(toNear + 0.01f, std::isfinite(mainCand.Comp.FarClip) ? mainCand.Comp.FarClip : 1000.0f);
        const float toFov = std::clamp(std::isfinite(mainCand.Comp.FOV) ? mainCand.Comp.FOV : 45.0f, 5.0f, 165.0f);
        const float toOrtho = std::clamp(std::isfinite(mainCand.Comp.OrthoSize) ? mainCand.Comp.OrthoSize : 10.0f, 0.05f, 10000.0f);
        const bool toIsOrtho = (mainCand.Comp.Projection == CameraProjectionType::Orthographic);

        glm::vec3 toUnshakenPos(0.0f), toShakenPos(0.0f);
        glm::quat toUnshakenRot(1.0f, 0.0f, 0.0f, 0.0f), toShakenRot(1.0f, 0.0f, 0.0f, 0.0f);
        float toShakeFovDelta = 0.0f;
        PerspectiveCamera toShakenCam;
        buildPoseAndCamera(mainCand.Handle, mainCand.Comp, mainRectAspect,
                           toUnshakenPos, toUnshakenRot, toShakeFovDelta,
                           toShakenCam, toShakenPos, toShakenRot);

        glm::vec3 totalShakeOffset(0.0f), totalShakeRotDeg(0.0f);
        float totalShakeFov = 0.0f;
        GatherHierarchyShake(scene, mainCand.Handle, isRuntime, totalShakeOffset, totalShakeRotDeg, totalShakeFov);

        PerspectiveCamera toUnshakenCam;
        mainCand.Comp.ApplyToCamera(toUnshakenCam, mainRectAspect);
        toUnshakenCam.SetPosition(toUnshakenPos);
        toUnshakenCam.SetOrientation(toUnshakenRot);

        const glm::vec3 prevPosePos = m_ActivePose.Position;
        const bool prevPoseValid = m_ActivePose.Valid;

        // Detect camera switch
        if (!m_HasActiveCamera || m_ActiveCameraUUID == UUID(0)) {
            m_ActiveCameraUUID = mainCand.ID;
            m_HasActiveCamera = true;
            m_Blending = false;
            m_PendingCameraCut = true;
        } else if (mainCand.ID != m_ActiveCameraUUID) {
            const float reqBlend = std::max(0.0f, mainCand.Comp.BlendTime);
            if (reqBlend > 1e-4f && m_LastSnapshot.Valid) {
                m_FromSnapshot = m_LastSnapshot;
                m_ActiveCameraUUID = mainCand.ID;
                m_Blending = true;
                m_BlendElapsed = 0.0f;
                m_BlendDuration = reqBlend;
                m_BlendCurve = mainCand.Comp.BlendCurve;
            } else {
                m_ActiveCameraUUID = mainCand.ID;
                m_Blending = false;
                m_PendingCameraCut = true;
            }
        }

        glm::vec3 blendedUnshakenPos = toUnshakenPos;
        glm::quat blendedUnshakenRot = toUnshakenRot;
        float blendedFov = toFov;
        float blendedOrtho = toOrtho;
        float blendedNear = toNear;
        float blendedFar = toFar;
        float blendedAspect = toAspect;
        bool blendedIsOrtho = toIsOrtho;
        glm::mat4 blendedProj = toUnshakenCam.GetProjectionMatrix();
        glm::mat4 blendedProjZO = toUnshakenCam.GetProjectionMatrixZO();

        if (m_Blending) {
            m_BlendElapsed += safeDt;
            const float rawT = (m_BlendDuration > 1e-5f)
                ? std::clamp(m_BlendElapsed / m_BlendDuration, 0.0f, 1.0f)
                : 1.0f;
            const float w = EvaluateBlendCurve(m_BlendCurve, rawT);

            blendedUnshakenPos = glm::mix(m_FromSnapshot.Position, toUnshakenPos, w);
            blendedUnshakenRot = glm::normalize(glm::slerp(m_FromSnapshot.Orientation, toUnshakenRot, w));
            blendedFov = glm::mix(m_FromSnapshot.FOV, toFov, w);
            blendedOrtho = glm::mix(m_FromSnapshot.OrthoSize, toOrtho, w);
            blendedNear = glm::mix(m_FromSnapshot.NearClip, toNear, w);
            blendedFar = glm::mix(m_FromSnapshot.FarClip, toFar, w);
            blendedAspect = glm::mix(m_FromSnapshot.AspectRatio, toAspect, w);

            if (m_FromSnapshot.IsOrthographic != toIsOrtho) {
                blendedProj = m_FromSnapshot.ProjectionMatrix * (1.0f - w) + toUnshakenCam.GetProjectionMatrix() * w;
                blendedProjZO = m_FromSnapshot.ProjectionMatrixZO * (1.0f - w) + toUnshakenCam.GetProjectionMatrixZO() * w;
                m_BlendedCamera.SetPerspective(blendedFov, blendedAspect, blendedNear, blendedFar);
                m_BlendedCamera.SetCustomProjection(blendedProj, blendedProjZO);
                blendedIsOrtho = (w >= 0.5f) ? toIsOrtho : m_FromSnapshot.IsOrthographic;
            } else if (toIsOrtho) {
                m_BlendedCamera.SetOrthographic(blendedOrtho, blendedAspect, blendedNear, blendedFar);
                blendedProj = m_BlendedCamera.GetProjectionMatrix();
                blendedProjZO = m_BlendedCamera.GetProjectionMatrixZO();
            } else {
                const float finalFov = std::clamp(blendedFov + totalShakeFov, 5.0f, 165.0f);
                m_BlendedCamera.SetPerspective(finalFov, blendedAspect, blendedNear, blendedFar);
                blendedProj = m_BlendedCamera.GetProjectionMatrix();
                blendedProjZO = m_BlendedCamera.GetProjectionMatrixZO();
            }

            if (rawT >= 1.0f) {
                m_Blending = false;
            }
        } else {
            m_BlendedCamera = toShakenCam;
        }

        const glm::vec3 finalPos = blendedUnshakenPos + blendedUnshakenRot * totalShakeOffset;
        const glm::quat finalRot = glm::normalize(blendedUnshakenRot * OrientationFromYXZDegrees(totalShakeRotDeg));
        m_BlendedCamera.SetPosition(finalPos);
        m_BlendedCamera.SetOrientation(finalRot);

        AnimationPresentationCameraHint camHint;
        camHint.Position = finalPos;
        camHint.Forward = glm::normalize(finalRot * glm::vec3(0.0f, 0.0f, -1.0f));
        camHint.VerticalFovDegrees = m_BlendedCamera.GetFOV();
        camHint.Valid = true;
        scene.SetAnimationPresentationCameraHint(camHint);

        // Record unshaken snapshot for uninterrupted mid-blend redirection
        m_LastSnapshot.Valid = true;
        m_LastSnapshot.Position = blendedUnshakenPos;
        m_LastSnapshot.Orientation = blendedUnshakenRot;
        m_LastSnapshot.FOV = blendedFov;
        m_LastSnapshot.OrthoSize = blendedOrtho;
        m_LastSnapshot.NearClip = blendedNear;
        m_LastSnapshot.FarClip = blendedFar;
        m_LastSnapshot.AspectRatio = blendedAspect;
        m_LastSnapshot.IsOrthographic = blendedIsOrtho;
        m_LastSnapshot.ProjectionMatrix = blendedProj;
        m_LastSnapshot.ProjectionMatrixZO = blendedProjZO;

        // Publish active pose (including AudioListener fallback coordinates)
        m_ActivePose.Valid = true;
        m_ActivePose.Position = finalPos;
        m_ActivePose.Orientation = finalRot;
        m_ActivePose.Forward = SafeNormalize(finalRot * glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 0.0f, -1.0f));
        m_ActivePose.Up = SafeNormalize(finalRot * glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        m_ActivePose.Velocity = (prevPoseValid && safeDt > 1e-5f) ? ((finalPos - prevPosePos) / safeDt) : glm::vec3(0.0f);
        m_ActivePose.FOV = m_BlendedCamera.GetFOV();
        m_ActivePose.OrthoSize = m_BlendedCamera.GetOrthographicSize();
        m_ActivePose.NearClip = m_BlendedCamera.GetNearClip();
        m_ActivePose.FarClip = m_BlendedCamera.GetFarClip();
        m_ActivePose.AspectRatio = m_BlendedCamera.GetAspectRatio();
        m_ActivePose.IsOrthographic = m_BlendedCamera.IsOrthographic();
        m_ActivePose.SourceCameraUUID = mainCand.ID;

        m_MainCullingMask = mainCand.Comp.CullingMask;
        m_MainViewportRect = normRect;
        m_MainClearMode = CameraComponent::ToViewClearMode(mainCand.Comp.ClearMode);
        m_HasMainPostProcess = mainCand.Comp.OverridePostProcess;
        m_MainPostProcess = mainCand.Comp.PostProcess;

        // 3. Collect custom sub-rect secondary views in ascending (Priority, UUID) order
        std::vector<Candidate> overlays;
        for (int i = 0; i < static_cast<int>(screenCandidates.size()); ++i) {
            if (i == mainIdx) continue;
            if (IsFullViewportRect(screenCandidates[i].Comp.ViewportRect)) continue;
            overlays.push_back(screenCandidates[i]);
        }
        std::sort(overlays.begin(), overlays.end(), [](const Candidate& a, const Candidate& b) {
            if (a.Comp.Priority != b.Comp.Priority) return a.Comp.Priority < b.Comp.Priority;
            return static_cast<uint64_t>(a.ID) < static_cast<uint64_t>(b.ID);
        });
        for (const auto& ov : overlays) {
            const glm::vec4 ovRect(
                std::clamp(ov.Comp.ViewportRect.x, 0.0f, 1.0f),
                std::clamp(ov.Comp.ViewportRect.y, 0.0f, 1.0f),
                std::clamp(ov.Comp.ViewportRect.z, 0.0f, 1.0f - std::clamp(ov.Comp.ViewportRect.x, 0.0f, 1.0f)),
                std::clamp(ov.Comp.ViewportRect.w, 0.0f, 1.0f - std::clamp(ov.Comp.ViewportRect.y, 0.0f, 1.0f)));
            if (ovRect.z <= 1e-4f || ovRect.w <= 1e-4f) continue;

            const float ovAspect = safeViewportAspect * (ovRect.z / ovRect.w);
            glm::vec3 uPos, sPos;
            glm::quat uRot, sRot;
            float sFov = 0.0f;
            PerspectiveCamera camObj;
            buildPoseAndCamera(ov.Handle, ov.Comp, ovAspect, uPos, uRot, sFov, camObj, sPos, sRot);

            DirectedCameraView view{};
            view.CameraUUID = ov.ID;
            view.Priority = ov.Comp.Priority;
            view.Primary = ov.Comp.Primary;
            view.Camera = camObj;
            view.CullingMask = ov.Comp.CullingMask;
            view.ViewportRect = ovRect;
            view.ClearMode = CameraComponent::ToViewClearMode(ov.Comp.ClearMode);
            view.OverridePostProcess = ov.Comp.OverridePostProcess;
            view.PostProcess = ov.Comp.PostProcess;
            m_ViewportOverlayViews.push_back(std::move(view));
        }
    }

    RenderResult CameraDirector::SubmitViews(Scene& scene, const ViewDispatchParams& params) {
        RenderResult mainResult;
        auto& renderService = RenderService::Get();
        auto& rtRegistry = RuntimeRenderTargetRegistry::Get();
        const bool isNative = RHI::RHIDevice::Get().IsNativeReady();

        // 1. Render all TargetTextureId cameras BEFORE Main so 3D screens & 2D minimaps sample live textures
        if (!params.RenderTargetTexturesOnlyWhenActive || scene.IsRuntimeSimulationActive() || !m_TargetTextureViews.empty()) {
            for (const auto& rtView : m_TargetTextureViews) {
                ViewRequest req;
                req.Kind = RenderViewKind::SecondaryCamera;
                req.Width = rtView.TargetTextureWidth;
                req.Height = rtView.TargetTextureHeight;
                req.Camera = rtView.Camera;
                req.Settings = params.BaseSettings;
                req.Settings.ShowPhysicsDebug = false;
                if (rtView.OverridePostProcess) {
                    rtView.PostProcess.ApplyTo(req.Settings);
                }
                req.ViewportRect = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
                req.ClearMode = rtView.ClearMode;
                req.CullingMask = rtView.CullingMask;
                req.IsGameplayView = params.IsGameplayView;
                req.ViewInstanceKey = static_cast<uint64_t>(rtView.CameraUUID) ^ 0x525443414D000000ull;
                req.SkipTargetTextureId = rtView.TargetTextureId;
                req.PhysicsScene = params.Physics;
                req.Name = "RenderTarget:" + rtView.TargetTextureId;
                req.CameraCut = true;
                req.TransformsCurrent = params.TransformsCurrent;
                req.DeltaTime = params.DeltaTime;

                if (isNative) {
                    const auto nativeTargets = rtRegistry.AcquireNative(
                        rtView.TargetTextureId, rtView.TargetTextureWidth, rtView.TargetTextureHeight);
                    if (!nativeTargets.Color || !nativeTargets.Color->IsValid()) {
                        RenderResult err;
                        err.Success = false;
                        err.ErrorMessage = "Failed to acquire native render target: " + rtView.TargetTextureId;
                        return err;
                    }
                    req.ColorTarget = nativeTargets.Color.get();
                    req.DepthTarget = nativeTargets.Depth.get();
                } else {
                    const auto glFBO = rtRegistry.AcquireGL(
                        rtView.TargetTextureId, rtView.TargetTextureWidth, rtView.TargetTextureHeight);
                    if (!glFBO) {
                        RenderResult err;
                        err.Success = false;
                        err.ErrorMessage = "Failed to acquire GL render target: " + rtView.TargetTextureId;
                        return err;
                    }
                    req.GLTargetFBO = glFBO;
                }

                const RenderResult rtRes = renderService.RenderView(scene, req);
                if (!rtRes.Success) {
                    return rtRes;
                }
            }
        }

        // 2. Render Main view
        ViewRequest mainReq;
        mainReq.Kind = RenderViewKind::Main;
        mainReq.Width = params.Width;
        mainReq.Height = params.Height;
        mainReq.Camera = params.MainCameraOverride ? *params.MainCameraOverride : m_BlendedCamera;
        mainReq.Settings = params.BaseSettings;
        if (!params.MainCameraOverride && m_HasMainPostProcess) {
            m_MainPostProcess.ApplyTo(mainReq.Settings);
        }
        mainReq.ViewportRect = params.MainCameraOverride ? glm::vec4(0.0f, 0.0f, 1.0f, 1.0f) : m_MainViewportRect;
        mainReq.ClearMode = params.MainCameraOverride ? ViewClearMode::ClearColorAndDepth : m_MainClearMode;
        mainReq.CullingMask = params.MainCameraOverride ? 0xFFFFFFFFu : m_MainCullingMask;
        mainReq.IsGameplayView = params.IsGameplayView;
        mainReq.ViewInstanceKey = 0;
        mainReq.ViewTargets = params.MainViewTargets;
        mainReq.ColorTarget = params.MainColorTarget;
        mainReq.DepthTarget = params.MainDepthTarget;
        mainReq.GLTargetFBO = params.MainGLTargetFBO;
        mainReq.PhysicsScene = params.Physics;
        if (params.MainExtraDebugLines && !params.MainExtraDebugLines->empty()) {
            mainReq.ExtraDebugLines = *params.MainExtraDebugLines;
        }
        mainReq.Name = "MainView";
        const bool directorCut = ConsumeCameraCut();
        mainReq.CameraCut = params.ForceMainCameraCut || (!params.MainCameraOverride && directorCut);
        mainReq.TransformsCurrent = params.TransformsCurrent;
        mainReq.DeltaTime = params.DeltaTime;

        mainResult = renderService.RenderView(scene, mainReq);
        if (!mainResult.Success) {
            return mainResult;
        }

        // 3. Render secondary sub-rect ViewportRect overlays (when not overridden by Editor/Eject camera)
        if (!params.MainCameraOverride) {
            for (const auto& ov : m_ViewportOverlayViews) {
                ViewRequest ovReq;
                ovReq.Kind = RenderViewKind::SecondaryCamera;
                ovReq.Width = params.Width;
                ovReq.Height = params.Height;
                ovReq.Camera = ov.Camera;
                ovReq.Settings = params.BaseSettings;
                ovReq.Settings.ShowPhysicsDebug = false;
                if (ov.OverridePostProcess) {
                    ov.PostProcess.ApplyTo(ovReq.Settings);
                }
                ovReq.ViewportRect = ov.ViewportRect;
                ovReq.ClearMode = ov.ClearMode;
                ovReq.CullingMask = ov.CullingMask;
                ovReq.IsGameplayView = params.IsGameplayView;
                ovReq.ViewInstanceKey = static_cast<uint64_t>(ov.CameraUUID) ^ 0x4F564C5900000000ull;
                ovReq.ViewTargets = nullptr; // Do not alias MainViewTargets onto secondary overlay policies
                ovReq.ColorTarget = params.MainColorTarget;
                ovReq.DepthTarget = params.MainDepthTarget;
                ovReq.GLTargetFBO = params.MainGLTargetFBO;
                ovReq.PhysicsScene = params.Physics;
                ovReq.Name = "OverlayCamera";
                ovReq.CameraCut = true;
                ovReq.TransformsCurrent = params.TransformsCurrent;
                ovReq.DeltaTime = params.DeltaTime;

                const RenderResult ovRes = renderService.RenderView(scene, ovReq);
                if (!ovRes.Success) {
                    return ovRes;
                }
            }
        }

        return mainResult;
    }

}
