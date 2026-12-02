#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/UIPalettePanel.hpp>
#include <Kite/AssetPreviewPanel.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/PrimitiveMesh.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/SceneRenderBridge.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Texture2D.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/Window.hpp>
#include <Kite/PlatformUtils.hpp>
#include <Kite/AudioEngine.hpp>
#include <Kite/AudioSource.hpp>
#include <Kite/AudioClip.hpp>
#include <Kite/UIVectorIcons.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/UI/UINode.hpp>
#include <Kite/UI/UIDocument.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <glm/gtc/type_ptr.hpp>
#include <cstring>
#include <filesystem>

#include <Kite/VertexArray.hpp>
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
        const char* ClassifyEntityTypeTag(Entity entity) {
            if (!entity) return "Actor";
            if (entity.HasComponent<CameraComponent>()) return "Camera";
            if (entity.HasComponent<DirectionalLightComponent>()) return "DirLight";
            if (entity.HasComponent<PointLightComponent>()) return "PtLight";
            if (entity.HasComponent<SpotLightComponent>()) return "SpotLight";
            if (entity.HasComponent<RectLightComponent>()) return "AreaLight";
            if (entity.HasComponent<DecalVolumeComponent>()) return "Decal";
            if (entity.HasComponent<ReflectionProbeComponent>()) return "Probe";
            if (entity.HasComponent<PlanarReflectionComponent>()) return "Reflector";
            if (entity.HasComponent<SkyboxComponent>()) return "Sky";
            if (entity.HasComponent<VolumetricFogComponent>() || entity.HasComponent<DDGIProbeGridComponent>()) return "Env";
            if (entity.HasComponent<UICanvasComponent>()) return "Canvas";
            if (entity.HasComponent<AudioSourceComponent>() || entity.HasComponent<AudioListenerComponent>()) return "Audio";
            if (entity.HasComponent<VFXComponent>() || entity.HasComponent<CharacterVFXComponent>()) return "VFX";
            if (entity.HasComponent<AnimatorComponent>() || entity.HasComponent<SkeletalMeshComponent>()) return "Anim";
            if (entity.HasComponent<MeshInstance3D>()) return "Mesh";
            if (entity.HasComponent<RigidBody3D>() || entity.HasComponent<CollisionShape3D>()) return "Physics";
            if (entity.HasComponent<ScriptStackComponent>()) return "Script";
            return "Actor";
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

    void SceneHierarchyPanel::SetMeshes(
        std::shared_ptr<VertexArray> cube,
        std::shared_ptr<VertexArray> sphere,
        std::shared_ptr<VertexArray> cylinder,
        std::shared_ptr<VertexArray> cone,
        std::shared_ptr<VertexArray> plane
    ) {
        m_CubeMesh = cube;
        m_SphereMesh = sphere;
        m_CylinderMesh = cylinder;
        m_ConeMesh = cone;
        m_PlaneMesh = plane;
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
                auto& mesh = entity.AddComponent<MeshInstance3D>(m_CubeMesh, 1, 4.0f,
                    defaultPrimaryColor, defaultSecondaryColor);
                mesh.AssetPath = GetBuiltinMeshDefinition(BuiltinMeshId::Cube)->URI;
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
                auto& mesh = entity.AddComponent<MeshInstance3D>(m_SphereMesh, 2, 4.0f,
                    defaultPrimaryColor, defaultSecondaryColor);
                mesh.AssetPath = GetBuiltinMeshDefinition(BuiltinMeshId::Sphere)->URI;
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
                auto& mesh = entity.AddComponent<MeshInstance3D>(m_CylinderMesh, 1, 4.0f,
                    defaultPrimaryColor, defaultSecondaryColor);
                mesh.AssetPath = GetBuiltinMeshDefinition(BuiltinMeshId::Cylinder)->URI;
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
                auto& mesh = entity.AddComponent<MeshInstance3D>(m_ConeMesh, 1, 4.0f,
                    defaultPrimaryColor, defaultSecondaryColor);
                mesh.AssetPath = GetBuiltinMeshDefinition(BuiltinMeshId::Cone)->URI;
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
                    m_PlaneMesh, 1, 8.0f,
                    glm::vec4(0.35f, 0.38f, 0.42f, 1.0f),
                    glm::vec4(0.20f, 0.22f, 0.25f, 1.0f)
                );
                mc.AssetPath = "builtin://plane";
                ResolveMeshResources(mc);
                break;
            }
            default:
                break;
        }

        if (entity && m_PhysicsScene && entity.HasComponent<RigidBody3D>() && entity.HasComponent<CollisionShape3D>()) {
            ScenePhysicsBridge::CreateBodyForEntity(*m_Scene, static_cast<entt::entity>(entity), m_PhysicsScene);
            m_PhysicsScene->OptimizeBroadPhase();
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
                    lightEntity.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 25.0f, 0.0f);
                    lightEntity.AddComponent<DirectionalLightComponent>();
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
            ImGui::EndMenu();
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
                // Header Bar: UE5 Outliner Create Dropdown & Search Input
                if (EditorWidgets::AccentButton(KITE_ICON_PLUS " Add " KITE_ICON_CHEVRON_DOWN "##OutlinerAdd",
                                                EditorTheme::AccentBlue, ImVec2(72.0f, 24.0f))) {
                    ImGui::OpenPopup("CreateEntityPopup");
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    ImGui::SetTooltip("Create New Actor / Primitive / Light / UI Component");
                }

                if (ImGui::BeginPopup("CreateEntityPopup")) {
                    DrawCreateMenu();
                    ImGui::EndPopup();
                }

                ImGui::SameLine(0.0f, 6.0f);
                EditorWidgets::SearchInput("##HierarchySearch", m_SearchFilter, sizeof(m_SearchFilter), "Search Outliner...");

                ImGui::Spacing();

                const ImGuiTableFlags outlinerFlags =
                    ImGuiTableFlags_RowBg |
                    ImGuiTableFlags_BordersInnerV |
                    ImGuiTableFlags_Resizable |
                    ImGuiTableFlags_SizingStretchProp;

                if (ImGui::BeginTable("OutlinerTreeTable", 2, outlinerFlags)) {
                    ImGui::TableSetupColumn("Item Label", ImGuiTableColumnFlags_WidthStretch, 0.74f);
                    ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthStretch, 0.26f);
                    ImGui::TableHeadersRow();

                    auto view = m_Scene->GetRegistry().view<TagComponent>();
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
                        std::filesystem::path p(pathStr);
                        std::string ext = p.extension().string();
                        std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });
                        if (ext == ".kiteasset" && PrefabSerializer::IsPrefabFile(p)) {
                            SceneSerializerContext ctx;
                            ctx.CubeMesh = m_CubeMesh;
                            ctx.SphereMesh = m_SphereMesh;
                            ctx.CylinderMesh = m_CylinderMesh;
                            ctx.ConeMesh = m_ConeMesh;
                            ctx.PlaneMesh = m_PlaneMesh;
                            auto spawned = m_Scene->InstantiatePrefab(p, m_PhysicsScene, glm::vec3(0.0f, 0.0f, 0.0f), &ctx);
                            if (spawned) {
                                m_SelectedEntity = spawned;
                            }
                        } else if (ext == ".kitemesh" || ext == ".kite" || ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx") {
                            {
                                if (ext != ".kitemesh" && ext != ".kite") {
                                    std::filesystem::path kitePath = p.parent_path() / (p.stem().string() + ".kitemesh");
                                    if (!std::filesystem::exists(kitePath)) {
                                        AssetSerializer::AutoConvertModel(p, kitePath, true);
                                    }
                                    p = kitePath;
                                }

                            auto pkg = AssetSerializer::LoadPackage(p);
                            if (pkg.Success) {
                                glm::vec3 spawnPos(0.0f, 0.0f, 0.0f);
                                if (pkg.IsPackage) {
                                    std::string rootTag = pkg.Name.empty() ? p.stem().string() : pkg.Name;
                                    auto rootEntity = m_Scene->CreateEntity(rootTag);
                                    rootEntity.AddComponent<TransformComponent>(spawnPos, glm::vec3(1.0f));
                                    auto& rootHierarchy = rootEntity.AddComponent<HierarchyComponent>();

                                    for (const auto& part : pkg.Parts) {
                                        auto childEntity = m_Scene->CreateEntity(part.Name);
                                        auto& ct = childEntity.AddComponent<TransformComponent>(part.LocalTranslation, part.LocalScale);
                                        ct.Rotation = part.LocalRotation;

                                        auto partFullPath = p.parent_path() / part.RelativePath;
                                        auto partVao = CreateVertexArrayFromMeshSource(part.LoadedMesh.SourceData);
                                        childEntity.AddComponent<MeshInstance3D>(
                                            partVao ? partVao : m_CubeMesh,
                                            partFullPath.string(),
                                            part.LoadedMesh.SourceData.PatternMode,
                                            part.LoadedMesh.SourceData.TileScale,
                                            part.LoadedMesh.SourceData.ColorPrimary,
                                            part.LoadedMesh.SourceData.ColorSecondary
                                        );

                                        childEntity.AddComponent<HierarchyComponent>((entt::entity)rootEntity);
                                        rootHierarchy.Children.push_back((entt::entity)childEntity);
                                    }
                                    m_SelectedEntity = rootEntity;
                                    KITE_INFO("Instantiated Model Package '{0}' ({1} submeshes) via Scene Hierarchy drop", 
                                        rootTag, pkg.Parts.size());
                                } else if (!pkg.Parts.empty()) {
                                    const auto& part = pkg.Parts[0];
                                    std::string entityTag = pkg.Name.empty() ? p.stem().string() : pkg.Name;
                                    auto newEnt = m_Scene->CreateEntity(entityTag);
                                    newEnt.AddComponent<TransformComponent>(spawnPos, glm::vec3(1.0f));
                                    auto partVao = CreateVertexArrayFromMeshSource(part.LoadedMesh.SourceData);
                                    newEnt.AddComponent<MeshInstance3D>(
                                        partVao ? partVao : m_CubeMesh,
                                        p.string(),
                                        part.LoadedMesh.SourceData.PatternMode,
                                        part.LoadedMesh.SourceData.TileScale,
                                        part.LoadedMesh.SourceData.ColorPrimary,
                                        part.LoadedMesh.SourceData.ColorSecondary
                                    );
                                    m_SelectedEntity = newEnt;
                                    KITE_INFO("Instantiated 3D model '{0}' via Scene Hierarchy drop", p.filename().string());
                                }
                            }
                        }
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
        if (!p_propertiesOpen || *p_propertiesOpen) {
            ImGui::SetNextWindowSize(ImVec2(340.0f, 500.0f), ImGuiCond_FirstUseEver);
            if (ImGui::Begin("Inspector", nullptr)) {
                bool hasEntity = (m_SelectedEntity && m_Scene && m_Scene->GetRegistry().valid((entt::entity)m_SelectedEntity));
                bool hasAsset = (!m_SelectedAsset.empty() && std::filesystem::exists(m_SelectedAsset));

                // Dual-Context Mode Switcher Tab Bar
                if (hasEntity && hasAsset) {
                    float tabWidth = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
                    bool isEntityMode = (m_InspectorMode == InspectorMode::Entity);
                    bool isAssetMode = (m_InspectorMode == InspectorMode::Asset);

                    if (isEntityMode) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.45f, 0.85f, 1.0f));
                    if (ImGui::Button("Scene Entity", ImVec2(tabWidth, 24.0f))) {
                        m_InspectorMode = InspectorMode::Entity;
                    }
                    if (isEntityMode) ImGui::PopStyleColor();

                    ImGui::SameLine();

                    if (isAssetMode) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.45f, 0.85f, 1.0f));
                    if (ImGui::Button("Asset File", ImVec2(tabWidth, 24.0f))) {
                        m_InspectorMode = InspectorMode::Asset;
                    }
                    if (isAssetMode) ImGui::PopStyleColor();

                    ImGui::Separator();
                    ImGui::Spacing();
                }

                if (m_InspectorMode == InspectorMode::Entity && hasEntity) {
                    DrawComponents(m_SelectedEntity);
                } else if (m_InspectorMode == InspectorMode::Asset && hasAsset) {
                    DrawAssetProperties(m_SelectedAsset);
                } else if (hasEntity) {
                    DrawComponents(m_SelectedEntity);
                } else if (hasAsset) {
                    DrawAssetProperties(m_SelectedAsset);
                } else {
                    ImGui::Spacing();
                    ImGui::TextDisabled("No entity selected.");
                    ImGui::TextWrapped("Select an entity in Hierarchy to inspect its components, or drag a 3D model (.obj) from Project to instantiate.");
                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();

                    float availW = ImGui::GetContentRegionAvail().x;
                    if (EditorWidgets::AccentButton(KITE_ICON_PLUS " Create Entity", EditorTheme::AccentBlue, ImVec2(availW, 28.0f))) {
                        ImGui::OpenPopup("PropsCreateEntityPopup");
                    }

                    if (ImGui::BeginPopup("PropsCreateEntityPopup")) {
                        DrawCreateMenu();
                        ImGui::EndPopup();
                    }

                    // Drag & Drop to instantiate when no entity selected
                    if (ImGui::BeginDragDropTarget()) {
                        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                            const char* pathStr = static_cast<const char*>(payload->Data);
                            std::filesystem::path p(pathStr);
                            std::string ext = p.extension().string();
                            std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });
                            if (ext == ".kiteasset" && PrefabSerializer::IsPrefabFile(p)) {
                                SceneSerializerContext ctx;
                                ctx.CubeMesh = m_CubeMesh;
                                ctx.SphereMesh = m_SphereMesh;
                                ctx.CylinderMesh = m_CylinderMesh;
                                ctx.ConeMesh = m_ConeMesh;
                                ctx.PlaneMesh = m_PlaneMesh;
                                auto spawned = m_Scene->InstantiatePrefab(p, m_PhysicsScene, glm::vec3(0.0f, 0.0f, 0.0f), &ctx);
                                if (spawned) {
                                    m_SelectedEntity = spawned;
                                }
                            } else if (ext == ".kitemesh" || ext == ".kite" || ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx") {
                                {
                                    if (ext != ".kitemesh" && ext != ".kite") {
                                        std::filesystem::path kitePath = p.parent_path() / (p.stem().string() + ".kitemesh");
                                        if (!std::filesystem::exists(kitePath)) {
                                            AssetSerializer::AutoConvertModel(p, kitePath, true);
                                        }
                                        p = kitePath;
                                    }

                                auto pkg = AssetSerializer::LoadPackage(p);
                                if (pkg.Success) {
                                    glm::vec3 spawnPos(0.0f, 0.0f, 0.0f);
                                    if (pkg.IsPackage) {
                                        std::string rootTag = pkg.Name.empty() ? p.stem().string() : pkg.Name;
                                        auto rootEntity = m_Scene->CreateEntity(rootTag);
                                        rootEntity.AddComponent<TransformComponent>(spawnPos, glm::vec3(1.0f));
                                        auto& rootHierarchy = rootEntity.AddComponent<HierarchyComponent>();

                                        for (const auto& part : pkg.Parts) {
                                            auto childEntity = m_Scene->CreateEntity(part.Name);
                                            auto& ct = childEntity.AddComponent<TransformComponent>(part.LocalTranslation, part.LocalScale);
                                            ct.Rotation = part.LocalRotation;

                                            auto partFullPath = p.parent_path() / part.RelativePath;
                                            auto partVao = CreateVertexArrayFromMeshSource(part.LoadedMesh.SourceData);
                                            childEntity.AddComponent<MeshInstance3D>(
                                                partVao ? partVao : m_CubeMesh,
                                                partFullPath.string(),
                                                part.LoadedMesh.SourceData.PatternMode,
                                                part.LoadedMesh.SourceData.TileScale,
                                                part.LoadedMesh.SourceData.ColorPrimary,
                                                part.LoadedMesh.SourceData.ColorSecondary
                                            );

                                            childEntity.AddComponent<HierarchyComponent>((entt::entity)rootEntity);
                                            rootHierarchy.Children.push_back((entt::entity)childEntity);
                                        }
                                        m_SelectedEntity = rootEntity;
                                        KITE_INFO("Instantiated Model Package '{0}' ({1} submeshes) via Properties drop", 
                                            rootTag, pkg.Parts.size());
                                    } else if (!pkg.Parts.empty()) {
                                        const auto& part = pkg.Parts[0];
                                        std::string entityTag = pkg.Name.empty() ? p.stem().string() : pkg.Name;
                                        auto newEnt = m_Scene->CreateEntity(entityTag);
                                        newEnt.AddComponent<TransformComponent>(spawnPos, glm::vec3(1.0f));
                                        auto partVao = CreateVertexArrayFromMeshSource(part.LoadedMesh.SourceData);
                                        newEnt.AddComponent<MeshInstance3D>(
                                            partVao ? partVao : m_CubeMesh,
                                            p.string(),
                                            part.LoadedMesh.SourceData.PatternMode,
                                            part.LoadedMesh.SourceData.TileScale,
                                            part.LoadedMesh.SourceData.ColorPrimary,
                                            part.LoadedMesh.SourceData.ColorSecondary
                                        );
                                        m_SelectedEntity = newEnt;
                                        KITE_INFO("Instantiated 3D model '{0}' via Properties drop", p.filename().string());
                                    }
                                }
                            }
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                }
            }
            ImGui::End();
        }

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
                                 | ImGuiTreeNodeFlags_FramePadding;

        if (!hasChildren) {
            flags |= ImGuiTreeNodeFlags_Leaf;
        } else {
            flags |= ImGuiTreeNodeFlags_DefaultOpen;
        }

        // UE5 Outliner Tree Node: chevron well + spaced crisp vector icon + name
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

        const float iconSize = 13.0f;
        const float textOffsetX = ImGui::GetTreeNodeToLabelSpacing();
        const ImVec2 iconPos(rowStart.x + textOffsetX, rowStart.y + (ImGui::GetFrameHeight() - iconSize) * 0.5f);
        UIIcons::DrawEntityVectorIcon(ImGui::GetWindowDrawList(), iconPos, iconSize, entity);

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

        ImGui::TableSetColumnIndex(1);
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::TextMuted);
        ImGui::TextUnformatted(ClassifyEntityTypeTag(entity));
        ImGui::PopStyleColor();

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

}
