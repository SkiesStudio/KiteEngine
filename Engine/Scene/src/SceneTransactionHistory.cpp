#include <Kite/SceneTransactionHistory.hpp>
#include "SceneCodecUserContext.hpp"

#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationSceneBinding.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/MaterialComponentCodec.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/JointComponents.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneJointBridge.hpp>
#include <Kite/SceneRagdollBridge.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/VFXComponents.hpp>

#include <algorithm>
#include <sstream>
#include <unordered_set>

namespace Kite {

    namespace {

        bool ArePassiveSectionsEqual(const std::vector<UnknownComponentSection>& a,
                                     const std::vector<UnknownComponentSection>& b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i) {
                if (a[i].SectionName != b[i].SectionName || a[i].Lines != b[i].Lines) return false;
            }
            return true;
        }

        size_t EstimatePropertyValueBytes(const PropertyValue& val) {
            size_t bytes = sizeof(PropertyValue) + val.StringVal.capacity();
            for (const auto& s : val.StringListVal) {
                bytes += sizeof(std::string) + s.capacity();
            }
            return bytes;
        }

        size_t EstimateTreeBytes(const ComponentPropertyTree& tree) {
            size_t bytes = sizeof(ComponentPropertyTree) + tree.ComponentName.capacity();
            for (const auto& [k, v] : tree.Properties) {
                bytes += sizeof(std::string) + k.capacity() + EstimatePropertyValueBytes(v);
            }
            return bytes;
        }

        size_t EstimateUndoRecordBytes(const SceneEntityUndoRecord& rec) {
            size_t bytes = sizeof(SceneEntityUndoRecord) + rec.ExtensionYaml.capacity();
            for (const auto& [k, tree] : rec.Components) {
                bytes += k.capacity() + EstimateTreeBytes(tree);
            }
            for (const auto& sec : rec.PassiveSections) {
                bytes += sizeof(UnknownComponentSection) + sec.SectionName.capacity();
                for (const auto& l : sec.Lines) bytes += sizeof(std::string) + l.capacity();
            }
            return bytes;
        }

        size_t EstimateEntityDiffBytes(const SceneEntityComponentDiff& diff) {
            size_t bytes = sizeof(SceneEntityComponentDiff) +
                           diff.BeforeExtensionYaml.capacity() +
                           diff.AfterExtensionYaml.capacity();
            for (const auto& [k, t] : diff.AddedComponents) bytes += k.capacity() + EstimateTreeBytes(t);
            for (const auto& [k, t] : diff.RemovedComponents) bytes += k.capacity() + EstimateTreeBytes(t);
            for (const auto& op : diff.ForwardPropertyOps) {
                bytes += sizeof(PropertyOverrideOp) + op.ComponentName.capacity() +
                         op.PropertyPath.capacity() + EstimatePropertyValueBytes(op.Value);
            }
            for (const auto& op : diff.ReversePropertyOps) {
                bytes += sizeof(PropertyOverrideOp) + op.ComponentName.capacity() +
                         op.PropertyPath.capacity() + EstimatePropertyValueBytes(op.Value);
            }
            for (const auto& s : diff.BeforePassiveSections) bytes += sizeof(UnknownComponentSection) + s.SectionName.capacity();
            for (const auto& s : diff.AfterPassiveSections) bytes += sizeof(UnknownComponentSection) + s.SectionName.capacity();
            return bytes;
        }

        size_t EstimateEntryBytes(const SceneTransactionEntry& entry) {
            size_t bytes = sizeof(SceneTransactionEntry) + entry.Label.capacity() + entry.CoalesceKey.capacity();
            if (entry.CustomCommand.has_value()) {
                bytes += entry.CustomCommand->EstimatedBytes;
            }
            for (const auto& r : entry.CreatedEntities) bytes += EstimateUndoRecordBytes(r);
            for (const auto& r : entry.DeletedEntities) bytes += EstimateUndoRecordBytes(r);
            for (const auto& d : entry.ModifiedEntities) bytes += EstimateEntityDiffBytes(d);
            return bytes;
        }

        bool ParseExtensionStreamSections(const std::string& encoded, std::vector<UnknownComponentSection>& outSections) {
            UnknownComponentSection current;
            const auto flush = [&]() {
                if (current.SectionName.empty()) return;
                outSections.push_back(std::move(current));
                current = {};
            };
            std::istringstream input(encoded);
            std::string line;
            while (std::getline(input, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.starts_with("    ") && !line.starts_with("     ") && line.ends_with(':')) {
                    flush();
                    current.SectionName = line.substr(4, line.size() - 5);
                } else if (!current.SectionName.empty()) {
                    current.Lines.push_back(line);
                }
            }
            flush();
            return true;
        }

        void RestoreExtensionSections(Scene& scene,
                                      Entity entity,
                                      const std::string& encoded,
                                      const SceneSerializerContext* context) {
            if (encoded.empty()) return;
            std::vector<UnknownComponentSection> sections;
            ParseExtensionStreamSections(encoded, sections);
            for (const auto& sec : sections) {
                bool handled = scene.DeserializeExtension(entity, sec.SectionName, sec.Lines);
                if (!handled && context && context->CustomSectionDeserializer) {
                    handled = context->CustomSectionDeserializer(entity, sec.SectionName, sec.Lines);
                }
                if (!handled) {
                    scene.StorePassiveSection(entity, sec.SectionName, sec.Lines);
                }
            }
        }

        u32 ComputeSiblingIndex(const entt::registry& registry, entt::entity handle, u32 fallbackRootIdx) {
            if (!registry.all_of<HierarchyComponent>(handle)) return fallbackRootIdx;
            const auto& hc = registry.get<HierarchyComponent>(handle);
            if (hc.Parent == entt::null || !registry.valid(hc.Parent) || !registry.all_of<HierarchyComponent>(hc.Parent)) {
                return fallbackRootIdx;
            }
            const auto& parentChildren = registry.get<HierarchyComponent>(hc.Parent).Children;
            for (size_t i = 0; i < parentChildren.size(); ++i) {
                if (parentChildren[i] == handle) return static_cast<u32>(i);
            }
            return static_cast<u32>(parentChildren.size());
        }

        bool CaptureEntityRecord(Scene& scene,
                                 Entity entity,
                                 u32 siblingIndex,
                                 PhysicsScene* physicsScene,
                                 const SceneSerializerContext* context,
                                 SceneEntityUndoRecord& outRecord) {
            if (!entity || !entity.HasComponent<IDComponent>()) return false;
            RegisterRuntimeComponentCodecs();

            auto& registry = scene.GetRegistry();
            const entt::entity handle = static_cast<entt::entity>(entity);

            outRecord = SceneEntityUndoRecord{};
            outRecord.EntityUUID = entity.GetUUID();
            outRecord.SiblingIndex = siblingIndex;

            if (entity.HasComponent<HierarchyComponent>()) {
                const auto& hc = entity.GetComponent<HierarchyComponent>();
                outRecord.InheritTransform = hc.InheritTransform;
                outRecord.InheritScale = hc.InheritScale;
                if (hc.Parent != entt::null && registry.valid(hc.Parent) && registry.all_of<IDComponent>(hc.Parent)) {
                    outRecord.ParentUUID = registry.get<IDComponent>(hc.Parent).ID;
                }
            }

            const auto codecs = ComponentCodecRegistry::Get().GetRegisteredCodecs();
            std::string writeErr;
            SceneCodecUserContext userCtx{ physicsScene, false, &writeErr };
            ComponentWriteContext writeCtx{ registry, handle, &userCtx, true };
            for (const auto& reg : codecs) {
                if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) continue;
                const std::string_view compName = reg->Codec->GetComponentName();
                if (compName == "HierarchyComponent") continue;
                if (!reg->Codec->HasComponent(registry, handle)) continue;
                ComponentPropertyTree tree;
                tree.ComponentName = std::string(compName);
                if (!reg->Codec->WritePropertyTree(writeCtx, tree)) return false;
                outRecord.Components.emplace(tree.ComponentName, std::move(tree));
            }

            if (const auto* passive = scene.GetPassiveSections(entity)) {
                outRecord.PassiveSections = *passive;
            }
            std::ostringstream extStream;
            if (!scene.SerializeExtensions(entity, extStream)) return false;
            outRecord.ExtensionYaml = extStream.str();

            if (entity.HasComponent<UICanvasComponent>()) {
                const auto& uic = entity.GetComponent<UICanvasComponent>();
                outRecord.CanvasDocument = uic.Document;
                outRecord.CanvasDefinition = uic.Definition;
                outRecord.CanvasInstance = uic.Instance;
            }
            return true;
        }

        bool CaptureSceneRecords(Scene& scene,
                                 PhysicsScene* physicsScene,
                                 const SceneSerializerContext* context,
                                 std::unordered_map<u64, SceneEntityUndoRecord>& outMap) {
            outMap.clear();
            auto& registry = scene.GetRegistry();
            u32 rootCounter = 0;
            for (auto entID : registry.view<IDComponent>()) {
                Entity ent{ entID, &scene };
                u32 fallbackIdx = rootCounter;
                if (!ent.HasComponent<HierarchyComponent>() || ent.GetComponent<HierarchyComponent>().Parent == entt::null) {
                    ++rootCounter;
                }
                const u32 sibIdx = ComputeSiblingIndex(registry, entID, fallbackIdx);
                SceneEntityUndoRecord rec;
                if (!CaptureEntityRecord(scene, ent, sibIdx, physicsScene, context, rec)) return false;
                outMap.emplace(static_cast<u64>(rec.EntityUUID), std::move(rec));
            }
            return true;
        }

        void SortRecordsParentBeforeChild(std::vector<SceneEntityUndoRecord>& records) {
            if (records.size() <= 1) return;
            std::unordered_set<u64> inSet;
            for (const auto& r : records) inSet.insert(static_cast<u64>(r.EntityUUID));

            std::vector<SceneEntityUndoRecord> remaining = std::move(records);
            records.clear();
            std::unordered_set<u64> placed;
            bool progressed = true;
            while (!remaining.empty() && progressed) {
                progressed = false;
                std::vector<SceneEntityUndoRecord> tier;
                for (auto it = remaining.begin(); it != remaining.end();) {
                    const u64 pID = static_cast<u64>(it->ParentUUID);
                    if (pID == 0 || !inSet.contains(pID) || placed.contains(pID)) {
                        tier.push_back(std::move(*it));
                        it = remaining.erase(it);
                        progressed = true;
                    } else {
                        ++it;
                    }
                }
                std::sort(tier.begin(), tier.end(), [](const auto& a, const auto& b) {
                    if (a.SiblingIndex != b.SiblingIndex) return a.SiblingIndex < b.SiblingIndex;
                    return static_cast<u64>(a.EntityUUID) < static_cast<u64>(b.EntityUUID);
                });
                for (auto& r : tier) {
                    placed.insert(static_cast<u64>(r.EntityUUID));
                    records.push_back(std::move(r));
                }
            }
            for (auto& r : remaining) records.push_back(std::move(r));
        }

        void ApplyPostRestoreBindings(Entity entity,
                                      Scene& scene,
                                      PhysicsScene* physicsScene,
                                      const SceneSerializerContext* context) {
            auto& registry = scene.GetRegistry();
            const entt::entity handle = static_cast<entt::entity>(entity);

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
                CanonicalizeMeshAssetIdentity(meshComp);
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
                    registry.try_get<SkeletalMeshComponent>(handle),
                    registry.try_get<AnimatorComponent>(handle));
            }
            if (physicsScene) {
                const entt::entity physicsTarget = (registry.all_of<RigidBody3D>(handle))
                    ? handle
                    : ScenePhysicsBridge::FindOwningRigidBodyEntity(scene, handle);
                if (physicsTarget != entt::null && registry.valid(physicsTarget)) {
                    ScenePhysicsBridge::RebuildBodyForEntity(scene, physicsTarget, physicsScene);
                } else {
                    ScenePhysicsBridge::TeardownEntityPhysics(scene, handle, physicsScene);
                }
            }
        }

        void MergeForwardPropertyOps(std::vector<PropertyOverrideOp>& existing,
                                     const std::vector<PropertyOverrideOp>& incoming) {
            for (const auto& op : incoming) {
                auto it = std::find_if(existing.begin(), existing.end(), [&](const PropertyOverrideOp& cur) {
                    return cur.ComponentName == op.ComponentName && cur.PropertyPath == op.PropertyPath;
                });
                if (it != existing.end()) {
                    *it = op;
                } else {
                    existing.push_back(op);
                }
            }
        }

    } // namespace

    void SceneTransactionHistory::SetLimits(size_t maxTransactions, size_t maxRetainedBytes) {
        m_MaxTransactions = maxTransactions;
        m_MaxRetainedBytes = maxRetainedBytes;
        EnforceBudget();
    }

    size_t SceneTransactionHistory::GetRetainedBytes() const {
        size_t total = 0;
        for (const auto& entry : m_UndoStack) total += entry.EstimatedBytes;
        for (const auto& entry : m_RedoStack) total += entry.EstimatedBytes;
        return total;
    }

    void SceneTransactionHistory::Clear() {
        m_Pending = PendingTransaction{};
        m_TransactionOpen = false;
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_WorkingRevision = 0;
        m_SavedRevision = 0;
        m_NextRevision = 1;
    }

    void SceneTransactionHistory::SetRecordingSuspended(bool suspended) {
        if (suspended && m_TransactionOpen) {
            CancelTransaction();
        }
        m_RecordingSuspended = suspended;
    }

    bool SceneTransactionHistory::BeginTransaction(Scene& scene,
                                                 std::string label,
                                                 std::string coalesceKey,
                                                 PhysicsScene* physicsScene,
                                                 const SceneSerializerContext* context) {
        if (m_RecordingSuspended || !scene.CanMutate()) return false;
        if (m_TransactionOpen) {
            CancelTransaction();
        }
        std::unordered_map<u64, SceneEntityUndoRecord> before;
        if (!CaptureSceneRecords(scene, physicsScene, context, before)) return false;

        m_Pending = PendingTransaction{};
        m_Pending.Label = label.empty() ? "Scene Edit" : std::move(label);
        m_Pending.CoalesceKey = std::move(coalesceKey);
        m_Pending.Targeted = false;
        m_Pending.BeforeRecords = std::move(before);
        m_TransactionOpen = true;
        return true;
    }

    bool SceneTransactionHistory::BeginEntityTransaction(Scene& scene,
                                                       Entity targetEntity,
                                                       std::string label,
                                                       std::string coalesceKey,
                                                       PhysicsScene* physicsScene,
                                                       const SceneSerializerContext* context) {
        if (m_RecordingSuspended || !scene.CanMutate() || !targetEntity || !targetEntity.HasComponent<IDComponent>()) {
            return false;
        }
        if (m_TransactionOpen) {
            CancelTransaction();
        }

        const entt::entity handle = static_cast<entt::entity>(targetEntity);
        const u32 sibIdx = ComputeSiblingIndex(scene.GetRegistry(), handle, 0);
        SceneEntityUndoRecord rec;
        if (!CaptureEntityRecord(scene, targetEntity, sibIdx, physicsScene, context, rec)) return false;

        m_Pending = PendingTransaction{};
        m_Pending.Label = label.empty() ? "Entity Edit" : std::move(label);
        m_Pending.CoalesceKey = std::move(coalesceKey);
        m_Pending.Targeted = true;
        m_Pending.TargetEntityUUID = targetEntity.GetUUID();
        m_Pending.BeforeRecords.emplace(static_cast<u64>(rec.EntityUUID), std::move(rec));
        m_TransactionOpen = true;
        return true;
    }

    void SceneTransactionHistory::CancelTransaction() {
        m_Pending = PendingTransaction{};
        m_TransactionOpen = false;
    }

    bool SceneTransactionHistory::CommitTransaction(Scene& scene,
                                                  PhysicsScene* physicsScene,
                                                  const SceneSerializerContext* context,
                                                  bool allowCoalesce) {
        if (!m_TransactionOpen) return false;
        PendingTransaction pending = std::move(m_Pending);
        m_Pending = PendingTransaction{};
        m_TransactionOpen = false;

        if (m_RecordingSuspended || !scene.CanMutate()) return false;

        std::unordered_map<u64, SceneEntityUndoRecord> afterRecords;
        if (pending.Targeted) {
            Entity target = scene.GetEntityByUUID(pending.TargetEntityUUID);
            if (target) {
                const u32 sibIdx = ComputeSiblingIndex(scene.GetRegistry(), static_cast<entt::entity>(target), 0);
                SceneEntityUndoRecord rec;
                if (!CaptureEntityRecord(scene, target, sibIdx, physicsScene, context, rec)) return false;
                afterRecords.emplace(static_cast<u64>(rec.EntityUUID), std::move(rec));
            }
        } else {
            if (!CaptureSceneRecords(scene, physicsScene, context, afterRecords)) return false;
        }

        SceneTransactionEntry entry;
        entry.Label = std::move(pending.Label);
        entry.CoalesceKey = std::move(pending.CoalesceKey);

        for (const auto& [id, afterRec] : afterRecords) {
            if (!pending.BeforeRecords.contains(id)) {
                entry.CreatedEntities.push_back(afterRec);
            }
        }
        for (const auto& [id, beforeRec] : pending.BeforeRecords) {
            if (!afterRecords.contains(id)) {
                entry.DeletedEntities.push_back(beforeRec);
            }
        }

        for (const auto& [id, beforeRec] : pending.BeforeRecords) {
            const auto afterIt = afterRecords.find(id);
            if (afterIt == afterRecords.end()) continue;
            const SceneEntityUndoRecord& afterRec = afterIt->second;

            SceneEntityComponentDiff diff;
            diff.EntityUUID = beforeRec.EntityUUID;
            diff.BeforeParentUUID = beforeRec.ParentUUID;
            diff.BeforeSiblingIndex = beforeRec.SiblingIndex;
            diff.BeforeInheritTransform = beforeRec.InheritTransform;
            diff.BeforeInheritScale = beforeRec.InheritScale;
            diff.AfterParentUUID = afterRec.ParentUUID;
            diff.AfterSiblingIndex = afterRec.SiblingIndex;
            diff.AfterInheritTransform = afterRec.InheritTransform;
            diff.AfterInheritScale = afterRec.InheritScale;
            diff.HierarchyChanged =
                (beforeRec.ParentUUID != afterRec.ParentUUID) ||
                (beforeRec.SiblingIndex != afterRec.SiblingIndex) ||
                (beforeRec.InheritTransform != afterRec.InheritTransform) ||
                (beforeRec.InheritScale != afterRec.InheritScale);

            for (const auto& [compName, afterTree] : afterRec.Components) {
                const auto beforeIt = beforeRec.Components.find(compName);
                if (beforeIt == beforeRec.Components.end()) {
                    diff.AddedComponents.emplace(compName, afterTree);
                } else {
                    SceneComponentCodec::DiffComponentTree(beforeIt->second, afterTree, diff.ForwardPropertyOps);
                    SceneComponentCodec::DiffComponentTree(afterTree, beforeIt->second, diff.ReversePropertyOps);
                }
            }
            for (const auto& [compName, beforeTree] : beforeRec.Components) {
                if (!afterRec.Components.contains(compName)) {
                    diff.RemovedComponents.emplace(compName, beforeTree);
                }
            }

            if (!ArePassiveSectionsEqual(beforeRec.PassiveSections, afterRec.PassiveSections)) {
                diff.PassiveChanged = true;
                diff.BeforePassiveSections = beforeRec.PassiveSections;
                diff.AfterPassiveSections = afterRec.PassiveSections;
            }
            if (beforeRec.ExtensionYaml != afterRec.ExtensionYaml) {
                diff.ExtensionChanged = true;
                diff.BeforeExtensionYaml = beforeRec.ExtensionYaml;
                diff.AfterExtensionYaml = afterRec.ExtensionYaml;
            }

            const bool anyComponentOrCanvasChange =
                diff.HierarchyChanged ||
                !diff.AddedComponents.empty() ||
                !diff.RemovedComponents.empty() ||
                !diff.ForwardPropertyOps.empty() ||
                diff.PassiveChanged ||
                diff.ExtensionChanged;

            if (anyComponentOrCanvasChange) {
                diff.BeforeCanvasDocument = beforeRec.CanvasDocument;
                diff.BeforeCanvasDefinition = beforeRec.CanvasDefinition;
                diff.BeforeCanvasInstance = beforeRec.CanvasInstance;
                diff.AfterCanvasDocument = afterRec.CanvasDocument;
                diff.AfterCanvasDefinition = afterRec.CanvasDefinition;
                diff.AfterCanvasInstance = afterRec.CanvasInstance;
                entry.ModifiedEntities.push_back(std::move(diff));
            }
        }

        if (entry.CreatedEntities.empty() && entry.DeletedEntities.empty() && entry.ModifiedEntities.empty()) {
            return false;
        }

        SortRecordsParentBeforeChild(entry.CreatedEntities);
        SortRecordsParentBeforeChild(entry.DeletedEntities);

        // Coalesce consecutive transactions sharing a non-empty CoalesceKey when purely property/hierarchy modifying.
        if (allowCoalesce && !entry.CoalesceKey.empty() && !m_UndoStack.empty()) {
            SceneTransactionEntry& top = m_UndoStack.back();
            if (top.CoalesceKey == entry.CoalesceKey &&
                top.CreatedEntities.empty() && top.DeletedEntities.empty() &&
                entry.CreatedEntities.empty() && entry.DeletedEntities.empty()) {
                for (const auto& newDiff : entry.ModifiedEntities) {
                    auto existingIt = std::find_if(top.ModifiedEntities.begin(), top.ModifiedEntities.end(),
                        [&](const auto& d) { return d.EntityUUID == newDiff.EntityUUID; });
                    if (existingIt == top.ModifiedEntities.end()) {
                        top.ModifiedEntities.push_back(newDiff);
                    } else if (existingIt->AddedComponents.empty() && existingIt->RemovedComponents.empty() &&
                               newDiff.AddedComponents.empty() && newDiff.RemovedComponents.empty()) {
                        existingIt->AfterParentUUID = newDiff.AfterParentUUID;
                        existingIt->AfterSiblingIndex = newDiff.AfterSiblingIndex;
                        existingIt->AfterInheritTransform = newDiff.AfterInheritTransform;
                        existingIt->AfterInheritScale = newDiff.AfterInheritScale;
                        existingIt->HierarchyChanged =
                            (existingIt->BeforeParentUUID != existingIt->AfterParentUUID) ||
                            (existingIt->BeforeSiblingIndex != existingIt->AfterSiblingIndex) ||
                            (existingIt->BeforeInheritTransform != existingIt->AfterInheritTransform) ||
                            (existingIt->BeforeInheritScale != existingIt->AfterInheritScale);
                        MergeForwardPropertyOps(existingIt->ForwardPropertyOps, newDiff.ForwardPropertyOps);
                        existingIt->AfterPassiveSections = newDiff.AfterPassiveSections;
                        existingIt->PassiveChanged = !ArePassiveSectionsEqual(existingIt->BeforePassiveSections, existingIt->AfterPassiveSections);
                        existingIt->AfterExtensionYaml = newDiff.AfterExtensionYaml;
                        existingIt->ExtensionChanged = (existingIt->BeforeExtensionYaml != existingIt->AfterExtensionYaml);
                        existingIt->AfterCanvasDocument = newDiff.AfterCanvasDocument;
                        existingIt->AfterCanvasDefinition = newDiff.AfterCanvasDefinition;
                        existingIt->AfterCanvasInstance = newDiff.AfterCanvasInstance;
                    } else {
                        // Mixed add/remove component inside coalesced key: fall through to separate entry.
                        goto push_new_entry;
                    }
                }
                const u64 revAfter = m_NextRevision++;
                top.RevisionAfter = revAfter;
                top.EstimatedBytes = EstimateEntryBytes(top);
                m_WorkingRevision = revAfter;
                m_RedoStack.clear();
                EnforceBudget();
                return true;
            }
        }

    push_new_entry:
        const u64 revAfter = m_NextRevision++;
        entry.RevisionBefore = m_WorkingRevision;
        entry.RevisionAfter = revAfter;
        entry.EstimatedBytes = EstimateEntryBytes(entry);

        m_UndoStack.push_back(std::move(entry));
        m_RedoStack.clear();
        m_WorkingRevision = revAfter;
        EnforceBudget();
        return true;
    }

    bool SceneTransactionHistory::PushCustomCommand(std::string label,
                                                    std::function<bool()> undoFn,
                                                    std::function<bool()> redoFn,
                                                    size_t estimatedBytes) {
        if (m_RecordingSuspended || m_TransactionOpen || !undoFn || !redoFn) {
            return false;
        }
        const u64 revAfter = m_NextRevision++;
        SceneTransactionEntry entry;
        entry.Label = label.empty() ? "Custom Edit" : std::move(label);
        entry.RevisionBefore = m_WorkingRevision;
        entry.RevisionAfter = revAfter;
        entry.CustomCommand = SceneCustomUndoCommand{
            std::move(undoFn),
            std::move(redoFn),
            estimatedBytes
        };
        entry.EstimatedBytes = EstimateEntryBytes(entry);

        m_UndoStack.push_back(std::move(entry));
        m_RedoStack.clear();
        m_WorkingRevision = revAfter;
        EnforceBudget();
        return true;
    }

    bool SceneTransactionHistory::Undo(Scene& scene,
                                       PhysicsScene* physicsScene,
                                       const SceneSerializerContext* context) {
        if (m_RecordingSuspended || m_TransactionOpen || m_UndoStack.empty() || !scene.CanMutate()) {
            return false;
        }
        SceneTransactionEntry entry = std::move(m_UndoStack.back());
        m_UndoStack.pop_back();

        if (!ApplyEntry(scene, physicsScene, entry, true, context)) {
            m_UndoStack.push_back(std::move(entry));
            return false;
        }

        m_WorkingRevision = entry.RevisionBefore;
        m_RedoStack.push_back(std::move(entry));
        return true;
    }

    bool SceneTransactionHistory::Redo(Scene& scene,
                                       PhysicsScene* physicsScene,
                                       const SceneSerializerContext* context) {
        if (m_RecordingSuspended || m_TransactionOpen || m_RedoStack.empty() || !scene.CanMutate()) {
            return false;
        }
        SceneTransactionEntry entry = std::move(m_RedoStack.back());
        m_RedoStack.pop_back();

        if (!ApplyEntry(scene, physicsScene, entry, false, context)) {
            m_RedoStack.push_back(std::move(entry));
            return false;
        }

        m_WorkingRevision = entry.RevisionAfter;
        m_UndoStack.push_back(std::move(entry));
        EnforceBudget();
        return true;
    }

    void SceneTransactionHistory::EnforceBudget() {
        if (m_MaxTransactions == 0) {
            m_UndoStack.clear();
            m_RedoStack.clear();
            return;
        }
        while (m_UndoStack.size() > m_MaxTransactions) {
            m_UndoStack.pop_front();
        }
        while (m_UndoStack.size() > 1 && GetRetainedBytes() > m_MaxRetainedBytes) {
            m_UndoStack.pop_front();
        }
    }

    bool SceneTransactionHistory::ApplyEntry(Scene& scene,
                                             PhysicsScene* physicsScene,
                                             const SceneTransactionEntry& entry,
                                             bool isUndo,
                                             const SceneSerializerContext* context) {
        if (!scene.CanMutate()) return false;
        if (entry.CustomCommand.has_value()) {
            return isUndo
                ? (entry.CustomCommand->UndoFn ? entry.CustomCommand->UndoFn() : false)
                : (entry.CustomCommand->RedoFn ? entry.CustomCommand->RedoFn() : false);
        }
        RegisterRuntimeComponentCodecs();

        auto& registry = scene.GetRegistry();
        const auto& toRecreate = isUndo ? entry.DeletedEntities : entry.CreatedEntities;
        const auto& toDestroy = isUndo ? entry.CreatedEntities : entry.DeletedEntities;

        std::unordered_set<u64> touchedParentUUIDs;
        std::unordered_map<u64, std::unordered_map<u64, u32>> targetSiblingByParentAndChild;

        // 1. Destroy entities introduced by the undone/redone direction without cascading into surviving children.
        if (!toDestroy.empty()) {
            std::unordered_set<entt::entity> destroySet;
            std::vector<Entity> destroyList;
            destroyList.reserve(toDestroy.size());
            for (const auto& rec : toDestroy) {
                Entity e = scene.GetEntityByUUID(rec.EntityUUID);
                if (e) {
                    destroySet.insert(static_cast<entt::entity>(e));
                    destroyList.push_back(e);
                }
            }
            for (Entity e : destroyList) {
                if (e.HasComponent<HierarchyComponent>()) {
                    auto& hc = e.GetComponent<HierarchyComponent>();
                    if (hc.Parent != entt::null && registry.valid(hc.Parent) && registry.all_of<IDComponent>(hc.Parent)) {
                        touchedParentUUIDs.insert(static_cast<u64>(registry.get<IDComponent>(hc.Parent).ID));
                    }
                    for (auto ch : hc.Children) {
                        if (ch != entt::null && registry.valid(ch) && !destroySet.contains(ch) &&
                            registry.all_of<HierarchyComponent>(ch)) {
                            registry.get<HierarchyComponent>(ch).Parent = entt::null;
                        }
                    }
                    hc.Children.erase(
                        std::remove_if(hc.Children.begin(), hc.Children.end(), [&](entt::entity ch) {
                            return !destroySet.contains(ch);
                        }),
                        hc.Children.end());
                }
            }
            // Destroy children before parents.
            for (auto it = destroyList.rbegin(); it != destroyList.rend(); ++it) {
                if (*it && registry.valid(static_cast<entt::entity>(*it))) {
                    scene.DestroyEntity(*it, physicsScene);
                }
            }
        }

        // 2. Recreate entities with exact authored EntityUUIDs.
        std::vector<Entity> recreatedEntities;
        recreatedEntities.reserve(toRecreate.size());
        std::vector<Entity> touchedEntities;

        for (const auto& rec : toRecreate) {
            std::string tag = "Entity";
            if (const auto tIt = rec.Components.find("TagComponent"); tIt != rec.Components.end()) {
                if (const auto pIt = tIt->second.Properties.find("Tag"); pIt != tIt->second.Properties.end()) {
                    tag = pIt->second.AsString();
                }
            }
            Entity ent = scene.CreateEntityWithUUID(rec.EntityUUID, tag);
            if (!ent) return false;
            recreatedEntities.push_back(ent);
            touchedEntities.push_back(ent);
        }

        SceneCodecUserContext userCtx{ physicsScene, false, nullptr };
        for (size_t i = 0; i < toRecreate.size(); ++i) {
            const auto& rec = toRecreate[i];
            Entity ent = recreatedEntities[i];
            const entt::entity handle = static_cast<entt::entity>(ent);
            ComponentReadContext readCtx{ registry, handle, &userCtx, true, nullptr };

            for (const auto& [compName, compTree] : rec.Components) {
                if (compName == "HierarchyComponent") continue;
                ComponentPropertyTree resolved = compTree;
                if (resolved.ComponentName.empty()) resolved.ComponentName = compName;
                SceneComponentCodec::ReadComponentTree(readCtx, resolved);
            }

            if (ent.HasComponent<UICanvasComponent>() &&
                (rec.CanvasDocument || rec.CanvasDefinition || rec.CanvasInstance)) {
                auto& uic = ent.GetComponent<UICanvasComponent>();
                uic.Document = rec.CanvasDocument;
                uic.Definition = rec.CanvasDefinition;
                uic.Instance = rec.CanvasInstance;
            }

            for (const auto& sec : rec.PassiveSections) {
                scene.StorePassiveSection(ent, sec.SectionName, sec.Lines);
            }
            RestoreExtensionSections(scene, ent, rec.ExtensionYaml, context);

            if (static_cast<u64>(rec.ParentUUID) != 0) {
                touchedParentUUIDs.insert(static_cast<u64>(rec.ParentUUID));
                targetSiblingByParentAndChild[static_cast<u64>(rec.ParentUUID)][static_cast<u64>(rec.EntityUUID)] = rec.SiblingIndex;
            } else {
                targetSiblingByParentAndChild[0ull][static_cast<u64>(rec.EntityUUID)] = rec.SiblingIndex;
            }
        }

        // 3. Apply component, property, hierarchy, passive, and extension diffs on surviving entities.
        for (const auto& diff : entry.ModifiedEntities) {
            Entity ent = scene.GetEntityByUUID(diff.EntityUUID);
            if (!ent) continue;
            touchedEntities.push_back(ent);
            const entt::entity handle = static_cast<entt::entity>(ent);

            const auto& compsToRemove = isUndo ? diff.AddedComponents : diff.RemovedComponents;
            const auto& compsToRestore = isUndo ? diff.RemovedComponents : diff.AddedComponents;
            const auto& propOps = isUndo ? diff.ReversePropertyOps : diff.ForwardPropertyOps;

            for (const auto& [compName, _] : compsToRemove) {
                if (physicsScene && (compName == "FixedJoint3D" || compName == "HingeJoint3D" ||
                                     compName == "SliderJoint3D" || compName == "DistanceJoint3D" ||
                                     compName == "ConeTwistJoint3D" || compName == "SixDOFJoint3D")) {
                    if (const auto reg = ComponentCodecRegistry::Get().FindCodec(compName);
                        reg && reg->Codec) {
                        SceneJointBridge::TeardownEntityJoints(scene, handle, physicsScene);
                    }
                }
                if (physicsScene && compName == "RagdollComponent") {
                    SceneRagdollBridge::TeardownEntityRagdoll(scene, handle);
                }
                if (physicsScene && (compName == "RigidBody3D" || compName == "CollisionShape3D" || compName == "CompoundCollider3D")) {
                    const entt::entity physicsTarget = (compName == "RigidBody3D" || registry.all_of<RigidBody3D>(handle))
                        ? handle
                        : ScenePhysicsBridge::FindOwningRigidBodyEntity(scene, handle);
                    if (physicsTarget != entt::null) {
                        ScenePhysicsBridge::TeardownEntityPhysics(scene, physicsTarget, physicsScene);
                    }
                }
                if (const auto reg = ComponentCodecRegistry::Get().FindCodec(compName);
                    reg && reg->Codec && reg->Codec->HasComponent(registry, handle)) {
                    reg->Codec->RemoveComponent(registry, handle);
                }
            }

            ComponentReadContext readCtx{ registry, handle, &userCtx, true, nullptr };
            for (const auto& [compName, tree] : compsToRestore) {
                ComponentPropertyTree resolved = tree;
                if (resolved.ComponentName.empty()) resolved.ComponentName = compName;
                SceneComponentCodec::ReadComponentTree(readCtx, resolved);
            }

            if (!propOps.empty()) {
                std::map<std::string, std::vector<PropertyOverrideOp>> byComp;
                for (const auto& op : propOps) {
                    byComp[op.ComponentName].push_back(op);
                }
                for (const auto& [compName, ops] : byComp) {
                    const auto reg = ComponentCodecRegistry::Get().FindCodec(compName);
                    if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree()) continue;
                    ComponentPropertyTree tree;
                    tree.ComponentName = std::string(reg->Codec->GetComponentName());
                    if (reg->Codec->HasComponent(registry, handle)) {
                        ComponentWriteContext writeCtx{ registry, handle, &userCtx, true };
                        reg->Codec->WritePropertyTree(writeCtx, tree);
                    }
                    SceneComponentCodec::ApplyComponentPatch(tree, ops);
                    reg->Codec->ReadPropertyTree(readCtx, tree);
                }
            }

            if (ent.HasComponent<UICanvasComponent>()) {
                const auto& doc = isUndo ? diff.BeforeCanvasDocument : diff.AfterCanvasDocument;
                const auto& def = isUndo ? diff.BeforeCanvasDefinition : diff.AfterCanvasDefinition;
                const auto& inst = isUndo ? diff.BeforeCanvasInstance : diff.AfterCanvasInstance;
                if (doc || def || inst) {
                    auto& uic = ent.GetComponent<UICanvasComponent>();
                    uic.Document = doc;
                    uic.Definition = def;
                    uic.Instance = inst;
                }
            }

            if (diff.PassiveChanged) {
                const auto& targetPassive = isUndo ? diff.BeforePassiveSections : diff.AfterPassiveSections;
                if (targetPassive.empty()) {
                    registry.remove<PassiveExtensionComponent>(handle);
                } else {
                    registry.emplace_or_replace<PassiveExtensionComponent>(handle).Sections = targetPassive;
                }
            }
            if (diff.ExtensionChanged) {
                scene.DestroyExtensions(ent);
                const std::string& targetExt = isUndo ? diff.BeforeExtensionYaml : diff.AfterExtensionYaml;
                RestoreExtensionSections(scene, ent, targetExt, context);
            }

            if (diff.HierarchyChanged) {
                const UUID targetParentUUID = isUndo ? diff.BeforeParentUUID : diff.AfterParentUUID;
                const u32 targetSibIdx = isUndo ? diff.BeforeSiblingIndex : diff.AfterSiblingIndex;
                const bool targetInheritT = isUndo ? diff.BeforeInheritTransform : diff.AfterInheritTransform;
                const bool targetInheritS = isUndo ? diff.BeforeInheritScale : diff.AfterInheritScale;

                if (ent.HasComponent<HierarchyComponent>()) {
                    auto& hc = ent.GetComponent<HierarchyComponent>();
                    if (hc.Parent != entt::null && registry.valid(hc.Parent) && registry.all_of<IDComponent>(hc.Parent)) {
                        touchedParentUUIDs.insert(static_cast<u64>(registry.get<IDComponent>(hc.Parent).ID));
                    }
                    hc.InheritTransform = targetInheritT;
                    hc.InheritScale = targetInheritS;
                }
                Entity newParent = (static_cast<u64>(targetParentUUID) != 0)
                    ? scene.GetEntityByUUID(targetParentUUID)
                    : Entity{};
                ent.SetParent(newParent, false);
                if (ent.HasComponent<HierarchyComponent>()) {
                    auto& hc = ent.GetComponent<HierarchyComponent>();
                    hc.InheritTransform = targetInheritT;
                    hc.InheritScale = targetInheritS;
                }
                if (static_cast<u64>(targetParentUUID) != 0) {
                    touchedParentUUIDs.insert(static_cast<u64>(targetParentUUID));
                    targetSiblingByParentAndChild[static_cast<u64>(targetParentUUID)][static_cast<u64>(diff.EntityUUID)] = targetSibIdx;
                }
            }
        }

        // 4. Link recreated entities into their exact parents before propagating transforms/states.
        for (size_t i = 0; i < toRecreate.size(); ++i) {
            const auto& rec = toRecreate[i];
            Entity ent = recreatedEntities[i];
            Entity parentEnt = (static_cast<u64>(rec.ParentUUID) != 0)
                ? scene.GetEntityByUUID(rec.ParentUUID)
                : Entity{};
            ent.SetParent(parentEnt, false);
            auto& hc = ent.HasComponent<HierarchyComponent>()
                ? ent.GetComponent<HierarchyComponent>()
                : ent.AddComponent<HierarchyComponent>();
            hc.InheritTransform = rec.InheritTransform;
            hc.InheritScale = rec.InheritScale;
        }

        // Record pre-UpdateWorldTransforms fallback indices for untouched survivors under touched parents.
        std::unordered_map<u64, std::unordered_map<u64, u32>> fallbackOrder;
        for (const u64 pUUID : touchedParentUUIDs) {
            Entity parentEnt = scene.GetEntityByUUID(UUID(pUUID));
            if (!parentEnt || !parentEnt.HasComponent<HierarchyComponent>()) continue;
            const auto& children = parentEnt.GetComponent<HierarchyComponent>().Children;
            auto& mapRef = fallbackOrder[pUUID];
            for (size_t idx = 0; idx < children.size(); ++idx) {
                const entt::entity ch = children[idx];
                if (ch != entt::null && registry.valid(ch) && registry.all_of<IDComponent>(ch)) {
                    mapRef.emplace(static_cast<u64>(registry.get<IDComponent>(ch).ID), static_cast<u32>(idx));
                }
            }
        }

        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();

        // Restore exact SiblingIndex ordering on every touched parent AFTER UpdateWorldTransforms().
        for (const u64 pUUID : touchedParentUUIDs) {
            Entity parentEnt = scene.GetEntityByUUID(UUID(pUUID));
            if (!parentEnt || !parentEnt.HasComponent<HierarchyComponent>()) continue;
            auto& hc = parentEnt.GetComponent<HierarchyComponent>();
            const entt::entity parentHandle = static_cast<entt::entity>(parentEnt);

            const auto& explicitIndices = targetSiblingByParentAndChild[pUUID];
            const auto& preIndices = fallbackOrder[pUUID];

            std::vector<std::pair<u32, entt::entity>> sortedChildren;
            for (const entt::entity ch : hc.Children) {
                if (ch == entt::null || !registry.valid(ch) || !registry.all_of<HierarchyComponent>(ch) ||
                    registry.get<HierarchyComponent>(ch).Parent != parentHandle) {
                    continue;
                }
                u32 rank = 0x7FFFFFFFu;
                if (registry.all_of<IDComponent>(ch)) {
                    const u64 cid = static_cast<u64>(registry.get<IDComponent>(ch).ID);
                    if (const auto eIt = explicitIndices.find(cid); eIt != explicitIndices.end()) {
                        rank = eIt->second;
                    } else if (const auto fIt = preIndices.find(cid); fIt != preIndices.end()) {
                        rank = fIt->second;
                    }
                }
                sortedChildren.emplace_back(rank, ch);
            }
            std::stable_sort(sortedChildren.begin(), sortedChildren.end(), [](const auto& a, const auto& b) {
                return a.first < b.first;
            });
            hc.Children.clear();
            hc.Children.reserve(sortedChildren.size());
            for (const auto& [_, ch] : sortedChildren) {
                hc.Children.push_back(ch);
            }
        }

        for (Entity ent : touchedEntities) {
            if (ent && registry.valid(static_cast<entt::entity>(ent))) {
                ApplyPostRestoreBindings(ent, scene, physicsScene, context);
            }
        }
        if (physicsScene) {
            physicsScene->MarkBroadPhaseDirty();
        }
        return true;
    }

} // namespace Kite
