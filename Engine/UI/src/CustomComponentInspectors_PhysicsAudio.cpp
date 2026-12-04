#include "EntityInspectorInternal.hpp"

#include <Kite/AssetManager.hpp>
#include <Kite/AudioClip.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/AudioEngine.hpp>
#include <Kite/AudioSource.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/JointComponents.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/SceneJointBridge.hpp>
#include <Kite/ScenePhysicsBridge.hpp>

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace Kite {

    namespace {

        void DrawCollisionShapeInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<CollisionShape3D>("CollisionShape3D", entity, [&](CollisionShape3D& cs) {
                bool shapeGeometryChanged = false;
                bool shapePropsChanged = false;

                const char* shapeTypeNames[] = { "Box", "Sphere", "Capsule", "Cylinder", "Cone", "Plane", "ConvexHull", "Mesh" };
                int currentShape = static_cast<int>(cs.ShapeType);
                if (ImGui::Combo("Shape Type", &currentShape, shapeTypeNames, IM_ARRAYSIZE(shapeTypeNames))) {
                    cs.ShapeType = static_cast<CollisionShapeType>(currentShape);
                    shapeGeometryChanged = true;
                }

                switch (cs.ShapeType) {
                    case CollisionShapeType::Box:
                        shapeGeometryChanged |= ImGui::DragFloat3("Half Extents", glm::value_ptr(cs.HalfExtent), 0.05f, 0.005f, 1000.0f);
                        break;
                    case CollisionShapeType::Sphere:
                        shapeGeometryChanged |= ImGui::DragFloat("Radius", &cs.Radius, 0.05f, 0.005f, 1000.0f);
                        break;
                    case CollisionShapeType::Capsule: {
                        const char* axisNames[] = { "X Axis", "Y Axis", "Z Axis" };
                        int axisIdx = static_cast<int>(std::min<uint8_t>(cs.CapsuleAxis, 2u));
                        if (ImGui::Combo("Capsule Axis", &axisIdx, axisNames, IM_ARRAYSIZE(axisNames))) {
                            cs.CapsuleAxis = static_cast<uint8_t>(axisIdx);
                            shapeGeometryChanged = true;
                        }
                        shapeGeometryChanged |= ImGui::DragFloat("Half Height", &cs.HalfHeight, 0.05f, 0.005f, 1000.0f);
                        shapeGeometryChanged |= ImGui::DragFloat("Radius", &cs.Radius, 0.05f, 0.005f, 1000.0f);
                        break;
                    }
                    case CollisionShapeType::Cylinder:
                    case CollisionShapeType::Cone:
                        shapeGeometryChanged |= ImGui::DragFloat("Half Height", &cs.HalfHeight, 0.05f, 0.005f, 1000.0f);
                        shapeGeometryChanged |= ImGui::DragFloat("Radius", &cs.Radius, 0.05f, 0.005f, 1000.0f);
                        break;
                    case CollisionShapeType::Plane:
                        if (ImGui::DragFloat("Plane Half Extent", &cs.HalfExtent.x, 0.5f, 0.005f, 5000.0f)) {
                            cs.HalfExtent.z = cs.HalfExtent.x;
                            shapeGeometryChanged = true;
                        }
                        break;
                    case CollisionShapeType::ConvexHull:
                    case CollisionShapeType::Mesh: {
                        if (cs.ShapeType == CollisionShapeType::Mesh &&
                            entity.HasComponent<RigidBody3D>() &&
                            entity.GetComponent<RigidBody3D>().MotionType != BodyMotionType::Static) {
                            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.3f, 1.0f), "[!] Static Mesh collider cannot be Dynamic/Kinematic.");
                        } else {
                            ImGui::TextDisabled("Uses active MeshInstance3D / CookedShapePath geometry");
                        }
                        char cookedBuf[512] = {};
                        std::snprintf(cookedBuf, sizeof(cookedBuf), "%s", cs.CookedShapePath.c_str());
                        if (ImGui::InputText("Cooked Shape", cookedBuf, sizeof(cookedBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                            cs.CookedShapePath = cookedBuf;
                            shapeGeometryChanged = true;
                        }
                        break;
                    }
                }

                const entt::entity handle = static_cast<entt::entity>(entity);
                const bool canFitToMesh = ctx.ScenePtr
                    ? EntityHasMeshSourceInHierarchy(*ctx.ScenePtr, handle)
                    : entity.HasComponent<MeshInstance3D>();
                auto runFitToMesh = [&]() -> bool {
                    if (ctx.ScenePtr) return FitColliderToEntityMeshBounds(*ctx.ScenePtr, handle, cs);
                    if (entity.HasComponent<MeshInstance3D>()) {
                        if (auto src = ResolveMeshSourceCPU(entity.GetComponent<MeshInstance3D>())) {
                            return FitColliderToMeshSource(*src, cs);
                        }
                    }
                    return false;
                };
                if (cs.ShapeType != CollisionShapeType::ConvexHull &&
                    cs.ShapeType != CollisionShapeType::Mesh &&
                    cs.ShapeType != CollisionShapeType::Plane &&
                    canFitToMesh) {
                    if (ImGui::Checkbox("Auto Fit To Mesh", &cs.AutoFitToMesh)) {
                        if (cs.AutoFitToMesh) runFitToMesh();
                        shapeGeometryChanged = true;
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Fit Collider to Mesh Bounds")) {
                        if (runFitToMesh()) shapeGeometryChanged = true;
                    }
                }

                shapeGeometryChanged |= ImGui::DragFloat3("Offset", glm::value_ptr(cs.Offset), 0.05f);
                glm::vec3 colRotDeg = glm::degrees(glm::eulerAngles(cs.Rotation));
                if (ImGui::DragFloat3("Collider Rotation", glm::value_ptr(colRotDeg), 0.5f)) {
                    cs.Rotation = glm::normalize(glm::quat(glm::radians(colRotDeg)));
                    shapeGeometryChanged = true;
                }

                shapePropsChanged |= ImGui::SliderFloat("Friction", &cs.Friction, 0.0f, 2.0f, "%.2f");
                shapePropsChanged |= ImGui::SliderFloat("Restitution", &cs.Restitution, 0.0f, 1.0f, "%.2f");
                shapePropsChanged |= ImGui::DragFloat("Density (kg/m3)", &cs.Density, 10.0f, 1.0f, 50000.0f, "%.1f");

                const char* combineNames[] = { "Average", "Min", "Max", "Multiply" };
                int fc = static_cast<int>(cs.FrictionCombine);
                if (ImGui::Combo("Friction Combine", &fc, combineNames, IM_ARRAYSIZE(combineNames))) {
                    cs.FrictionCombine = static_cast<PhysicsCombineMode>(fc);
                    shapePropsChanged = true;
                }
                int rc = static_cast<int>(cs.RestitutionCombine);
                if (ImGui::Combo("Restitution Combine", &rc, combineNames, IM_ARRAYSIZE(combineNames))) {
                    cs.RestitutionCombine = static_cast<PhysicsCombineMode>(rc);
                    shapePropsChanged = true;
                }

                char tagBuf[128] = {};
                std::snprintf(tagBuf, sizeof(tagBuf), "%s", cs.SurfaceTag.c_str());
                if (ImGui::InputText("Surface Tag", tagBuf, sizeof(tagBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    cs.SurfaceTag = tagBuf[0] ? std::string(tagBuf) : std::string("Default");
                    shapePropsChanged = true;
                }
                char matPathBuf[512] = {};
                std::snprintf(matPathBuf, sizeof(matPathBuf), "%s", cs.PhysicsMaterialPath.c_str());
                if (ImGui::InputText("Physics Material", matPathBuf, sizeof(matPathBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    cs.PhysicsMaterialPath = matPathBuf;
                    cs.PhysicsMaterialAsset = cs.PhysicsMaterialPath.empty() ? UUID(0) : AssetManager::GetAssetUUID(cs.PhysicsMaterialPath);
                    shapePropsChanged = true;
                }
                shapePropsChanged |= ImGui::Checkbox("Is Trigger (Sensor)", &cs.IsTrigger);

                if (ctx.ScenePtr && ctx.PhysicsPtr) {
                    const entt::entity physicsTarget = entity.HasComponent<RigidBody3D>()
                        ? handle
                        : ScenePhysicsBridge::FindOwningRigidBodyEntity(*ctx.ScenePtr, handle);
                    if (physicsTarget != entt::null) {
                        if (shapeGeometryChanged) ScenePhysicsBridge::RebuildBodyForEntity(*ctx.ScenePtr, physicsTarget, ctx.PhysicsPtr);
                        else if (shapePropsChanged) ScenePhysicsBridge::SyncBodyProperties(*ctx.ScenePtr, physicsTarget, ctx.PhysicsPtr);
                    }
                }
            }, true, [&](CollisionShape3D&) {
                if (ctx.ScenePtr && ctx.PhysicsPtr) {
                    const entt::entity h = static_cast<entt::entity>(entity);
                    const entt::entity physicsTarget = entity.HasComponent<RigidBody3D>() ? h : ScenePhysicsBridge::FindOwningRigidBodyEntity(*ctx.ScenePtr, h);
                    if (physicsTarget == h) ScenePhysicsBridge::TeardownEntityPhysics(*ctx.ScenePtr, h, ctx.PhysicsPtr);
                    else if (physicsTarget != entt::null) ScenePhysicsBridge::RebuildBodyForEntity(*ctx.ScenePtr, physicsTarget, ctx.PhysicsPtr);
                }
            });
        }

        void DrawCompoundColliderInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<CompoundCollider3D>("CompoundCollider3D", entity, [&](CompoundCollider3D& cc) {
                bool compoundChanged = ImGui::Checkbox("Allow Runtime Shape Mutation", &cc.AllowRuntimeShapeMutation);
                if (ImGui::Button("+ Add SubShape")) {
                    cc.SubShapes.emplace_back();
                    compoundChanged = true;
                }
                const char* shapeTypeNames[] = { "Box", "Sphere", "Capsule", "Cylinder", "Cone", "Plane", "ConvexHull", "Mesh" };
                int removeIndex = -1;
                for (size_t i = 0; i < cc.SubShapes.size(); ++i) {
                    auto& sub = cc.SubShapes[i];
                    ImGui::PushID(static_cast<int>(i));
                    const std::string header = "SubShape #" + std::to_string(i) +
                        (sub.SubShapeTag.empty() ? std::string("") : (" [" + sub.SubShapeTag + "]"));
                    if (ImGui::TreeNodeEx(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                        int currentType = static_cast<int>(sub.ShapeType);
                        if (ImGui::Combo("Type", &currentType, shapeTypeNames, IM_ARRAYSIZE(shapeTypeNames))) {
                            sub.ShapeType = static_cast<CollisionShapeType>(currentType);
                            compoundChanged = true;
                        }
                        if (sub.ShapeType == CollisionShapeType::Box) {
                            compoundChanged |= ImGui::DragFloat3("Half Extent", glm::value_ptr(sub.HalfExtent), 0.05f, 0.01f, 100.0f);
                        } else if (sub.ShapeType == CollisionShapeType::Sphere) {
                            compoundChanged |= ImGui::DragFloat("Radius", &sub.Radius, 0.05f, 0.01f, 100.0f);
                        } else if (sub.ShapeType == CollisionShapeType::Capsule || sub.ShapeType == CollisionShapeType::Cylinder || sub.ShapeType == CollisionShapeType::Cone) {
                            compoundChanged |= ImGui::DragFloat("Radius", &sub.Radius, 0.05f, 0.01f, 100.0f);
                            compoundChanged |= ImGui::DragFloat("Half Height", &sub.HalfHeight, 0.05f, 0.01f, 100.0f);
                        }
                        compoundChanged |= ImGui::DragFloat3("Offset", glm::value_ptr(sub.Offset), 0.05f);
                        glm::vec3 rotDeg = glm::degrees(glm::eulerAngles(sub.Rotation));
                        if (ImGui::DragFloat3("Rotation", glm::value_ptr(rotDeg), 0.5f)) {
                            sub.Rotation = glm::normalize(glm::quat(glm::radians(rotDeg)));
                            compoundChanged = true;
                        }
                        compoundChanged |= ImGui::Checkbox("Is Trigger", &sub.IsTrigger);
                        if (ImGui::SmallButton("Remove SubShape")) removeIndex = static_cast<int>(i);
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
                if (removeIndex >= 0 && static_cast<size_t>(removeIndex) < cc.SubShapes.size()) {
                    cc.SubShapes.erase(cc.SubShapes.begin() + removeIndex);
                    compoundChanged = true;
                }
                if (compoundChanged && ctx.ScenePtr && ctx.PhysicsPtr) {
                    const entt::entity h = static_cast<entt::entity>(entity);
                    const entt::entity physicsTarget = entity.HasComponent<RigidBody3D>() ? h : ScenePhysicsBridge::FindOwningRigidBodyEntity(*ctx.ScenePtr, h);
                    if (physicsTarget != entt::null) ScenePhysicsBridge::RebuildBodyForEntity(*ctx.ScenePtr, physicsTarget, ctx.PhysicsPtr);
                }
            }, true, [&](CompoundCollider3D&) {
                if (ctx.ScenePtr && ctx.PhysicsPtr) {
                    const entt::entity h = static_cast<entt::entity>(entity);
                    const entt::entity physicsTarget = entity.HasComponent<RigidBody3D>() ? h : ScenePhysicsBridge::FindOwningRigidBodyEntity(*ctx.ScenePtr, h);
                    if (physicsTarget != entt::null) ScenePhysicsBridge::RebuildBodyForEntity(*ctx.ScenePtr, physicsTarget, ctx.PhysicsPtr);
                }
            });
        }

        void DrawRigidBodyInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<RigidBody3D>("RigidBody3D", entity, [&](RigidBody3D& rb) {
                ImGui::Text("Body ID: %u", rb.RuntimeBodyID.GetIndexAndSequenceNumber());
                bool bodyPropsChanged = false;

                const char* motionNames[] = { "Static", "Kinematic", "Dynamic" };
                int currentMotion = static_cast<int>(rb.MotionType);
                if (ImGui::Combo("Motion Type", &currentMotion, motionNames, IM_ARRAYSIZE(motionNames))) {
                    rb.MotionType = static_cast<BodyMotionType>(currentMotion);
                    rb.IsDynamic = (rb.MotionType == BodyMotionType::Dynamic);
                    bodyPropsChanged = true;
                }
                const char* ccdNames[] = { "Discrete", "LinearCast (CCD)" };
                int currentCCD = static_cast<int>(rb.CollisionDetection);
                if (ImGui::Combo("Collision Detection", &currentCCD, ccdNames, IM_ARRAYSIZE(ccdNames))) {
                    rb.CollisionDetection = (currentCCD == 1) ? CollisionDetectionMode::LinearCast : CollisionDetectionMode::Discrete;
                    bodyPropsChanged = true;
                }
                bodyPropsChanged |= ImGui::Checkbox("Allow Sleeping", &rb.AllowSleeping);
                bodyPropsChanged |= ImGui::Checkbox("Auto Mass From Density", &rb.AutoMassFromDensity);
                ImGui::BeginDisabled(rb.AutoMassFromDensity);
                bodyPropsChanged |= ImGui::DragFloat("Mass (kg)", &rb.Mass, 1.0f, 0.001f, 100000.0f, "%.2f");
                ImGui::EndDisabled();
                bodyPropsChanged |= ImGui::DragFloat3("Center Of Mass Offset", &rb.CenterOfMassOffset.x, 0.01f, -100.0f, 100.0f, "%.3f");
                bodyPropsChanged |= ImGui::DragFloat("Linear Damping", &rb.LinearDamping, 0.01f, 0.0f, 10.0f, "%.2f");
                bodyPropsChanged |= ImGui::DragFloat("Angular Damping", &rb.AngularDamping, 0.01f, 0.0f, 10.0f, "%.2f");
                bodyPropsChanged |= ImGui::DragFloat("Gravity Scale", &rb.GravityFactor, 0.05f, -10.0f, 10.0f, "%.2f");
                bodyPropsChanged |= ImGui::DragFloat("Max Linear Velocity", &rb.MaxLinearVelocity, 1.0f, 0.0f, 10000.0f, "%.1f");
                bodyPropsChanged |= ImGui::DragFloat("Max Angular Velocity", &rb.MaxAngularVelocity, 0.5f, 0.0f, 1000.0f, "%.2f");
                bodyPropsChanged |= ImGui::DragFloat("Wind Drag Coefficient", &rb.WindDragCoefficient, 0.05f, 0.0f, 100.0f, "%.2f");

                if (ImGui::TreeNodeEx("Constraints (Allowed DOFs)", ImGuiTreeNodeFlags_DefaultOpen)) {
                    auto drawFreezeBit = [&](const char* label, uint8_t bitFlag) {
                        bool frozen = (rb.AllowedDOFs & bitFlag) == 0;
                        if (ImGui::Checkbox(label, &frozen)) {
                            if (frozen) rb.AllowedDOFs = static_cast<uint8_t>(rb.AllowedDOFs & ~bitFlag);
                            else rb.AllowedDOFs = static_cast<uint8_t>(rb.AllowedDOFs | bitFlag);
                            bodyPropsChanged = true;
                        }
                    };
                    ImGui::TextUnformatted("Freeze Position:");
                    ImGui::SameLine(); drawFreezeBit("X##PosX", PhysicsDOFFlags::DOF_TranslationX);
                    ImGui::SameLine(); drawFreezeBit("Y##PosY", PhysicsDOFFlags::DOF_TranslationY);
                    ImGui::SameLine(); drawFreezeBit("Z##PosZ", PhysicsDOFFlags::DOF_TranslationZ);
                    ImGui::TextUnformatted("Freeze Rotation:");
                    ImGui::SameLine(); drawFreezeBit("X##RotX", PhysicsDOFFlags::DOF_RotationX);
                    ImGui::SameLine(); drawFreezeBit("Y##RotY", PhysicsDOFFlags::DOF_RotationY);
                    ImGui::SameLine(); drawFreezeBit("Z##RotZ", PhysicsDOFFlags::DOF_RotationZ);
                    ImGui::TreePop();
                }

                const bool hasShapes = ctx.ScenePtr
                    ? ScenePhysicsBridge::HasAnyColliderShape(*ctx.ScenePtr, static_cast<entt::entity>(entity))
                    : (entity.HasComponent<CollisionShape3D>() || entity.HasComponent<CompoundCollider3D>());
                if (!hasShapes) {
                    ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "[!] No CollisionShape3D attached.");
                    if (ImGui::Button("+ Add CollisionShape3D")) {
                        entity.AddComponent<CollisionShape3D>();
                        if (ctx.ScenePtr && ctx.PhysicsPtr) ScenePhysicsBridge::RebuildBodyForEntity(*ctx.ScenePtr, static_cast<entt::entity>(entity), ctx.PhysicsPtr);
                    }
                } else if (bodyPropsChanged && ctx.ScenePtr && ctx.PhysicsPtr) {
                    ScenePhysicsBridge::SyncBodyProperties(*ctx.ScenePtr, static_cast<entt::entity>(entity), ctx.PhysicsPtr);
                }

                if (ctx.PhysicsPtr && !rb.RuntimeBodyID.IsInvalid() && ctx.PhysicsPtr->IsBodyAlive(rb.RuntimeBodyID)) {
                    const bool isActive = ctx.PhysicsPtr->IsActive(rb.RuntimeBodyID);
                    ImGui::TextColored(isActive ? ImVec4(0.2f, 0.9f, 0.3f, 1.0f) : ImVec4(0.6f, 0.6f, 0.6f, 1.0f),
                        isActive ? "State: ACTIVE" : "State: SLEEPING");
                    if (rb.MotionType == BodyMotionType::Dynamic) {
                        if (ImGui::Button("Wake Up")) ctx.PhysicsPtr->ActivateBody(rb.RuntimeBodyID);
                        ImGui::SameLine();
                        if (ImGui::Button("Put to Sleep")) ctx.PhysicsPtr->DeactivateBody(rb.RuntimeBodyID);
                        const glm::vec3 vel = ctx.PhysicsPtr->GetLinearVelocity(rb.RuntimeBodyID);
                        ImGui::Text("Velocity: (%.2f, %.2f, %.2f) m/s (Speed: %.2f)", vel.x, vel.y, vel.z, glm::length(vel));
                        if (ImGui::Button("Zero Velocity")) ctx.PhysicsPtr->SetLinearVelocity(rb.RuntimeBodyID, glm::vec3(0.0f));
                    }
                }
            }, true, [&](RigidBody3D&) {
                if (ctx.ScenePtr && ctx.PhysicsPtr) ScenePhysicsBridge::TeardownEntityPhysics(*ctx.ScenePtr, static_cast<entt::entity>(entity), ctx.PhysicsPtr);
            });
        }

        void DrawAudioSourceInspector(const InspectorDrawContext& ctx) {
            if (!ctx.Panel) return;
            auto& panel = *ctx.Panel;
            auto& previewAudio = InspectorAccess::PreviewAudioSource(panel);
            auto& previewPath = InspectorAccess::PreviewAudioPath(panel);

            DrawCustomComponentCard<AudioSourceComponent>("Audio Source", ctx.SelectedEntity, [&](AudioSourceComponent& asc) {
                ImGui::Text("Audio Clip:");
                std::string displayName = asc.AssetPath.empty() ? "(None - Drop .wav / .mp3 here)" : std::filesystem::path(asc.AssetPath).filename().string();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.22f, 0.28f, 0.85f));
                ImGui::Button(displayName.c_str(), ImVec2(-32.0f, 26.0f));
                ImGui::PopStyleColor();
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                        std::filesystem::path p(static_cast<const char*>(payload->Data));
                        std::string ext = p.extension().string();
                        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        if (ext == ".wav" || ext == ".mp3" || ext == ".ogg" || ext == ".flac") {
                            asc.AssetPath = p.string();
                            InspectorAccess::StopPreviewAudio(panel);
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                ImGui::SameLine();
                if (ImGui::Button("X##ClearAudio", ImVec2(24.0f, 26.0f))) {
                    asc.AssetPath.clear();
                    InspectorAccess::StopPreviewAudio(panel);
                }

                const bool isPreviewing = previewAudio && previewAudio->IsPlaying() && previewPath == asc.AssetPath;
                if (ImGui::Button(isPreviewing ? "Playing..." : "Play Preview", ImVec2(100.0f, 24.0f)) && !asc.AssetPath.empty()) {
                    if (!previewAudio) previewAudio = std::make_shared<AudioSource>();
                    if (previewPath != asc.AssetPath && previewAudio->Load(asc.AssetPath)) previewPath = asc.AssetPath;
                    if (previewAudio) {
                        previewAudio->SetVolume(asc.Volume);
                        previewAudio->SetPitch(asc.Pitch);
                        previewAudio->SetLooping(asc.Loop);
                        previewAudio->Play();
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("Pause", ImVec2(60.0f, 24.0f)) && previewAudio) previewAudio->Pause();
                ImGui::SameLine();
                if (ImGui::Button("Stop", ImVec2(60.0f, 24.0f))) InspectorAccess::StopPreviewAudio(panel);

                ImGui::Separator();
                if (ImGui::SliderFloat("Volume", &asc.Volume, 0.0f, 1.0f, "%.2f")) {
                    if (previewAudio && previewPath == asc.AssetPath) previewAudio->SetVolume(asc.Volume);
                    if (asc.Source) asc.Source->SetVolume(asc.Volume);
                }
                if (ImGui::SliderFloat("Pitch", &asc.Pitch, 0.1f, 3.0f, "%.2f")) {
                    if (previewAudio && previewPath == asc.AssetPath) previewAudio->SetPitch(asc.Pitch);
                    if (asc.Source) asc.Source->SetPitch(asc.Pitch);
                }
                ImGui::Checkbox("Looping", &asc.Loop);
                ImGui::SameLine();
                ImGui::Checkbox("Play On Awake", &asc.PlayOnAwake);
                ImGui::Checkbox("3D Spatialized", &asc.Spatialized);
                if (asc.Spatialized) {
                    const char* attenuationModels[] = { "Inverse", "Linear", "Exponential" };
                    int currentModel = static_cast<int>(asc.Attenuation);
                    if (ImGui::Combo("Attenuation Model", &currentModel, attenuationModels, IM_ARRAYSIZE(attenuationModels))) {
                        asc.Attenuation = static_cast<AttenuationModel>(currentModel);
                        if (asc.Source) asc.Source->SetAttenuationModel(asc.Attenuation);
                    }
                    if (ImGui::DragFloat("Min Distance", &asc.MinDistance, 0.2f, 0.1f, 100.0f, "%.1f m")) {
                        asc.MinDistance = glm::max(0.1f, asc.MinDistance);
                        if (asc.Source) asc.Source->SetMinDistance(asc.MinDistance);
                    }
                    if (ImGui::DragFloat("Max Distance", &asc.MaxDistance, 1.0f, asc.MinDistance + 0.1f, 1000.0f, "%.1f m")) {
                        asc.MaxDistance = glm::max(asc.MinDistance + 0.1f, asc.MaxDistance);
                        if (asc.Source) asc.Source->SetMaxDistance(asc.MaxDistance);
                    }
                    if (ImGui::DragFloat("Roll-Off Factor", &asc.RollOff, 0.05f, 0.0f, 10.0f, "%.2f") && asc.Source) asc.Source->SetRollOff(asc.RollOff);
                    if (ImGui::CollapsingHeader("Directional Cone Settings")) {
                        if (ImGui::SliderFloat("Inner Angle", &asc.InnerAngle, 0.0f, 360.0f, "%.0f deg") ||
                            ImGui::SliderFloat("Outer Angle", &asc.OuterAngle, 0.0f, 360.0f, "%.0f deg") ||
                            ImGui::SliderFloat("Outer Gain", &asc.OuterGain, 0.0f, 1.0f, "%.2f")) {
                            if (asc.Source) asc.Source->SetCone(glm::radians(asc.InnerAngle), glm::radians(asc.OuterAngle), asc.OuterGain);
                        }
                        if (ImGui::DragFloat("Doppler Factor", &asc.DopplerFactor, 0.05f, 0.0f, 5.0f, "%.2f") && asc.Source) asc.Source->SetDopplerFactor(asc.DopplerFactor);
                    }
                }
                ImGui::Separator();
                ImGui::DragFloat("Wind Volume Scale", &asc.WindVolumeScale, 0.01f, 0.0f, 10.0f, "%.2f");
                ImGui::DragFloat("Wind Pitch Scale", &asc.WindPitchScale, 0.01f, -1.0f, 1.0f, "%.2f");
            }, true);
        }

        template<typename JointT>
        void RegisterJointHooks(std::string_view typeName) {
            CustomInspectorEntry entry;
            entry.PostReflectedDrawFn = [](const InspectorDrawContext&, void* compPtr) {
                const auto& j = *static_cast<const JointT*>(compPtr);
                if (j.Broken) ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "Status: BROKEN");
                else if (j.RuntimeHandle.IsValid()) ImGui::Text("Status: ACTIVE (#%u)", j.RuntimeHandle.Index);
            };
            entry.OnRemovedFn = [](const InspectorDrawContext& ctx, void*) {
                if (ctx.ScenePtr && ctx.PhysicsPtr && ctx.SelectedEntity) {
                    SceneJointBridge::TeardownJointComponent(
                        *ctx.ScenePtr, static_cast<entt::entity>(ctx.SelectedEntity), ctx.PhysicsPtr, entt::type_hash<JointT>::value());
                }
            };
            ComponentInspectorRegistry::Get().Register(typeName, std::move(entry));
        }

    } // namespace

    void RegisterBuiltinCustomInspectors_PhysicsAudio() {
        auto& reg = ComponentInspectorRegistry::Get();

        CustomInspectorEntry cs; cs.DrawCardFn = DrawCollisionShapeInspector;
        reg.Register("CollisionShape3D", std::move(cs));

        CustomInspectorEntry cc; cc.DrawCardFn = DrawCompoundColliderInspector;
        reg.Register("CompoundCollider3D", std::move(cc));

        CustomInspectorEntry rb; rb.DrawCardFn = DrawRigidBodyInspector;
        reg.Register("RigidBody3D", std::move(rb));

        CustomInspectorEntry audio; audio.DrawCardFn = DrawAudioSourceInspector;
        reg.Register("AudioSourceComponent", std::move(audio));

        CustomInspectorEntry cam;
        cam.PostReflectedDrawFn = [](const InspectorDrawContext& ctx, void*) {
            if (!ctx.Panel) return;
            auto& togglePilot = InspectorAccess::TogglePilotCamera(*ctx.Panel);
            if (!togglePilot) return;
            auto& isPilotingFn = InspectorAccess::IsPilotingCamera(*ctx.Panel);
            const bool isPiloting = isPilotingFn && isPilotingFn(ctx.SelectedEntity);
            const char* pilotLabel = isPiloting ? (KITE_ICON_EYE " Eject Camera Pilot") : (KITE_ICON_VIDEO " Pilot Selected Camera");
            if (isPiloting ? EditorWidgets::AccentButton(pilotLabel, EditorTheme::AccentBlue, ImVec2(-1.0f, 24.0f))
                           : ImGui::Button(pilotLabel, ImVec2(-1.0f, 24.0f))) {
                togglePilot(ctx.SelectedEntity);
            }
        };
        reg.Register("CameraComponent", std::move(cam));

        CustomInspectorEntry shake;
        shake.PostReflectedDrawFn = [](const InspectorDrawContext&, void* compPtr) {
            auto& s = *static_cast<CameraShakeComponent*>(compPtr);
            if (ImGui::Button("Pulse Trauma (+0.5)##ShakeTest")) {
                s.AddTrauma(0.5f);
            }
        };
        reg.Register("CameraShakeComponent", std::move(shake));

        RegisterJointHooks<FixedJoint3D>("FixedJoint3D");
        RegisterJointHooks<HingeJoint3D>("HingeJoint3D");
        RegisterJointHooks<SliderJoint3D>("SliderJoint3D");
        RegisterJointHooks<DistanceJoint3D>("DistanceJoint3D");
        RegisterJointHooks<ConeTwistJoint3D>("ConeTwistJoint3D");
        RegisterJointHooks<SixDOFJoint3D>("SixDOFJoint3D");
    }

} // namespace Kite
