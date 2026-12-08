#include "EntityInspectorInternal.hpp"
#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/UIPalettePanel.hpp>
#include <Kite/AssetPreviewPanel.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/JointComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/Window.hpp>
#include <Kite/PlatformUtils.hpp>
#include <Kite/AudioEngine.hpp>
#include <Kite/AudioSource.hpp>
#include <Kite/AudioClip.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorIconAtlas.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/EditorAssetSpawnHelper.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/UI/UINode.hpp>
#include <Kite/UI/UIDocument.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <glm/gtc/type_ptr.hpp>
#include <cstring>
#include <filesystem>

#include <Kite/RHIMeshRegistry.hpp>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <GLFW/glfw3.h>

namespace Kite {

    static bool ContainsIgnoreCase(const std::string& str, const std::string& query) {
        if (query.empty()) return true;
        auto it = std::search(
            str.begin(), str.end(),
            query.begin(), query.end(),
            [](char ch1, char ch2) { return std::tolower(ch1) == std::tolower(ch2); }
        );
        return it != str.end();
    }

    namespace {
        EditorIconId ResolveEntityPrimaryIcon(Entity entity) {
            if (!entity) return EditorIconId::Entity;
            if (entity.HasComponent<CameraComponent>()) return EditorIconId::Camera;
            if (entity.HasComponent<DirectionalLightComponent>()) return EditorIconId::DirectionalLight;
            if (entity.HasComponent<PointLightComponent>()) return EditorIconId::PointLight;
            if (entity.HasComponent<SpotLightComponent>()) return EditorIconId::SpotLight;
            if (entity.HasComponent<RectLightComponent>()) return EditorIconId::AreaLight;
            if (entity.HasComponent<SkyboxComponent>() ||
                entity.HasComponent<VolumetricFogComponent>() ||
                entity.HasComponent<DDGIProbeGridComponent>()) return EditorIconId::SkyLight;
            if (entity.HasComponent<DecalVolumeComponent>()) return EditorIconId::Decal;
            if (entity.HasComponent<ReflectionProbeComponent>() ||
                entity.HasComponent<PlanarReflectionComponent>()) return EditorIconId::ReflectionProbe;
            if (entity.HasComponent<UICanvasComponent>()) return EditorIconId::UICanvas;
            if (entity.HasComponent<VFXComponent>() || entity.HasComponent<CharacterVFXComponent>()) return EditorIconId::VFX;
            if (entity.HasComponent<AudioSourceComponent>() || entity.HasComponent<AudioListenerComponent>()) return EditorIconId::Audio;
            if (entity.HasComponent<AnimatorComponent>() || entity.HasComponent<SkeletalMeshComponent>()) return EditorIconId::Animation;
            if (entity.HasComponent<MeshInstance3D>()) return EditorIconId::Mesh;
            if (entity.HasComponent<CollisionShape3D>()) {
                const auto& shape = entity.GetComponent<CollisionShape3D>();
                if (shape.IsTrigger) return EditorIconId::Trigger;
                if (shape.ShapeType == CollisionShapeType::Sphere) return EditorIconId::SphereCollider;
                return EditorIconId::BoxCollider;
            }
            if (entity.HasComponent<RigidBody3D>()) return EditorIconId::RigidBody;
            if (entity.HasComponent<ScriptStackComponent>()) return EditorIconId::Script;
            if (entity.HasComponent<PrefabInstanceComponent>()) return EditorIconId::Prefab;
            return EditorIconId::Entity;
        }

        void CollectEntityComponentIcons(Entity entity, std::vector<std::pair<EditorIconId, const char*>>& out) {
            out.clear();
            if (!entity) return;
            if (entity.HasComponent<TransformComponent>()) out.emplace_back(EditorIconId::Transform, "Transform");
            if (entity.HasComponent<MeshInstance3D>()) out.emplace_back(EditorIconId::Mesh, "Static Mesh");
            if (entity.HasComponent<MaterialComponent>()) out.emplace_back(EditorIconId::Material, "Material");
            if (entity.HasComponent<CameraComponent>()) out.emplace_back(EditorIconId::Camera, "Camera");
            if (entity.HasComponent<DirectionalLightComponent>()) out.emplace_back(EditorIconId::DirectionalLight, "Directional Light");
            if (entity.HasComponent<PointLightComponent>()) out.emplace_back(EditorIconId::PointLight, "Point Light");
            if (entity.HasComponent<SpotLightComponent>()) out.emplace_back(EditorIconId::SpotLight, "Spot Light");
            if (entity.HasComponent<RectLightComponent>()) out.emplace_back(EditorIconId::AreaLight, "Area Light");
            if (entity.HasComponent<SkyboxComponent>()) out.emplace_back(EditorIconId::SkyLight, "Atmospheric Skybox");
            if (entity.HasComponent<RigidBody3D>()) out.emplace_back(EditorIconId::RigidBody, "RigidBody 3D");
            if (entity.HasComponent<CollisionShape3D>()) {
                const auto& cs = entity.GetComponent<CollisionShape3D>();
                if (cs.IsTrigger) out.emplace_back(EditorIconId::Trigger, "Trigger Volume");
                else if (cs.ShapeType == CollisionShapeType::Sphere) out.emplace_back(EditorIconId::SphereCollider, "Sphere Collider");
                else out.emplace_back(EditorIconId::BoxCollider, "Collision Shape");
            } else if (entity.HasComponent<CompoundCollider3D>()) {
                out.emplace_back(EditorIconId::BoxCollider, "Compound Collider");
            }
            if (entity.HasComponent<FixedJoint3D>() || entity.HasComponent<HingeJoint3D>() ||
                entity.HasComponent<SliderJoint3D>() || entity.HasComponent<DistanceJoint3D>() ||
                entity.HasComponent<ConeTwistJoint3D>() || entity.HasComponent<SixDOFJoint3D>()) {
                out.emplace_back(EditorIconId::Joint, "Physics Joint");
            }
            if (entity.HasComponent<ScriptStackComponent>()) out.emplace_back(EditorIconId::Script, "Script");
            if (entity.HasComponent<AudioSourceComponent>() || entity.HasComponent<AudioListenerComponent>()) {
                out.emplace_back(EditorIconId::Audio, "Audio");
            }
            if (entity.HasComponent<VFXComponent>() || entity.HasComponent<CharacterVFXComponent>()) {
                out.emplace_back(EditorIconId::VFX, "VFX Emitter");
            }
            if (entity.HasComponent<DecalVolumeComponent>()) out.emplace_back(EditorIconId::Decal, "Decal Volume");
            if (entity.HasComponent<AnimatorComponent>() || entity.HasComponent<SkeletalMeshComponent>()) {
                out.emplace_back(EditorIconId::Animation, "Animation / Skeletal");
            }
            if (entity.HasComponent<UICanvasComponent>()) out.emplace_back(EditorIconId::UICanvas, "UI Canvas");
            if (entity.HasComponent<ReflectionProbeComponent>() || entity.HasComponent<PlanarReflectionComponent>()) {
                out.emplace_back(EditorIconId::ReflectionProbe, "Reflection");
            }
            if (entity.HasComponent<PrefabInstanceComponent>()) out.emplace_back(EditorIconId::Prefab, "Prefab Instance");
        }
    } // namespace

    void SceneHierarchyPanel::DrawVec3Control(const std::string& label, glm::vec3& values, float resetValue, float columnWidth, float speed) {
        ImGui::PushID(label.c_str());

        const float totalWidth = ImGui::GetContentRegionAvail().x;
        const float labelWidth = std::min(columnWidth, totalWidth * 0.34f);

        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::TextSecondary);
        ImGui::TextUnformatted(label.c_str());
        ImGui::PopStyleColor();
        if (ImGui::BeginPopupContextItem("##ResetContext")) {
            if (ImGui::MenuItem("Reset All Axes")) {
                values = glm::vec3(resetValue);
            }
            ImGui::EndPopup();
        }

        ImGui::SameLine(labelWidth);
        bool resetClicked = false;
        EditorWidgets::DrawVec3Control("##V3", &values.x, resetValue, speed, false, nullptr, &resetClicked);
        ImGui::PopID();
    }


    SceneHierarchyPanel::SceneHierarchyPanel(Scene* scene, PhysicsScene* physicsScene) {
        SetContext(scene, physicsScene);
    }

    SceneHierarchyPanel::~SceneHierarchyPanel() {
        ClearTexturePreview();
    }

    void SceneHierarchyPanel::SetContext(Scene* scene, PhysicsScene* physicsScene) {
        ClearTexturePreview();
        m_Scene = scene;
        m_PhysicsScene = physicsScene;
        m_SelectedEntity = {};
        m_SelectedAsset.clear();
        m_InspectorWidgetTxOpen = false;
        m_InspectorWidgetEntityUUID = UUID{ 0 };
        if (m_AssetPreviewPanel) m_AssetPreviewPanel->SetAsset({});
    }

    void SceneHierarchyPanel::SetSelectedEntity(Entity entity) {
        if (m_SelectedEntity != entity) {
            StopAudioPreview();
        }
        m_SelectedEntity = entity;
        m_InspectorMode = InspectorMode::Entity;
    }

    void SceneHierarchyPanel::StopAudioPreview() {
        if (m_EditorPreviewAudioSource) {
            m_EditorPreviewAudioSource->Stop();
            m_EditorPreviewAudioSource->Rewind();
        }
    }

    void SceneHierarchyPanel::SetSelectedAsset(const std::filesystem::path& assetPath) {
        if (assetPath.empty()) {
            ClearSelectedAsset();
            return;
        }
        if (m_SelectedAsset != assetPath) {
            ClearTexturePreview();
        }
        m_SelectedAsset = assetPath;
        m_InspectorMode = InspectorMode::Asset;
        if (m_AssetPreviewPanel) {
            m_AssetPreviewPanel->SetAsset(assetPath);
        }
    }

    void SceneHierarchyPanel::ClearSelectedAsset() {
        ClearTexturePreview();
        m_SelectedAsset.clear();
        m_InspectorMode = InspectorMode::Entity;
        if (m_AssetPreviewPanel) {
            m_AssetPreviewPanel->SetAsset({});
        }
    }

    Entity SceneHierarchyPanel::CreatePrimitive(int primitiveType, const glm::vec3& position, bool isDynamic) {
        if (!m_Scene) return {};

        if (m_OnBeginSceneTransaction) {
            m_OnBeginSceneTransaction("Create Primitive", "", {});
        }
        Entity entity{};
        const glm::vec4 defaultPrimaryColor{ 0.88f, 0.89f, 0.92f, 1.0f };   // Studio Light Silver
        const glm::vec4 defaultSecondaryColor{ 0.45f, 0.48f, 0.52f, 1.0f }; // Subtle Slate Accent

        switch (primitiveType) {
            case 0: { // 3D Cube
                std::string name = isDynamic ? "Dynamic Box" : "Cube";
                entity = m_Scene->CreateEntity(name);
                entity.AddComponent<TransformComponent>(position, glm::vec3(1.0f, 1.0f, 1.0f));
                auto& mesh = entity.AddComponent<MeshInstance3D>(
                    std::string(GetBuiltinMeshDefinition(BuiltinMeshId::Cube)->URI),
                    1, 4.0f, defaultPrimaryColor, defaultSecondaryColor);
                ResolveMeshResources(mesh);
                if (isDynamic) {
                    entity.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3(0.5f));
                    entity.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, true);
                }
                break;
            }
            case 1: { // 3D Sphere
                std::string name = isDynamic ? "Dynamic Sphere" : "Sphere";
                entity = m_Scene->CreateEntity(name);
                entity.AddComponent<TransformComponent>(position, glm::vec3(1.0f, 1.0f, 1.0f));
                auto& mesh = entity.AddComponent<MeshInstance3D>(
                    std::string(GetBuiltinMeshDefinition(BuiltinMeshId::Sphere)->URI),
                    2, 4.0f, defaultPrimaryColor, defaultSecondaryColor);
                ResolveMeshResources(mesh);
                if (isDynamic) {
                    entity.AddComponent<CollisionShape3D>(CollisionShapeType::Sphere, 0.5f);
                    entity.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, true);
                }
                break;
            }
            case 2: { // 3D Cylinder
                std::string name = isDynamic ? "Dynamic Cylinder" : "Cylinder";
                entity = m_Scene->CreateEntity(name);
                entity.AddComponent<TransformComponent>(position, glm::vec3(1.0f, 1.0f, 1.0f));
                auto& mesh = entity.AddComponent<MeshInstance3D>(
                    std::string(GetBuiltinMeshDefinition(BuiltinMeshId::Cylinder)->URI),
                    1, 4.0f, defaultPrimaryColor, defaultSecondaryColor);
                ResolveMeshResources(mesh);
                if (isDynamic) {
                    entity.AddComponent<CollisionShape3D>(CollisionShapeType::Cylinder, 0.5f, 0.5f);
                    entity.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, true);
                }
                break;
            }
            case 3: { // 3D Cone
                std::string name = isDynamic ? "Dynamic Cone" : "Cone";
                entity = m_Scene->CreateEntity(name);
                entity.AddComponent<TransformComponent>(position, glm::vec3(1.0f, 1.0f, 1.0f));
                auto& mesh = entity.AddComponent<MeshInstance3D>(
                    std::string(GetBuiltinMeshDefinition(BuiltinMeshId::Cone)->URI),
                    1, 4.0f, defaultPrimaryColor, defaultSecondaryColor);
                ResolveMeshResources(mesh);
                if (isDynamic) {
                    entity.AddComponent<CollisionShape3D>(CollisionShapeType::Cone, 0.5f, 0.5f);
                    entity.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, true);
                }
                break;
            }
            case 4: { // 3D Plane
                entity = m_Scene->CreateEntity("Plane");
                entity.AddComponent<TransformComponent>(position, glm::vec3(20.0f, 1.0f, 20.0f));
                auto& mc = entity.AddComponent<MeshInstance3D>(
                    "builtin://plane", 1, 8.0f,
                    glm::vec4(0.35f, 0.38f, 0.42f, 1.0f),
                    glm::vec4(0.20f, 0.22f, 0.25f, 1.0f)
                );
                ResolveMeshResources(mc);
                break;
            }
            default:
                break;
        }

        if (entity && m_PhysicsScene && entity.HasComponent<RigidBody3D>() && entity.HasComponent<CollisionShape3D>()) {
            ScenePhysicsBridge::CreateBodyForEntity(*m_Scene, static_cast<entt::entity>(entity), m_PhysicsScene);
            m_PhysicsScene->MarkBroadPhaseDirty();
        }

        m_SelectedEntity = entity;
        if (m_OnCommitSceneTransaction) {
            if (entity) m_OnCommitSceneTransaction(false);
            else if (m_OnCancelSceneTransaction) m_OnCancelSceneTransaction();
        }
        return entity;
    }

    Entity SceneHierarchyPanel::CreateDecalVolume(const glm::vec3& position, Entity parent) {
        if (!m_Scene) return {};

        if (m_OnBeginSceneTransaction) {
            m_OnBeginSceneTransaction("Create Decal Volume", "", {});
        }
        Entity entity = m_Scene->CreateEntity("Decal Volume");
        if (entity) {
            auto& tc = entity.GetComponent<TransformComponent>();
            tc.Translation = position;
            if (parent && m_Scene->GetRegistry().valid(static_cast<entt::entity>(parent))) {
                entity.SetParent(parent);
            }
            auto& decal = entity.AddComponent<DecalVolumeComponent>();
            decal.Enabled = true;
            decal.BoxExtents = glm::vec3(1.0f, 1.0f, 1.0f);
            SanitizeDecalVolumeComponent(decal);
            entity.RecomputeWorldTransform();
        }
        m_SelectedEntity = entity;
        if (m_OnCommitSceneTransaction) {
            if (entity) m_OnCommitSceneTransaction(false);
            else if (m_OnCancelSceneTransaction) m_OnCancelSceneTransaction();
        }
        return entity;
    }

    void SceneHierarchyPanel::DrawCreateMenu() {
        if (!m_Scene) return;
        bool hasSelected = m_SelectedEntity && m_Scene->GetRegistry().valid((entt::entity)m_SelectedEntity);

        if (ImGui::MenuItem("Create Empty")) {
            if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Create Entity", "", {});
            m_SelectedEntity = m_Scene->CreateEntity("GameObject");
            if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
        }
        if (ImGui::MenuItem("Create Empty Child", nullptr, false, hasSelected)) {
            if (hasSelected) {
                if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Create Child Entity", "", {});
                auto child = m_Scene->CreateEntity("Child");
                child.SetParent(m_SelectedEntity);
                m_SelectedEntity = child;
                if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
            }
        }
        ImGui::Separator();

        if (ImGui::BeginMenu("3D Object")) {
            if (ImGui::MenuItem("Cube")) {
                CreatePrimitive(0, glm::vec3(0.0f, 0.5f, 0.0f));
            }
            if (ImGui::MenuItem("Sphere")) {
                CreatePrimitive(1, glm::vec3(0.0f, 1.0f, 0.0f));
            }
            if (ImGui::MenuItem("Cylinder")) {
                CreatePrimitive(2, glm::vec3(0.0f, 0.5f, 0.0f));
            }
            if (ImGui::MenuItem("Cone")) {
                CreatePrimitive(3, glm::vec3(0.0f, 0.5f, 0.0f));
            }
            if (ImGui::MenuItem("Plane")) {
                CreatePrimitive(4, glm::vec3(0.0f, 0.0f, 0.0f));
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Physics Templates")) {
            if (ImGui::MenuItem("Dynamic Box (Falling)")) {
                CreatePrimitive(0, glm::vec3(0.0f, 2.0f, 0.0f), true);
            }
            if (ImGui::MenuItem("Dynamic Sphere (Falling)")) {
                CreatePrimitive(1, glm::vec3(0.0f, 2.0f, 0.0f), true);
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Light")) {
            auto spawnSimple = [&](auto&& fn, const char* label) {
                if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction(label, "", {});
                fn();
                if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
            };
            if (ImGui::MenuItem("Directional Light")) {
                spawnSimple([&]() {
                    auto lightEntity = m_Scene->CreateEntity("Directional Light");
                    auto& tc = lightEntity.GetComponent<TransformComponent>();
                    tc.Translation = glm::vec3(0.0f, 25.0f, 0.0f);
                    auto& dlc = lightEntity.AddComponent<DirectionalLightComponent>();
                    dlc.DirectionMode = SunDirectionMode::TransformRotation;
                    tc.Rotation = dlc.GetRotationFromAngles();
                    lightEntity.RecomputeWorldTransform();
                    m_SelectedEntity = lightEntity;
                }, "Create Directional Light");
            }
            if (ImGui::MenuItem("Point Light")) {
                spawnSimple([&]() {
                    auto pointLight = m_Scene->CreateEntity("Point Light");
                    pointLight.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 3.0f, 0.0f);
                    pointLight.AddComponent<PointLightComponent>();
                    m_SelectedEntity = pointLight;
                }, "Create Point Light");
            }
            if (ImGui::MenuItem("Spot Light")) {
                spawnSimple([&]() {
                    auto spotLight = m_Scene->CreateEntity("Spot Light");
                    spotLight.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 4.0f, 0.0f);
                    spotLight.AddComponent<SpotLightComponent>();
                    m_SelectedEntity = spotLight;
                }, "Create Spot Light");
            }
            if (ImGui::MenuItem("Area Light (LTC)")) {
                spawnSimple([&]() {
                    auto rectLight = m_Scene->CreateEntity("Area Light");
                    rectLight.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 4.0f, 0.0f);
                    rectLight.AddComponent<RectLightComponent>();
                    m_SelectedEntity = rectLight;
                }, "Create Area Light");
            }
            if (ImGui::MenuItem("Planar Reflector")) {
                spawnSimple([&]() {
                    auto planar = m_Scene->CreateEntity("Planar Reflector");
                    planar.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 0.0f);
                    planar.AddComponent<PlanarReflectionComponent>();
                    m_SelectedEntity = planar;
                }, "Create Planar Reflector");
            }
            if (ImGui::MenuItem("Reflection Probe")) {
                spawnSimple([&]() {
                    auto probeEnt = m_Scene->CreateEntity("Reflection Probe");
                    probeEnt.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 2.0f, 0.0f);
                    auto& rpc = probeEnt.AddComponent<ReflectionProbeComponent>();
                    rpc.DynamicCapture = true;
                    m_SelectedEntity = probeEnt;
                }, "Create Reflection Probe");
            }
            ImGui::EndMenu();
        }

        if (ImGui::MenuItem("Canvas")) {
            if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Create Canvas", "", {});
            Entity canvasEntity = UIPalettePanel::GetOrCreateCanvasEntity(m_Scene);
            m_SelectedEntity = canvasEntity;
            if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
        }

        if (ImGui::MenuItem("Camera")) {
            if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Create Camera", "", {});
            auto camEntity = m_Scene->CreateEntity("Camera");
            camEntity.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 2.0f, 5.0f);
            camEntity.AddComponent<CameraComponent>(45.0f, 0.1f, 1000.0f, false);
            m_SelectedEntity = camEntity;
            if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
        }

        if (ImGui::BeginMenu("Effects")) {
            if (ImGui::MenuItem("Particle Emitter")) {
                if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Create Particle Emitter", "", {});
                auto vfxEntity = m_Scene->CreateEntity("Particle Emitter");
                vfxEntity.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 1.0f, 0.0f);
                vfxEntity.AddComponent<VFXComponent>();
                m_SelectedEntity = vfxEntity;
                if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
            }
            if (ImGui::MenuItem("Decal Volume")) {
                CreateDecalVolume(glm::vec3(0.0f, 1.0f, 0.0f));
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Environment")) {
            if (ImGui::MenuItem("Atmospheric Skybox")) {
                if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Create Skybox", "", {});
                auto skyEntity = m_Scene->CreateEntity("Atmospheric Skybox");
                // Editor-created environments are intended to be immediately useful for
                // material authoring. Runtime/serialized defaults remain background-only;
                // this explicit authoring action opts the new sky into its ambient fallback.
                auto& skybox = skyEntity.AddComponent<SkyboxComponent>();
                skybox.EnvironmentLighting = true;
                m_SelectedEntity = skyEntity;
                if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
            }
            if (ImGui::MenuItem("Physical Sky & Sun Rig")) {
                if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Create Physical Sky & Sun Rig", "", {});
                CreatePhysicalSkyAndSunRig(*m_Scene, m_SelectedEntity);
                if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
            }
            ImGui::EndMenu();
        }
        if (m_CustomCreateEntityDrawer) {
            m_CustomCreateEntityDrawer();
        }
    }


    void SceneHierarchyPanel::OnImGuiRender(bool* p_hierarchyOpen, bool* p_propertiesOpen) {
        if (!m_Scene) return;

        if (m_SelectedEntity && !m_Scene->GetRegistry().valid((entt::entity)m_SelectedEntity)) {
            m_SelectedEntity = {};
        }

        // 1. Scene Hierarchy Window
        if (!p_hierarchyOpen || *p_hierarchyOpen) {
            ImGui::SetNextWindowSize(ImVec2(280.0f, 400.0f), ImGuiCond_FirstUseEver);
            if (ImGui::Begin("Hierarchy", nullptr)) {
                // Header Bar: Matte Add button + Recessed Search Input + Muted Entity Count
                const bool createPopupOpen = ImGui::IsPopupOpen("CreateEntityPopup");
                if (EditorWidgets::HudSvgButton("##OutlinerAdd", EditorIconId::Plus, createPopupOpen,
                        "Create New Actor / Primitive / Light / UI Component",
                        ImVec2(26.0f, ImGui::GetFrameHeight()))) {
                    ImGui::OpenPopup("CreateEntityPopup");
                }

                if (ImGui::BeginPopup("CreateEntityPopup")) {
                    DrawCreateMenu();
                    ImGui::EndPopup();
                }

                ImGui::SameLine(0.0f, 6.0f);
                EditorWidgets::SearchInput("##HierarchySearch", m_SearchFilter, sizeof(m_SearchFilter), "Search...");

                auto view = m_Scene->GetRegistry().view<TagComponent>();
                const size_t entityCount = view.size();
                ImGui::PushFont(ImGuiLayer::GetSmallFont() ? ImGuiLayer::GetSmallFont() : ImGui::GetFont());
                ImGui::TextColored(EditorTheme::TextMuted, " %zu %s", entityCount, entityCount == 1 ? "entity" : "entities");
                ImGui::PopFont();

                const ImGuiTableFlags outlinerFlags =
                    ImGuiTableFlags_RowBg |
                    ImGuiTableFlags_Resizable |
                    ImGuiTableFlags_SizingStretchProp |
                    ImGuiTableFlags_NoBordersInBodyUntilResize;

                if (ImGui::BeginTable("OutlinerTreeTable", 3, outlinerFlags)) {
                    ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthStretch, 0.56f);
                    ImGui::TableSetupColumn("Components", ImGuiTableColumnFlags_WidthStretch, 0.34f);
                    ImGui::TableSetupColumn("##Visibility", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, 28.0f);
                    ImGui::TableHeadersRow();

                    for (auto entityID : view) {
                        Entity entity{ entityID, m_Scene };

                        // Filter search: display all matching entities directly
                        if (m_SearchFilter[0] != '\0') {
                            const auto& tag = entity.GetComponent<TagComponent>().Tag;
                            if (!ContainsIgnoreCase(tag, m_SearchFilter)) {
                                continue;
                            }
                            DrawEntityNode(entity);
                            continue;
                        }

                        // Strict hierarchical tree view: render only root entities (no parent) at top level
                        if (entity.HasComponent<HierarchyComponent>()) {
                            auto& hc = entity.GetComponent<HierarchyComponent>();
                            if (hc.Parent != entt::null && m_Scene->GetRegistry().valid(hc.Parent)) {
                                continue;
                            }
                        }
                        DrawEntityNode(entity);
                    }
                    ImGui::EndTable();
                }

                // Right click blank space context menu
                if (ImGui::BeginPopupContextWindow(nullptr, ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
                    DrawCreateMenu();
                    ImGui::EndPopup();
                }

                // Drag & Drop to instantiate 3D model or unparent to Root in Hierarchy
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SCENE_HIERARCHY_ENTITY")) {
                        uint32_t draggedID = *(const uint32_t*)payload->Data;
                        Entity draggedEntity{ (entt::entity)draggedID, m_Scene };
                        if (draggedEntity) {
                            draggedEntity.Unparent();
                            m_SelectedEntity = draggedEntity;
                            KITE_INFO("Unparented Entity '{0}' to Root via Tree Drag & Drop", draggedEntity.GetName());
                        }
                    }

                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                        const char* pathStr = static_cast<const char*>(payload->Data);
                        const std::filesystem::path p(pathStr);
                        const auto spawnRes = InstantiateSceneAsset(
                            *m_Scene, m_PhysicsScene, p, glm::vec3(0.0f, 0.0f, 0.0f), nullptr, "Scene Hierarchy drop");
                        if (spawnRes.SpawnedEntity) {
                            m_SelectedEntity = spawnRes.SpawnedEntity;
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                // Blank space at bottom of Hierarchy: accept drops to Root & click to deselect
                ImVec2 avail = ImGui::GetContentRegionAvail();
                if (avail.y > 10.0f) {
                    ImGui::Dummy(avail);
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                        SetSelectedEntity({});
                    }
                    if (ImGui::BeginDragDropTarget()) {
                        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SCENE_HIERARCHY_ENTITY")) {
                            uint32_t draggedID = *(const uint32_t*)payload->Data;
                            Entity draggedEntity{ (entt::entity)draggedID, m_Scene };
                            if (draggedEntity) {
                                draggedEntity.Unparent();
                                m_SelectedEntity = draggedEntity;
                                KITE_INFO("Unparented Entity '{0}' to Root via Tree Drag & Drop", draggedEntity.GetName());
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                } else {
                    if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered()) {
                        SetSelectedEntity({});
                    }
                }
            }
            ImGui::End();
        }

        // 2. Properties / Inspector Window
        RenderInspectorWindow(p_propertiesOpen);

        // Global Scene Hierarchy / Inspector Shortcuts (when not typing in an InputText)
        if (!ImGui::GetIO().WantTextInput) {
            // Ctrl+D: Deep recursive duplication of selected entity
            if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D)) {
                if (m_SelectedEntity && m_Scene && m_Scene->GetRegistry().valid((entt::entity)m_SelectedEntity)) {
                    if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Duplicate Entity", "", {});
                    Entity duplicated = m_Scene->DuplicateEntity(m_SelectedEntity, m_PhysicsScene);
                    if (duplicated) {
                        m_SelectedEntity = duplicated;
                        if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
                        KITE_INFO("Duplicated Entity '{0}' via Ctrl+D", duplicated.GetName());
                    } else if (m_OnCancelSceneTransaction) {
                        m_OnCancelSceneTransaction();
                    }
                }
            }

            // Delete key: Deferred deletion of selected entity
            if (ImGui::IsKeyPressed(ImGuiKey_Delete)) {
                if (m_SelectedEntity && m_Scene && m_Scene->GetRegistry().valid((entt::entity)m_SelectedEntity)) {
                    m_EntitiesToDestroy.push_back(m_SelectedEntity);
                }
            }
        }

        // Process end-of-frame deferred deletion queue
        if (!m_EntitiesToDestroy.empty()) {
            if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Delete Entity", "", {});
            for (auto entityToDestroy : m_EntitiesToDestroy) {
                if (m_Scene && entityToDestroy && m_Scene->GetRegistry().valid((entt::entity)entityToDestroy)) {
                    if (m_SelectedEntity == entityToDestroy || (m_SelectedEntity && m_SelectedEntity.IsChildOf(entityToDestroy))) {
                        m_SelectedEntity = {};
                    }
                    m_Scene->DestroyEntity(entityToDestroy, m_PhysicsScene);
                }
            }
            if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
            m_EntitiesToDestroy.clear();
        }
    }

    void SceneHierarchyPanel::DrawEntityNode(Entity entity) {
        std::string tag = entity.HasComponent<TagComponent>() ? entity.GetComponent<TagComponent>().Tag : "Entity";

        bool hasChildren = false;
        if (entity.HasComponent<HierarchyComponent>()) {
            hasChildren = !entity.GetComponent<HierarchyComponent>().Children.empty();
        }

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);

        ImGuiTreeNodeFlags flags = ((m_SelectedEntity == entity) ? ImGuiTreeNodeFlags_Selected : 0)
                                 | ImGuiTreeNodeFlags_OpenOnArrow
                                 | ImGuiTreeNodeFlags_SpanAllColumns
                                 | ImGuiTreeNodeFlags_AllowOverlap
                                 | ImGuiTreeNodeFlags_FramePadding;

        if (!hasChildren) {
            flags |= ImGuiTreeNodeFlags_Leaf;
        } else {
            flags |= ImGuiTreeNodeFlags_DefaultOpen;
        }

        // Column 0 (Label): chevron well + 14px EditorIconAtlas glyph + name
        const bool nodeActive = IsEntityActive(m_Scene->GetRegistry(), entity, false);
        const bool nodeVisible = IsEntityVisible(m_Scene->GetRegistry(), entity, false);
        const bool dimNode = !nodeActive || !nodeVisible;
        if (dimNode) {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::TextMuted);
        }
        ImVec2 rowStart = ImGui::GetCursorScreenPos();
        bool opened = ImGui::TreeNodeEx((void*)(uint64_t)(uint32_t)entity, flags, "     %s", tag.c_str());
        if (dimNode) {
            ImGui::PopStyleColor();
        }

        const float iconSize = 14.0f;
        const float textOffsetX = ImGui::GetTreeNodeToLabelSpacing();
        const ImVec2 iconPos(rowStart.x + textOffsetX, rowStart.y + (ImGui::GetFrameHeight() - iconSize) * 0.5f);
        const EditorIconId primaryIcon = ResolveEntityPrimaryIcon(entity);
        const ImVec4 primaryTint = dimNode ? EditorTheme::TextMuted : GetEditorIconSemanticColor(primaryIcon);
        EditorIconAtlas::Get().Draw(ImGui::GetWindowDrawList(), iconPos, iconSize, primaryIcon, EditorTheme::ToU32(primaryTint));

        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
            m_SelectedEntity = entity;
            m_SelectedAsset.clear();
        }

        // Type column (note: Attach drag/drop & context menu AFTER TreeNodeEx before switching columns?
        // Actually in ImGui, BeginDragDropSource / BeginPopupContextItem attach to TreeNodeEx,
        // so defer TableSetColumnIndex(1) after item interaction or put inside!)
        // Wait: attach DragDropSource, DragDropTarget, and ContextPopup right here on TreeNodeEx item!

        // Drag Source: Allow dragging this entity to reparent
        if (ImGui::BeginDragDropSource()) {
            uint32_t entityID = (uint32_t)entity;
            ImGui::SetDragDropPayload("SCENE_HIERARCHY_ENTITY", &entityID, sizeof(uint32_t));
            ImGui::Text("Reparent '%s'", tag.c_str());
            ImGui::EndDragDropSource();
        }

        // Drag & Drop payload onto Entity node
        if (ImGui::BeginDragDropTarget()) {
            // 1. Reparent dragged entity under this entity
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SCENE_HIERARCHY_ENTITY")) {
                uint32_t draggedID = *(const uint32_t*)payload->Data;
                Entity draggedEntity{ (entt::entity)draggedID, m_Scene };
                if (draggedEntity && draggedEntity != entity && !entity.IsChildOf(draggedEntity)) {
                    if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Reparent Entity", "", {});
                    draggedEntity.SetParent(entity);
                    m_SelectedEntity = draggedEntity;
                    if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
                    KITE_INFO("Reparented Entity '{0}' under '{1}' via Tree Drag & Drop", draggedEntity.GetName(), entity.GetName());
                }
            }

            // 2. Attach Script or Apply Material from Content Browser
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                const char* pathStr = static_cast<const char*>(payload->Data);
                std::filesystem::path p(pathStr);
                std::string ext = p.extension().string();
                std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });
                if (ext == ".hpp" || ext == ".h" || ext == ".cpp") {
                    std::string scriptName = ScriptRegistry::ResolveScriptNameFromSourceFile(p);
                    if (!entity.HasComponent<ScriptStackComponent>()) {
                        entity.AddComponent<ScriptStackComponent>(scriptName);
                    } else {
                        auto& stack = entity.GetComponent<ScriptStackComponent>();
                        if (auto* slot = stack.FindScript(scriptName)) {
                            slot->Bind(scriptName, false);
                        } else {
                            stack.AddScript(scriptName);
                        }
                    }
                    m_SelectedEntity = entity;
                    KITE_INFO("Attached Script '{0}' to Entity '{1}' via Tree Drag & Drop", scriptName, tag);
                } else if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(p.string()) == AssetKind::Material) {
                    MaterialComponent matComp;
                    if (ApplyMaterialAssetToComponent(p, matComp)) {
                        if (entity.HasComponent<MaterialComponent>()) {
                            entity.GetComponent<MaterialComponent>() = matComp;
                        } else {
                            entity.AddComponent<MaterialComponent>(matComp);
                        }
                        m_SelectedEntity = entity;
                        KITE_INFO("Applied Material '{0}' to Entity '{1}' via Tree Drag & Drop", p.stem().string(), tag);
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }

        bool entityDeleted = false;
        if (ImGui::BeginPopupContextItem()) {
            m_SelectedEntity = entity;
            m_SelectedAsset.clear();

            if (ImGui::MenuItem("Create Empty Child")) {
                if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Create Child Entity", "", {});
                auto child = m_Scene->CreateEntity("Child");
                child.SetParent(entity);
                m_SelectedEntity = child;
                if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
            }

            if (ImGui::BeginMenu("3D Object")) {
                if (ImGui::MenuItem("Cube")) {
                    auto prim = CreatePrimitive(0, glm::vec3(0.0f, 0.5f, 0.0f));
                    prim.SetParent(entity);
                    m_SelectedEntity = prim;
                }
                if (ImGui::MenuItem("Sphere")) {
                    auto prim = CreatePrimitive(1, glm::vec3(0.0f, 1.0f, 0.0f));
                    prim.SetParent(entity);
                    m_SelectedEntity = prim;
                }
                if (ImGui::MenuItem("Cylinder")) {
                    auto prim = CreatePrimitive(2, glm::vec3(0.0f, 0.5f, 0.0f));
                    prim.SetParent(entity);
                    m_SelectedEntity = prim;
                }
                if (ImGui::MenuItem("Cone")) {
                    auto prim = CreatePrimitive(3, glm::vec3(0.0f, 0.5f, 0.0f));
                    prim.SetParent(entity);
                    m_SelectedEntity = prim;
                }
                if (ImGui::MenuItem("Plane")) {
                    auto prim = CreatePrimitive(4, glm::vec3(0.0f, 0.0f, 0.0f));
                    prim.SetParent(entity);
                    m_SelectedEntity = prim;
                }
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("Physics Templates")) {
                if (ImGui::MenuItem("Dynamic Box (Falling)")) {
                    auto prim = CreatePrimitive(0, glm::vec3(0.0f, 2.0f, 0.0f), true);
                    prim.SetParent(entity);
                    m_SelectedEntity = prim;
                }
                if (ImGui::MenuItem("Dynamic Sphere (Falling)")) {
                    auto prim = CreatePrimitive(1, glm::vec3(0.0f, 2.0f, 0.0f), true);
                    prim.SetParent(entity);
                    m_SelectedEntity = prim;
                }
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("Light")) {
                if (ImGui::MenuItem("Point Light")) {
                    auto light = m_Scene->CreateEntity("Point Light");
                    light.SetParent(entity);
                    light.AddComponent<PointLightComponent>();
                    m_SelectedEntity = light;
                }
                if (ImGui::MenuItem("Spot Light")) {
                    auto light = m_Scene->CreateEntity("Spot Light");
                    light.SetParent(entity);
                    light.AddComponent<SpotLightComponent>();
                    m_SelectedEntity = light;
                }
                if (ImGui::MenuItem("Area Light (LTC)")) {
                    auto light = m_Scene->CreateEntity("Area Light");
                    light.SetParent(entity);
                    light.AddComponent<RectLightComponent>();
                    m_SelectedEntity = light;
                }
                if (ImGui::MenuItem("Planar Reflector")) {
                    auto planar = m_Scene->CreateEntity("Planar Reflector");
                    planar.SetParent(entity);
                    planar.AddComponent<PlanarReflectionComponent>();
                    m_SelectedEntity = planar;
                }
                if (ImGui::MenuItem("Reflection Probe")) {
                    auto probeEnt = m_Scene->CreateEntity("Reflection Probe");
                    probeEnt.SetParent(entity);
                    auto& rpc = probeEnt.AddComponent<ReflectionProbeComponent>();
                    rpc.DynamicCapture = true;
                    m_SelectedEntity = probeEnt;
                }
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("Effects")) {
                if (ImGui::MenuItem("Decal Volume")) {
                    CreateDecalVolume(glm::vec3(0.0f), entity);
                }
                ImGui::EndMenu();
            }

            if (entity.HasComponent<HierarchyComponent>()) {
                auto& hc = entity.GetComponent<HierarchyComponent>();
                if (hc.Parent != entt::null && m_Scene->GetRegistry().valid(hc.Parent)) {
                    if (ImGui::MenuItem("Detach from Parent")) {
                        if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Unparent Entity", "", {});
                        entity.Unparent();
                        if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
                    }
                }
            }

            ImGui::Separator();

            if (ImGui::MenuItem("Duplicate Entity", "Ctrl+D")) {
                if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Duplicate Entity", "", {});
                Entity duplicated = m_Scene->DuplicateEntity(entity, m_PhysicsScene);
                if (duplicated) {
                    m_SelectedEntity = duplicated;
                    if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
                    KITE_INFO("Duplicated Entity '{0}' via Context Menu", duplicated.GetName());
                } else if (m_OnCancelSceneTransaction) {
                    m_OnCancelSceneTransaction();
                }
            }

            if (ImGui::MenuItem("Save as Prefab...")) {
                std::string entityTag = entity.HasComponent<TagComponent>() ? entity.GetComponent<TagComponent>().Tag : "Prefab";
                std::filesystem::path outPath = FileSystem::GetAssetDirectory() / (entityTag + ".kiteasset");
                int counter = 1;
                while (std::filesystem::exists(outPath)) {
                    outPath = FileSystem::GetAssetDirectory() / (entityTag + "_" + std::to_string(counter++) + ".kiteasset");
                }
                if (PrefabSerializer::Serialize(outPath, entity, m_PhysicsScene)) {
                    AssetManager::GetOrCreateMetadata(outPath);
                }
            }
            if (entity.HasComponent<PrefabInstanceComponent>()) {
                Entity instRoot = PrefabComposer::FindPrefabInstanceRoot(entity);
                Entity targetRoot = instRoot ? instRoot : entity;
                const auto& rootPic = targetRoot.GetComponent<PrefabInstanceComponent>();
                std::filesystem::path prefabResolved;
                if (static_cast<u64>(rootPic.SourceUUID) != 0) {
                    prefabResolved = AssetManager::GetAssetPath(rootPic.SourceUUID);
                }
                if (prefabResolved.empty() && !rootPic.SourceAssetPath.empty()) {
                    prefabResolved = FileSystem::ResolveAssetPath(PathFromUtf8(rootPic.SourceAssetPath));
                }
                if (m_OnOpenPrefabStudioCallback && !prefabResolved.empty() && FileSystem::Exists(prefabResolved)) {
                    if (ImGui::MenuItem("Open in Prefab Studio")) {
                        m_OnOpenPrefabStudioCallback(prefabResolved);
                    }
                }
                PrefabInstanceComponent delta;
                if (PrefabComposer::ComputeInstanceDelta(targetRoot, delta, m_PhysicsScene) &&
                    (!delta.PropertyOverrides.empty() || !delta.ComponentOverrides.empty() || !delta.RemovedNodeUUIDs.empty())) {
                    if (ImGui::MenuItem("Apply Overrides to Base")) {
                        PrefabComposer::ApplyOverridesToBase(targetRoot, m_PhysicsScene);
                    }
                    if (ImGui::MenuItem("Revert All Overrides")) {
                        if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Revert Prefab Overrides", "", {});
                        PrefabComposer::RevertAllOverrides(targetRoot, m_PhysicsScene, nullptr, true);
                        if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
                    }
                }
                if (ImGui::MenuItem("Unpack Prefab")) {
                    if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Unpack Prefab", "", {});
                    if (!PrefabComposer::UnpackPrefab(targetRoot, true)) {
                        entity.RemoveComponent<PrefabInstanceComponent>();
                    }
                    if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Delete Entity", "Del")) {
                entityDeleted = true;
            }
            ImGui::EndPopup();
        }

        // Column 1 (Components): inline 14px EditorIconAtlas strip with semantic colors & tooltips
        ImGui::TableSetColumnIndex(1);
        {
            std::vector<std::pair<EditorIconId, const char*>> compIcons;
            CollectEntityComponentIcons(entity, compIcons);

            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 colStart = ImGui::GetCursorScreenPos();
            const float availCompW = ImGui::GetContentRegionAvail().x;
            const float compIconSize = 14.0f;
            const float compGap = 3.0f;
            const float colMidY = colStart.y + (ImGui::GetFrameHeight() - compIconSize) * 0.5f;
            float curCompX = colStart.x;

            for (const auto& [cid, cname] : compIcons) {
                if (curCompX + compIconSize > colStart.x + availCompW) {
                    break;
                }
                const ImVec2 iMin(curCompX, colMidY);
                const ImVec2 iMax(curCompX + compIconSize, colMidY + compIconSize);
                const ImVec4 cTint = dimNode ? EditorTheme::TextMuted : GetEditorIconSemanticColor(cid);
                EditorIconAtlas::Get().Draw(dl, iMin, compIconSize, cid, EditorTheme::ToU32(cTint));
                if (ImGui::IsMouseHoveringRect(iMin, iMax, false)) {
                    ImGui::SetTooltip("%s", cname);
                }
                curCompX += compIconSize + compGap;
            }
        }

        // Column 2 (Visibility): clickable eye toggle
        ImGui::TableSetColumnIndex(2);
        {
            const bool selfVisible = entity.IsVisibleSelf();
            const ImVec2 cellStart = ImGui::GetCursorScreenPos();
            const float rowH = ImGui::GetFrameHeight();
            const float btnW = 22.0f;
            ImGui::PushID(static_cast<int>(static_cast<uint32_t>(entity)));
            if (ImGui::InvisibleButton("##VisToggle", ImVec2(btnW, rowH))) {
                if (m_OnBeginSceneTransaction) m_OnBeginSceneTransaction("Toggle Visibility", "", entity);
                entity.SetVisible(!selfVisible);
                if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
            }
            const bool eyeHovered = ImGui::IsItemHovered();
            const ImVec2 eyePos(cellStart.x + (btnW - 14.0f) * 0.5f, cellStart.y + (rowH - 14.0f) * 0.5f);
            const ImVec4 eyeTint = eyeHovered
                ? EditorTheme::IconNeutral
                : (selfVisible ? EditorTheme::IconMuted : EditorTheme::WithAlpha(EditorTheme::TextMuted, 0.55f));
            EditorIconAtlas::Get().Draw(
                ImGui::GetWindowDrawList(), eyePos, 14.0f,
                selfVisible ? EditorIconId::Visible : EditorIconId::Hidden,
                EditorTheme::ToU32(eyeTint));
            if (eyeHovered) {
                ImGui::SetTooltip("%s", selfVisible ? "Hide Entity in Scene" : "Show Entity in Scene");
            }
            ImGui::PopID();
        }

        if (opened) {
            if (hasChildren) {
                // Copy children list to avoid iterator invalidation upon modification
                if (entity.HasComponent<HierarchyComponent>()) {
                    auto children = entity.GetComponent<HierarchyComponent>().Children;
                    for (auto childID : children) {
                        if (m_Scene->GetRegistry().valid(childID)) {
                            Entity childEntity{ childID, m_Scene };
                            DrawEntityNode(childEntity);
                        }
                    }
                }

                // UI DOM micro-nodes are decoupled from 3D Scene Hierarchy (edited via UI Canvas Designer)
            }
            ImGui::TreePop();
        }

        if (entityDeleted) {
            m_EntitiesToDestroy.push_back(entity);
        }
    }

    void SceneHierarchyPanel::SyncDirectionalLightTransformFromAngles(Entity entity) {
        if (!entity || !entity.HasComponent<DirectionalLightComponent>() || !entity.HasComponent<TransformComponent>()) {
            return;
        }
        const auto& dlc = entity.GetComponent<DirectionalLightComponent>();
        const glm::quat worldRot = dlc.GetRotationFromAngles();
        glm::quat localRot = worldRot;
        if (entity.HasComponent<HierarchyComponent>()) {
            const auto& hc = entity.GetComponent<HierarchyComponent>();
            if (hc.InheritTransform) {
                if (Entity parent = entity.GetParent(); parent) {
                    const glm::mat4 parentWorld = parent.GetWorldTransform();
                    auto safeNorm = [](const glm::vec3& v, const glm::vec3& fb) {
                        const float l = glm::length(v);
                        return (std::isfinite(l) && l > 1e-6f) ? (v / l) : fb;
                    };
                    const glm::vec3 ax = safeNorm(glm::vec3(parentWorld[0]), glm::vec3(1.0f, 0.0f, 0.0f));
                    const glm::vec3 ay = safeNorm(glm::vec3(parentWorld[1]), glm::vec3(0.0f, 1.0f, 0.0f));
                    const glm::vec3 az = safeNorm(glm::cross(ax, ay), glm::vec3(0.0f, 0.0f, 1.0f));
                    const glm::quat parentRot = glm::normalize(
                        glm::quat_cast(glm::mat3(ax, glm::cross(az, ax), az)));
                    localRot = glm::normalize(glm::inverse(parentRot) * worldRot);
                }
            }
        }
        entity.GetComponent<TransformComponent>().Rotation = localRot;
        entity.RecomputeWorldTransform();
    }

    void SceneHierarchyPanel::SyncDirectionalLightAnglesFromTransform(Entity entity) {
        if (!entity || !entity.HasComponent<DirectionalLightComponent>() || !entity.HasComponent<TransformComponent>()) {
            return;
        }
        auto& dlc = entity.GetComponent<DirectionalLightComponent>();
        const glm::vec3 worldPlusZ = glm::vec3(entity.GetWorldTransform()[2]);
        if (glm::length(worldPlusZ) > 1e-6f) {
            DirectionalLightComponent::DirectionToAzimuthElevation(worldPlusZ, dlc.Azimuth, dlc.Elevation);
        }
    }

}
