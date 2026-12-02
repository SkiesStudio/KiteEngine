#include <Kite/PrefabComposer.hpp>
#include "SceneCodecUserContext.hpp"

#include <Kite/AnimationSceneBinding.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialComponentCodec.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneJointBridge.hpp>
#include <Kite/SceneRagdollBridge.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/UI/UIParser.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/VFXComponents.hpp>

#include <algorithm>
#include <cctype>
#include <functional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace Kite {

    namespace {

        std::string NormalizePathKey(const std::filesystem::path& path) {
            if (path.empty()) return {};
            std::error_code ec;
            const auto canon = std::filesystem::weakly_canonical(path, ec);
            std::string key = PathToUtf8((ec ? path : canon).lexically_normal());
#ifdef _WIN32
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
            return key;
        }

        void SyncTagAndTransformToComponents(PrefabNode& node) {
            auto& tagTree = node.Components["TagComponent"];
            tagTree.ComponentName = "TagComponent";
            tagTree.Properties["Tag"] = PropertyValue::FromString(node.Tag);

            auto& trTree = node.Components["TransformComponent"];
            trTree.ComponentName = "TransformComponent";
            trTree.Properties["Translation"] = PropertyValue::FromVec3(node.Transform.Translation);
            trTree.Properties["Rotation"] = PropertyValue::FromQuat(node.Transform.Rotation);
            trTree.Properties["Scale"] = PropertyValue::FromVec3(node.Transform.Scale);
        }

        void SyncComponentsToTagAndTransform(PrefabNode& node) {
            if (const auto* p = node.FindProperty("TagComponent", "Tag")) {
                node.Tag = p->AsString();
            }
            if (const auto* t = node.FindProperty("TransformComponent", "Translation")) {
                node.Transform.Translation = t->AsVec3(node.Transform.Translation);
            }
            if (const auto* r = node.FindProperty("TransformComponent", "Rotation")) {
                node.Transform.Rotation = r->AsQuat(node.Transform.Rotation);
            }
            if (const auto* s = node.FindProperty("TransformComponent", "Scale")) {
                node.Transform.Scale = s->AsVec3(node.Transform.Scale);
            }
        }

        std::filesystem::path ResolvePrefabAssetPath(UUID refUUID,
                                                       const std::string& refPath,
                                                       const std::filesystem::path& ownerDocPath) {
            if (static_cast<u64>(refUUID) != 0) {
                const auto byHandle = AssetManager::GetAssetPath(refUUID);
                if (!byHandle.empty() && FileSystem::Exists(byHandle)) {
                    return byHandle;
                }
            }
            if (!refPath.empty()) {
                const auto rawPath = PathFromUtf8(refPath);
                if (!ownerDocPath.empty() && !rawPath.is_absolute()) {
                    const auto ownerRelative = (ownerDocPath.parent_path() / rawPath).lexically_normal();
                    if (FileSystem::Exists(ownerRelative)) {
                        return ownerRelative;
                    }
                }
                const auto resolvedAsset = FileSystem::ResolveAssetPath(rawPath);
                if (FileSystem::Exists(resolvedAsset)) {
                    return resolvedAsset;
                }
                if (FileSystem::Exists(rawPath)) {
                    return rawPath;
                }
            }
            return {};
        }

        void RemapEntityRefValue(std::string_view compName,
                                 std::string_view propPath,
                                 PropertyValue& val,
                                 const std::unordered_map<u64, u64>& uuidRemap) {
            if (!PrefabComposer::IsEntityRefProperty(compName, propPath) || val.Kind != PropertyValueKind::UInt64) {
                return;
            }
            const u64 oldID = val.AsUInt64(0);
            if (oldID == 0) return;
            const auto it = uuidRemap.find(oldID);
            if (it != uuidRemap.end()) {
                val = PropertyValue::FromUInt64(it->second);
            }
        }

        void RemapPropertyTreeEntityRefs(ComponentPropertyTree& tree,
                                         const std::unordered_map<u64, u64>& uuidRemap) {
            if (uuidRemap.empty()) return;
            for (auto& [propPath, propVal] : tree.Properties) {
                RemapEntityRefValue(tree.ComponentName, propPath, propVal, uuidRemap);
            }
        }

        void RemapNodeSubtreeUUIDs(PrefabNode& node,
                                   UUID newParentUUID,
                                   const std::unordered_map<u64, u64>& uuidRemap) {
            if (const auto it = uuidRemap.find(static_cast<u64>(node.NodeUUID)); it != uuidRemap.end()) {
                node.NodeUUID = UUID(it->second);
            }
            node.ParentUUID = newParentUUID;
            for (auto& [compName, compTree] : node.Components) {
                if (compTree.ComponentName.empty()) compTree.ComponentName = compName;
                RemapPropertyTreeEntityRefs(compTree, uuidRemap);
            }
            for (auto& child : node.Children) {
                RemapNodeSubtreeUUIDs(child, node.NodeUUID, uuidRemap);
            }
        }

        PrefabNode* FindNodeMutable(PrefabNode& current, UUID targetUUID) {
            if (current.NodeUUID == targetUUID) return &current;
            for (auto& child : current.Children) {
                if (auto* found = FindNodeMutable(child, targetUUID)) return found;
            }
            return nullptr;
        }

        const PrefabNode* FindNodeConst(const PrefabNode& current, UUID targetUUID) {
            if (current.NodeUUID == targetUUID) return &current;
            for (const auto& child : current.Children) {
                if (const auto* found = FindNodeConst(child, targetUUID)) return found;
            }
            return nullptr;
        }

        bool RemoveNonRootNode(PrefabNode& current, UUID targetUUID) {
            for (auto it = current.Children.begin(); it != current.Children.end(); ++it) {
                if (it->NodeUUID == targetUUID) {
                    current.Children.erase(it);
                    return true;
                }
                if (RemoveNonRootNode(*it, targetUUID)) return true;
            }
            return false;
        }

        void CollectSubtreeNodeUUIDs(const PrefabNode& node, std::vector<UUID>& outIDs) {
            outIDs.push_back(node.NodeUUID);
            for (const auto& child : node.Children) {
                CollectSubtreeNodeUUIDs(child, outIDs);
            }
        }

        void AppendUniqueUnresolved(std::vector<PrefabUnresolvedOverride>& dst,
                                    const PrefabUnresolvedOverride& item) {
            if (std::find(dst.begin(), dst.end(), item) == dst.end()) {
                dst.push_back(item);
            }
        }

        void MergePassiveSections(std::vector<UnknownComponentSection>& dst,
                                  const std::vector<UnknownComponentSection>& src) {
            for (const auto& sec : src) {
                const auto it = std::find_if(dst.begin(), dst.end(), [&](const auto& existing) {
                    return existing.SectionName == sec.SectionName;
                });
                if (it != dst.end()) {
                    *it = sec;
                } else {
                    dst.push_back(sec);
                }
            }
        }

        struct VisitState {
            std::unordered_set<u64> VisitingUUIDs;
            std::unordered_set<std::string> VisitingPaths;
        };

        class ScopedVisitGuard {
        public:
            ScopedVisitGuard(VisitState& state, u64 uuid, std::string pathKey)
                : m_State(state), m_UUID(uuid), m_PathKey(std::move(pathKey)) {
                if (m_UUID != 0) m_InsertedUUID = m_State.VisitingUUIDs.insert(m_UUID).second;
                if (!m_PathKey.empty()) m_InsertedPath = m_State.VisitingPaths.insert(m_PathKey).second;
            }
            ~ScopedVisitGuard() {
                if (m_InsertedUUID) m_State.VisitingUUIDs.erase(m_UUID);
                if (m_InsertedPath && !m_PathKey.empty()) m_State.VisitingPaths.erase(m_PathKey);
            }

            bool IsDuplicate() const {
                return (m_UUID != 0 && !m_InsertedUUID) || (!m_PathKey.empty() && !m_InsertedPath);
            }

        private:
            VisitState& m_State;
            u64 m_UUID = 0;
            std::string m_PathKey;
            bool m_InsertedUUID = false;
            bool m_InsertedPath = false;
        };

        bool ComposeInternal(const PrefabDocument& doc,
                             u32 depth,
                             VisitState& visitState,
                             ComposedPrefabResult& outResult);

        bool ExpandNestedMountsInNode(PrefabNode& node,
                                      const std::filesystem::path& ownerDocPath,
                                      u32 depth,
                                      VisitState& visitState,
                                      std::vector<PrefabUnresolvedOverride>& outUnresolved,
                                      PrefabCompositionStatus& outFailStatus,
                                      std::string& outError) {
            if (node.IsNestedPrefabMount()) {
                if (depth + 1 > MaxPrefabInheritanceDepth) {
                    outFailStatus = PrefabCompositionStatus::MaxDepthExceeded;
                    outError = "Prefab nested mount exceeds max inheritance depth (" +
                               std::to_string(MaxPrefabInheritanceDepth) + ")";
                    return false;
                }

                const auto nestedPath = ResolvePrefabAssetPath(node.NestedPrefabUUID, node.NestedPrefabRef, ownerDocPath);
                if (nestedPath.empty()) {
                    outFailStatus = PrefabCompositionStatus::MissingNestedPrefab;
                    outError = "Missing nested prefab reference: '" + node.NestedPrefabRef + "'";
                    return false;
                }

                const std::string nestedPathKey = NormalizePathKey(nestedPath);
                uint64_t embeddedID = 0;
                FileSystem::ReadFileIdentity(nestedPath, embeddedID, nullptr);
                if ((!nestedPathKey.empty() && visitState.VisitingPaths.contains(nestedPathKey)) ||
                    (embeddedID != 0 && visitState.VisitingUUIDs.contains(embeddedID))) {
                    outFailStatus = PrefabCompositionStatus::InheritanceCycle;
                    outError = "Cycle detected while expanding nested prefab mount '" + PathToUtf8(nestedPath) + "'";
                    return false;
                }

                std::string loadErr;
                const PrefabDocument nestedDoc = PrefabSerializer::LoadPrefabDocument(nestedPath, &loadErr);
                if (!nestedDoc.IsValid) {
                    outFailStatus = PrefabCompositionStatus::InvalidDocument;
                    outError = !loadErr.empty() ? loadErr : ("Invalid nested prefab: " + PathToUtf8(nestedPath));
                    return false;
                }

                ComposedPrefabResult nestedComposed;
                if (!ComposeInternal(nestedDoc, depth + 1, visitState, nestedComposed)) {
                    outFailStatus = nestedComposed.Status;
                    outError = nestedComposed.ErrorMessage;
                    return false;
                }

                PrefabNode nestedRoot = std::move(nestedComposed.ComposedDocument.RootNode);
                std::unordered_map<u64, u64> nestedRemap;
                nestedRemap.emplace(static_cast<u64>(nestedRoot.NodeUUID), static_cast<u64>(node.NodeUUID));

                std::function<void(const PrefabNode&)> buildNestedRemap = [&](const PrefabNode& current) {
                    for (const auto& ch : current.Children) {
                        const UUID combined = CombinePrefabNodeUUID(node.NodeUUID, ch.NodeUUID);
                        nestedRemap.emplace(static_cast<u64>(ch.NodeUUID), static_cast<u64>(combined));
                        buildNestedRemap(ch);
                    }
                };
                buildNestedRemap(nestedRoot);

                // Merge nested root components under outer mount node's authored overrides.
                RemapNodeSubtreeUUIDs(nestedRoot, node.ParentUUID, nestedRemap);

                std::map<std::string, ComponentPropertyTree> mergedComps = std::move(nestedRoot.Components);
                for (auto& [compName, compTree] : node.Components) {
                    mergedComps[compName] = compTree;
                }
                node.Components = std::move(mergedComps);
                SyncComponentsToTagAndTransform(node);
                SyncTagAndTransformToComponents(node);

                std::vector<UnknownComponentSection> mergedPassive = std::move(nestedRoot.PassiveSections);
                MergePassiveSections(mergedPassive, node.PassiveSections);
                node.PassiveSections = std::move(mergedPassive);

                // Prepend mounted prefab's direct children before any authored children on mountNode.
                std::vector<PrefabNode> outerChildren = std::move(node.Children);
                node.Children.clear();
                node.Children.reserve(nestedRoot.Children.size() + outerChildren.size());
                for (auto& nc : nestedRoot.Children) {
                    node.Children.push_back(std::move(nc));
                }
                for (auto& oc : outerChildren) {
                    node.Children.push_back(std::move(oc));
                }

                for (auto uo : nestedComposed.UnresolvedOverrides) {
                    if (const auto rIt = nestedRemap.find(static_cast<u64>(uo.TargetNodeUUID)); rIt != nestedRemap.end()) {
                        uo.TargetNodeUUID = UUID(rIt->second);
                    }
                    AppendUniqueUnresolved(outUnresolved, uo);
                }

                node.NestedPrefabUUID = UUID(0);
                node.NestedPrefabRef.clear();
            }

            for (auto& child : node.Children) {
                if (!ExpandNestedMountsInNode(child, ownerDocPath, depth, visitState, outUnresolved, outFailStatus, outError)) {
                    return false;
                }
            }
            return true;
        }

        bool ComposeInternal(const PrefabDocument& doc,
                             u32 depth,
                             VisitState& visitState,
                             ComposedPrefabResult& outResult) {
            outResult = ComposedPrefabResult{};
            if (!doc.IsValid) {
                outResult.Status = PrefabCompositionStatus::InvalidDocument;
                outResult.ErrorMessage = "Cannot compose invalid PrefabDocument";
                return false;
            }
            if (depth > MaxPrefabInheritanceDepth) {
                outResult.Status = PrefabCompositionStatus::MaxDepthExceeded;
                outResult.ErrorMessage = "Prefab inheritance depth exceeded maximum (" +
                                         std::to_string(MaxPrefabInheritanceDepth) + ")";
                return false;
            }

            const std::string selfPathKey = NormalizePathKey(doc.SourcePath);
            const u64 selfUUID = static_cast<u64>(doc.AssetUUID);
            ScopedVisitGuard guard(visitState, selfUUID, selfPathKey);
            if (guard.IsDuplicate()) {
                outResult.Status = PrefabCompositionStatus::InheritanceCycle;
                outResult.ErrorMessage = "Cycle detected in Prefab inheritance chain";
                return false;
            }

            PrefabDocument working;
            if (doc.IsVariant()) {
                if (depth + 1 > MaxPrefabInheritanceDepth) {
                    outResult.Status = PrefabCompositionStatus::MaxDepthExceeded;
                    outResult.ErrorMessage = "Prefab inheritance depth exceeded maximum (" +
                                             std::to_string(MaxPrefabInheritanceDepth) + ")";
                    return false;
                }

                const auto basePath = ResolvePrefabAssetPath(doc.BasePrefabUUID, doc.BasePrefabRef, doc.SourcePath);
                if (basePath.empty()) {
                    outResult.Status = PrefabCompositionStatus::MissingBasePrefab;
                    outResult.ErrorMessage = "Missing base prefab '" + doc.BasePrefabRef + "' for variant '" + doc.Name + "'";
                    return false;
                }

                const std::string basePathKey = NormalizePathKey(basePath);
                uint64_t baseFileID = 0;
                FileSystem::ReadFileIdentity(basePath, baseFileID, nullptr);
                if ((!basePathKey.empty() && visitState.VisitingPaths.contains(basePathKey)) ||
                    (baseFileID != 0 && visitState.VisitingUUIDs.contains(baseFileID)) ||
                    (static_cast<u64>(doc.BasePrefabUUID) != 0 && visitState.VisitingUUIDs.contains(static_cast<u64>(doc.BasePrefabUUID)))) {
                    outResult.Status = PrefabCompositionStatus::InheritanceCycle;
                    outResult.ErrorMessage = "Inheritance cycle detected referencing '" + PathToUtf8(basePath) + "'";
                    return false;
                }

                std::string loadErr;
                const PrefabDocument baseDoc = PrefabSerializer::LoadPrefabDocument(basePath, &loadErr);
                if (!baseDoc.IsValid) {
                    outResult.Status = PrefabCompositionStatus::InvalidDocument;
                    outResult.ErrorMessage = !loadErr.empty() ? loadErr : ("Invalid base prefab '" + PathToUtf8(basePath) + "'");
                    return false;
                }

                ComposedPrefabResult baseResult;
                if (!ComposeInternal(baseDoc, depth + 1, visitState, baseResult)) {
                    outResult = std::move(baseResult);
                    return false;
                }

                working = std::move(baseResult.ComposedDocument);
                outResult.InheritanceChainUUIDs = std::move(baseResult.InheritanceChainUUIDs);
                outResult.InheritanceChainPaths = std::move(baseResult.InheritanceChainPaths);
                outResult.UnresolvedOverrides = std::move(baseResult.UnresolvedOverrides);

                working.Name = doc.Name.empty() ? working.Name : doc.Name;
                working.SourcePath = doc.SourcePath;
                working.AssetUUID = doc.AssetUUID;
            } else {
                working = doc;
                PrefabCompositionStatus nestedFailStatus = PrefabCompositionStatus::Ok;
                std::string nestedErr;
                if (!ExpandNestedMountsInNode(
                        working.RootNode,
                        doc.SourcePath,
                        depth,
                        visitState,
                        outResult.UnresolvedOverrides,
                        nestedFailStatus,
                        nestedErr)) {
                    outResult.Status = nestedFailStatus;
                    outResult.ErrorMessage = std::move(nestedErr);
                    return false;
                }
            }

            if (static_cast<u64>(doc.AssetUUID) != 0) {
                outResult.InheritanceChainUUIDs.push_back(doc.AssetUUID);
            }
            if (!doc.SourcePath.empty()) {
                outResult.InheritanceChainPaths.push_back(doc.SourcePath);
            }

            // Apply Variant AddedNodes topologically (parent must exist either in base or earlier added node).
            if (!doc.AddedNodes.empty()) {
                std::vector<PrefabNode> pendingAdded = doc.AddedNodes;
                bool progressed = true;
                while (!pendingAdded.empty() && progressed) {
                    progressed = false;
                    for (auto it = pendingAdded.begin(); it != pendingAdded.end();) {
                        PrefabNode addedCopy = *it;
                        PrefabCompositionStatus nestedFailStatus = PrefabCompositionStatus::Ok;
                        std::string nestedErr;
                        if (!ExpandNestedMountsInNode(
                                addedCopy,
                                doc.SourcePath,
                                depth,
                                visitState,
                                outResult.UnresolvedOverrides,
                                nestedFailStatus,
                                nestedErr)) {
                            outResult.Status = nestedFailStatus;
                            outResult.ErrorMessage = std::move(nestedErr);
                            return false;
                        }
                        if (static_cast<u64>(addedCopy.NodeUUID) != 0 && FindNodeMutable(working.RootNode, addedCopy.NodeUUID) == nullptr) {
                            PrefabNode* parent = FindNodeMutable(working.RootNode, addedCopy.ParentUUID);
                            if (parent) {
                                addedCopy.ParentUUID = parent->NodeUUID;
                                SyncTagAndTransformToComponents(addedCopy);
                                parent->Children.push_back(std::move(addedCopy));
                                it = pendingAdded.erase(it);
                                progressed = true;
                                continue;
                            }
                        }
                        ++it;
                    }
                }
                for (const auto& unparented : pendingAdded) {
                    if (FindNodeConst(working.RootNode, unparented.NodeUUID) != nullptr) {
                        AppendUniqueUnresolved(outResult.UnresolvedOverrides, PrefabUnresolvedOverride{
                            unparented.NodeUUID,
                            "HierarchyComponent",
                            "NodeUUID",
                            PropertyValue::FromUInt64(static_cast<u64>(unparented.NodeUUID)),
                            false,
                            "Added node UUID collides with existing base node"
                        });
                    } else {
                        AppendUniqueUnresolved(outResult.UnresolvedOverrides, PrefabUnresolvedOverride{
                            unparented.NodeUUID,
                            "HierarchyComponent",
                            "ParentUUID",
                            PropertyValue::FromUInt64(static_cast<u64>(unparented.ParentUUID)),
                            false,
                            "Parent node not found in base prefab"
                        });
                    }
                }
            }

            // Apply Variant RemovedNodeUUIDs cleanly (never remove root).
            for (const UUID remID : doc.RemovedNodeUUIDs) {
                if (remID == working.RootNode.NodeUUID) {
                    AppendUniqueUnresolved(outResult.UnresolvedOverrides, PrefabUnresolvedOverride{
                        remID,
                        "HierarchyComponent",
                        "",
                        PropertyValue::Null(),
                        true,
                        "Cannot remove root node from base prefab"
                    });
                    continue;
                }
                if (!RemoveNonRootNode(working.RootNode, remID)) {
                    AppendUniqueUnresolved(outResult.UnresolvedOverrides, PrefabUnresolvedOverride{
                        remID,
                        "HierarchyComponent",
                        "",
                        PropertyValue::Null(),
                        true,
                        "Target node missing from base prefab"
                    });
                }
            }

            // Apply Variant ComponentOverrides.
            for (const auto& co : doc.ComponentOverrides) {
                if (co.ComponentName == "HierarchyComponent" || co.ComponentName == "PrefabInstanceComponent") continue;
                PrefabNode* targetNode = FindNodeMutable(working.RootNode, co.TargetNodeUUID);
                if (!targetNode) {
                    AppendUniqueUnresolved(outResult.UnresolvedOverrides, PrefabUnresolvedOverride{
                        co.TargetNodeUUID,
                        co.ComponentName,
                        "",
                        PropertyValue::Null(),
                        !co.Added,
                        "Target node missing from base prefab"
                    });
                    continue;
                }
                if (co.Added) {
                    ComponentPropertyTree compTree = co.InitialValues;
                    if (compTree.ComponentName.empty()) compTree.ComponentName = co.ComponentName;
                    targetNode->Components[co.ComponentName] = std::move(compTree);
                    if (co.ComponentName == "TagComponent" || co.ComponentName == "TransformComponent") {
                        SyncComponentsToTagAndTransform(*targetNode);
                    }
                } else {
                    if (targetNode->Components.erase(co.ComponentName) == 0) {
                        AppendUniqueUnresolved(outResult.UnresolvedOverrides, PrefabUnresolvedOverride{
                            co.TargetNodeUUID,
                            co.ComponentName,
                            "",
                            PropertyValue::Null(),
                            true,
                            "Target component missing from base node"
                        });
                    }
                }
            }

            // Apply Variant PropertyOverrides.
            for (const auto& po : doc.PropertyOverrides) {
                if (po.ComponentName == "HierarchyComponent" || po.ComponentName == "PrefabInstanceComponent") continue;
                PrefabNode* targetNode = FindNodeMutable(working.RootNode, po.TargetNodeUUID);
                if (!targetNode) {
                    AppendUniqueUnresolved(outResult.UnresolvedOverrides, PrefabUnresolvedOverride{
                        po.TargetNodeUUID,
                        po.ComponentName,
                        po.PropertyPath,
                        po.Value,
                        po.Remove,
                        "Target node missing from base prefab"
                    });
                    continue;
                }
                auto* compTree = targetNode->FindComponent(po.ComponentName);
                if (!compTree) {
                    AppendUniqueUnresolved(outResult.UnresolvedOverrides, PrefabUnresolvedOverride{
                        po.TargetNodeUUID,
                        po.ComponentName,
                        po.PropertyPath,
                        po.Value,
                        po.Remove,
                        "Target component missing from base node"
                    });
                    continue;
                }
                SceneComponentCodec::ApplyComponentPatch(*compTree, {
                    PropertyOverrideOp{ po.ComponentName, po.PropertyPath, po.Value, po.Remove }
                });
                if (po.ComponentName == "TagComponent" || po.ComponentName == "TransformComponent") {
                    SyncComponentsToTagAndTransform(*targetNode);
                }
            }

            // Produce clean standalone flattened ComposedDocument so downstream InstantiateDocument sees zero pending deltas.
            working.SchemaVersion = 1;
            working.BasePrefabUUID = UUID(0);
            working.BasePrefabRef.clear();
            working.AddedNodes.clear();
            working.RemovedNodeUUIDs.clear();
            working.ComponentOverrides.clear();
            working.PropertyOverrides.clear();
            working.IsValid = true;

            outResult.ComposedDocument = std::move(working);
            outResult.Status = PrefabCompositionStatus::Ok;
            outResult.ErrorMessage.clear();
            return true;
        }

        void FlattenComposedNodesConst(const PrefabNode& node,
                                       std::vector<const PrefabNode*>& outNodes,
                                       std::unordered_map<u64, const PrefabNode*>& outByUUID) {
            outNodes.push_back(&node);
            outByUUID.emplace(static_cast<u64>(node.NodeUUID), &node);
            for (const auto& ch : node.Children) {
                FlattenComposedNodesConst(ch, outNodes, outByUUID);
            }
        }

        bool ResolveBaseComposition(const PrefabInstanceComponent& rootPic,
                                    const std::filesystem::path& ownerPath,
                                    ComposedPrefabResult& outComposed,
                                    std::string* outError) {
            const auto resolvedPath = ResolvePrefabAssetPath(rootPic.SourceUUID, rootPic.SourceAssetPath, ownerPath);
            if (resolvedPath.empty()) {
                outComposed.Status = PrefabCompositionStatus::MissingBasePrefab;
                outComposed.ErrorMessage = "Cannot resolve base prefab '" + rootPic.SourceAssetPath + "'";
                if (outError) *outError = outComposed.ErrorMessage;
                return false;
            }
            if (!PrefabComposer::ComposeFromFile(resolvedPath, outComposed)) {
                if (outError) *outError = outComposed.ErrorMessage;
                return false;
            }
            return true;
        }

        void ApplyPostComponentBindings(Entity entity,
                                        SceneData& sceneData,
                                        Scene* runtimeScene,
                                        PhysicsScene* physicsScene,
                                        const SceneSerializerContext* context,
                                        const std::filesystem::path& sourcePath,
                                        bool createPhysicsBodies) {
            auto& registry = sceneData.GetRegistry();
            const entt::entity entHandle = static_cast<entt::entity>(entity);

            if (entity.HasComponent<VFXComponent>()) {
                entity.GetComponent<VFXComponent>().ClearRuntimeState();
            }
            if (entity.HasComponent<CharacterVFXComponent>()) {
                entity.GetComponent<CharacterVFXComponent>().ClearRuntimeState();
            }
            if (entity.HasComponent<CameraFollowComponent>()) {
                entity.GetComponent<CameraFollowComponent>().HasFocusState = false;
            }
            if (entity.HasComponent<ScriptStackComponent>()) {
                auto& stack = entity.GetComponent<ScriptStackComponent>();
                for (auto& slot : stack.Slots) {
                    slot.Bind(slot.ScriptName, false);
                    if (context && context->ScriptBinder && !slot.ScriptName.empty()) {
                        context->ScriptBinder(entity, slot.ScriptName);
                    }
                }
            }
            if (entity.HasComponent<MeshInstance3D>()) {
                auto& meshComp = entity.GetComponent<MeshInstance3D>();
                CanonicalizeMeshAssetIdentity(meshComp, context);
                if (entity.HasComponent<CollisionShape3D>()) {
                    const auto st = entity.GetComponent<CollisionShape3D>().ShapeType;
                    if (st == CollisionShapeType::ConvexHull || st == CollisionShapeType::Mesh ||
                        entity.GetComponent<CollisionShape3D>().AutoFitToMesh) {
                        ResolveMeshSourceCPU(meshComp);
                    }
                }
            }
            if (entity.HasComponent<MaterialComponent>()) {
                auto& mat = entity.GetComponent<MaterialComponent>();
                if (mat.MaterialAsset) mat.SyncToAsset();
            }
            if (entity.HasComponent<SkeletalMeshComponent>() || entity.HasComponent<AnimatorComponent>()) {
                ResolveAnimationBinding(
                    registry.try_get<SkeletalMeshComponent>(entHandle),
                    registry.try_get<AnimatorComponent>(entHandle),
                    PathToUtf8(sourcePath));
            }
            if (entity.HasComponent<UICanvasComponent>()) {
                auto& uic = entity.GetComponent<UICanvasComponent>();
                std::filesystem::path resolved;
                if (static_cast<uint64_t>(uic.AssetHandle) != 0) {
                    const auto byHandle = AssetManager::GetAssetPath(uic.AssetHandle);
                    if (!byHandle.empty() && FileSystem::Exists(byHandle)) {
                        resolved = byHandle;
                        std::string relRef;
                        if (FileSystem::MakeAssetReference(byHandle, relRef)) uic.AssetPath = std::move(relRef);
                    } else if (!uic.AssetPath.empty()) {
                        const auto candidate = FileSystem::ResolveAssetPath(PathFromUtf8(uic.AssetPath));
                        if (FileSystem::Exists(candidate)) {
                            uint64_t embeddedID = 0;
                            FileSystem::ReadFileIdentity(candidate, embeddedID, nullptr);
                            if (embeddedID == 0 || embeddedID == static_cast<uint64_t>(uic.AssetHandle)) resolved = candidate;
                        }
                    }
                } else if (!uic.AssetPath.empty()) {
                    const auto candidate = FileSystem::ResolveAssetPath(PathFromUtf8(uic.AssetPath));
                    if (FileSystem::Exists(candidate)) resolved = candidate;
                }
                if (!resolved.empty()) {
                    UIDocumentDef def;
                    UIValidationDiagnostic diag;
                    if (UIParser::ParseFileDefinition(resolved, def, &diag)) {
                        if (static_cast<uint64_t>(uic.AssetHandle) == 0) {
                            uint64_t id = def.FileIdentityUUID;
                            if (id == 0) id = static_cast<uint64_t>(AssetManager::GetAssetUUID(resolved));
                            if (id != 0) uic.AssetHandle = UUID(id);
                        }
                        auto sharedDef = std::make_shared<const UIDocumentDef>(std::move(def));
                        uic.Definition = sharedDef;
                        uic.Instance = std::make_shared<UIInstance>(sharedDef);
                        uic.Document = UIDocument::FromDefinition(sharedDef);
                        if (uic.Document) {
                            uic.Document->SetFilePath(PathToUtf8(resolved));
                            uic.Document->SetDirty(false);
                        }
                    }
                }
            }
            if (createPhysicsBodies && physicsScene && runtimeScene) {
                const entt::entity physicsTarget = registry.all_of<RigidBody3D>(entHandle)
                    ? entHandle
                    : ScenePhysicsBridge::FindOwningRigidBodyEntity(*runtimeScene, entHandle);
                if (physicsTarget != entt::null) {
                    ScenePhysicsBridge::RebuildBodyForEntity(*runtimeScene, physicsTarget, physicsScene);
                } else {
                    ScenePhysicsBridge::TeardownEntityPhysics(*runtimeScene, entHandle, physicsScene);
                }
            }
        }

        std::map<std::string, ComponentPropertyTree> BuildRemappedNodeComponents(
            const PrefabNode& node,
            const std::unordered_map<u64, u64>& nodeToSceneUUID) {
            std::map<std::string, ComponentPropertyTree> result;
            for (const auto& [compName, compTree] : node.Components) {
                if (compName == "HierarchyComponent" || compName == "PrefabInstanceComponent") continue;
                ComponentPropertyTree copy = compTree;
                if (copy.ComponentName.empty()) copy.ComponentName = compName;
                RemapPropertyTreeEntityRefs(copy, nodeToSceneUUID);
                result.emplace(compName, std::move(copy));
            }
            return result;
        }

        void RestoreAllManagedComponentsFromMap(
            Entity entity,
            const std::map<std::string, ComponentPropertyTree>& targetComps,
            const ComponentReadContext& readCtx) {
            const auto codecs = ComponentCodecRegistry::Get().GetRegisteredCodecs();
            for (const auto& reg : codecs) {
                if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) continue;
                const std::string compName(reg->Codec->GetComponentName());
                if (compName == "HierarchyComponent" || compName == "PrefabInstanceComponent") continue;
                if (!targetComps.contains(compName) && reg->Codec->HasComponent(readCtx.Registry, readCtx.Entity)) {
                    reg->Codec->RemoveComponent(readCtx.Registry, readCtx.Entity);
                }
            }
            for (const auto& [compName, compTree] : targetComps) {
                ComponentPropertyTree resolved = compTree;
                if (resolved.ComponentName.empty()) resolved.ComponentName = compName;
                SceneComponentCodec::ReadComponentTree(readCtx, resolved);
            }
        }

        void RemapOverrideOpsInPlace(PrefabDocument& doc, const std::unordered_map<u64, u64>& uuidRemap) {
            for (auto& co : doc.ComponentOverrides) {
                RemapPropertyTreeEntityRefs(co.InitialValues, uuidRemap);
            }
            for (auto& po : doc.PropertyOverrides) {
                RemapEntityRefValue(po.ComponentName, po.PropertyPath, po.Value, uuidRemap);
            }
        }

        void RemapNodeComponentsInPlace(PrefabNode& node, const std::unordered_map<u64, u64>& uuidRemap) {
            for (auto& [compName, compTree] : node.Components) {
                if (compTree.ComponentName.empty()) compTree.ComponentName = compName;
                RemapPropertyTreeEntityRefs(compTree, uuidRemap);
            }
        }

    } // namespace

    bool PrefabComposer::IsEntityRefProperty(std::string_view componentName, std::string_view propertyPath) {
        if (componentName == "PlayerControllerComponent" && propertyPath == "PossessedPawnUUID") return true;
        if (componentName == "CameraFollowComponent" &&
            (propertyPath == "FollowTarget" || propertyPath == "LookAtTarget")) return true;
        if (componentName == "BoneSocketComponent" && propertyPath == "TargetEntityUUID") return true;
        if (componentName == "UICanvasComponent" && propertyPath == "DataSourceEntityID") return true;
        if ((componentName == "FixedJoint3D" || componentName == "HingeJoint3D" ||
             componentName == "SliderJoint3D" || componentName == "DistanceJoint3D" ||
             componentName == "ConeTwistJoint3D" || componentName == "SixDOFJoint3D") &&
            propertyPath == "ConnectedEntityUUID") return true;
        if (componentName == "ScriptStackComponent" && propertyPath.starts_with("Slots[")) {
            return propertyPath.find("].EntityFields.") != std::string_view::npos;
        }
        return false;
    }

    bool PrefabComposer::ComposeDocument(const PrefabDocument& leafDoc, ComposedPrefabResult& outResult) {
        VisitState visitState;
        return ComposeInternal(leafDoc, 0, visitState, outResult);
    }

    bool PrefabComposer::ComposeFromFile(const std::filesystem::path& filepath, ComposedPrefabResult& outResult) {
        std::string loadError;
        const PrefabDocument leafDoc = PrefabSerializer::LoadPrefabDocument(filepath, &loadError);
        if (!leafDoc.IsValid) {
            outResult = ComposedPrefabResult{};
            outResult.Status = PrefabCompositionStatus::InvalidDocument;
            outResult.ErrorMessage = !loadError.empty() ? loadError : ("Failed loading prefab: " + PathToUtf8(filepath));
            return false;
        }
        return ComposeDocument(leafDoc, outResult);
    }

    PrefabDocument PrefabComposer::CreateVariantDocument(const std::filesystem::path& basePrefabPath,
                                                         const std::string& variantName,
                                                         std::string* outError) {
        PrefabDocument variant;
        ComposedPrefabResult baseComposed;
        if (!ComposeFromFile(basePrefabPath, baseComposed)) {
            if (outError) *outError = baseComposed.ErrorMessage;
            return variant;
        }

        const PrefabDocument& baseDoc = baseComposed.ComposedDocument;
        variant.SchemaVersion = 1;
        variant.Name = variantName.empty() ? (baseDoc.Name + "_Variant") : variantName;
        variant.BasePrefabUUID = baseDoc.AssetUUID;
        if (!baseDoc.SourcePath.empty()) {
            std::string relRef;
            if (FileSystem::MakeAssetReference(baseDoc.SourcePath, relRef)) {
                variant.BasePrefabRef = std::move(relRef);
            } else {
                variant.BasePrefabRef = PathToUtf8(baseDoc.SourcePath);
            }
        }
        variant.IsValid = true;
        return variant;
    }

    Entity PrefabComposer::InstantiatePrefab(const std::filesystem::path& filepath,
                                             Scene* targetScene,
                                             PhysicsScene* physicsScene,
                                             const glm::vec3& spawnPosition,
                                             const SceneSerializerContext* context,
                                             ComposedPrefabResult* outComposition,
                                             std::string* outError) {
        if (!targetScene) {
            if (outError) *outError = "Target scene is null";
            return {};
        }
        ComposedPrefabResult localComp;
        if (!ComposeFromFile(filepath, localComp)) {
            if (outError) *outError = localComp.ErrorMessage;
            if (outComposition) *outComposition = std::move(localComp);
            KITE_ERROR("PrefabComposer: Failed composing prefab '{0}': {1}", PathToUtf8(filepath), localComp.ErrorMessage);
            return {};
        }

        Entity rootEntity = PrefabSerializer::InstantiateDocument(
            localComp.ComposedDocument,
            targetScene,
            physicsScene,
            spawnPosition,
            context,
            false,
            true,
            outError);

        if (rootEntity && rootEntity.HasComponent<PrefabInstanceComponent>()) {
            rootEntity.GetComponent<PrefabInstanceComponent>().UnresolvedOverrides = localComp.UnresolvedOverrides;
        }
        if (outComposition) *outComposition = std::move(localComp);
        return rootEntity;
    }

    Entity PrefabComposer::FindPrefabInstanceRoot(Entity entity) {
        if (!entity || !entity.GetSceneData()) return {};
        SceneData* scene = entity.GetSceneData();
        const auto& reg = scene->GetRegistry();
        Entity cursor = entity;
        std::unordered_set<u32> visitedHandles;

        while (cursor) {
            const entt::entity handle = static_cast<entt::entity>(cursor);
            if (!reg.valid(handle) || !visitedHandles.insert(static_cast<u32>(handle)).second) break;
            if (cursor.HasComponent<PrefabInstanceComponent>() &&
                cursor.GetComponent<PrefabInstanceComponent>().IsRoot) {
                return cursor;
            }
            if (!cursor.HasComponent<HierarchyComponent>()) break;
            const entt::entity parentHandle = cursor.GetComponent<HierarchyComponent>().Parent;
            if (parentHandle == entt::null || !reg.valid(parentHandle)) break;
            cursor = Entity{ parentHandle, scene };
        }
        return {};
    }

    void PrefabComposer::CollectPrefabInstanceMembers(Entity rootEntity, std::vector<Entity>& outMembers) {
        outMembers.clear();
        if (!rootEntity || !rootEntity.GetSceneData() || !rootEntity.HasComponent<PrefabInstanceComponent>()) return;

        const auto& rootPic = rootEntity.GetComponent<PrefabInstanceComponent>();
        if (!rootPic.IsRoot) return;

        SceneData* scene = rootEntity.GetSceneData();
        const auto& reg = scene->GetRegistry();
        std::unordered_set<u32> visited;

        std::function<void(Entity, bool)> walk = [&](Entity current, bool isRootNode) {
            const entt::entity handle = static_cast<entt::entity>(current);
            if (!reg.valid(handle) || !visited.insert(static_cast<u32>(handle)).second) return;

            if (isRootNode) {
                outMembers.push_back(current);
            } else {
                if (!current.HasComponent<PrefabInstanceComponent>()) {
                    return;
                }
                const auto& pic = current.GetComponent<PrefabInstanceComponent>();
                if (pic.IsRoot) {
                    // Separate nested prefab instance owns its own subtree.
                    return;
                }
                if (static_cast<u64>(rootPic.SourceUUID) != 0 &&
                    static_cast<u64>(pic.SourceUUID) != 0 &&
                    pic.SourceUUID != rootPic.SourceUUID) {
                    return;
                }
                outMembers.push_back(current);
            }

            if (current.HasComponent<HierarchyComponent>()) {
                for (const entt::entity childHandle : current.GetComponent<HierarchyComponent>().Children) {
                    if (childHandle != entt::null && reg.valid(childHandle)) {
                        if (reg.all_of<HierarchyComponent>(childHandle) &&
                            reg.get<HierarchyComponent>(childHandle).Parent == handle) {
                            walk(Entity{ childHandle, scene }, false);
                        }
                    }
                }
            }
        };

        walk(rootEntity, true);
    }

    bool PrefabComposer::ComputeInstanceDelta(Entity rootEntity,
                                              PrefabInstanceComponent& outDelta,
                                              PhysicsScene* physicsScene,
                                              const SceneSerializerContext* context,
                                              std::string* outError) {
        if (!rootEntity || !rootEntity.GetSceneData() || !rootEntity.HasComponent<PrefabInstanceComponent>()) {
            if (outError) *outError = "Invalid prefab instance root entity";
            return false;
        }
        const auto& rootPic = rootEntity.GetComponent<PrefabInstanceComponent>();
        if (!rootPic.IsRoot) {
            if (outError) *outError = "Entity is not a PrefabInstance root";
            return false;
        }

        ComposedPrefabResult composed;
        if (!ResolveBaseComposition(rootPic, {}, composed, outError)) {
            return false;
        }

        RegisterRuntimeComponentCodecs();

        outDelta = PrefabInstanceComponent{};
        outDelta.SourceAssetPath = rootPic.SourceAssetPath;
        outDelta.SourceUUID = rootPic.SourceUUID;
        outDelta.InstanceNodeUUID = rootPic.InstanceNodeUUID;
        outDelta.IsRoot = true;
        outDelta.IsDeltaInstance = true;
        outDelta.UnresolvedOverrides = rootPic.UnresolvedOverrides;

        std::vector<Entity> liveMembers;
        CollectPrefabInstanceMembers(rootEntity, liveMembers);

        std::unordered_map<u64, Entity> liveByNodeUUID;
        std::unordered_map<u64, u64> nodeToSceneUUID;
        for (Entity member : liveMembers) {
            if (!member.HasComponent<PrefabInstanceComponent>() || !member.HasComponent<IDComponent>()) continue;
            const UUID nodeID = member.GetComponent<PrefabInstanceComponent>().InstanceNodeUUID;
            const UUID sceneID = member.GetUUID();
            if (static_cast<u64>(nodeID) != 0) {
                liveByNodeUUID.emplace(static_cast<u64>(nodeID), member);
                nodeToSceneUUID.emplace(static_cast<u64>(nodeID), static_cast<u64>(sceneID));
                outDelta.NodeEntityUUIDMap.emplace(nodeID, sceneID);
            }
        }

        // Preserve any base-prefab nodes whose removal was already tracked minimally.
        std::unordered_set<u64> explicitlyRemovedSubtrees;
        std::function<void(const PrefabNode&)> computeRemoved = [&](const PrefabNode& node) {
            if (&node != &composed.ComposedDocument.RootNode &&
                !liveByNodeUUID.contains(static_cast<u64>(node.NodeUUID))) {
                outDelta.RemovedNodeUUIDs.push_back(node.NodeUUID);
                std::vector<UUID> subtreeIDs;
                CollectSubtreeNodeUUIDs(node, subtreeIDs);
                for (const UUID sid : subtreeIDs) {
                    explicitlyRemovedSubtrees.insert(static_cast<u64>(sid));
                }
                return;
            }
            for (const auto& ch : node.Children) {
                computeRemoved(ch);
            }
        };
        computeRemoved(composed.ComposedDocument.RootNode);

        SceneData* sceneData = rootEntity.GetSceneData();
        auto& registry = sceneData->GetRegistry();
        const auto codecs = ComponentCodecRegistry::Get().GetRegisteredCodecs();
        std::string writeError;
        SceneCodecUserContext userCtx{ context, physicsScene, false, &writeError };

        std::vector<const PrefabNode*> baseNodes;
        std::unordered_map<u64, const PrefabNode*> baseByUUID;
        FlattenComposedNodesConst(composed.ComposedDocument.RootNode, baseNodes, baseByUUID);

        for (const PrefabNode* baseNode : baseNodes) {
            const auto liveIt = liveByNodeUUID.find(static_cast<u64>(baseNode->NodeUUID));
            if (liveIt == liveByNodeUUID.end()) continue;

            Entity liveEntity = liveIt->second;
            const entt::entity liveHandle = static_cast<entt::entity>(liveEntity);
            const bool isRoot = (liveEntity == rootEntity);

            std::map<std::string, ComponentPropertyTree> liveTrees;
            ComponentWriteContext writeCtx{ registry, liveHandle, &userCtx, true };
            for (const auto& reg : codecs) {
                if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) continue;
                const std::string_view compName = reg->Codec->GetComponentName();
                if (compName == "HierarchyComponent" || compName == "PrefabInstanceComponent") continue;
                if (!reg->Codec->HasComponent(registry, liveHandle)) continue;
                ComponentPropertyTree tree;
                tree.ComponentName = std::string(compName);
                if (!reg->Codec->WritePropertyTree(writeCtx, tree)) {
                    if (outError) *outError = "Failed snapshotting component " + std::string(compName);
                    return false;
                }
                liveTrees.emplace(tree.ComponentName, std::move(tree));
            }

            std::map<std::string, ComponentPropertyTree> remappedBase =
                BuildRemappedNodeComponents(*baseNode, nodeToSceneUUID);

            // Detect added and removed components vs base.
            for (const auto& [compName, baseTree] : remappedBase) {
                (void)baseTree;
                if (isRoot && (compName == "TagComponent" || compName == "TransformComponent")) continue;
                if (!liveTrees.contains(compName)) {
                    PrefabComponentOverride co;
                    co.TargetNodeUUID = baseNode->NodeUUID;
                    co.ComponentName = compName;
                    co.Added = false;
                    outDelta.ComponentOverrides.push_back(std::move(co));
                }
            }
            for (const auto& [compName, liveTree] : liveTrees) {
                if (isRoot && (compName == "TagComponent" || compName == "TransformComponent")) continue;
                if (!remappedBase.contains(compName)) {
                    PrefabComponentOverride co;
                    co.TargetNodeUUID = baseNode->NodeUUID;
                    co.ComponentName = compName;
                    co.Added = true;
                    co.InitialValues = liveTree;
                    outDelta.ComponentOverrides.push_back(std::move(co));
                }
            }

            // Detect property diffs on shared components.
            for (const auto& [compName, baseTree] : remappedBase) {
                if (isRoot && (compName == "TagComponent" || compName == "TransformComponent")) continue;
                const auto liveCompIt = liveTrees.find(compName);
                if (liveCompIt == liveTrees.end()) continue;
                std::vector<PropertyOverrideOp> ops;
                SceneComponentCodec::DiffComponentTree(baseTree, liveCompIt->second, ops);
                for (auto& op : ops) {
                    PrefabPropertyOverride po;
                    po.TargetNodeUUID = baseNode->NodeUUID;
                    po.ComponentName = compName;
                    po.PropertyPath = std::move(op.PropertyPath);
                    po.Value = std::move(op.Value);
                    po.Remove = op.Remove;
                    outDelta.PropertyOverrides.push_back(std::move(po));
                }
            }
        }

        // Preserve overrides in rootPic that targeted base nodes already missing at compose time or previously unresolved.
        for (const auto& oldPo : rootPic.PropertyOverrides) {
            if (!baseByUUID.contains(static_cast<u64>(oldPo.TargetNodeUUID))) {
                AppendUniqueUnresolved(outDelta.UnresolvedOverrides, PrefabUnresolvedOverride{
                    oldPo.TargetNodeUUID,
                    oldPo.ComponentName,
                    oldPo.PropertyPath,
                    oldPo.Value,
                    oldPo.Remove,
                    "Target node missing from base prefab"
                });
            }
        }
        return true;
    }

    bool PrefabComposer::ExpandScenePrefabInstance(
        Entity rootEntity,
        SceneData* targetSceneData,
        PhysicsScene* physicsScene,
        const SceneSerializerContext* context,
        const std::filesystem::path& sceneOwnerPath,
        bool createPhysicsBodies,
        std::vector<std::pair<Entity, std::vector<Entity>>>* outAuthoredChildOrder,
        std::string* outError) {
        if (!rootEntity || !targetSceneData || !rootEntity.HasComponent<PrefabInstanceComponent>()) {
            if (outError) *outError = "Invalid root entity for scene prefab expansion";
            return false;
        }
        RegisterRuntimeComponentCodecs();

        const PrefabInstanceComponent parsedPic = rootEntity.GetComponent<PrefabInstanceComponent>();
        if (!parsedPic.IsRoot) {
            if (outError) *outError = "Cannot expand non-root PrefabInstanceComponent";
            return false;
        }

        ComposedPrefabResult composed;
        if (!ResolveBaseComposition(parsedPic, sceneOwnerPath, composed, outError)) {
            return false;
        }

        const PrefabNode& baseRoot = composed.ComposedDocument.RootNode;
        const std::unordered_set<u64> removedSet = [&]() {
            std::unordered_set<u64> s;
            for (const UUID id : parsedPic.RemovedNodeUUIDs) {
                if (id != baseRoot.NodeUUID) s.insert(static_cast<u64>(id));
            }
            return s;
        }();

        // Filter out removed subtrees from composed hierarchy.
        std::vector<const PrefabNode*> activeNodes;
        std::unordered_map<u64, const PrefabNode*> activeByNodeUUID;
        std::function<void(const PrefabNode&)> collectActive = [&](const PrefabNode& node) {
            if (&node != &baseRoot && removedSet.contains(static_cast<u64>(node.NodeUUID))) return;
            activeNodes.push_back(&node);
            activeByNodeUUID.emplace(static_cast<u64>(node.NodeUUID), &node);
            for (const auto& ch : node.Children) {
                collectActive(ch);
            }
        };
        collectActive(baseRoot);

        Scene* runtimeScene = dynamic_cast<Scene*>(targetSceneData);
        auto& registry = targetSceneData->GetRegistry();

        // Preserve scene-authored root Tag, Transform, and Hierarchy settings parsed in Pass 1.
        const std::string preservedRootTag = rootEntity.HasComponent<TagComponent>()
            ? rootEntity.GetComponent<TagComponent>().Tag
            : baseRoot.Tag;
        const TransformComponent preservedRootTransform = rootEntity.HasComponent<TransformComponent>()
            ? rootEntity.GetComponent<TransformComponent>()
            : baseRoot.Transform;
        const entt::entity preservedRootParent = rootEntity.HasComponent<HierarchyComponent>()
            ? rootEntity.GetComponent<HierarchyComponent>().Parent
            : entt::null;
        const bool preservedRootInheritT = rootEntity.HasComponent<HierarchyComponent>()
            ? rootEntity.GetComponent<HierarchyComponent>().InheritTransform
            : baseRoot.InheritTransform;
        const bool preservedRootInheritS = rootEntity.HasComponent<HierarchyComponent>()
            ? rootEntity.GetComponent<HierarchyComponent>().InheritScale
            : baseRoot.InheritScale;

        std::vector<Entity> createdChildren;
        auto rollbackChildren = [&]() {
            for (auto it = createdChildren.rbegin(); it != createdChildren.rend(); ++it) {
                if (*it && registry.valid(static_cast<entt::entity>(*it))) {
                    if (runtimeScene) runtimeScene->DestroyEntity(*it, physicsScene);
                    else targetSceneData->DestroyEntity(*it);
                }
            }
        };

        std::unordered_map<u64, u64> nodeToSceneUUID;
        std::unordered_map<u64, Entity> nodeToEntity;
        const UUID rootSceneUUID = rootEntity.GetUUID();
        nodeToSceneUUID.emplace(static_cast<u64>(baseRoot.NodeUUID), static_cast<u64>(rootSceneUUID));
        nodeToEntity.emplace(static_cast<u64>(baseRoot.NodeUUID), rootEntity);

        std::unordered_set<u64> reservedSceneIDs;
        reservedSceneIDs.insert(static_cast<u64>(rootSceneUUID));

        // Pre-allocate all non-root member entities preserving recorded NodeEntityUUIDMap IDs where possible.
        for (size_t i = 1; i < activeNodes.size(); ++i) {
            const PrefabNode* node = activeNodes[i];
            const u64 nodeID = static_cast<u64>(node->NodeUUID);
            u64 desiredSceneID = 0;
            if (const auto mIt = parsedPic.NodeEntityUUIDMap.find(node->NodeUUID);
                mIt != parsedPic.NodeEntityUUIDMap.end()) {
                const u64 candidate = static_cast<u64>(mIt->second);
                if (candidate != 0 && !reservedSceneIDs.contains(candidate) && !targetSceneData->GetEntityByUUID(UUID(candidate))) {
                    desiredSceneID = candidate;
                }
            }
            if (desiredSceneID == 0) {
                do {
                    desiredSceneID = static_cast<u64>(UUID());
                } while (desiredSceneID == 0 || reservedSceneIDs.contains(desiredSceneID) || targetSceneData->GetEntityByUUID(UUID(desiredSceneID)));
            }
            reservedSceneIDs.insert(desiredSceneID);

            Entity childEnt = targetSceneData->CreateEntityWithUUID(UUID(desiredSceneID), node->Tag.empty() ? "Entity" : node->Tag);
            if (!childEnt) {
                rollbackChildren();
                if (outError) *outError = "Failed creating prefab member entity";
                return false;
            }
            createdChildren.push_back(childEnt);
            nodeToSceneUUID.emplace(nodeID, desiredSceneID);
            nodeToEntity.emplace(nodeID, childEnt);
        }

        // Build per-node effective component map (Base -> internal EntityRef remap -> ComponentOverrides -> PropertyOverrides).
        std::unordered_map<u64, std::map<std::string, ComponentPropertyTree>> effectiveComps;
        for (const PrefabNode* node : activeNodes) {
            effectiveComps.emplace(
                static_cast<u64>(node->NodeUUID),
                BuildRemappedNodeComponents(*node, nodeToSceneUUID));
        }

        std::vector<PrefabUnresolvedOverride> mergedUnresolved = composed.UnresolvedOverrides;
        for (const auto& uo : parsedPic.UnresolvedOverrides) {
            AppendUniqueUnresolved(mergedUnresolved, uo);
        }

        for (const auto& co : parsedPic.ComponentOverrides) {
            if (co.ComponentName == "HierarchyComponent" || co.ComponentName == "PrefabInstanceComponent") continue;
            const auto nodeIt = effectiveComps.find(static_cast<u64>(co.TargetNodeUUID));
            if (nodeIt == effectiveComps.end()) {
                AppendUniqueUnresolved(mergedUnresolved, PrefabUnresolvedOverride{
                    co.TargetNodeUUID,
                    co.ComponentName,
                    "",
                    PropertyValue::Null(),
                    !co.Added,
                    "Target node missing from base prefab"
                });
                continue;
            }
            if (co.Added) {
                ComponentPropertyTree tree = co.InitialValues;
                if (tree.ComponentName.empty()) tree.ComponentName = co.ComponentName;
                nodeIt->second[co.ComponentName] = std::move(tree);
            } else {
                if (nodeIt->second.erase(co.ComponentName) == 0) {
                    AppendUniqueUnresolved(mergedUnresolved, PrefabUnresolvedOverride{
                        co.TargetNodeUUID,
                        co.ComponentName,
                        "",
                        PropertyValue::Null(),
                        true,
                        "Target component missing from base node"
                    });
                }
            }
        }

        for (const auto& po : parsedPic.PropertyOverrides) {
            if (po.ComponentName == "HierarchyComponent" || po.ComponentName == "PrefabInstanceComponent") continue;
            const auto nodeIt = effectiveComps.find(static_cast<u64>(po.TargetNodeUUID));
            if (nodeIt == effectiveComps.end()) {
                AppendUniqueUnresolved(mergedUnresolved, PrefabUnresolvedOverride{
                    po.TargetNodeUUID,
                    po.ComponentName,
                    po.PropertyPath,
                    po.Value,
                    po.Remove,
                    "Target node missing from base prefab"
                });
                continue;
            }
            const auto compIt = nodeIt->second.find(po.ComponentName);
            if (compIt == nodeIt->second.end()) {
                AppendUniqueUnresolved(mergedUnresolved, PrefabUnresolvedOverride{
                    po.TargetNodeUUID,
                    po.ComponentName,
                    po.PropertyPath,
                    po.Value,
                    po.Remove,
                    "Target component missing from base node"
                });
                continue;
            }
            SceneComponentCodec::ApplyComponentPatch(compIt->second, {
                PropertyOverrideOp{ po.ComponentName, po.PropertyPath, po.Value, po.Remove }
            });
        }

        const UUID sourceUUID = static_cast<u64>(composed.ComposedDocument.AssetUUID) != 0
            ? composed.ComposedDocument.AssetUUID
            : (static_cast<u64>(parsedPic.SourceUUID) != 0 ? parsedPic.SourceUUID : baseRoot.NodeUUID);
        std::string effectiveSourcePath = parsedPic.SourceAssetPath;
        if (effectiveSourcePath.empty() && !composed.ComposedDocument.SourcePath.empty()) {
            std::string relRef;
            if (FileSystem::MakeAssetReference(composed.ComposedDocument.SourcePath, relRef)) {
                effectiveSourcePath = std::move(relRef);
            } else {
                effectiveSourcePath = PathToUtf8(composed.ComposedDocument.SourcePath);
            }
        }

        SceneCodecUserContext userCtx{ context, physicsScene, false, nullptr };

        for (size_t i = 0; i < activeNodes.size(); ++i) {
            const PrefabNode* node = activeNodes[i];
            Entity entity = nodeToEntity.at(static_cast<u64>(node->NodeUUID));
            const entt::entity entHandle = static_cast<entt::entity>(entity);
            ComponentReadContext readCtx{ registry, entHandle, &userCtx, true, nullptr };

            const auto& nodeComps = effectiveComps.at(static_cast<u64>(node->NodeUUID));
            if (i == 0) {
                for (const auto& [compName, compTree] : nodeComps) {
                    if (compName == "TagComponent" || compName == "TransformComponent") continue;
                    ComponentPropertyTree resolved = compTree;
                    if (resolved.ComponentName.empty()) resolved.ComponentName = compName;
                    if (!SceneComponentCodec::ReadComponentTree(readCtx, resolved)) {
                        rollbackChildren();
                        if (outError) *outError = "Failed deserializing component " + compName + " on prefab root";
                        return false;
                    }
                }
                if (entity.HasComponent<TagComponent>()) {
                    entity.GetComponent<TagComponent>().Tag = preservedRootTag;
                }
                if (entity.HasComponent<TransformComponent>()) {
                    entity.GetComponent<TransformComponent>() = preservedRootTransform;
                }
            } else {
                RestoreAllManagedComponentsFromMap(entity, nodeComps, readCtx);
                if (!nodeComps.contains("TagComponent") && entity.HasComponent<TagComponent>()) {
                    entity.GetComponent<TagComponent>().Tag = node->Tag;
                }
                if (!nodeComps.contains("TransformComponent")) {
                    auto& tc = entity.HasComponent<TransformComponent>()
                        ? entity.GetComponent<TransformComponent>()
                        : entity.AddComponent<TransformComponent>();
                    tc = node->Transform;
                }
            }

            // Stamp/refresh PrefabInstanceComponent provenance on root & members.
            auto& pic = entity.AddOrReplaceComponent<PrefabInstanceComponent>(
                effectiveSourcePath,
                sourceUUID,
                node->NodeUUID,
                (i == 0),
                (i == 0));
            if (i == 0) {
                pic.NodeEntityUUIDMap.clear();
                for (const auto& [nID, sID] : nodeToSceneUUID) {
                    pic.NodeEntityUUIDMap.emplace(UUID(nID), UUID(sID));
                }
                pic.UnresolvedOverrides = std::move(mergedUnresolved);
            }

            ApplyPostComponentBindings(
                entity,
                *targetSceneData,
                runtimeScene,
                physicsScene,
                context,
                composed.ComposedDocument.SourcePath,
                createPhysicsBodies);

            for (const auto& sec : node->PassiveSections) {
                bool handled = false;
                if (context && context->CustomSectionDeserializer) {
                    handled = context->CustomSectionDeserializer(entity, sec.SectionName, sec.Lines);
                }
                if (!handled) {
                    targetSceneData->StorePassiveSection(entity, sec.SectionName, sec.Lines);
                }
            }
        }

        // Link internal hierarchy and capture authored child order.
        for (size_t i = 0; i < activeNodes.size(); ++i) {
            const PrefabNode* node = activeNodes[i];
            Entity entity = nodeToEntity.at(static_cast<u64>(node->NodeUUID));
            auto& hc = entity.HasComponent<HierarchyComponent>()
                ? entity.GetComponent<HierarchyComponent>()
                : entity.AddComponent<HierarchyComponent>();
            if (i == 0) {
                hc.Parent = preservedRootParent;
                hc.InheritTransform = preservedRootInheritT;
                hc.InheritScale = preservedRootInheritS;
            } else {
                hc.InheritTransform = node->InheritTransform;
                hc.InheritScale = node->InheritScale;
                const auto pIt = nodeToEntity.find(static_cast<u64>(node->ParentUUID));
                hc.Parent = (pIt != nodeToEntity.end()) ? static_cast<entt::entity>(pIt->second) : entt::null;
            }

            std::vector<Entity> authoredChildren;
            for (const auto& child : node->Children) {
                const auto cIt = nodeToEntity.find(static_cast<u64>(child.NodeUUID));
                if (cIt != nodeToEntity.end()) {
                    const entt::entity chHandle = static_cast<entt::entity>(cIt->second);
                    if (std::find(hc.Children.begin(), hc.Children.end(), chHandle) == hc.Children.end()) {
                        hc.Children.push_back(chHandle);
                    }
                    authoredChildren.push_back(cIt->second);
                }
            }
            if (outAuthoredChildOrder && !authoredChildren.empty()) {
                outAuthoredChildOrder->emplace_back(entity, std::move(authoredChildren));
            }
        }

        return true;
    }

    bool PrefabComposer::RevertProperty(Entity targetEntity,
                                        std::string_view componentName,
                                        std::string_view propertyPath,
                                        PhysicsScene* physicsScene,
                                        const SceneSerializerContext* context,
                                        std::string* outError) {
        if (!targetEntity || !targetEntity.GetSceneData() || !targetEntity.HasComponent<PrefabInstanceComponent>()) {
            if (outError) *outError = "Target entity is not part of a PrefabInstance";
            return false;
        }
        Entity rootEntity = FindPrefabInstanceRoot(targetEntity);
        if (!rootEntity) {
            if (outError) *outError = "Could not locate PrefabInstance root";
            return false;
        }

        ComposedPrefabResult composed;
        if (!ResolveBaseComposition(rootEntity.GetComponent<PrefabInstanceComponent>(), {}, composed, outError)) {
            return false;
        }

        const UUID targetNodeUUID = targetEntity.GetComponent<PrefabInstanceComponent>().InstanceNodeUUID;
        const PrefabNode* baseNode = FindNodeConst(composed.ComposedDocument.RootNode, targetNodeUUID);
        if (!baseNode) {
            if (outError) *outError = "Target node no longer exists in base prefab";
            return false;
        }
        const auto* baseCompTree = baseNode->FindComponent(componentName);
        if (!baseCompTree) {
            if (outError) *outError = "Target component does not exist on base node";
            return false;
        }

        std::vector<Entity> members;
        CollectPrefabInstanceMembers(rootEntity, members);
        std::unordered_map<u64, u64> nodeToSceneUUID;
        for (Entity m : members) {
            if (m.HasComponent<PrefabInstanceComponent>() && m.HasComponent<IDComponent>()) {
                nodeToSceneUUID.emplace(
                    static_cast<u64>(m.GetComponent<PrefabInstanceComponent>().InstanceNodeUUID),
                    static_cast<u64>(m.GetUUID()));
            }
        }

        ComponentPropertyTree remappedBase = *baseCompTree;
        if (remappedBase.ComponentName.empty()) remappedBase.ComponentName = std::string(componentName);
        RemapPropertyTreeEntityRefs(remappedBase, nodeToSceneUUID);

        RegisterRuntimeComponentCodecs();
        SceneData* sceneData = targetEntity.GetSceneData();
        Scene* runtimeScene = dynamic_cast<Scene*>(sceneData);
        auto& registry = sceneData->GetRegistry();
        const entt::entity entHandle = static_cast<entt::entity>(targetEntity);

        std::string writeError;
        SceneCodecUserContext userCtx{ context, physicsScene, false, &writeError };
        ComponentPropertyTree liveTree;
        liveTree.ComponentName = std::string(componentName);
        const auto reg = ComponentCodecRegistry::Get().FindCodec(componentName);
        if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) {
            if (outError) *outError = "Unsupported component codec: " + std::string(componentName);
            return false;
        }
        if (reg->Codec->HasComponent(registry, entHandle)) {
            ComponentWriteContext writeCtx{ registry, entHandle, &userCtx, true };
            if (!reg->Codec->WritePropertyTree(writeCtx, liveTree)) {
                if (outError) *outError = "Failed reading live component property tree";
                return false;
            }
        } else {
            liveTree = remappedBase;
        }

        const auto basePropIt = remappedBase.Properties.find(std::string(propertyPath));
        PropertyOverrideOp revertOp;
        revertOp.ComponentName = std::string(componentName);
        revertOp.PropertyPath = std::string(propertyPath);
        if (basePropIt != remappedBase.Properties.end()) {
            revertOp.Value = basePropIt->second;
            revertOp.Remove = false;
        } else {
            revertOp.Value = PropertyValue::Null();
            revertOp.Remove = true;
        }
        SceneComponentCodec::ApplyComponentPatch(liveTree, { revertOp });

        ComponentReadContext readCtx{ registry, entHandle, &userCtx, true, nullptr };
        if (!SceneComponentCodec::ReadComponentTree(readCtx, liveTree)) {
            if (outError) *outError = "Failed applying reverted property to component";
            return false;
        }

        const bool rebuildPhysics = (componentName == "TransformComponent" ||
                                     componentName == "RigidBody3D" ||
                                     componentName == "CollisionShape3D" ||
                                     componentName == "CompoundCollider3D" ||
                                     (componentName == "MeshInstance3D" &&
                                      targetEntity.HasComponent<RigidBody3D>() &&
                                      (targetEntity.HasComponent<CollisionShape3D>() ||
                                       targetEntity.HasComponent<CompoundCollider3D>())));
        sceneData->PropagateEntityState();
        sceneData->UpdateWorldTransforms();

        ApplyPostComponentBindings(
            targetEntity,
            *sceneData,
            runtimeScene,
            physicsScene,
            context,
            composed.ComposedDocument.SourcePath,
            rebuildPhysics);

        auto& rootPic = rootEntity.GetComponent<PrefabInstanceComponent>();
        rootPic.PropertyOverrides.erase(
            std::remove_if(rootPic.PropertyOverrides.begin(), rootPic.PropertyOverrides.end(), [&](const auto& po) {
                return po.TargetNodeUUID == targetNodeUUID &&
                       po.ComponentName == componentName &&
                       po.PropertyPath == propertyPath;
            }),
            rootPic.PropertyOverrides.end());
        return true;
    }

    bool PrefabComposer::RevertComponent(Entity targetEntity,
                                         std::string_view componentName,
                                         PhysicsScene* physicsScene,
                                         const SceneSerializerContext* context,
                                         std::string* outError) {
        if (!targetEntity || !targetEntity.GetSceneData() || !targetEntity.HasComponent<PrefabInstanceComponent>()) {
            if (outError) *outError = "Target entity is not part of a PrefabInstance";
            return false;
        }
        Entity rootEntity = FindPrefabInstanceRoot(targetEntity);
        if (!rootEntity) {
            if (outError) *outError = "Could not locate PrefabInstance root";
            return false;
        }

        ComposedPrefabResult composed;
        if (!ResolveBaseComposition(rootEntity.GetComponent<PrefabInstanceComponent>(), {}, composed, outError)) {
            return false;
        }

        const UUID targetNodeUUID = targetEntity.GetComponent<PrefabInstanceComponent>().InstanceNodeUUID;
        const PrefabNode* baseNode = FindNodeConst(composed.ComposedDocument.RootNode, targetNodeUUID);
        if (!baseNode) {
            if (outError) *outError = "Target node no longer exists in base prefab";
            return false;
        }

        RegisterRuntimeComponentCodecs();
        SceneData* sceneData = targetEntity.GetSceneData();
        Scene* runtimeScene = dynamic_cast<Scene*>(sceneData);
        auto& registry = sceneData->GetRegistry();
        const entt::entity entHandle = static_cast<entt::entity>(targetEntity);

        const auto reg = ComponentCodecRegistry::Get().FindCodec(componentName);
        if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) {
            if (outError) *outError = "Unsupported component codec: " + std::string(componentName);
            return false;
        }

        const auto* baseCompTree = baseNode->FindComponent(componentName);
        if (!baseCompTree) {
            if (physicsScene && runtimeScene &&
                (componentName == "RigidBody3D" || componentName == "CollisionShape3D" || componentName == "CompoundCollider3D")) {
                ScenePhysicsBridge::TeardownEntityPhysics(*runtimeScene, entHandle, physicsScene);
            }
            if (reg->Codec->HasComponent(registry, entHandle)) {
                reg->Codec->RemoveComponent(registry, entHandle);
            }
            sceneData->PropagateEntityState();
            sceneData->UpdateWorldTransforms();
            if (physicsScene && runtimeScene &&
                (componentName == "CollisionShape3D" || componentName == "CompoundCollider3D")) {
                const entt::entity physicsTarget = targetEntity.HasComponent<RigidBody3D>()
                    ? entHandle
                    : ScenePhysicsBridge::FindOwningRigidBodyEntity(*runtimeScene, entHandle);
                if (physicsTarget != entt::null) {
                    ScenePhysicsBridge::RebuildBodyForEntity(*runtimeScene, physicsTarget, physicsScene);
                }
            }
        } else {
            std::vector<Entity> members;
            CollectPrefabInstanceMembers(rootEntity, members);
            std::unordered_map<u64, u64> nodeToSceneUUID;
            for (Entity m : members) {
                if (m.HasComponent<PrefabInstanceComponent>() && m.HasComponent<IDComponent>()) {
                    nodeToSceneUUID.emplace(
                        static_cast<u64>(m.GetComponent<PrefabInstanceComponent>().InstanceNodeUUID),
                        static_cast<u64>(m.GetUUID()));
                }
            }
            ComponentPropertyTree remappedBase = *baseCompTree;
            if (remappedBase.ComponentName.empty()) remappedBase.ComponentName = std::string(componentName);
            RemapPropertyTreeEntityRefs(remappedBase, nodeToSceneUUID);

            SceneCodecUserContext userCtx{ context, physicsScene, false, nullptr };
            ComponentReadContext readCtx{ registry, entHandle, &userCtx, true, nullptr };
            if (!SceneComponentCodec::ReadComponentTree(readCtx, remappedBase)) {
                if (outError) *outError = "Failed restoring component from base prefab";
                return false;
            }
            sceneData->PropagateEntityState();
            sceneData->UpdateWorldTransforms();
            const bool rebuildPhysics = (componentName == "TransformComponent" ||
                                         componentName == "RigidBody3D" ||
                                         componentName == "CollisionShape3D" ||
                                         componentName == "CompoundCollider3D" ||
                                         (componentName == "MeshInstance3D" &&
                                          targetEntity.HasComponent<RigidBody3D>() &&
                                          (targetEntity.HasComponent<CollisionShape3D>() ||
                                           targetEntity.HasComponent<CompoundCollider3D>())));
            ApplyPostComponentBindings(
                targetEntity,
                *sceneData,
                runtimeScene,
                physicsScene,
                context,
                composed.ComposedDocument.SourcePath,
                rebuildPhysics);
        }

        auto& rootPic = rootEntity.GetComponent<PrefabInstanceComponent>();
        rootPic.ComponentOverrides.erase(
            std::remove_if(rootPic.ComponentOverrides.begin(), rootPic.ComponentOverrides.end(), [&](const auto& co) {
                return co.TargetNodeUUID == targetNodeUUID && co.ComponentName == componentName;
            }),
            rootPic.ComponentOverrides.end());
        rootPic.PropertyOverrides.erase(
            std::remove_if(rootPic.PropertyOverrides.begin(), rootPic.PropertyOverrides.end(), [&](const auto& po) {
                return po.TargetNodeUUID == targetNodeUUID && po.ComponentName == componentName;
            }),
            rootPic.PropertyOverrides.end());
        return true;
    }

    bool PrefabComposer::RevertAllOverrides(Entity rootEntity,
                                            PhysicsScene* physicsScene,
                                            const SceneSerializerContext* context,
                                            bool preserveRootTransform,
                                            std::string* outError) {
        if (!rootEntity || !rootEntity.GetSceneData() || !rootEntity.HasComponent<PrefabInstanceComponent>()) {
            if (outError) *outError = "Invalid prefab instance root entity";
            return false;
        }
        auto& rootPic = rootEntity.GetComponent<PrefabInstanceComponent>();
        if (!rootPic.IsRoot) {
            if (outError) *outError = "Entity is not a PrefabInstance root";
            return false;
        }

        ComposedPrefabResult composed;
        if (!ResolveBaseComposition(rootPic, {}, composed, outError)) {
            return false;
        }

        RegisterRuntimeComponentCodecs();
        SceneData* sceneData = rootEntity.GetSceneData();
        Scene* runtimeScene = dynamic_cast<Scene*>(sceneData);
        auto& registry = sceneData->GetRegistry();

        const TransformComponent preservedTransform = rootEntity.HasComponent<TransformComponent>()
            ? rootEntity.GetComponent<TransformComponent>()
            : composed.ComposedDocument.RootNode.Transform;

        // Collect existing live members to reuse their scene entity UUIDs and Handles when reverting.
        std::vector<Entity> liveMembers;
        CollectPrefabInstanceMembers(rootEntity, liveMembers);
        std::unordered_map<u64, Entity> existingByNodeUUID;
        std::unordered_set<u64> reservedIDs;
        for (Entity m : liveMembers) {
            if (m.HasComponent<PrefabInstanceComponent>() && m.HasComponent<IDComponent>()) {
                const u64 nID = static_cast<u64>(m.GetComponent<PrefabInstanceComponent>().InstanceNodeUUID);
                if (nID != 0 && !existingByNodeUUID.contains(nID)) {
                    existingByNodeUUID.emplace(nID, m);
                }
                reservedIDs.insert(static_cast<u64>(m.GetUUID()));
            }
        }

        std::vector<const PrefabNode*> baseNodes;
        std::unordered_map<u64, const PrefabNode*> baseByUUID;
        FlattenComposedNodesConst(composed.ComposedDocument.RootNode, baseNodes, baseByUUID);

        // Destroy stale members no longer in base prefab cleanly while rescuing scene-added children if needed?
        for (Entity m : liveMembers) {
            if (m == rootEntity) continue;
            const u64 nID = m.HasComponent<PrefabInstanceComponent>()
                ? static_cast<u64>(m.GetComponent<PrefabInstanceComponent>().InstanceNodeUUID)
                : 0ull;
            if (nID == 0 || !baseByUUID.contains(nID)) {
                if (runtimeScene) runtimeScene->DestroyEntity(m, physicsScene);
                else sceneData->DestroyEntity(m);
            }
        }

        std::unordered_map<u64, u64> nodeToSceneUUID;
        std::unordered_map<u64, Entity> nodeToEntity;
        nodeToSceneUUID.emplace(static_cast<u64>(composed.ComposedDocument.RootNode.NodeUUID), static_cast<u64>(rootEntity.GetUUID()));
        nodeToEntity.emplace(static_cast<u64>(composed.ComposedDocument.RootNode.NodeUUID), rootEntity);

        for (size_t i = 1; i < baseNodes.size(); ++i) {
            const PrefabNode* node = baseNodes[i];
            const u64 nodeID = static_cast<u64>(node->NodeUUID);
            Entity memberEnt;
            if (const auto exIt = existingByNodeUUID.find(nodeID);
                exIt != existingByNodeUUID.end() && registry.valid(static_cast<entt::entity>(exIt->second))) {
                memberEnt = exIt->second;
            } else {
                u64 newID = 0;
                if (const auto mapIt = rootPic.NodeEntityUUIDMap.find(node->NodeUUID);
                    mapIt != rootPic.NodeEntityUUIDMap.end()) {
                    const u64 cand = static_cast<u64>(mapIt->second);
                    if (cand != 0 && !reservedIDs.contains(cand) && !sceneData->GetEntityByUUID(UUID(cand))) {
                        newID = cand;
                    }
                }
                if (newID == 0) {
                    do {
                        newID = static_cast<u64>(UUID());
                    } while (newID == 0 || reservedIDs.contains(newID) || sceneData->GetEntityByUUID(UUID(newID)));
                }
                reservedIDs.insert(newID);
                memberEnt = sceneData->CreateEntityWithUUID(UUID(newID), node->Tag.empty() ? "Entity" : node->Tag);
            }
            nodeToSceneUUID.emplace(nodeID, static_cast<u64>(memberEnt.GetUUID()));
            nodeToEntity.emplace(nodeID, memberEnt);
        }

        const UUID sourceUUID = static_cast<u64>(composed.ComposedDocument.AssetUUID) != 0
            ? composed.ComposedDocument.AssetUUID
            : composed.ComposedDocument.RootNode.NodeUUID;

        SceneCodecUserContext userCtx{ context, physicsScene, false, nullptr };
        for (size_t i = 0; i < baseNodes.size(); ++i) {
            const PrefabNode* node = baseNodes[i];
            Entity ent = nodeToEntity.at(static_cast<u64>(node->NodeUUID));
            const entt::entity handle = static_cast<entt::entity>(ent);
            ComponentReadContext readCtx{ registry, handle, &userCtx, true, nullptr };

            const auto remappedComps = BuildRemappedNodeComponents(*node, nodeToSceneUUID);
            RestoreAllManagedComponentsFromMap(ent, remappedComps, readCtx);
            if (!remappedComps.contains("TagComponent") && ent.HasComponent<TagComponent>()) {
                ent.GetComponent<TagComponent>().Tag = node->Tag;
            }
            if (!remappedComps.contains("TransformComponent")) {
                auto& tc = ent.HasComponent<TransformComponent>()
                    ? ent.GetComponent<TransformComponent>()
                    : ent.AddComponent<TransformComponent>();
                tc = node->Transform;
            }
            if (i == 0 && preserveRootTransform && ent.HasComponent<TransformComponent>()) {
                ent.GetComponent<TransformComponent>() = preservedTransform;
            }

            auto& pic = ent.AddOrReplaceComponent<PrefabInstanceComponent>(
                rootPic.SourceAssetPath,
                sourceUUID,
                node->NodeUUID,
                (i == 0),
                (i == 0 && rootPic.IsDeltaInstance));
            if (i == 0) {
                pic.NodeEntityUUIDMap.clear();
                for (const auto& [nID, sID] : nodeToSceneUUID) {
                    pic.NodeEntityUUIDMap.emplace(UUID(nID), UUID(sID));
                }
                pic.UnresolvedOverrides = composed.UnresolvedOverrides;
            }

            ApplyPostComponentBindings(
                ent,
                *sceneData,
                runtimeScene,
                physicsScene,
                context,
                composed.ComposedDocument.SourcePath,
                false);
        }

        // Rebuild internal prefab hierarchy while keeping any external scene children on members intact.
        for (size_t i = 0; i < baseNodes.size(); ++i) {
            const PrefabNode* node = baseNodes[i];
            Entity ent = nodeToEntity.at(static_cast<u64>(node->NodeUUID));
            auto& hc = ent.HasComponent<HierarchyComponent>()
                ? ent.GetComponent<HierarchyComponent>()
                : ent.AddComponent<HierarchyComponent>();
            if (i > 0) {
                hc.InheritTransform = node->InheritTransform;
                hc.InheritScale = node->InheritScale;
                const auto pIt = nodeToEntity.find(static_cast<u64>(node->ParentUUID));
                hc.Parent = (pIt != nodeToEntity.end()) ? static_cast<entt::entity>(pIt->second) : entt::null;
            }
            std::vector<entt::entity> extraSceneChildren;
            for (const entt::entity chHandle : hc.Children) {
                if (chHandle == entt::null || !registry.valid(chHandle)) continue;
                const bool isPrefabMember = registry.all_of<PrefabInstanceComponent>(chHandle) &&
                    !registry.get<PrefabInstanceComponent>(chHandle).IsRoot;
                if (!isPrefabMember) extraSceneChildren.push_back(chHandle);
            }
            hc.Children.clear();
            for (const auto& childNode : node->Children) {
                const auto cIt = nodeToEntity.find(static_cast<u64>(childNode.NodeUUID));
                if (cIt != nodeToEntity.end()) hc.Children.push_back(static_cast<entt::entity>(cIt->second));
            }
            for (const entt::entity ex : extraSceneChildren) {
                hc.Children.push_back(ex);
            }
        }

        sceneData->PropagateEntityState();
        sceneData->UpdateWorldTransforms();

        // Restore authored child ordering on base nodes after UpdateWorldTransforms().
        for (const PrefabNode* node : baseNodes) {
            Entity ent = nodeToEntity.at(static_cast<u64>(node->NodeUUID));
            if (!ent.HasComponent<HierarchyComponent>()) continue;
            auto& hc = ent.GetComponent<HierarchyComponent>();
            std::vector<entt::entity> extraSceneChildren;
            for (const entt::entity chHandle : hc.Children) {
                if (chHandle == entt::null || !registry.valid(chHandle)) continue;
                const bool isPrefabMember = registry.all_of<PrefabInstanceComponent>(chHandle) &&
                    !registry.get<PrefabInstanceComponent>(chHandle).IsRoot;
                if (!isPrefabMember) extraSceneChildren.push_back(chHandle);
            }
            hc.Children.clear();
            for (const auto& childNode : node->Children) {
                const auto cIt = nodeToEntity.find(static_cast<u64>(childNode.NodeUUID));
                if (cIt != nodeToEntity.end()) hc.Children.push_back(static_cast<entt::entity>(cIt->second));
            }
            for (const entt::entity ex : extraSceneChildren) {
                hc.Children.push_back(ex);
            }
        }
        if (physicsScene && runtimeScene) {
            for (const PrefabNode* node : baseNodes) {
                Entity ent = nodeToEntity.at(static_cast<u64>(node->NodeUUID));
                const entt::entity entHandle = static_cast<entt::entity>(ent);
                SceneJointBridge::TeardownEntityJoints(*runtimeScene, entHandle, physicsScene);
                SceneRagdollBridge::TeardownEntityRagdoll(*runtimeScene, entHandle);
                ScenePhysicsBridge::TeardownEntityPhysics(*runtimeScene, entHandle, physicsScene);
                ScenePhysicsBridge::CreateBodyForEntity(*runtimeScene, entHandle, physicsScene);
            }
            for (const PrefabNode* node : baseNodes) {
                Entity ent = nodeToEntity.at(static_cast<u64>(node->NodeUUID));
                SceneJointBridge::SyncEntityJoints(*runtimeScene, static_cast<entt::entity>(ent), physicsScene);
                SceneRagdollBridge::SyncEntityRagdoll(*runtimeScene, static_cast<entt::entity>(ent), physicsScene);
            }
            physicsScene->OptimizeBroadPhase();
        }
        return true;
    }

    bool PrefabComposer::ApplyOverridesToBase(Entity rootEntity,
                                            PhysicsScene* physicsScene,
                                            const SceneSerializerContext* context,
                                            bool applyRootTransform,
                                            std::string* outError) {
        if (!rootEntity || !rootEntity.GetSceneData() || !rootEntity.HasComponent<PrefabInstanceComponent>()) {
            if (outError) *outError = "Invalid prefab instance root entity";
            return false;
        }
        auto& rootPic = rootEntity.GetComponent<PrefabInstanceComponent>();
        if (!rootPic.IsRoot) {
            if (outError) *outError = "Entity is not a PrefabInstance root";
            return false;
        }

        const auto basePath = ResolvePrefabAssetPath(rootPic.SourceUUID, rootPic.SourceAssetPath, {});
        if (basePath.empty()) {
            if (outError) *outError = "Cannot resolve base prefab path for ApplyOverridesToBase";
            return false;
        }

        PrefabInstanceComponent delta;
        if (!ComputeInstanceDelta(rootEntity, delta, physicsScene, context, outError)) {
            return false;
        }

        std::string loadErr;
        PrefabDocument immediateDoc = PrefabSerializer::LoadPrefabDocument(basePath, &loadErr);
        if (!immediateDoc.IsValid) {
            if (outError) *outError = !loadErr.empty() ? loadErr : "Failed loading immediate base prefab";
            return false;
        }

        // Inverse remap internal scene EntityRefs back to InstanceNodeUUIDs before writing into .kiteasset.
        std::unordered_map<u64, u64> sceneToNodeUUID;
        for (const auto& [nodeID, sceneID] : delta.NodeEntityUUIDMap) {
            sceneToNodeUUID.emplace(static_cast<u64>(sceneID), static_cast<u64>(nodeID));
        }

        for (auto& co : delta.ComponentOverrides) {
            RemapPropertyTreeEntityRefs(co.InitialValues, sceneToNodeUUID);
        }
        for (auto& po : delta.PropertyOverrides) {
            RemapEntityRefValue(po.ComponentName, po.PropertyPath, po.Value, sceneToNodeUUID);
        }

        if (applyRootTransform && rootEntity.HasComponent<TransformComponent>()) {
            const auto& tc = rootEntity.GetComponent<TransformComponent>();
            delta.PropertyOverrides.push_back({ delta.InstanceNodeUUID, "TransformComponent", "Translation", PropertyValue::FromVec3(tc.Translation), false });
            delta.PropertyOverrides.push_back({ delta.InstanceNodeUUID, "TransformComponent", "Rotation", PropertyValue::FromQuat(tc.Rotation), false });
            delta.PropertyOverrides.push_back({ delta.InstanceNodeUUID, "TransformComponent", "Scale", PropertyValue::FromVec3(tc.Scale), false });
        }

        if (!immediateDoc.IsVariant()) {
            for (const UUID remID : delta.RemovedNodeUUIDs) {
                RemoveNonRootNode(immediateDoc.RootNode, remID);
            }
            for (const auto& co : delta.ComponentOverrides) {
                PrefabNode* targetNode = FindNodeMutable(immediateDoc.RootNode, co.TargetNodeUUID);
                if (!targetNode) continue;
                if (co.Added) {
                    ComponentPropertyTree tree = co.InitialValues;
                    if (tree.ComponentName.empty()) tree.ComponentName = co.ComponentName;
                    RemapNodeComponentsInPlace(*targetNode, {});
                    targetNode->Components[co.ComponentName] = std::move(tree);
                    if (co.ComponentName == "TagComponent" || co.ComponentName == "TransformComponent") {
                        SyncComponentsToTagAndTransform(*targetNode);
                    }
                } else {
                    targetNode->Components.erase(co.ComponentName);
                }
            }
            for (const auto& po : delta.PropertyOverrides) {
                PrefabNode* targetNode = FindNodeMutable(immediateDoc.RootNode, po.TargetNodeUUID);
                if (!targetNode) continue;
                auto* compTree = targetNode->FindComponent(po.ComponentName);
                if (!compTree) continue;
                SceneComponentCodec::ApplyComponentPatch(*compTree, {
                    PropertyOverrideOp{ po.ComponentName, po.PropertyPath, po.Value, po.Remove }
                });
                if (po.ComponentName == "TagComponent" || po.ComponentName == "TransformComponent") {
                    SyncComponentsToTagAndTransform(*targetNode);
                }
            }
        } else {
            // Merge deltas into immediate variant document without mutating any grandparent base prefab.
            for (const UUID remID : delta.RemovedNodeUUIDs) {
                // If removing a node added on this variant, remove from AddedNodes directly; else add to RemovedNodeUUIDs.
                bool removedFromAdded = false;
                for (auto it = immediateDoc.AddedNodes.begin(); it != immediateDoc.AddedNodes.end();) {
                    if (it->NodeUUID == remID) {
                        it = immediateDoc.AddedNodes.erase(it);
                        removedFromAdded = true;
                        break;
                    }
                    if (RemoveNonRootNode(*it, remID)) {
                        removedFromAdded = true;
                        break;
                    }
                    ++it;
                }
                if (!removedFromAdded &&
                    std::find(immediateDoc.RemovedNodeUUIDs.begin(), immediateDoc.RemovedNodeUUIDs.end(), remID) == immediateDoc.RemovedNodeUUIDs.end()) {
                    immediateDoc.RemovedNodeUUIDs.push_back(remID);
                }
            }

            auto upsertAddedOrVariantOverride = [&](const PrefabPropertyOverride& po) {
                for (auto& addedRoot : immediateDoc.AddedNodes) {
                    if (PrefabNode* addedTarget = FindNodeMutable(addedRoot, po.TargetNodeUUID)) {
                        if (auto* comp = addedTarget->FindComponent(po.ComponentName)) {
                            SceneComponentCodec::ApplyComponentPatch(*comp, {
                                PropertyOverrideOp{ po.ComponentName, po.PropertyPath, po.Value, po.Remove }
                            });
                            SyncComponentsToTagAndTransform(*addedTarget);
                        }
                        return;
                    }
                }
                for (auto& existingCo : immediateDoc.ComponentOverrides) {
                    if (existingCo.Added && existingCo.TargetNodeUUID == po.TargetNodeUUID && existingCo.ComponentName == po.ComponentName) {
                        SceneComponentCodec::ApplyComponentPatch(existingCo.InitialValues, {
                            PropertyOverrideOp{ po.ComponentName, po.PropertyPath, po.Value, po.Remove }
                        });
                        return;
                    }
                }
                for (auto& existingPo : immediateDoc.PropertyOverrides) {
                    if (existingPo.TargetNodeUUID == po.TargetNodeUUID &&
                        existingPo.ComponentName == po.ComponentName &&
                        existingPo.PropertyPath == po.PropertyPath) {
                        existingPo.Value = po.Value;
                        existingPo.Remove = po.Remove;
                        return;
                    }
                }
                immediateDoc.PropertyOverrides.push_back(po);
            };

            for (const auto& co : delta.ComponentOverrides) {
                bool handledOnAdded = false;
                for (auto& addedRoot : immediateDoc.AddedNodes) {
                    if (PrefabNode* addedTarget = FindNodeMutable(addedRoot, co.TargetNodeUUID)) {
                        if (co.Added) addedTarget->Components[co.ComponentName] = co.InitialValues;
                        else addedTarget->Components.erase(co.ComponentName);
                        handledOnAdded = true;
                        break;
                    }
                }
                if (handledOnAdded) continue;

                immediateDoc.PropertyOverrides.erase(
                    std::remove_if(immediateDoc.PropertyOverrides.begin(), immediateDoc.PropertyOverrides.end(), [&](const auto& po) {
                        return po.TargetNodeUUID == co.TargetNodeUUID && po.ComponentName == co.ComponentName;
                    }),
                    immediateDoc.PropertyOverrides.end());

                bool updatedExisting = false;
                for (auto& existingCo : immediateDoc.ComponentOverrides) {
                    if (existingCo.TargetNodeUUID == co.TargetNodeUUID && existingCo.ComponentName == co.ComponentName) {
                        existingCo = co;
                        updatedExisting = true;
                        break;
                    }
                }
                if (!updatedExisting) immediateDoc.ComponentOverrides.push_back(co);
            }

            for (const auto& po : delta.PropertyOverrides) {
                upsertAddedOrVariantOverride(po);
            }

            RemapOverrideOpsInPlace(immediateDoc, {});
        }

        if (!PrefabSerializer::SavePrefabDocument(basePath, immediateDoc, outError)) {
            return false;
        }

        rootPic.RemovedNodeUUIDs.clear();
        rootPic.ComponentOverrides.clear();
        rootPic.PropertyOverrides.clear();
        rootPic.UnresolvedOverrides.clear();
        return true;
    }

    bool PrefabComposer::UnpackPrefab(Entity rootEntity, bool recursive) {
        if (!rootEntity || !rootEntity.GetSceneData() || !rootEntity.HasComponent<PrefabInstanceComponent>()) {
            return false;
        }
        auto& pic = rootEntity.GetComponent<PrefabInstanceComponent>();
        if (!pic.IsRoot) return false;

        SceneData* sceneData = rootEntity.GetSceneData();
        auto& reg = sceneData->GetRegistry();
        std::vector<Entity> queue;
        queue.push_back(rootEntity);

        std::unordered_set<u32> visited;
        while (!queue.empty()) {
            Entity cur = queue.back();
            queue.pop_back();
            const entt::entity handle = static_cast<entt::entity>(cur);
            if (!reg.valid(handle) || !visited.insert(static_cast<u32>(handle)).second) continue;

            if (cur != rootEntity && cur.HasComponent<PrefabInstanceComponent>() &&
                cur.GetComponent<PrefabInstanceComponent>().IsRoot) {
                if (!recursive) continue;
            }
            if (cur.HasComponent<PrefabInstanceComponent>()) {
                cur.RemoveComponent<PrefabInstanceComponent>();
            }
            if (cur.HasComponent<HierarchyComponent>()) {
                for (const entt::entity chHandle : cur.GetComponent<HierarchyComponent>().Children) {
                    if (chHandle != entt::null && reg.valid(chHandle)) {
                        queue.push_back(Entity{ chHandle, sceneData });
                    }
                }
            }
        }
        return true;
    }

    bool PrefabComposer::ClearUnresolvedOverride(Entity rootEntity, size_t index) {
        if (!rootEntity || !rootEntity.HasComponent<PrefabInstanceComponent>()) return false;
        auto& pic = rootEntity.GetComponent<PrefabInstanceComponent>();
        if (!pic.IsRoot || index >= pic.UnresolvedOverrides.size()) return false;
        pic.UnresolvedOverrides.erase(pic.UnresolvedOverrides.begin() + static_cast<ptrdiff_t>(index));
        return true;
    }

    bool PrefabComposer::ClearAllUnresolvedOverrides(Entity rootEntity) {
        if (!rootEntity || !rootEntity.HasComponent<PrefabInstanceComponent>()) return false;
        auto& pic = rootEntity.GetComponent<PrefabInstanceComponent>();
        if (!pic.IsRoot) return false;
        pic.UnresolvedOverrides.clear();
        return true;
    }

} // namespace Kite
