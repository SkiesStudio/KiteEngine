#include <Kite/PrefabStudioPanel.hpp>

#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationSceneBinding.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderBridge.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/Window.hpp>

#include <imgui.h>
#include <imgui_internal.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <functional>
#include <sstream>
#include <unordered_set>

namespace Kite {

    namespace {

        PrefabNode* FindNodeByUUID(PrefabNode& root, u64 targetUUID) {
            if (static_cast<u64>(root.NodeUUID) == targetUUID) return &root;
            for (auto& ch : root.Children) {
                if (auto* found = FindNodeByUUID(ch, targetUUID)) return found;
            }
            return nullptr;
        }

        const PrefabNode* FindNodeByUUIDConst(const PrefabNode& root, u64 targetUUID) {
            if (static_cast<u64>(root.NodeUUID) == targetUUID) return &root;
            for (const auto& ch : root.Children) {
                if (const auto* found = FindNodeByUUIDConst(ch, targetUUID)) return found;
            }
            return nullptr;
        }

        bool RemoveChildNodeByUUID(PrefabNode& current, u64 targetUUID) {
            for (auto it = current.Children.begin(); it != current.Children.end(); ++it) {
                if (static_cast<u64>(it->NodeUUID) == targetUUID) {
                    current.Children.erase(it);
                    return true;
                }
                if (RemoveChildNodeByUUID(*it, targetUUID)) return true;
            }
            return false;
        }

        void CollectNodesByUUID(const PrefabNode& node, std::unordered_map<u64, const PrefabNode*>& outMap) {
            outMap.emplace(static_cast<u64>(node.NodeUUID), &node);
            for (const auto& ch : node.Children) {
                CollectNodesByUUID(ch, outMap);
            }
        }

        bool EraseFromAddedSubtree(std::vector<PrefabNode>& addedRoots, u64 targetUUID) {
            for (auto it = addedRoots.begin(); it != addedRoots.end(); ++it) {
                if (static_cast<u64>(it->NodeUUID) == targetUUID) {
                    addedRoots.erase(it);
                    return true;
                }
                if (RemoveChildNodeByUUID(*it, targetUUID)) return true;
            }
            return false;
        }

        void ReconcileNodeOrder(PrefabNode& existing, const PrefabNode& fresh) {
            existing.Tag = fresh.Tag;
            existing.Transform = fresh.Transform;
            existing.InheritTransform = fresh.InheritTransform;
            existing.InheritScale = fresh.InheritScale;
            if (!existing.IsNestedPrefabMount()) {
                existing.Components = fresh.Components;
                existing.PassiveSections = fresh.PassiveSections;
            } else {
                // Nested mounts preserve outer transform/tag while keeping mounted base children out of parent file.
                if (const auto it = fresh.Components.find("TagComponent"); it != fresh.Components.end()) {
                    existing.Components["TagComponent"] = it->second;
                }
                if (const auto it = fresh.Components.find("TransformComponent"); it != fresh.Components.end()) {
                    existing.Components["TransformComponent"] = it->second;
                }
                return;
            }

            std::unordered_map<u64, const PrefabNode*> freshChildrenByUUID;
            freshChildrenByUUID.reserve(fresh.Children.size());
            for (const auto& fc : fresh.Children) {
                freshChildrenByUUID.emplace(static_cast<u64>(fc.NodeUUID), &fc);
            }

            std::vector<PrefabNode> reconciledChildren;
            reconciledChildren.reserve(fresh.Children.size());
            std::unordered_set<u64> keptUUIDs;
            keptUUIDs.reserve(fresh.Children.size());

            for (auto& ec : existing.Children) {
                const u64 cid = static_cast<u64>(ec.NodeUUID);
                const auto it = freshChildrenByUUID.find(cid);
                if (it != freshChildrenByUUID.end()) {
                    ReconcileNodeOrder(ec, *it->second);
                    keptUUIDs.insert(cid);
                    reconciledChildren.push_back(std::move(ec));
                }
            }
            for (const auto& fc : fresh.Children) {
                const u64 cid = static_cast<u64>(fc.NodeUUID);
                if (keptUUIDs.insert(cid).second) {
                    reconciledChildren.push_back(fc);
                }
            }
            existing.Children = std::move(reconciledChildren);
        }

        void DrawVec3Row(const char* label, glm::vec3& values) {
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

    } // namespace

    void PrefabStudioPanel::InitRHI(ImGuiLayer* layer) {
        m_ImGuiLayer = layer;
        m_DeferredRelease = layer ? layer->GetDeferredReleaser() : GuiDeferredReleaser{};
        if (RHI::RHIDevice::Get().IsNativeReady() && layer) {
            m_RHIViewport.Init(layer, m_ViewportWidth, m_ViewportHeight, RHI::RHITextureFormat::RGBA8_UNORM, true);
        }
    }

    PrefabStudioPanel::PrefabStudioPanel() {
        m_PreviewScene = std::make_unique<Scene>();
        SyncPreviewScene();
    }

    void PrefabStudioPanel::SetSceneContext(Scene* scene, PhysicsScene* physicsScene, const SceneSerializerContext* serializerContext) {
        m_Scene = scene;
        m_PhysicsScene = physicsScene;
        m_SerializerContext = serializerContext;
        SyncPreviewScene();
    }

    void PrefabStudioPanel::RelocateCleanDocument(const std::filesystem::path& path) {
        if (!m_IsDirty) {
            m_CurrentAssetPath = path;
            m_PrefabData.SourcePath = path;
            if (m_HasPrefab) {
                RefreshComposition(true);
            }
        }
    }

    std::filesystem::path PrefabStudioPanel::ResolveImmediateBasePath() const {
        if (m_ComposedResult.InheritanceChainPaths.size() >= 2) {
            return m_ComposedResult.InheritanceChainPaths[m_ComposedResult.InheritanceChainPaths.size() - 2];
        }
        if (static_cast<u64>(m_PrefabData.BasePrefabUUID) != 0) {
            const auto byID = AssetManager::GetAssetPath(m_PrefabData.BasePrefabUUID);
            if (!byID.empty() && FileSystem::Exists(byID)) return byID;
        }
        if (!m_PrefabData.BasePrefabRef.empty()) {
            const auto raw = PathFromUtf8(m_PrefabData.BasePrefabRef);
            if (!m_CurrentAssetPath.empty() && !raw.is_absolute()) {
                const auto ownerRel = (m_CurrentAssetPath.parent_path() / raw).lexically_normal();
                if (FileSystem::Exists(ownerRel)) return ownerRel;
            }
            const auto assetRel = FileSystem::ResolveAssetPath(raw);
            if (FileSystem::Exists(assetRel)) return assetRel;
            if (FileSystem::Exists(raw)) return raw;
        }
        return {};
    }

    bool PrefabStudioPanel::RefreshComposition(bool refreshParentBase) {
        if (!m_HasPrefab) return false;
        ComposedPrefabResult nextComposed;
        if (!PrefabComposer::ComposeDocument(m_PrefabData, nextComposed)) {
            m_DiagnosticMessage = nextComposed.ErrorMessage;
            return false;
        }
        m_ComposedResult = std::move(nextComposed);

        if (refreshParentBase) {
            m_ParentBaseResult = ComposedPrefabResult{};
            if (m_PrefabData.IsVariant()) {
                const auto basePath = ResolveImmediateBasePath();
                if (basePath.empty() || !PrefabComposer::ComposeFromFile(basePath, m_ParentBaseResult)) {
                    m_DiagnosticMessage = !m_ParentBaseResult.ErrorMessage.empty()
                        ? m_ParentBaseResult.ErrorMessage
                        : "Could not compose immediate base prefab";
                    return false;
                }
            }
        }
        m_DiagnosticMessage.clear();
        return true;
    }

    bool PrefabStudioPanel::SetPrefab(const std::filesystem::path& filepath) {
        std::string loadError;
        PrefabDocument candidate = PrefabSerializer::LoadPrefabDocument(filepath, &loadError);
        if (!candidate.IsValid) {
            m_StatusMessage = "Could not open Prefab: " + (loadError.empty() ? PathToUtf8(filepath) : loadError);
            return false;
        }

        ComposedPrefabResult candidateComposed;
        if (!PrefabComposer::ComposeDocument(candidate, candidateComposed)) {
            m_StatusMessage = "Failed composing Prefab: " + candidateComposed.ErrorMessage;
            return false;
        }

        ComposedPrefabResult parentComposed;
        if (candidate.IsVariant()) {
            std::filesystem::path basePath;
            if (candidateComposed.InheritanceChainPaths.size() >= 2) {
                basePath = candidateComposed.InheritanceChainPaths[candidateComposed.InheritanceChainPaths.size() - 2];
            } else if (static_cast<u64>(candidate.BasePrefabUUID) != 0) {
                basePath = AssetManager::GetAssetPath(candidate.BasePrefabUUID);
            }
            if (basePath.empty() && !candidate.BasePrefabRef.empty()) {
                basePath = FileSystem::ResolveAssetPath(PathFromUtf8(candidate.BasePrefabRef));
            }
            if (basePath.empty() || !PrefabComposer::ComposeFromFile(basePath, parentComposed)) {
                m_StatusMessage = "Failed loading immediate base prefab";
                return false;
            }
        }

        m_CurrentAssetPath = filepath;
        m_PrefabData = std::move(candidate);
        m_ComposedResult = std::move(candidateComposed);
        m_ParentBaseResult = std::move(parentComposed);
        m_NodeUUIDToEntityID.clear();
        m_HasPrefab = true;
        m_IsOpen = true;
        m_IsDirty = false;
        m_SelectedNodeUUID = static_cast<u64>(m_ComposedResult.ComposedDocument.RootNode.NodeUUID);
        m_SelectedNode = &m_ComposedResult.ComposedDocument.RootNode;

        m_Pitch = 22.0f;
        m_Yaw = 40.0f;
        m_Zoom = 1.0f;
        m_PanOffset = glm::vec3(0.0f);

        SyncPreviewScene();
        return true;
    }

    bool PrefabStudioPanel::CapturePreviewData() {
        if (!m_PreviewScene || !m_HasPrefab || m_NodeUUIDToEntityID.empty()) return true;

        const u64 composedRootUUID = static_cast<u64>(m_ComposedResult.ComposedDocument.RootNode.NodeUUID);
        const auto rootIt = m_NodeUUIDToEntityID.find(composedRootUUID);
        if (rootIt == m_NodeUUIDToEntityID.end()) return false;

        Entity rootEntity{ static_cast<entt::entity>(rootIt->second), m_PreviewScene.get() };
        if (!rootEntity) return false;

        PrefabDocument captured = PrefabSerializer::CaptureFromEntity(rootEntity, nullptr, m_SerializerContext);
        if (!captured.IsValid) return false;

        if (!m_PrefabData.IsVariant()) {
            ReconcileNodeOrder(m_PrefabData.RootNode, captured.RootNode);
            m_PrefabData.IsValid = true;
            RefreshComposition(false);
        } else {
            if (!m_ParentBaseResult.IsOk()) {
                if (!RefreshComposition(true)) return false;
            }

            const PrefabNode& baseRoot = m_ParentBaseResult.ComposedDocument.RootNode;
            std::unordered_map<u64, const PrefabNode*> baseByUUID;
            CollectNodesByUUID(baseRoot, baseByUUID);

            std::unordered_map<u64, const PrefabNode*> capturedByUUID;
            CollectNodesByUUID(captured.RootNode, capturedByUUID);

            // 1. Rebuild AddedNodes (top-level subtrees added relative to immediate parent base).
            std::vector<PrefabNode> nextAdded;
            std::function<void(const PrefabNode&)> collectAddedSubtrees = [&](const PrefabNode& node) {
                const u64 nid = static_cast<u64>(node.NodeUUID);
                if (!baseByUUID.contains(nid)) {
                    nextAdded.push_back(node);
                    return;
                }
                for (const auto& ch : node.Children) {
                    collectAddedSubtrees(ch);
                }
            };
            collectAddedSubtrees(captured.RootNode);
            m_PrefabData.AddedNodes = std::move(nextAdded);

            // 2. Rebuild RemovedNodeUUIDs (minimal non-root base subtrees removed).
            std::vector<UUID> nextRemoved;
            std::function<void(const PrefabNode&)> collectRemoved = [&](const PrefabNode& baseNode) {
                if (&baseNode != &baseRoot && !capturedByUUID.contains(static_cast<u64>(baseNode.NodeUUID))) {
                    nextRemoved.push_back(baseNode.NodeUUID);
                    return;
                }
                for (const auto& ch : baseNode.Children) {
                    collectRemoved(ch);
                }
            };
            collectRemoved(baseRoot);
            m_PrefabData.RemovedNodeUUIDs = std::move(nextRemoved);

            // 3. Rebuild ComponentOverrides & PropertyOverrides on shared base nodes.
            std::vector<PrefabComponentOverride> nextCompOvs;
            std::vector<PrefabPropertyOverride> nextPropOvs;
            for (const auto& [nodeID, capNode] : capturedByUUID) {
                const auto baseIt = baseByUUID.find(nodeID);
                if (baseIt == baseByUUID.end()) continue;
                const PrefabNode* baseNode = baseIt->second;

                for (const auto& [compName, baseTree] : baseNode->Components) {
                    (void)baseTree;
                    if (!capNode->Components.contains(compName)) {
                        PrefabComponentOverride co;
                        co.TargetNodeUUID = capNode->NodeUUID;
                        co.ComponentName = compName;
                        co.Added = false;
                        nextCompOvs.push_back(std::move(co));
                    }
                }
                for (const auto& [compName, capTree] : capNode->Components) {
                    const auto baseCompIt = baseNode->Components.find(compName);
                    if (baseCompIt == baseNode->Components.end()) {
                        PrefabComponentOverride co;
                        co.TargetNodeUUID = capNode->NodeUUID;
                        co.ComponentName = compName;
                        co.Added = true;
                        co.InitialValues = capTree;
                        nextCompOvs.push_back(std::move(co));
                    } else {
                        std::vector<PropertyOverrideOp> ops;
                        SceneComponentCodec::DiffComponentTree(baseCompIt->second, capTree, ops);
                        for (auto& op : ops) {
                            nextPropOvs.push_back(PrefabPropertyOverride{
                                capNode->NodeUUID,
                                compName,
                                std::move(op.PropertyPath),
                                std::move(op.Value),
                                op.Remove
                            });
                        }
                    }
                }
            }
            m_PrefabData.ComponentOverrides = std::move(nextCompOvs);
            m_PrefabData.PropertyOverrides = std::move(nextPropOvs);
            m_PrefabData.RootNode = PrefabNode{};
            m_PrefabData.IsValid = true;
            RefreshComposition(false);
        }

        m_SelectedNode = FindNodeByUUID(m_ComposedResult.ComposedDocument.RootNode, m_SelectedNodeUUID);
        if (!m_SelectedNode) {
            m_SelectedNode = &m_ComposedResult.ComposedDocument.RootNode;
            m_SelectedNodeUUID = static_cast<u64>(m_SelectedNode->NodeUUID);
        }
        return true;
    }

    bool PrefabStudioPanel::SaveDocument() { return SavePrefab(); }

    void PrefabStudioPanel::DiscardChanges() {
        if (!m_CurrentAssetPath.empty()) {
            SetPrefab(m_CurrentAssetPath);
        }
    }

    void PrefabStudioPanel::ShutdownPreview() {
        m_ComponentDrawer = {};
        m_AddComponentDrawer = {};
        if (m_PreviewScene) m_PreviewScene->Clear();
        m_PreviewScene.reset();
        m_NodeUUIDToEntityID.clear();
        m_SelectedNode = nullptr;
    }

    bool PrefabStudioPanel::SavePrefab() {
        if (!m_HasPrefab || m_CurrentAssetPath.empty()) return false;
        if (!CapturePreviewData()) {
            m_StatusMessage = "Could not capture edits in Prefab preview.";
            return false;
        }

        std::string saveError;
        if (PrefabSerializer::SavePrefabDocument(m_CurrentAssetPath, m_PrefabData, &saveError)) {
            if (!AssetManager::GetAssetDirectory().empty()) {
                AssetManager::GetOrCreateMetadata(m_CurrentAssetPath);
            }
            uint64_t embeddedID = 0;
            FileSystem::ReadFileIdentity(m_CurrentAssetPath, embeddedID, nullptr);
            if (embeddedID != 0) m_PrefabData.AssetUUID = UUID(embeddedID);
            RefreshComposition(false);
            m_IsDirty = false;
            m_StatusMessage = "Saved Prefab successfully!";
            m_StatusTimer = 3.5f;
            KITE_INFO("Prefab Studio: Saved '{0}'", PathToUtf8(m_CurrentAssetPath.filename()));
            return true;
        }
        m_StatusMessage = "Could not save Prefab: " + saveError;
        return false;
    }

    void PrefabStudioPanel::InstantiateIntoScene() {
        if (!m_HasPrefab || !m_Scene || m_CurrentAssetPath.empty()) return;
        if (m_IsDirty && !SavePrefab()) return;

        m_Scene->InstantiatePrefab(m_CurrentAssetPath, m_PhysicsScene, glm::vec3(0.0f), m_SerializerContext);
        m_StatusMessage = "Added Prefab instance into active Scene!";
        m_StatusTimer = 3.5f;
    }

    bool PrefabStudioPanel::CreateNewPrefab(const std::filesystem::path& outputPath,
                                            const std::string& prefabName,
                                            std::string* outError) {
        if (!PrefabSerializer::CreateEmptyPrefab(outputPath, prefabName, outError)) {
            return false;
        }
        if (!AssetManager::GetAssetDirectory().empty()) {
            AssetManager::GetOrCreateMetadata(outputPath);
        }
        return SetPrefab(outputPath);
    }

    bool PrefabStudioPanel::CreateVariantFromCurrent(const std::filesystem::path& outputPath,
                                                     const std::string& variantName,
                                                     std::string* outError) {
        if (!m_HasPrefab || m_CurrentAssetPath.empty()) {
            if (outError) *outError = "No active prefab open in Prefab Studio";
            return false;
        }
        if (m_IsDirty && !SavePrefab()) {
            if (outError) *outError = "Failed saving current prefab before creating variant";
            return false;
        }

        PrefabDocument variantDoc = PrefabComposer::CreateVariantDocument(m_CurrentAssetPath, variantName, outError);
        if (!variantDoc.IsValid) return false;
        if (!PrefabSerializer::SavePrefabDocument(outputPath, variantDoc, outError)) return false;

        if (!AssetManager::GetAssetDirectory().empty()) {
            AssetManager::GetOrCreateMetadata(outputPath);
        }
        return SetPrefab(outputPath);
    }

    UUID PrefabStudioPanel::AddChildNode(UUID parentNodeUUID, const std::string& tag) {
        if (!m_HasPrefab) return UUID(0);
        if (!CapturePreviewData()) return UUID(0);

        PrefabNode* composedParent = FindNodeByUUID(m_ComposedResult.ComposedDocument.RootNode, static_cast<u64>(parentNodeUUID));
        if (!composedParent) return UUID(0);

        PrefabNode newChild;
        newChild.NodeUUID = UUID();
        newChild.ParentUUID = parentNodeUUID;
        newChild.Tag = tag.empty() ? ("Part_" + std::to_string(composedParent->Children.size() + 1)) : tag;

        ComponentPropertyTree meshTree;
        meshTree.ComponentName = "MeshInstance3D";
        meshTree.Properties["AssetPath"] = PropertyValue::FromString("builtin://cube");
        newChild.SetComponentTree(std::move(meshTree));

        ComponentPropertyTree colTree;
        colTree.ComponentName = "CollisionShape3D";
        newChild.SetComponentTree(std::move(colTree));

        const UUID createdID = newChild.NodeUUID;

        if (!m_PrefabData.IsVariant()) {
            PrefabNode* targetParent = FindNodeByUUID(m_PrefabData.RootNode, static_cast<u64>(parentNodeUUID));
            if (!targetParent) return UUID(0);
            targetParent->Children.push_back(std::move(newChild));
        } else {
            // Attach under an existing AddedNode subtree if parent is an added node; otherwise add a new AddedNode entry.
            bool attachedUnderAdded = false;
            for (auto& addedRoot : m_PrefabData.AddedNodes) {
                if (PrefabNode* addedParent = FindNodeByUUID(addedRoot, static_cast<u64>(parentNodeUUID))) {
                    addedParent->Children.push_back(newChild);
                    attachedUnderAdded = true;
                    break;
                }
            }
            if (!attachedUnderAdded) {
                m_PrefabData.AddedNodes.push_back(newChild);
            }
        }

        if (!RefreshComposition(false)) return UUID(0);
        m_IsDirty = true;
        m_NodeUUIDToEntityID.clear();
        m_SelectedNodeUUID = static_cast<u64>(createdID);
        SyncPreviewScene();
        return createdID;
    }

    bool PrefabStudioPanel::DeleteNode(UUID nodeUUID) {
        if (!m_HasPrefab) return false;
        if (!CapturePreviewData()) return false;

        if (nodeUUID == m_ComposedResult.ComposedDocument.RootNode.NodeUUID) {
            return false;
        }

        if (!m_PrefabData.IsVariant()) {
            if (!RemoveChildNodeByUUID(m_PrefabData.RootNode, static_cast<u64>(nodeUUID))) {
                return false;
            }
        } else {
            if (!EraseFromAddedSubtree(m_PrefabData.AddedNodes, static_cast<u64>(nodeUUID))) {
                if (std::find(m_PrefabData.RemovedNodeUUIDs.begin(), m_PrefabData.RemovedNodeUUIDs.end(), nodeUUID) ==
                    m_PrefabData.RemovedNodeUUIDs.end()) {
                    m_PrefabData.RemovedNodeUUIDs.push_back(nodeUUID);
                }
            }
        }

        if (!RefreshComposition(false)) return false;
        m_IsDirty = true;
        m_NodeUUIDToEntityID.clear();
        if (m_SelectedNodeUUID == static_cast<u64>(nodeUUID)) {
            m_SelectedNodeUUID = static_cast<u64>(m_ComposedResult.ComposedDocument.RootNode.NodeUUID);
        }
        SyncPreviewScene();
        return true;
    }

    bool PrefabStudioPanel::AttachNestedPrefabMount(UUID parentNodeUUID,
                                                    const std::filesystem::path& nestedPrefabPath,
                                                    const std::string& mountTag,
                                                    std::string* outError) {
        if (!m_HasPrefab) {
            if (outError) *outError = "No active prefab opened";
            return false;
        }
        if (!CapturePreviewData()) {
            if (outError) *outError = "Failed capturing current preview edits";
            return false;
        }

        const PrefabDocument nestedDoc = PrefabSerializer::LoadPrefabDocument(nestedPrefabPath, outError);
        if (!nestedDoc.IsValid) return false;

        const PrefabDocument docBackup = m_PrefabData;

        PrefabNode mountNode;
        mountNode.NodeUUID = UUID();
        mountNode.ParentUUID = parentNodeUUID;
        mountNode.Tag = mountTag.empty() ? nestedDoc.Name : mountTag;
        mountNode.NestedPrefabUUID = nestedDoc.AssetUUID;
        if (!AssetManager::GetAssetDirectory().empty() &&
            FileSystem::MakeAssetReference(nestedPrefabPath, mountNode.NestedPrefabRef)) {
        } else {
            mountNode.NestedPrefabRef = PathToUtf8(nestedPrefabPath);
        }

        if (!m_PrefabData.IsVariant()) {
            PrefabNode* parent = FindNodeByUUID(m_PrefabData.RootNode, static_cast<u64>(parentNodeUUID));
            if (!parent) {
                if (outError) *outError = "Parent node not found in prefab";
                return false;
            }
            parent->Children.push_back(mountNode);
        } else {
            bool attachedUnderAdded = false;
            for (auto& addedRoot : m_PrefabData.AddedNodes) {
                if (PrefabNode* addedParent = FindNodeByUUID(addedRoot, static_cast<u64>(parentNodeUUID))) {
                    addedParent->Children.push_back(mountNode);
                    attachedUnderAdded = true;
                    break;
                }
            }
            if (!attachedUnderAdded) {
                m_PrefabData.AddedNodes.push_back(mountNode);
            }
        }

        ComposedPrefabResult testCompose;
        if (!PrefabComposer::ComposeDocument(m_PrefabData, testCompose)) {
            if (outError) *outError = testCompose.ErrorMessage;
            m_PrefabData = std::move(docBackup);
            RefreshComposition(false);
            return false;
        }

        m_ComposedResult = std::move(testCompose);
        m_IsDirty = true;
        m_NodeUUIDToEntityID.clear();
        m_SelectedNodeUUID = static_cast<u64>(mountNode.NodeUUID);
        SyncPreviewScene();
        return true;
    }

    bool PrefabStudioPanel::RevertPropertyOverride(UUID targetNodeUUID,
                                                   std::string_view componentName,
                                                   std::string_view propertyPath) {
        if (!m_HasPrefab || !m_PrefabData.IsVariant()) return false;
        if (!CapturePreviewData()) return false;

        const auto prevSize = m_PrefabData.PropertyOverrides.size();
        m_PrefabData.PropertyOverrides.erase(
            std::remove_if(m_PrefabData.PropertyOverrides.begin(), m_PrefabData.PropertyOverrides.end(), [&](const auto& po) {
                return po.TargetNodeUUID == targetNodeUUID &&
                       po.ComponentName == componentName &&
                       po.PropertyPath == propertyPath;
            }),
            m_PrefabData.PropertyOverrides.end());
        if (m_PrefabData.PropertyOverrides.size() == prevSize) return false;

        if (!RefreshComposition(false)) return false;
        m_IsDirty = true;
        m_PreviewScene.reset();
        m_NodeUUIDToEntityID.clear();
        SyncPreviewScene();
        return true;
    }

    bool PrefabStudioPanel::RevertComponentOverride(UUID targetNodeUUID, std::string_view componentName) {
        if (!m_HasPrefab || !m_PrefabData.IsVariant()) return false;
        if (!CapturePreviewData()) return false;

        bool changed = false;
        const auto coPrev = m_PrefabData.ComponentOverrides.size();
        m_PrefabData.ComponentOverrides.erase(
            std::remove_if(m_PrefabData.ComponentOverrides.begin(), m_PrefabData.ComponentOverrides.end(), [&](const auto& co) {
                return co.TargetNodeUUID == targetNodeUUID && co.ComponentName == componentName;
            }),
            m_PrefabData.ComponentOverrides.end());
        changed |= (m_PrefabData.ComponentOverrides.size() != coPrev);

        const auto poPrev = m_PrefabData.PropertyOverrides.size();
        m_PrefabData.PropertyOverrides.erase(
            std::remove_if(m_PrefabData.PropertyOverrides.begin(), m_PrefabData.PropertyOverrides.end(), [&](const auto& po) {
                return po.TargetNodeUUID == targetNodeUUID && po.ComponentName == componentName;
            }),
            m_PrefabData.PropertyOverrides.end());
        changed |= (m_PrefabData.PropertyOverrides.size() != poPrev);

        if (!changed || !RefreshComposition(false)) return false;
        m_IsDirty = true;
        m_PreviewScene.reset();
        m_NodeUUIDToEntityID.clear();
        SyncPreviewScene();
        return true;
    }

    bool PrefabStudioPanel::RevertAllVariantOverrides() {
        if (!m_HasPrefab || !m_PrefabData.IsVariant()) return false;
        m_PrefabData.AddedNodes.clear();
        m_PrefabData.RemovedNodeUUIDs.clear();
        m_PrefabData.ComponentOverrides.clear();
        m_PrefabData.PropertyOverrides.clear();
        m_PrefabData.RootNode = PrefabNode{};
        if (!RefreshComposition(false)) return false;

        m_IsDirty = true;
        m_PreviewScene.reset();
        m_NodeUUIDToEntityID.clear();
        m_SelectedNodeUUID = static_cast<u64>(m_ComposedResult.ComposedDocument.RootNode.NodeUUID);
        SyncPreviewScene();
        return true;
    }

    bool PrefabStudioPanel::ClearUnresolvedOverride(size_t index) {
        if (index >= m_ComposedResult.UnresolvedOverrides.size()) return false;
        const auto target = m_ComposedResult.UnresolvedOverrides[index];
        m_PrefabData.PropertyOverrides.erase(
            std::remove_if(m_PrefabData.PropertyOverrides.begin(), m_PrefabData.PropertyOverrides.end(), [&](const auto& po) {
                return po.TargetNodeUUID == target.TargetNodeUUID &&
                       po.ComponentName == target.ComponentName &&
                       po.PropertyPath == target.PropertyPath;
            }),
            m_PrefabData.PropertyOverrides.end());
        m_PrefabData.ComponentOverrides.erase(
            std::remove_if(m_PrefabData.ComponentOverrides.begin(), m_PrefabData.ComponentOverrides.end(), [&](const auto& co) {
                return co.TargetNodeUUID == target.TargetNodeUUID &&
                       co.ComponentName == target.ComponentName;
            }),
            m_PrefabData.ComponentOverrides.end());
        m_PrefabData.RemovedNodeUUIDs.erase(
            std::remove(m_PrefabData.RemovedNodeUUIDs.begin(), m_PrefabData.RemovedNodeUUIDs.end(), target.TargetNodeUUID),
            m_PrefabData.RemovedNodeUUIDs.end());

        RefreshComposition(false);
        m_IsDirty = true;
        return true;
    }

    bool PrefabStudioPanel::ClearAllUnresolvedOverrides() {
        if (m_ComposedResult.UnresolvedOverrides.empty()) return false;
        while (!m_ComposedResult.UnresolvedOverrides.empty()) {
            const size_t before = m_ComposedResult.UnresolvedOverrides.size();
            ClearUnresolvedOverride(0);
            if (m_ComposedResult.UnresolvedOverrides.size() == before) break;
        }
        return true;
    }

    void PrefabStudioPanel::SelectNode(UUID nodeUUID) {
        m_SelectedNodeUUID = static_cast<u64>(nodeUUID);
        if (m_HasPrefab && m_ComposedResult.IsOk()) {
            m_SelectedNode = FindNodeByUUID(m_ComposedResult.ComposedDocument.RootNode, m_SelectedNodeUUID);
        }
    }

    void PrefabStudioPanel::SyncPreviewScene() {
        if (m_HasPrefab && m_PreviewScene && !m_NodeUUIDToEntityID.empty()) {
            if (!CapturePreviewData()) {
                m_StatusMessage = "Could not preserve edits while rebuilding Prefab preview.";
                return;
            }
        }

        m_PreviewScene = std::make_unique<Scene>();
        m_NodeUUIDToEntityID.clear();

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

        if (m_ShowPedestal) {
            Entity pedestal = m_PreviewScene->CreateEntity("Pedestal");
            auto& tc = pedestal.GetComponent<TransformComponent>();
            tc.Translation = glm::vec3(0.0f, -0.01f, 0.0f);
            tc.Scale = glm::vec3(6.0f, 1.0f, 6.0f);

            auto& mesh = pedestal.AddComponent<MeshInstance3D>();
            mesh.AssetPath = "builtin://plane";
            mesh.PatternMode = 1;
            mesh.TileScale = 2.0f;
            mesh.Color1 = glm::vec4(0.14f, 0.17f, 0.22f, 1.0f);
            mesh.Color2 = glm::vec4(0.09f, 0.11f, 0.15f, 1.0f);
            ResolveMeshResources(mesh, m_SerializerContext);
        }

        if (m_HasPrefab && m_ComposedResult.IsOk()) {
            if (PrefabSerializer::InstantiateDocument(
                    m_ComposedResult.ComposedDocument,
                    m_PreviewScene.get(),
                    nullptr,
                    glm::vec3(0.0f),
                    m_SerializerContext,
                    true,
                    false)) {
                std::function<void(const PrefabNode&)> recordMap = [&](const PrefabNode& node) {
                    Entity ent = m_PreviewScene->GetEntityByUUID(node.NodeUUID);
                    if (ent) {
                        m_NodeUUIDToEntityID[static_cast<u64>(node.NodeUUID)] = static_cast<uint32_t>(static_cast<entt::entity>(ent));
                    }
                    for (const auto& child : node.Children) recordMap(child);
                };
                recordMap(m_ComposedResult.ComposedDocument.RootNode);
                m_SelectedNode = FindNodeByUUID(m_ComposedResult.ComposedDocument.RootNode, m_SelectedNodeUUID);
                if (!m_SelectedNode) {
                    m_SelectedNode = &m_ComposedResult.ComposedDocument.RootNode;
                    m_SelectedNodeUUID = static_cast<u64>(m_SelectedNode->NodeUUID);
                }
            }
        }

        m_PreviewScene->UpdateWorldTransforms();
    }

    void PrefabStudioPanel::RenderPreview(float width, float height) {
        if (width < 32.0f || height < 32.0f) return;
        if (!RHI::RHIDevice::Get().IsNativeReady() && !Window::HasActiveContext()) return;

        m_ViewportWidth = static_cast<u32>(width);
        m_ViewportHeight = static_cast<u32>(height);

        if (!m_PreviewScene) {
            SyncPreviewScene();
        }

        if (m_TurntableActive) {
            m_Yaw += 30.0f * (1.0f / 60.0f) * m_TurntableSpeed;
            if (m_Yaw > 360.0f) m_Yaw -= 360.0f;
        }

        const float aspect = static_cast<float>(m_ViewportWidth) / static_cast<float>(m_ViewportHeight);
        const float distance = 4.0f * m_Zoom;
        const float radYaw = glm::radians(m_Yaw);
        const float radPitch = glm::radians(m_Pitch);

        glm::vec3 eye;
        eye.x = distance * cosf(radPitch) * sinf(radYaw);
        eye.y = distance * sinf(radPitch);
        eye.z = distance * cosf(radPitch) * cosf(radYaw);
        eye += m_PanOffset;

        PerspectiveCamera cam(45.0f, aspect, 0.1f, 100.0f);
        cam.SetViewMatrix(glm::lookAt(eye, m_PanOffset, glm::vec3(0.0f, 1.0f, 0.0f)), eye);

        ViewRequest request;
        request.Kind = RenderViewKind::AssemblyPreview;
        request.Width = m_ViewportWidth;
        request.Height = m_ViewportHeight;
        request.Camera = cam;
        request.Settings.Wireframe = m_WireframeMode;
        request.Settings.ClearColor = glm::vec4(0.08f, 0.10f, 0.13f, 1.0f);
        request.Settings.EnableShadows = false;
        request.Settings.EnableSkybox = false;
        request.Name = "PrefabStudioPreviewView";

        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (!m_RHIViewport.IsValid() && m_ImGuiLayer) InitRHI(m_ImGuiLayer);
            if (!m_RHIViewport.IsValid() || m_RHIViewport.GetWidth() != m_ViewportWidth || m_RHIViewport.GetHeight() != m_ViewportHeight) {
                m_RHIViewport.Resize(m_ViewportWidth, m_ViewportHeight);
            }
            request.ColorTarget = m_RHIViewport.GetColorTexture();
            request.DepthTarget = m_RHIViewport.GetDepthTexture();
            request.ViewTargets = m_RHIViewport.GetTargets();
        } else if (Window::HasActiveContext()) {
            if (!m_Framebuffer || m_Framebuffer->GetSpecification().Width != m_ViewportWidth || m_Framebuffer->GetSpecification().Height != m_ViewportHeight) {
                FramebufferSpecification spec;
                spec.Width = m_ViewportWidth;
                spec.Height = m_ViewportHeight;
                m_Framebuffer = Framebuffer::Create(spec);
            }
            request.GLTargetFBO = m_Framebuffer;
        }

        std::unordered_set<uint32_t> selectedEntities;
        if (const auto it = m_NodeUUIDToEntityID.find(m_SelectedNodeUUID); it != m_NodeUUIDToEntityID.end()) {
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

    void PrefabStudioPanel::DrawNodeHierarchy(PrefabNode& node, std::uint64_t& selectedId, PrefabNode*& selectedNode) {
        const u64 index = static_cast<u64>(node.NodeUUID);
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
        if (index == selectedId) {
            flags |= ImGuiTreeNodeFlags_Selected;
            selectedNode = &node;
        }
        if (node.Children.empty()) {
            flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
        }

        std::string badge;
        if (IsEditingVariant()) {
            const bool isAdded = FindNodeByUUIDConst(m_ParentBaseResult.ComposedDocument.RootNode, index) == nullptr;
            if (isAdded) {
                badge = " [Added]";
            } else {
                const bool hasOv = std::any_of(m_PrefabData.PropertyOverrides.begin(), m_PrefabData.PropertyOverrides.end(),
                                               [&](const auto& po) { return static_cast<u64>(po.TargetNodeUUID) == index; }) ||
                                   std::any_of(m_PrefabData.ComponentOverrides.begin(), m_PrefabData.ComponentOverrides.end(),
                                               [&](const auto& co) { return static_cast<u64>(co.TargetNodeUUID) == index; });
                if (hasOv) badge = " [Overridden]";
            }
        }
        const std::string display = node.Tag + badge;
        const bool opened = ImGui::TreeNodeEx((void*)(intptr_t)index, flags, "%s", display.c_str());

        if (ImGui::IsItemClicked()) {
            selectedId = index;
            selectedNode = &node;
        }

        bool rebuildTriggered = false;
        if (ImGui::BeginPopupContextItem()) {
            if (ImGui::MenuItem("+ Add Child Part")) {
                AddChildNode(node.NodeUUID);
                rebuildTriggered = true;
            }
            if (node.NodeUUID != m_ComposedResult.ComposedDocument.RootNode.NodeUUID &&
                ImGui::MenuItem("Delete Part")) {
                DeleteNode(node.NodeUUID);
                rebuildTriggered = true;
            }
            ImGui::EndPopup();
        }

        if (opened && !node.Children.empty()) {
            if (!rebuildTriggered) {
                for (size_t i = 0; i < node.Children.size(); ++i) {
                    DrawNodeHierarchy(node.Children[i], selectedId, selectedNode);
                }
            }
            ImGui::TreePop();
        }
    }

    void PrefabStudioPanel::DrawNodeInspector(PrefabNode* node) {
        if (!node || !m_PreviewScene) {
            ImGui::TextDisabled("No part selected in hierarchy.");
            return;
        }
        const auto entIt = m_NodeUUIDToEntityID.find(static_cast<u64>(node->NodeUUID));
        if (entIt == m_NodeUUIDToEntityID.end()) {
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

        if (ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& tr = ent.GetComponent<TransformComponent>();
            glm::vec3 translation = tr.Translation;
            DrawVec3Row("Translation", translation);
            if (translation != tr.Translation) {
                tr.Translation = translation;
                node->Transform.Translation = translation;
                m_PreviewScene->UpdateWorldTransforms();
                m_IsDirty = true;
            }

            glm::vec3 eulerAngles = glm::degrees(glm::eulerAngles(tr.Rotation));
            glm::vec3 oldEuler = eulerAngles;
            DrawVec3Row("Rotation", eulerAngles);
            if (eulerAngles != oldEuler) {
                tr.Rotation = glm::quat(glm::radians(eulerAngles));
                node->Transform.Rotation = tr.Rotation;
                m_PreviewScene->UpdateWorldTransforms();
                m_IsDirty = true;
            }

            glm::vec3 scale = tr.Scale;
            DrawVec3Row("Scale", scale);
            if (scale != tr.Scale) {
                tr.Scale = scale;
                node->Transform.Scale = scale;
                m_PreviewScene->UpdateWorldTransforms();
                m_IsDirty = true;
            }
        }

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
                        if (ext == ".kite" || ext == ".kitemesh" || ext == ".obj" || ext == ".gltf" || ext == ".glb") {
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
                    DrawVec3Row("Half Extent", he);
                    if (he != col.HalfExtent) { col.HalfExtent = he; m_IsDirty = true; }
                } else if (col.ShapeType == CollisionShapeType::Sphere) {
                    if (ImGui::SliderFloat("Radius", &col.Radius, 0.05f, 10.0f)) m_IsDirty = true;
                } else if (col.ShapeType == CollisionShapeType::Cylinder || col.ShapeType == CollisionShapeType::Cone) {
                    if (ImGui::SliderFloat("Half Height", &col.HalfHeight, 0.05f, 10.0f)) m_IsDirty = true;
                    if (ImGui::SliderFloat("Radius", &col.Radius, 0.05f, 10.0f)) m_IsDirty = true;
                }
                glm::vec3 off = col.Offset;
                DrawVec3Row("Collider Offset", off);
                if (off != col.Offset) { col.Offset = off; m_IsDirty = true; }
                glm::vec3 rotDeg = glm::degrees(glm::eulerAngles(col.Rotation));
                glm::vec3 origRotDeg = rotDeg;
                DrawVec3Row("Collider Rotation", rotDeg);
                if (rotDeg != origRotDeg) { col.Rotation = glm::normalize(glm::quat(glm::radians(rotDeg))); m_IsDirty = true; }
                if (ImGui::SliderFloat("Friction", &col.Friction, 0.0f, 1.0f)) m_IsDirty = true;
                if (ImGui::SliderFloat("Restitution", &col.Restitution, 0.0f, 1.0f)) m_IsDirty = true;
                if (ImGui::Checkbox("Is Trigger", &col.IsTrigger)) m_IsDirty = true;
            }
        }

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

        if (IsEditingVariant()) {
            DrawVariantOverridesInspector(node);
        }
    }

    void PrefabStudioPanel::DrawVariantOverridesInspector(const PrefabNode* node) {
        if (!node) return;
        const UUID nodeUUID = node->NodeUUID;
        if (ImGui::CollapsingHeader("Variant Overrides", ImGuiTreeNodeFlags_DefaultOpen)) {
            int shown = 0;
            const auto compOvs = m_PrefabData.ComponentOverrides;
            for (size_t i = 0; i < compOvs.size(); ++i) {
                const auto& co = compOvs[i];
                if (co.TargetNodeUUID != nodeUUID) continue;
                ++shown;
                ImGui::PushID(static_cast<int>(i));
                ImGui::Text("[%s] %s", co.Added ? "Added Comp" : "Removed Comp", co.ComponentName.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("Revert##CompOv")) {
                    RevertComponentOverride(nodeUUID, co.ComponentName);
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }

            const auto propOvs = m_PrefabData.PropertyOverrides;
            for (size_t i = 0; i < propOvs.size(); ++i) {
                const auto& po = propOvs[i];
                if (po.TargetNodeUUID != nodeUUID) continue;
                ++shown;
                ImGui::PushID(static_cast<int>(10000 + i));
                const std::string valStr = CodecYaml::FormatPropertyValue(po.Value);
                ImGui::TextWrapped("%s.%s = %s", po.ComponentName.c_str(), po.PropertyPath.c_str(), valStr.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("Revert##PropOv")) {
                    RevertPropertyOverride(nodeUUID, po.ComponentName, po.PropertyPath);
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
            if (shown == 0) {
                ImGui::TextDisabled("No overrides on selected node.");
            }
        }
    }

    void PrefabStudioPanel::OnImGuiRender(bool* p_open) {
        if (p_open) {
            m_IsOpen = *p_open;
        }
        if (!m_IsOpen) return;

        ImGui::SetNextWindowSize(ImVec2(1050.0f, 650.0f), ImGuiCond_FirstUseEver);
        std::string winTitle = "Prefab Studio: " + (m_HasPrefab ? m_PrefabData.Name : "No Prefab") +
                               (IsEditingVariant() ? " [Variant]" : "") +
                               (m_IsDirty ? " *###PrefabStudio" : "###PrefabStudio");

        if (ImGui::Begin(winTitle.c_str(), &m_IsOpen, ImGuiWindowFlags_MenuBar)) {
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
                ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S)) {
                SavePrefab();
            }

            if (ImGui::BeginMenuBar()) {
                if (ImGui::BeginMenu("File")) {
                    if (ImGui::MenuItem("Save Prefab", "Ctrl+S", false, m_HasPrefab)) {
                        SavePrefab();
                    }
                    if (ImGui::MenuItem("Create Variant...", nullptr, false, m_HasPrefab && !m_CurrentAssetPath.empty())) {
                        std::filesystem::path varPath = m_CurrentAssetPath.parent_path() / (PathToUtf8(m_CurrentAssetPath.stem()) + "_Variant.kiteasset");
                        int counter = 1;
                        while (FileSystem::Exists(varPath)) {
                            varPath = m_CurrentAssetPath.parent_path() / (PathToUtf8(m_CurrentAssetPath.stem()) + "_Variant_" + std::to_string(counter++) + ".kiteasset");
                        }
                        std::string err;
                        if (!CreateVariantFromCurrent(varPath, PathToUtf8(varPath.stem()), &err)) {
                            m_StatusMessage = "Create Variant failed: " + err;
                        } else {
                            m_StatusMessage = "Created Variant: " + PathToUtf8(varPath.filename());
                            m_StatusTimer = 3.5f;
                        }
                    }
                    if (ImGui::MenuItem("Add to Scene", nullptr, false, m_HasPrefab && m_Scene != nullptr)) {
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

            if (IsEditingVariant()) {
                ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f), "Variant Base:");
                ImGui::SameLine();
                ImGui::Text("%s", m_PrefabData.BasePrefabRef.c_str());
                ImGui::SameLine();
                if (m_OnOpenPrefabCallback && ImGui::SmallButton("Open Base Prefab")) {
                    const auto basePath = ResolveImmediateBasePath();
                    if (!basePath.empty()) m_OnOpenPrefabCallback(basePath);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Revert All Overrides")) {
                    RevertAllVariantOverrides();
                }
                ImGui::SameLine();
                ImGui::TextDisabled("(+%zu added, -%zu removed, %zu comp ov, %zu prop ov)",
                    m_PrefabData.AddedNodes.size(),
                    m_PrefabData.RemovedNodeUUIDs.size(),
                    m_PrefabData.ComponentOverrides.size(),
                    m_PrefabData.PropertyOverrides.size());
                ImGui::Separator();
            }

            if (!m_ComposedResult.UnresolvedOverrides.empty()) {
                ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f), "Unresolved Variant Overrides (%zu):",
                    m_ComposedResult.UnresolvedOverrides.size());
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear All##StudioUnres")) {
                    ClearAllUnresolvedOverrides();
                }
                for (size_t ui = 0; ui < m_ComposedResult.UnresolvedOverrides.size(); ++ui) {
                    const auto& uo = m_ComposedResult.UnresolvedOverrides[ui];
                    ImGui::PushID(static_cast<int>(20000 + ui));
                    ImGui::BulletText("Node %llu | %s.%s (%s)",
                        static_cast<unsigned long long>(static_cast<u64>(uo.TargetNodeUUID)),
                        uo.ComponentName.c_str(),
                        uo.PropertyPath.c_str(),
                        uo.Reason.c_str());
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Dismiss##StudioUnres")) {
                        ClearUnresolvedOverride(ui);
                        ImGui::PopID();
                        break;
                    }
                    ImGui::PopID();
                }
                ImGui::Separator();
            }

            if (m_StatusTimer > 0.0f) {
                m_StatusTimer -= 1.0f / 60.0f;
                ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.45f, 1.0f), "%s", m_StatusMessage.c_str());
                ImGui::Separator();
            }

            const float totalWidth = ImGui::GetContentRegionAvail().x;
            const float totalHeight = (std::max)(ImGui::GetContentRegionAvail().y - 38.0f, 120.0f);

            const float hierarchyWidth = 235.0f;
            const float inspectorWidth = 350.0f;
            const float viewportWidth = (std::max)(totalWidth - hierarchyWidth - inspectorWidth - 24.0f, 200.0f);

            ImGui::BeginChild("PrefabHierarchyPane", ImVec2(hierarchyWidth, totalHeight), true);
            ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "Prefab Hierarchy");
            ImGui::Separator();
            if (m_HasPrefab && m_ComposedResult.IsOk()) {
                DrawNodeHierarchy(m_ComposedResult.ComposedDocument.RootNode, m_SelectedNodeUUID, m_SelectedNode);
            } else {
                ImGui::TextDisabled("No Prefab loaded.");
            }
            ImGui::EndChild();

            ImGui::SameLine();

            ImGui::BeginChild("PrefabViewportPane", ImVec2(viewportWidth, totalHeight), true);
            {
                const ImVec2 viewSize = ImGui::GetContentRegionAvail();
                RenderPreview(viewSize.x, viewSize.y);

                bool imageDrawn = false;
                if (RHI::RHIDevice::Get().IsNativeReady() && m_RHIViewport.GetImTextureID()) {
                    ImGui::Image((ImTextureID)m_RHIViewport.GetImTextureID(), viewSize);
                    imageDrawn = true;
                }
                if (!imageDrawn && m_Framebuffer) {
                    ImTextureID texID = (ImTextureID)(intptr_t)m_Framebuffer->GetColorAttachmentRendererID();
                    if (m_DeferredRelease) m_DeferredRelease([owner = m_Framebuffer] {});
                    ImGui::Image(texID, viewSize, ImVec2(0, 1), ImVec2(1, 0));
                    imageDrawn = true;
                }

                if (!imageDrawn) {
                    const ImVec2 p0 = ImGui::GetCursorScreenPos();
                    const ImVec2 p1 = ImVec2(p0.x + viewSize.x, p0.y + viewSize.y);
                    ImDrawList* drawList = ImGui::GetWindowDrawList();
                    drawList->AddRectFilled(p0, p1, IM_COL32(20, 22, 26, 255));
                    drawList->AddRect(p0, p1, IM_COL32(40, 44, 52, 255));
                    const char* txt = "Prefab Studio preview requires an active render backend";
                    const ImVec2 txtSize = ImGui::CalcTextSize(txt);
                    const ImVec2 txtPos = ImVec2(p0.x + (viewSize.x - txtSize.x) * 0.5f, p0.y + (viewSize.y - txtSize.y) * 0.5f);
                    drawList->AddText(txtPos, IM_COL32(130, 135, 145, 255), txt);
                    ImGui::Dummy(viewSize);
                }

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

            ImGui::BeginChild("PrefabInspectorPane", ImVec2(inspectorWidth, totalHeight), true);
            ImGui::TextColored(ImVec4(0.9f, 0.7f, 0.2f, 1.0f), "Node Inspector");
            ImGui::Separator();
            if (m_HasPrefab && m_ComposedResult.IsOk()) {
                DrawNodeInspector(m_SelectedNode);
                const auto found = m_NodeUUIDToEntityID.find(m_SelectedNodeUUID);
                if (m_PreviewScene && found != m_NodeUUIDToEntityID.end()) {
                    Entity selected{ static_cast<entt::entity>(found->second), m_PreviewScene.get() };
                    if (selected && m_ComponentDrawer && m_ComponentDrawer(selected)) m_IsDirty = true;
                    if (selected && m_AddComponentDrawer) {
                        if (ImGui::Button("Add plugin component")) ImGui::OpenPopup("PrefabPluginComponents");
                        if (ImGui::BeginPopup("PrefabPluginComponents")) {
                            if (m_AddComponentDrawer(selected)) m_IsDirty = true;
                            ImGui::EndPopup();
                        }
                    }
                }
            } else {
                ImGui::TextDisabled("Select a node.");
            }
            ImGui::EndChild();

            ImGui::Spacing();
            if (ImGui::Button("Save Prefab", ImVec2(140.0f, 28.0f))) {
                SavePrefab();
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

} // namespace Kite
