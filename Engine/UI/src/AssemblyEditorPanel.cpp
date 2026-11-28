#include <Axle/AssemblyEditorPanel.hpp>
#include <Axle/Window.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/AssetSerializer.hpp>
#include <Axle/SceneRenderBridge.hpp>
#include <Axle/MeshResourceResolver.hpp>
#include <Axle/SceneExtraction.hpp>
#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/CompiledControllerProgram.hpp>
#include <Axle/Log.hpp>
#include <Axle/Path.hpp>
#include <Axle/ImGuiLayer.hpp>
#include <Axle/RHI/RHIDevice.hpp>

#include <imgui.h>
#include <imgui_internal.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <functional>
#include <unordered_set>
#include <sstream>
#include <Axle/PhysicsComponents.hpp>
#include <Axle/LightingComponents.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/VFXComponents.hpp>

namespace Axle {
    void AssemblyEditorPanel::InitRHI(ImGuiLayer* layer) {
        m_ImGuiLayer=layer;
        m_DeferredRelease=layer?layer->GetDeferredReleaser():GuiDeferredReleaser{};
        if (RHI::RHIDevice::Get().IsNativeReady() && layer)
            m_RHIViewport.Init(layer,m_ViewportWidth,m_ViewportHeight,RHI::RHITextureFormat::RGBA8_UNORM,true);
    }

    AssemblyEditorPanel::AssemblyEditorPanel() {
        m_PreviewScene = std::make_unique<Scene>();
        SyncPreviewScene();
    }

    void AssemblyEditorPanel::SetSceneContext(Scene* scene, PhysicsScene* physicsScene, const SceneSerializerContext* serializerContext) {
        m_Scene = scene;
        m_PhysicsScene = physicsScene;
        m_SerializerContext = serializerContext;
        SyncPreviewScene();
    }

    void AssemblyEditorPanel::SetAssembly(const std::filesystem::path& filepath) {
        auto candidate = PrefabSerializer::LoadPrefabDocument(filepath);
        if (!candidate.IsValid) { m_StatusMessage = "Could not open Prefab: " + PathToUtf8(filepath); return; }
        m_CurrentAssetPath = filepath;
        m_PrefabData = std::move(candidate);
        m_NodeIndexToEntityID.clear();
        m_HasAssembly = m_PrefabData.IsValid;
        m_IsOpen = true;
        m_IsDirty = false;
        m_SelectedNodeIndex = 0;
        m_SelectedNode = m_HasAssembly ? &m_PrefabData.RootNode : nullptr;

        m_Pitch = 22.0f;
        m_Yaw = 40.0f;
        m_Zoom = 1.0f;
        m_PanOffset = glm::vec3(0.0f);

        SyncPreviewScene();
        if (m_HasAssembly) m_SelectedNodeIndex = static_cast<std::uint64_t>(m_PrefabData.RootNode.NodeUUID);
    }

    bool AssemblyEditorPanel::CapturePreviewData() {
        if (!m_PreviewScene || !m_HasAssembly || m_NodeIndexToEntityID.empty()) return true;
        const auto rootIt = m_NodeIndexToEntityID.find(static_cast<std::uint64_t>(m_PrefabData.RootNode.NodeUUID));
        if (rootIt == m_NodeIndexToEntityID.end()) return false;
        Entity rootEntity{ static_cast<entt::entity>(rootIt->second), m_PreviewScene.get() };
        if (!rootEntity) return false;
        PrefabDocument captured = PrefabSerializer::CaptureFromEntity(rootEntity, nullptr, m_SerializerContext);
        if (!captured.IsValid) return false;

        std::function<void(PrefabNode&, const PrefabNode&)> reconcile = [&](PrefabNode& existing, const PrefabNode& fresh) {
            existing.Tag = fresh.Tag;
            existing.Transform = fresh.Transform;
            existing.InheritTransform = fresh.InheritTransform;
            existing.InheritScale = fresh.InheritScale;
            existing.Components = fresh.Components;
            existing.PassiveSections = fresh.PassiveSections;

            std::unordered_map<std::uint64_t, const PrefabNode*> freshChildrenByUUID;
            freshChildrenByUUID.reserve(fresh.Children.size());
            for (const auto& fc : fresh.Children) {
                freshChildrenByUUID.emplace(static_cast<std::uint64_t>(fc.NodeUUID), &fc);
            }

            std::vector<PrefabNode> reconciledChildren;
            reconciledChildren.reserve(fresh.Children.size());
            std::unordered_set<std::uint64_t> keptUUIDs;
            keptUUIDs.reserve(fresh.Children.size());
            for (auto& ec : existing.Children) {
                const std::uint64_t cid = static_cast<std::uint64_t>(ec.NodeUUID);
                const auto it = freshChildrenByUUID.find(cid);
                if (it != freshChildrenByUUID.end()) {
                    reconcile(ec, *it->second);
                    keptUUIDs.insert(cid);
                    reconciledChildren.push_back(std::move(ec));
                }
            }
            for (const auto& fc : fresh.Children) {
                const std::uint64_t cid = static_cast<std::uint64_t>(fc.NodeUUID);
                if (keptUUIDs.insert(cid).second) {
                    reconciledChildren.push_back(fc);
                }
            }
            existing.Children = std::move(reconciledChildren);
        };

        reconcile(m_PrefabData.RootNode, captured.RootNode);
        m_PrefabData.IsValid = true;
        const std::uint64_t selectedUUID = m_SelectedNodeIndex;
        m_SelectedNode = nullptr;
        std::function<void(PrefabNode&)> reselect = [&](PrefabNode& node) {
            if (static_cast<std::uint64_t>(node.NodeUUID) == selectedUUID) m_SelectedNode = &node;
            for (auto& ch : node.Children) reselect(ch);
        };
        reselect(m_PrefabData.RootNode);
        if (!m_SelectedNode) {
            m_SelectedNode = &m_PrefabData.RootNode;
            m_SelectedNodeIndex = static_cast<std::uint64_t>(m_PrefabData.RootNode.NodeUUID);
        }
        return true;
    }
    bool AssemblyEditorPanel::SaveDocument() { return SaveAssembly(); }
    void AssemblyEditorPanel::DiscardChanges() { if (!m_CurrentAssetPath.empty()) SetAssembly(m_CurrentAssetPath); }
    void AssemblyEditorPanel::ShutdownPreview() {
        m_ComponentDrawer = {}; m_AddComponentDrawer = {};
        if (m_PreviewScene) m_PreviewScene->Clear();
        m_PreviewScene.reset(); m_NodeIndexToEntityID.clear();
        m_SelectedNode = nullptr;
    }
    bool AssemblyEditorPanel::SaveAssembly() {
        if (!m_HasAssembly || m_CurrentAssetPath.empty()) return false;
        if (!CapturePreviewData()) { m_StatusMessage = "Could not save plugin data in the Prefab preview."; return false; }

        if (PrefabSerializer::SavePrefabDocument(m_CurrentAssetPath, m_PrefabData)) {
            m_IsDirty = false;
            m_StatusMessage = "Saved Prefab successfully!";
            m_StatusTimer = 3.5f;
            AXLE_INFO("Prefab Editor: Saved '{0}'", PathToUtf8(m_CurrentAssetPath.filename()));
            return true;
        }
        m_StatusMessage = "Could not save Prefab. Changes are still pending.";
        return false;
    }

    void AssemblyEditorPanel::InstantiateIntoScene() {
        if (!m_HasAssembly || !m_Scene || m_CurrentAssetPath.empty()) return;

        // Auto-save before instantiating if modified
        if (m_IsDirty && !SaveAssembly()) return;

        m_Scene->InstantiatePrefab(m_CurrentAssetPath, m_PhysicsScene, glm::vec3(0.0f), m_SerializerContext);
        m_StatusMessage = "Added Prefab instance into active Scene!";
        m_StatusTimer = 3.5f;
    }

    void AssemblyEditorPanel::SyncPreviewScene() {
        if (!CapturePreviewData()) { m_StatusMessage = "Could not preserve plugin edits while rebuilding the preview."; return; }
        m_PreviewScene = std::make_unique<Scene>();
        m_NodeIndexToEntityID.clear();

        // 1. Studio Lighting: Primary Key Light
        Entity fillLight = m_PreviewScene->CreateEntity("FillLight");
        auto& dlc2 = fillLight.AddComponent<DirectionalLightComponent>();
        dlc2.Azimuth = 225.0f;
        dlc2.Elevation = 30.0f;
        dlc2.Color = glm::vec3(0.85f, 0.90f, 1.0f);
        dlc2.Intensity = 0.4f;
        dlc2.AmbientIntensity = 0.0f;
        dlc2.CastShadows = false;

        Entity keyLight = m_PreviewScene->CreateEntity("KeyLight");
        auto& dlc1 = keyLight.AddComponent<DirectionalLightComponent>();
        dlc1.Azimuth = 45.0f;
        dlc1.Elevation = 50.0f;
        dlc1.Color = glm::vec3(1.0f);
        dlc1.Intensity = 1.0f;
        dlc1.AmbientIntensity = 0.32f;
        dlc1.CastShadows = false;

        // 2. Pedestal Grid
        if (m_ShowPedestal) {
            Entity pedestal = m_PreviewScene->CreateEntity("Pedestal");
            auto& tc = pedestal.GetComponent<TransformComponent>();
            tc.Translation = glm::vec3(0.0f, -0.01f, 0.0f);
            tc.Scale = glm::vec3(6.0f, 1.0f, 6.0f);

            auto& mesh = pedestal.AddComponent<MeshInstance3D>();
            mesh.AssetPath = "builtin://plane";
            mesh.PatternMode = 1; // 3D Caro
            mesh.TileScale = 2.0f;
            mesh.Color1 = glm::vec4(0.14f, 0.17f, 0.22f, 1.0f);
            mesh.Color2 = glm::vec4(0.09f, 0.11f, 0.15f, 1.0f);
            ResolveMeshResources(mesh, m_SerializerContext);
        }

        // 3. Recursive Prefab Hierarchy
        if (m_HasAssembly) {
            if (PrefabSerializer::InstantiateDocument(
                    m_PrefabData, m_PreviewScene.get(), nullptr, glm::vec3(0.0f), m_SerializerContext, true, false)) {
                std::function<void(PrefabNode&)> recordMap = [&](PrefabNode& node) {
                    Entity ent = m_PreviewScene->GetEntityByUUID(node.NodeUUID);
                    if (ent) {
                        m_NodeIndexToEntityID[static_cast<std::uint64_t>(node.NodeUUID)] = static_cast<uint32_t>(static_cast<entt::entity>(ent));
                    }
                    for (auto& child : node.Children) recordMap(child);
                };
                recordMap(m_PrefabData.RootNode);
            }
        }

        m_PreviewScene->UpdateWorldTransforms();
    }

    void AssemblyEditorPanel::RenderPreview(float width, float height) {
        if (width < 32.0f || height < 32.0f) return;

        u32 w = static_cast<u32>(width);
        u32 h = static_cast<u32>(height);
        m_ViewportWidth = w;
        m_ViewportHeight = h;

        if (!m_PreviewScene) {
            SyncPreviewScene();
        }

        if (m_TurntableActive) {
            m_Yaw += 30.0f * (1.0f / 60.0f) * m_TurntableSpeed;
            if (m_Yaw > 360.0f) m_Yaw -= 360.0f;
        }

        float fov = 45.0f;
        float aspect = static_cast<float>(m_ViewportWidth) / static_cast<float>(m_ViewportHeight);
        float distance = 4.0f * m_Zoom;
        float radYaw = glm::radians(m_Yaw);
        float radPitch = glm::radians(m_Pitch);

        glm::vec3 eye;
        eye.x = distance * cosf(radPitch) * sinf(radYaw);
        eye.y = distance * sinf(radPitch);
        eye.z = distance * cosf(radPitch) * cosf(radYaw);
        eye += m_PanOffset;

        glm::vec3 target = m_PanOffset;
        glm::mat4 view = glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f));

        PerspectiveCamera cam(fov, aspect, 0.1f, 100.0f);
        cam.SetViewMatrix(view, eye);

        ViewRequest request;
        request.Kind = RenderViewKind::AssemblyPreview;
        request.Width = m_ViewportWidth;
        request.Height = m_ViewportHeight;
        request.Camera = cam;
        request.Settings.Wireframe = m_WireframeMode;
        request.Settings.ClearColor = glm::vec4(0.08f, 0.10f, 0.13f, 1.0f);
        request.Settings.EnableShadows = false;
        request.Settings.EnableSkybox = false;
        request.Name = "AssemblyPreviewView";

        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (!m_RHIViewport.IsValid() && m_ImGuiLayer) InitRHI(m_ImGuiLayer);
            if (!m_RHIViewport.IsValid() || m_RHIViewport.GetWidth() != m_ViewportWidth || m_RHIViewport.GetHeight() != m_ViewportHeight) {
                m_RHIViewport.Resize(m_ViewportWidth, m_ViewportHeight);
            }
            request.ColorTarget = m_RHIViewport.GetColorTexture();
            request.DepthTarget = m_RHIViewport.GetDepthTexture();
            request.ViewTargets = m_RHIViewport.GetTargets();
        } else
        {
            if (Window::HasActiveContext()) {
                if (!m_Framebuffer || m_Framebuffer->GetSpecification().Width != m_ViewportWidth || m_Framebuffer->GetSpecification().Height != m_ViewportHeight) {
                    FramebufferSpecification spec;
                    spec.Width = m_ViewportWidth;
                    spec.Height = m_ViewportHeight;
                    m_Framebuffer = Framebuffer::Create(spec);
                }
                request.GLTargetFBO = m_Framebuffer;
            }
        }

        std::unordered_set<uint32_t> selectedEntities;
        auto it = m_NodeIndexToEntityID.find(m_SelectedNodeIndex);
        if (it != m_NodeIndexToEntityID.end()) {
            selectedEntities.insert(it->second);
        }

        SceneExtractionOptions options;
        options.SelectedEntities = &selectedEntities;
        options.ResolveResources = true;

        RenderWorld world = ExtractRenderWorld(*m_PreviewScene, options);
        RenderResult result = RenderService::Get().RenderView(world, request);

        if (!result.Success || !result.ErrorMessage.empty()) {
            m_DiagnosticMessage = result.ErrorMessage;
        } else {
            m_DiagnosticMessage.clear();
        }
    }

    void AssemblyEditorPanel::DrawNodeHierarchy(PrefabNode& node, std::uint64_t index, std::uint64_t& selectedId, PrefabNode*& selectedNode) {
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
        if (index == selectedId) {
            flags |= ImGuiTreeNodeFlags_Selected;
            selectedNode = &node;
        }

        if (node.Children.empty()) {
            flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
        }

        std::string label = node.Tag + "##Node_" + std::to_string(index);
        bool opened = ImGui::TreeNodeEx((void*)(intptr_t)index, flags, "%s", node.Tag.c_str());

        if (ImGui::IsItemClicked()) {
            selectedId = index;
            selectedNode = &node;
        }

        if (ImGui::BeginPopupContextItem()) {
            if (ImGui::MenuItem("+ Add Child Part")) {
                PrefabNode newChild;
                newChild.NodeUUID = UUID();
                newChild.ParentUUID = node.NodeUUID;
                newChild.Tag = "Part_" + std::to_string(node.Children.size() + 1);
                ComponentPropertyTree meshTree;
                meshTree.ComponentName = "MeshInstance3D";
                meshTree.Properties["AssetPath"] = PropertyValue::FromString("builtin://cube");
                newChild.SetComponentTree(std::move(meshTree));
                ComponentPropertyTree colTree;
                colTree.ComponentName = "CollisionShape3D";
                newChild.SetComponentTree(std::move(colTree));
                node.Children.push_back(std::move(newChild));
                m_IsDirty = true;
                SyncPreviewScene();
            }
            ImGui::EndPopup();
        }

        if (opened && !node.Children.empty()) {
            for (size_t i = 0; i < node.Children.size(); ++i) {
                auto childId = static_cast<std::uint64_t>(node.Children[i].NodeUUID);
                DrawNodeHierarchy(node.Children[i], childId, selectedId, selectedNode);
            }
            ImGui::TreePop();
        }
    }

    static void DrawVec3(const char* label, glm::vec3& values, float resetValue = 0.0f) {
        (void)resetValue;
        ImGui::PushID(label);
        ImGui::Columns(2);
        ImGui::SetColumnWidth(0, 95.0f);
        ImGui::Text("%s", label);
        ImGui::NextColumn();

        ImGui::PushMultiItemsWidths(3, ImGui::CalcItemWidth());
        ImGui::DragFloat("##X", &values.x, 0.05f);
        ImGui::SameLine();
        ImGui::DragFloat("##Y", &values.y, 0.05f);
        ImGui::SameLine();
        ImGui::DragFloat("##Z", &values.z, 0.05f);
        ImGui::PopItemWidth();
        ImGui::PopItemWidth();
        ImGui::PopItemWidth();

        ImGui::Columns(1);
        ImGui::PopID();
    }

    void AssemblyEditorPanel::DrawNodeInspector(PrefabNode* node) {
        if (!node || !m_PreviewScene) {
            ImGui::TextDisabled("No part selected in hierarchy.");
            return;
        }
        const auto entIt = m_NodeIndexToEntityID.find(static_cast<std::uint64_t>(node->NodeUUID));
        if (entIt == m_NodeIndexToEntityID.end()) {
            ImGui::TextDisabled("Preview entity not ready.");
            return;
        }
        Entity ent{ static_cast<entt::entity>(entIt->second), m_PreviewScene.get() };
        if (!ent) return;

        auto& tagComp = ent.GetComponent<TagComponent>();
        char tagBuf[128];
        std::strncpy(tagBuf, tagComp.Tag.c_str(), sizeof(tagBuf) - 1);
        tagBuf[sizeof(tagBuf) - 1] = '\0';
        ImGui::Text("Part Name:");
        ImGui::SameLine();
        if (ImGui::InputText("##PartName", tagBuf, sizeof(tagBuf))) {
            tagComp.Tag = tagBuf;
            node->Tag = tagBuf;
            m_IsDirty = true;
        }
        ImGui::Separator();

        // 1. TransformComponent
        if (ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& tr = ent.GetComponent<TransformComponent>();
            glm::vec3 translation = tr.Translation;
            DrawVec3("Translation", translation);
            if (translation != tr.Translation) {
                tr.Translation = translation;
                node->Transform.Translation = translation;
                m_PreviewScene->UpdateWorldTransforms();
                m_IsDirty = true;
            }

            glm::vec3 eulerAngles = glm::degrees(glm::eulerAngles(tr.Rotation));
            glm::vec3 oldEuler = eulerAngles;
            DrawVec3("Rotation", eulerAngles);
            if (eulerAngles != oldEuler) {
                tr.Rotation = glm::quat(glm::radians(eulerAngles));
                node->Transform.Rotation = tr.Rotation;
                m_PreviewScene->UpdateWorldTransforms();
                m_IsDirty = true;
            }

            glm::vec3 scale = tr.Scale;
            DrawVec3("Scale", scale, 1.0f);
            if (scale != tr.Scale) {
                tr.Scale = scale;
                node->Transform.Scale = scale;
                m_PreviewScene->UpdateWorldTransforms();
                m_IsDirty = true;
            }
        }

        // 2. MeshInstance3D
        if (ImGui::CollapsingHeader("Mesh Instance 3D", ImGuiTreeNodeFlags_DefaultOpen)) {
            bool hasMesh = ent.HasComponent<MeshInstance3D>();
            if (ImGui::Checkbox("Enable Mesh", &hasMesh)) {
                if (hasMesh) ent.AddComponent<MeshInstance3D>();
                else ent.RemoveComponent<MeshInstance3D>();
                m_IsDirty = true;
            }
            if (ent.HasComponent<MeshInstance3D>()) {
                auto& mesh = ent.GetComponent<MeshInstance3D>();
                char pathBuf[256];
                std::strncpy(pathBuf, mesh.AssetPath.c_str(), sizeof(pathBuf) - 1);
                pathBuf[sizeof(pathBuf) - 1] = '\0';
                ImGui::Text("Mesh Path:");
                if (ImGui::InputText("##MeshAssetPath", pathBuf, sizeof(pathBuf))) {
                    mesh.AssetPath = pathBuf;
                    mesh.VAO = nullptr;
                    mesh.RHIMeshAsset = nullptr;
                    ResolveMeshResources(mesh, m_SerializerContext);
                    m_IsDirty = true;
                }
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                        std::string droppedPath = (const char*)payload->Data;
                        std::string ext = std::filesystem::path(droppedPath).extension().string();
                        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
                        if (ext == ".axle" || ext == ".axlemesh" || ext == ".obj" || ext == ".gltf" || ext == ".glb") {
                            mesh.AssetPath = droppedPath;
                            mesh.VAO = nullptr;
                            mesh.RHIMeshAsset = nullptr;
                            ResolveMeshResources(mesh, m_SerializerContext);
                            m_IsDirty = true;
                        }
                    }
                    ImGui::EndDragDropTarget();
                }

                const char* patterns[] = { "0: World XZ Caro", "1: 3D Caro", "2: Spherical Caro", "3: Solid Color" };
                int currentPat = mesh.PatternMode;
                if (ImGui::Combo("Pattern Mode", &currentPat, patterns, 4)) {
                    mesh.PatternMode = currentPat;
                    m_IsDirty = true;
                }
                if (ImGui::SliderFloat("Tile Scale", &mesh.TileScale, 0.2f, 32.0f, "%.1fx")) m_IsDirty = true;
                if (ImGui::ColorEdit4("Color 1", glm::value_ptr(mesh.Color1))) m_IsDirty = true;
                if (ImGui::ColorEdit4("Color 2", glm::value_ptr(mesh.Color2))) m_IsDirty = true;
            }
        }

        // 3. CollisionShape3D
        if (ImGui::CollapsingHeader("Collision Shape 3D", ImGuiTreeNodeFlags_DefaultOpen)) {
            bool hasCol = ent.HasComponent<CollisionShape3D>();
            if (ImGui::Checkbox("Enable Collider", &hasCol)) {
                if (hasCol) ent.AddComponent<CollisionShape3D>();
                else ent.RemoveComponent<CollisionShape3D>();
                m_IsDirty = true;
            }
            if (ent.HasComponent<CollisionShape3D>()) {
                auto& col = ent.GetComponent<CollisionShape3D>();
                const char* shapeTypes[] = { "Box", "Sphere", "Cylinder", "Cone", "Plane", "Mesh" };
                int currentShape = (int)col.ShapeType;
                if (ImGui::Combo("Shape Type", &currentShape, shapeTypes, 6)) {
                    col.ShapeType = (CollisionShapeType)currentShape;
                    m_IsDirty = true;
                }
                if (col.ShapeType == CollisionShapeType::Box || col.ShapeType == CollisionShapeType::Plane) {
                    glm::vec3 he = col.HalfExtent;
                    DrawVec3("Half Extent", he, 0.5f);
                    if (he != col.HalfExtent) { col.HalfExtent = he; m_IsDirty = true; }
                } else if (col.ShapeType == CollisionShapeType::Sphere) {
                    if (ImGui::SliderFloat("Radius", &col.Radius, 0.05f, 10.0f)) m_IsDirty = true;
                } else if (col.ShapeType == CollisionShapeType::Cylinder || col.ShapeType == CollisionShapeType::Cone) {
                    if (ImGui::SliderFloat("Half Height", &col.HalfHeight, 0.05f, 10.0f)) m_IsDirty = true;
                    if (ImGui::SliderFloat("Radius", &col.Radius, 0.05f, 10.0f)) m_IsDirty = true;
                }
                glm::vec3 off = col.Offset;
                DrawVec3("Collider Offset", off, 0.0f);
                if (off != col.Offset) { col.Offset = off; m_IsDirty = true; }
                if (ImGui::SliderFloat("Friction", &col.Friction, 0.0f, 1.0f)) m_IsDirty = true;
                if (ImGui::SliderFloat("Restitution", &col.Restitution, 0.0f, 1.0f)) m_IsDirty = true;
                if (ImGui::Checkbox("Is Trigger", &col.IsTrigger)) m_IsDirty = true;
            }
        }

        // 4. RigidBody3D
        if (ImGui::CollapsingHeader("Rigid Body 3D", ImGuiTreeNodeFlags_DefaultOpen)) {
            bool hasRb = ent.HasComponent<RigidBody3D>();
            if (ImGui::Checkbox("Enable Rigid Body", &hasRb)) {
                if (hasRb) ent.AddComponent<RigidBody3D>();
                else ent.RemoveComponent<RigidBody3D>();
                m_IsDirty = true;
            }
            if (ent.HasComponent<RigidBody3D>()) {
                auto& rb = ent.GetComponent<RigidBody3D>();
                const char* motions[] = { "Static", "Kinematic", "Dynamic" };
                int curMotion = (int)rb.MotionType;
                if (ImGui::Combo("Motion Type", &curMotion, motions, 3)) {
                    rb.MotionType = (BodyMotionType)curMotion;
                    rb.IsDynamic = (rb.MotionType == BodyMotionType::Dynamic);
                    m_IsDirty = true;
                }
                if (rb.MotionType == BodyMotionType::Dynamic) {
                    if (ImGui::DragFloat("Mass (kg)", &rb.Mass, 1.0f, 0.1f, 50000.0f)) m_IsDirty = true;
                    if (ImGui::SliderFloat("Linear Damping", &rb.LinearDamping, 0.0f, 1.0f)) m_IsDirty = true;
                    if (ImGui::SliderFloat("Angular Damping", &rb.AngularDamping, 0.0f, 1.0f)) m_IsDirty = true;
                    if (ImGui::SliderFloat("Gravity Factor", &rb.GravityFactor, 0.0f, 5.0f)) m_IsDirty = true;
                }
            }
        }
    }

    void AssemblyEditorPanel::OnImGuiRender(bool* p_open) {
        if (p_open) {
            m_IsOpen = *p_open;
        }
        if (!m_IsOpen) return;

        ImGui::SetNextWindowSize(ImVec2(1050.0f, 650.0f), ImGuiCond_FirstUseEver);
        std::string winTitle = "Prefab Editor: " + (m_HasAssembly ? m_PrefabData.Name : "No Prefab") +
                               (m_IsDirty ? " *###AssemblyEditor" : "###AssemblyEditor");

        if (ImGui::Begin(winTitle.c_str(), &m_IsOpen, ImGuiWindowFlags_MenuBar)) {
            // Check Ctrl+S inside window
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
                ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S)) {
                SaveAssembly();
            }

            // Top Menu Bar
            if (ImGui::BeginMenuBar()) {
                if (ImGui::BeginMenu("File")) {
                    if (ImGui::MenuItem("Save Prefab", "Ctrl+S", false, m_HasAssembly)) {
                        SaveAssembly();
                    }
                    if (ImGui::MenuItem("Add to Scene", nullptr, false, m_HasAssembly && m_Scene != nullptr)) {
                        InstantiateIntoScene();
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Close")) {
                        m_IsOpen = false;
                    }
                    ImGui::EndMenu();
                }

                if (ImGui::BeginMenu("View")) {
                    if (ImGui::MenuItem("Show Pedestal Grid", nullptr, &m_ShowPedestal)) {
                        SyncPreviewScene();
                    }
                    ImGui::MenuItem("Wireframe Mode", nullptr, &m_WireframeMode);
                    ImGui::MenuItem("Turntable Auto-Orbit", nullptr, &m_TurntableActive);
                    ImGui::EndMenu();
                }

                ImGui::EndMenuBar();
            }

            // Status bar notification
            if (m_StatusTimer > 0.0f) {
                m_StatusTimer -= 1.0f / 60.0f;
                ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.45f, 1.0f), "%s", m_StatusMessage.c_str());
                ImGui::Separator();
            }

            // Layout 3 Columns: [Hierarchy Tree | 3D Viewport | Inspector]
            float totalWidth = ImGui::GetContentRegionAvail().x;
            float totalHeight = ImGui::GetContentRegionAvail().y - 38.0f; // leave room for action bar

            float hierarchyWidth = 220.0f;
            float inspectorWidth = 340.0f;
            float viewportWidth = std::max(totalWidth - hierarchyWidth - inspectorWidth - 24.0f, 200.0f);

            // Left Pane: Hierarchy
            ImGui::BeginChild("AsmHierarchyPane", ImVec2(hierarchyWidth, totalHeight), true);
            ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "Prefab Hierarchy");
            ImGui::Separator();
            if (m_HasAssembly) {
                DrawNodeHierarchy(m_PrefabData.RootNode, static_cast<std::uint64_t>(m_PrefabData.RootNode.NodeUUID), m_SelectedNodeIndex, m_SelectedNode);
            } else {
                ImGui::TextDisabled("No Assembly loaded.");
            }
            ImGui::EndChild();

            ImGui::SameLine();

            // Center Pane: 3D Viewport
            ImGui::BeginChild("AsmViewportPane", ImVec2(viewportWidth, totalHeight), true);
            {
                ImVec2 viewSize = ImGui::GetContentRegionAvail();
                RenderPreview(viewSize.x, viewSize.y);

                bool imageDrawn = false;
                if (RHI::RHIDevice::Get().IsNativeReady() && m_RHIViewport.GetImTextureID()) {
                    ImGui::Image((ImTextureID)m_RHIViewport.GetImTextureID(), viewSize);
                    imageDrawn = true;
                }
                if (!imageDrawn && m_Framebuffer) {
                    ImTextureID texID = (ImTextureID)(intptr_t)m_Framebuffer->GetColorAttachmentRendererID();
                    if(m_DeferredRelease)m_DeferredRelease([owner=m_Framebuffer]{});
                    ImGui::Image(texID, viewSize, ImVec2(0, 1), ImVec2(1, 0));
                    imageDrawn = true;
                }

                if (!imageDrawn) {
                    ImVec2 p0 = ImGui::GetCursorScreenPos();
                    ImVec2 p1 = ImVec2(p0.x + viewSize.x, p0.y + viewSize.y);
                    ImDrawList* drawList = ImGui::GetWindowDrawList();
                    drawList->AddRectFilled(p0, p1, IM_COL32(20, 22, 26, 255));
                    drawList->AddRect(p0, p1, IM_COL32(40, 44, 52, 255));
                    const char* txt = "Assembly preview requires an active render backend";
                    ImVec2 txtSize = ImGui::CalcTextSize(txt);
                    ImVec2 txtPos = ImVec2(p0.x + (viewSize.x - txtSize.x) * 0.5f, p0.y + (viewSize.y - txtSize.y) * 0.5f);
                    drawList->AddText(txtPos, IM_COL32(130, 135, 145, 255), txt);
                    ImGui::Dummy(viewSize);
                }

                // Show diagnostic warning banner if feature not supported (e.g. Wireframe on RHI)
                if (!m_DiagnosticMessage.empty()) {
                    ImVec2 badgePos = ImGui::GetItemRectMin();
                    badgePos.x += 10.0f;
                    badgePos.y += 10.0f;
                    ImGui::GetWindowDrawList()->AddRectFilled(badgePos, ImVec2(badgePos.x + 360.0f, badgePos.y + 24.0f), IM_COL32(30, 30, 35, 220), 4.0f);
                    ImGui::GetWindowDrawList()->AddText(ImVec2(badgePos.x + 8.0f, badgePos.y + 4.0f), IM_COL32(255, 190, 60, 255), m_DiagnosticMessage.c_str());
                }

                m_IsViewportHovered = ImGui::IsItemHovered();
                if (m_IsViewportHovered) {
                    ImGuiIO& io = ImGui::GetIO();
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
                        m_Yaw += io.MouseDelta.x * 0.45f;
                        m_Pitch -= io.MouseDelta.y * 0.45f;
                        m_Pitch = std::clamp(m_Pitch, -89.0f, 89.0f);
                    }
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
                        m_PanOffset.x -= io.MouseDelta.x * 0.005f * m_Zoom;
                        m_PanOffset.y += io.MouseDelta.y * 0.005f * m_Zoom;
                    }
                    if (io.MouseWheel != 0.0f) {
                        m_Zoom *= (io.MouseWheel > 0 ? 0.88f : 1.14f);
                        m_Zoom = std::clamp(m_Zoom, 0.1f, 10.0f);
                    }
                }
            }
            ImGui::EndChild();

            ImGui::SameLine();

            // Right Pane: Inspector
            ImGui::BeginChild("AsmInspectorPane", ImVec2(inspectorWidth, totalHeight), true);
            ImGui::TextColored(ImVec4(0.9f, 0.7f, 0.2f, 1.0f), "Part Inspector");
            ImGui::Separator();
            if (m_HasAssembly) {
                DrawNodeInspector(m_SelectedNode);
                const auto found = m_NodeIndexToEntityID.find(m_SelectedNodeIndex);
                if (m_PreviewScene && found != m_NodeIndexToEntityID.end()) {
                    Entity selected{static_cast<entt::entity>(found->second), m_PreviewScene.get()};
                    if (selected && m_ComponentDrawer && m_ComponentDrawer(selected)) m_IsDirty = true;
                    if (selected && m_AddComponentDrawer) {
                        if (ImGui::Button("Add plugin component")) ImGui::OpenPopup("AssemblyPluginComponents");
                        if (ImGui::BeginPopup("AssemblyPluginComponents")) {
                            if (m_AddComponentDrawer(selected)) m_IsDirty = true;
                            ImGui::EndPopup();
                        }
                    }
                }
            } else {
                ImGui::TextDisabled("Select an entity.");
            }
            ImGui::EndChild();

            // Bottom Action Bar
            ImGui::Spacing();
            if (ImGui::Button("Save Prefab", ImVec2(140.0f, 28.0f))) {
                SaveAssembly();
            }
            ImGui::SameLine();
            if (ImGui::Button("Add to Scene", ImVec2(140.0f, 28.0f))) {
                InstantiateIntoScene();
            }
            ImGui::SameLine();
            ImGui::TextDisabled("Location: %s", PathToUtf8(m_CurrentAssetPath).c_str());
        }
        ImGui::End();

        if (p_open) {
            *p_open = m_IsOpen;
        }
    }

}
