#include <Axle/UI/UICanvasSession.hpp>
#include <Axle/UI/UIParser.hpp>
#include <Axle/UUID.hpp>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace Axle {

    namespace {
        void SetError(UIValidationDiagnostic* out, std::string msg, UINodeUID uid = kInvalidNodeUID) {
            if (!out) return;
            out->Message = std::move(msg);
            out->Line = 0;
            out->Column = 0;
            out->NodeUID = uid;
            out->IsWarning = false;
        }

        bool IsDescendantOrSelf(const UIDocumentDef& def, UINodeUID ancestorUID, UINodeUID queryUID) {
            UINodeUID cur = queryUID;
            while (cur != kInvalidNodeUID) {
                if (cur == ancestorUID) return true;
                const auto* node = def.FindNode(cur);
                cur = node ? node->ParentUID : kInvalidNodeUID;
            }
            return false;
        }

        void CollectSubtreeUIDs(const UIDocumentDef& def, UINodeUID rootUID, std::unordered_set<UINodeUID>& outUIDs) {
            const auto* node = def.FindNode(rootUID);
            if (!node || !outUIDs.insert(rootUID).second) return;
            for (UINodeUID childUID : node->ChildUIDs) {
                CollectSubtreeUIDs(def, childUID, outUIDs);
            }
        }
    } // namespace

    // --- UICanvasHistory ---
    bool UICanvasHistory::DocumentsEqual(const UIDocumentDef& a, const UIDocumentDef& b) {
        return a == b;
    }

    void UICanvasHistory::Reset(uint64_t savedRevision) {
        m_CurrentRevision = savedRevision;
        m_SavedRevision = savedRevision;
        m_NextRevision = savedRevision + 1;
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_Transaction.reset();
    }

    void UICanvasHistory::ResetSavedRevision(uint64_t savedRevision) {
        m_SavedRevision = savedRevision;
    }

    bool UICanvasHistory::RecordChange(std::string label,
                                       const UIDocumentDef& before,
                                       const UIDocumentDef& after,
                                       std::vector<UINodeUID> beforeSelection,
                                       std::vector<UINodeUID> afterSelection) {
        if (DocumentsEqual(before, after)) return false;
        if (m_Transaction.has_value()) {
            m_CurrentRevision = m_NextRevision++;
            return true;
        }

        Entry entry;
        entry.Label = std::move(label);
        entry.Before = before;
        entry.After = after;
        entry.BeforeRevision = m_CurrentRevision;
        entry.AfterRevision = m_NextRevision++;
        entry.BeforeSelection = std::move(beforeSelection);
        entry.AfterSelection = std::move(afterSelection);

        m_CurrentRevision = entry.AfterRevision;
        m_UndoStack.push_back(std::move(entry));
        m_RedoStack.clear();
        return true;
    }

    void UICanvasHistory::BeginTransaction(std::string label,
                                           const UIDocumentDef& before,
                                           std::vector<UINodeUID> beforeSelection) {
        m_Transaction = PendingTransaction{ std::move(label), before, std::move(beforeSelection) };
    }

    bool UICanvasHistory::CommitTransaction(std::string labelOverride,
                                            const UIDocumentDef& after,
                                            std::vector<UINodeUID> afterSelection) {
        if (!m_Transaction.has_value()) return false;
        PendingTransaction tx = std::move(*m_Transaction);
        m_Transaction.reset();

        if (DocumentsEqual(tx.Before, after)) {
            return false;
        }

        Entry entry;
        entry.Label = !labelOverride.empty() ? std::move(labelOverride) : std::move(tx.Label);
        entry.Before = std::move(tx.Before);
        entry.After = after;
        entry.BeforeRevision = m_CurrentRevision;
        entry.AfterRevision = m_NextRevision++;
        entry.BeforeSelection = std::move(tx.BeforeSelection);
        entry.AfterSelection = std::move(afterSelection);

        m_CurrentRevision = entry.AfterRevision;
        m_UndoStack.push_back(std::move(entry));
        m_RedoStack.clear();
        return true;
    }

    std::optional<std::pair<UIDocumentDef, std::vector<UINodeUID>>> UICanvasHistory::CancelTransaction() {
        if (!m_Transaction.has_value()) return std::nullopt;
        PendingTransaction tx = std::move(*m_Transaction);
        m_Transaction.reset();
        return std::make_pair(std::move(tx.Before), std::move(tx.BeforeSelection));
    }

    bool UICanvasHistory::Undo(UIDocumentDef& outDocument, std::vector<UINodeUID>& outSelection) {
        if (m_Transaction.has_value() || m_UndoStack.empty()) return false;
        Entry entry = std::move(m_UndoStack.back());
        m_UndoStack.pop_back();
        outDocument = entry.Before;
        outSelection = entry.BeforeSelection;
        m_CurrentRevision = entry.BeforeRevision;
        m_RedoStack.push_back(std::move(entry));
        return true;
    }

    bool UICanvasHistory::Redo(UIDocumentDef& outDocument, std::vector<UINodeUID>& outSelection) {
        if (m_Transaction.has_value() || m_RedoStack.empty()) return false;
        Entry entry = std::move(m_RedoStack.back());
        m_RedoStack.pop_back();
        outDocument = entry.After;
        outSelection = entry.AfterSelection;
        m_CurrentRevision = entry.AfterRevision;
        m_UndoStack.push_back(std::move(entry));
        return true;
    }

    void UICanvasHistory::UpdateDocumentIdentity(uint64_t newIdentity) {
        for (auto& entry : m_UndoStack) {
            entry.Before.FileIdentityUUID = newIdentity;
            entry.After.FileIdentityUUID = newIdentity;
        }
        for (auto& entry : m_RedoStack) {
            entry.Before.FileIdentityUUID = newIdentity;
            entry.After.FileIdentityUUID = newIdentity;
        }
        if (m_Transaction.has_value()) {
            m_Transaction->Before.FileIdentityUUID = newIdentity;
        }
    }

    std::string_view UICanvasHistory::UndoLabel() const noexcept {
        return m_UndoStack.empty() ? std::string_view{} : std::string_view(m_UndoStack.back().Label);
    }

    std::string_view UICanvasHistory::RedoLabel() const noexcept {
        return m_RedoStack.empty() ? std::string_view{} : std::string_view(m_RedoStack.back().Label);
    }

    // --- UICanvasSession ---
    UICanvasSession::UICanvasSession() {
        NewDocument();
    }

    void UICanvasSession::RefreshSharedWorking() {
        m_WorkingShared = std::make_shared<const UIDocumentDef>(m_Working);
    }

    void UICanvasSession::PruneSelection() {
        std::erase_if(m_SelectedNodes, [&](UINodeUID uid) {
            return m_Working.FindNode(uid) == nullptr;
        });
    }

    void UICanvasSession::NewDocument(std::string rootId, glm::vec2 refResolution) {
        UIDocumentDef def;
        const UINodeUID rootUID = def.AllocateNodeUID();
        UINodeDef root = UINodeDef::CreateDefault(UINodeType::Canvas, rootUID);
        root.ID = std::move(rootId);
        root.UseRectTransform = true;
        root.ReferenceResolution = refResolution;
        def.RootUID = rootUID;
        def.Nodes.push_back(std::move(root));

        m_Working = def;
        m_Saved = std::move(def);
        m_FilePath.reset();
        m_SelectedNodes = { rootUID };
        m_History.Reset(0);
        RefreshSharedWorking();
    }

    bool UICanvasSession::OpenDocument(const std::filesystem::path& path, UIValidationDiagnostic* error) {
        UIDocumentDef def;
        if (!UIParser::ParseFileDefinition(path, def, error)) {
            return false;
        }
        return LoadDefinition(std::move(def), path, error);
    }

    bool UICanvasSession::LoadDefinition(UIDocumentDef document,
                                         std::optional<std::filesystem::path> filePath,
                                         UIValidationDiagnostic* error) {
        if (!document.Validate(error)) {
            return false;
        }
        m_Working = document;
        m_Saved = std::move(document);
        m_FilePath = std::move(filePath);
        m_SelectedNodes.clear();
        if (m_Working.RootUID != kInvalidNodeUID) {
            m_SelectedNodes.push_back(m_Working.RootUID);
        }
        m_History.Reset(0);
        RefreshSharedWorking();
        return true;
    }

    bool UICanvasSession::Save(UIValidationDiagnostic* error) {
        if (!m_FilePath.has_value()) {
            SetError(error, "Cannot save canvas without a target file path");
            return false;
        }
        if (m_Working.FileIdentityUUID == 0) {
            m_Working.FileIdentityUUID = static_cast<uint64_t>(UUID());
        }
        if (!UIParser::SaveDefinition(*m_FilePath, m_Working, error, m_Working.FileIdentityUUID)) {
            return false;
        }
        m_Saved = m_Working;
        m_History.ResetSavedRevision(m_History.CurrentRevision());
        m_History.UpdateDocumentIdentity(m_Working.FileIdentityUUID);
        RefreshSharedWorking();
        return true;
    }

    bool UICanvasSession::SaveAs(const std::filesystem::path& newPath, UIValidationDiagnostic* error) {
        if (newPath.empty()) {
            SetError(error, "SaveAs target path cannot be empty");
            return false;
        }
        const uint64_t newIdentity = static_cast<uint64_t>(UUID());
        UIDocumentDef copyForSave = m_Working;
        copyForSave.FileIdentityUUID = newIdentity;
        if (!UIParser::SaveDefinition(newPath, copyForSave, error, newIdentity)) {
            return false;
        }
        m_Working.FileIdentityUUID = newIdentity;
        m_Saved = m_Working;
        m_FilePath = newPath;
        m_History.ResetSavedRevision(m_History.CurrentRevision());
        m_History.UpdateDocumentIdentity(newIdentity);
        RefreshSharedWorking();
        return true;
    }

    bool UICanvasSession::DiscardChanges(UIValidationDiagnostic* error) {
        if (m_FilePath.has_value()) {
            return OpenDocument(*m_FilePath, error);
        }
        m_Working = m_Saved;
        PruneSelection();
        m_History.Reset(0);
        RefreshSharedWorking();
        return true;
    }

    void UICanvasSession::RelocateCleanPath(const std::filesystem::path& newPath) {
        if (!IsDirty()) {
            m_FilePath = newPath;
        }
    }

    bool UICanvasSession::IsDirty() const noexcept {
        return m_History.CurrentRevision() != m_History.SavedRevision() ||
               !UICanvasHistory::DocumentsEqual(m_Working, m_Saved);
    }

    UINodeUID UICanvasSession::PrimarySelectedUID() const noexcept {
        return m_SelectedNodes.empty() ? kInvalidNodeUID : m_SelectedNodes.front();
    }

    void UICanvasSession::SetSelection(std::vector<UINodeUID> nodeUIDs) {
        m_SelectedNodes = std::move(nodeUIDs);
        PruneSelection();
    }

    bool UICanvasSession::Validate(UIValidationDiagnostic* error) const {
        return m_Working.Validate(error);
    }

    std::string UICanvasSession::Serialize() const {
        return UIParser::SerializeDefinition(m_Working);
    }

    bool UICanvasSession::ApplySourceCandidate(std::string_view candidateSource,
                                               std::vector<UIValidationDiagnostic>* outDiagnostics) {
        if (outDiagnostics) outDiagnostics->clear();
        UIDocumentDef candidate;
        UIValidationDiagnostic diag;
        if (!UIParser::ParseDefinition(candidateSource, candidate, &diag)) {
            if (outDiagnostics) outDiagnostics->push_back(diag);
            return false;
        }
        candidate.FileIdentityUUID = m_Working.FileIdentityUUID;
        if (!ValidateAndCommit(std::move(candidate), "Edit Source", &diag)) {
            if (outDiagnostics) outDiagnostics->push_back(diag);
            return false;
        }
        return true;
    }

    void UICanvasSession::BeginTransaction(std::string label) {
        m_History.BeginTransaction(std::move(label), m_Working, m_SelectedNodes);
    }

    bool UICanvasSession::CommitTransaction(std::string label) {
        return m_History.CommitTransaction(std::move(label), m_Working, m_SelectedNodes);
    }

    bool UICanvasSession::CancelTransaction() {
        auto reverted = m_History.CancelTransaction();
        if (!reverted.has_value()) return false;
        m_Working = std::move(reverted->first);
        m_SelectedNodes = std::move(reverted->second);
        PruneSelection();
        RefreshSharedWorking();
        return true;
    }

    bool UICanvasSession::Undo() {
        UIDocumentDef restored;
        std::vector<UINodeUID> restoredSel;
        if (!m_History.Undo(restored, restoredSel)) return false;
        m_Working = std::move(restored);
        m_SelectedNodes = std::move(restoredSel);
        PruneSelection();
        RefreshSharedWorking();
        return true;
    }

    bool UICanvasSession::Redo() {
        UIDocumentDef restored;
        std::vector<UINodeUID> restoredSel;
        if (!m_History.Redo(restored, restoredSel)) return false;
        m_Working = std::move(restored);
        m_SelectedNodes = std::move(restoredSel);
        PruneSelection();
        RefreshSharedWorking();
        return true;
    }

    bool UICanvasSession::ValidateAndCommit(UIDocumentDef candidate,
                                            std::string actionLabel,
                                            UIValidationDiagnostic* error,
                                            std::optional<std::vector<UINodeUID>> nextSelection) {
        if (!candidate.Validate(error)) {
            return false;
        }
        std::vector<UINodeUID> nextSel = nextSelection.has_value() ? *nextSelection : m_SelectedNodes;
        std::erase_if(nextSel, [&](UINodeUID uid) { return candidate.FindNode(uid) == nullptr; });
        if (nextSel.empty() && candidate.RootUID != kInvalidNodeUID) {
            nextSel.push_back(candidate.RootUID);
        }

        const UIDocumentDef before = m_Working;
        const auto beforeSel = m_SelectedNodes;
        m_Working = std::move(candidate);
        m_SelectedNodes = std::move(nextSel);
        m_History.RecordChange(std::move(actionLabel), before, m_Working, beforeSel, m_SelectedNodes);
        RefreshSharedWorking();
        return true;
    }

    UINodeUID UICanvasSession::CreateNode(UINodeType type,
                                          UINodeUID parentUID,
                                          std::optional<size_t> insertIndex,
                                          std::string id,
                                          UIValidationDiagnostic* error) {
        if (type == UINodeType::Canvas) {
            SetError(error, "Cannot create a nested Canvas node");
            return kInvalidNodeUID;
        }
        UIDocumentDef candidate = m_Working;
        UINodeUID targetParent = (parentUID == kInvalidNodeUID) ? candidate.RootUID : parentUID;
        UINodeDef* parent = candidate.FindNodeMutable(targetParent);
        if (!parent) {
            SetError(error, "Target parent UI node does not exist", targetParent);
            return kInvalidNodeUID;
        }

        const UINodeUID newUID = candidate.AllocateNodeUID();
        UINodeDef created = UINodeDef::CreateDefault(type, newUID);
        created.ID = std::move(id);
        created.ParentUID = targetParent;
        created.UseRectTransform = true;

        const size_t idx = insertIndex.has_value() ? std::min(*insertIndex, parent->ChildUIDs.size()) : parent->ChildUIDs.size();
        parent->ChildUIDs.insert(parent->ChildUIDs.begin() + static_cast<ptrdiff_t>(idx), newUID);
        candidate.Nodes.push_back(std::move(created));

        if (!ValidateAndCommit(std::move(candidate), std::string("Create ") + UINodeTypeToString(type), error, std::vector<UINodeUID>{ newUID })) {
            return kInvalidNodeUID;
        }
        return newUID;
    }

    bool UICanvasSession::DeleteNodes(std::span<const UINodeUID> uids, UIValidationDiagnostic* error) {
        if (uids.empty()) return false;
        UIDocumentDef candidate = m_Working;
        std::unordered_set<UINodeUID> toRemove;
        for (UINodeUID uid : uids) {
            if (uid == candidate.RootUID) {
                SetError(error, "Cannot delete the Canvas root node", uid);
                return false;
            }
            CollectSubtreeUIDs(candidate, uid, toRemove);
        }
        if (toRemove.empty()) return false;

        for (auto& node : candidate.Nodes) {
            std::erase_if(node.ChildUIDs, [&](UINodeUID childUID) { return toRemove.contains(childUID); });
        }
        std::erase_if(candidate.Nodes, [&](const UINodeDef& node) { return toRemove.contains(node.UID); });
        std::erase_if(candidate.Bindings, [&](const UIBindingDef& b) { return toRemove.contains(b.TargetNodeUID); });

        return ValidateAndCommit(std::move(candidate), "Delete Nodes", error);
    }

    std::vector<UINodeUID> UICanvasSession::DuplicateNodes(std::span<const UINodeUID> uids, UIValidationDiagnostic* error) {
        if (uids.empty()) return {};
        UIDocumentDef candidate = m_Working;
        std::vector<UINodeUID> topLevelUIDs;
        for (UINodeUID uid : uids) {
            if (uid == candidate.RootUID || !candidate.FindNode(uid)) continue;
            bool coveredBySelectedAncestor = false;
            for (UINodeUID other : uids) {
                if (other != uid && IsDescendantOrSelf(candidate, other, uid)) {
                    coveredBySelectedAncestor = true;
                    break;
                }
            }
            if (!coveredBySelectedAncestor) topLevelUIDs.push_back(uid);
        }
        if (topLevelUIDs.empty()) {
            SetError(error, "No duplicable UI nodes selected");
            return {};
        }

        std::unordered_set<std::string> usedIDs;
        for (const auto& n : candidate.Nodes) {
            if (!n.ID.empty()) usedIDs.insert(n.ID);
        }
        auto makeUniqueID = [&](const std::string& base) -> std::string {
            if (base.empty()) return {};
            std::string candidateID = base + "_copy";
            int n = 2;
            while (usedIDs.contains(candidateID)) {
                candidateID = base + "_copy_" + std::to_string(n++);
            }
            usedIDs.insert(candidateID);
            return candidateID;
        };

        std::vector<UINodeUID> createdRoots;
        std::unordered_map<UINodeUID, UINodeUID> uidRemap;

        auto cloneSubtree = [&](auto& self, UINodeUID srcUID, UINodeUID newParentUID) -> UINodeUID {
            const UINodeDef srcCopy = *candidate.FindNode(srcUID);
            const UINodeUID dstUID = candidate.AllocateNodeUID();
            uidRemap[srcUID] = dstUID;

            UINodeDef cloned = srcCopy;
            cloned.UID = dstUID;
            cloned.ParentUID = newParentUID;
            cloned.ChildUIDs.clear();
            cloned.ID = makeUniqueID(srcCopy.ID);

            const size_t insertPos = candidate.Nodes.size();
            candidate.Nodes.push_back(std::move(cloned));
            for (UINodeUID childSrc : srcCopy.ChildUIDs) {
                const UINodeUID childDst = self(self, childSrc, dstUID);
                candidate.Nodes[insertPos].ChildUIDs.push_back(childDst);
            }
            return dstUID;
        };

        for (UINodeUID srcRoot : topLevelUIDs) {
            const UINodeUID parentUID = candidate.FindNode(srcRoot)->ParentUID;
            const UINodeUID dstRoot = cloneSubtree(cloneSubtree, srcRoot, parentUID);
            if (auto* parent = candidate.FindNodeMutable(parentUID)) {
                auto it = std::find(parent->ChildUIDs.begin(), parent->ChildUIDs.end(), srcRoot);
                if (it != parent->ChildUIDs.end()) ++it;
                parent->ChildUIDs.insert(it, dstRoot);
            }
            createdRoots.push_back(dstRoot);
        }

        const size_t originalBindingCount = candidate.Bindings.size();
        for (size_t i = 0; i < originalBindingCount; ++i) {
            const auto it = uidRemap.find(candidate.Bindings[i].TargetNodeUID);
            if (it != uidRemap.end()) {
                UIBindingDef clonedBinding = candidate.Bindings[i];
                clonedBinding.TargetNodeUID = it->second;
                candidate.Bindings.push_back(std::move(clonedBinding));
            }
        }

        if (!ValidateAndCommit(std::move(candidate), "Duplicate Nodes", error, createdRoots)) {
            return {};
        }
        return createdRoots;
    }

    bool UICanvasSession::ReparentNode(UINodeUID nodeUID,
                                       UINodeUID newParentUID,
                                       std::optional<size_t> insertIndex,
                                       UIValidationDiagnostic* error) {
        if (nodeUID == m_Working.RootUID) {
            SetError(error, "Cannot reparent Canvas root node", nodeUID);
            return false;
        }
        if (IsDescendantOrSelf(m_Working, nodeUID, newParentUID)) {
            SetError(error, "Cannot reparent node under itself or a descendant", nodeUID);
            return false;
        }
        UIDocumentDef candidate = m_Working;
        UINodeDef* node = candidate.FindNodeMutable(nodeUID);
        UINodeDef* newParent = candidate.FindNodeMutable(newParentUID);
        if (!node || !newParent) {
            SetError(error, "Reparent target node or parent missing", nodeUID);
            return false;
        }
        if (auto* oldParent = candidate.FindNodeMutable(node->ParentUID)) {
            std::erase(oldParent->ChildUIDs, nodeUID);
        }
        node->ParentUID = newParentUID;
        const size_t idx = insertIndex.has_value() ? std::min(*insertIndex, newParent->ChildUIDs.size()) : newParent->ChildUIDs.size();
        newParent->ChildUIDs.insert(newParent->ChildUIDs.begin() + static_cast<ptrdiff_t>(idx), nodeUID);
        return ValidateAndCommit(std::move(candidate), "Reparent Node", error);
    }

    bool UICanvasSession::ReorderNode(UINodeUID nodeUID, size_t newIndex, UIValidationDiagnostic* error) {
        if (nodeUID == m_Working.RootUID) {
            SetError(error, "Cannot reorder Canvas root node", nodeUID);
            return false;
        }
        UIDocumentDef candidate = m_Working;
        const auto* node = candidate.FindNode(nodeUID);
        if (!node) {
            SetError(error, "Node not found", nodeUID);
            return false;
        }
        UINodeDef* parent = candidate.FindNodeMutable(node->ParentUID);
        if (!parent || parent->ChildUIDs.empty()) return false;
        auto it = std::find(parent->ChildUIDs.begin(), parent->ChildUIDs.end(), nodeUID);
        if (it == parent->ChildUIDs.end()) return false;

        parent->ChildUIDs.erase(it);
        const size_t clamped = std::min(newIndex, parent->ChildUIDs.size());
        parent->ChildUIDs.insert(parent->ChildUIDs.begin() + static_cast<ptrdiff_t>(clamped), nodeUID);
        return ValidateAndCommit(std::move(candidate), "Reorder Node", error);
    }

    bool UICanvasSession::SetNodeTransform(UINodeUID nodeUID, const RectTransform& transform, UIValidationDiagnostic* error) {
        return SetNodeProperty(nodeUID, [&](UINodeDef& node) {
            node.UseRectTransform = true;
            node.Transform = transform;
        }, "Transform Node", error);
    }

    bool UICanvasSession::SetNodeProperty(UINodeUID nodeUID,
                                          const std::function<void(UINodeDef&)>& mutator,
                                          std::string actionLabel,
                                          UIValidationDiagnostic* error) {
        if (!mutator) return false;
        UIDocumentDef candidate = m_Working;
        UINodeDef* node = candidate.FindNodeMutable(nodeUID);
        if (!node) {
            SetError(error, "UI node not found", nodeUID);
            return false;
        }
        mutator(*node);
        return ValidateAndCommit(std::move(candidate), std::move(actionLabel), error);
    }

    bool UICanvasSession::SetNodeBinding(UINodeUID nodeUID, const UIBindingDef& binding, UIValidationDiagnostic* error) {
        UIDocumentDef candidate = m_Working;
        if (!candidate.FindNode(nodeUID)) {
            SetError(error, "Binding target node not found", nodeUID);
            return false;
        }
        UIBindingDef updated = binding;
        updated.TargetNodeUID = nodeUID;
        std::erase_if(candidate.Bindings, [&](const UIBindingDef& b) {
            return b.TargetNodeUID == nodeUID && b.PropertyName == updated.PropertyName;
        });
        candidate.Bindings.push_back(std::move(updated));
        return ValidateAndCommit(std::move(candidate), "Set Binding", error);
    }

    bool UICanvasSession::RemoveNodeBinding(UINodeUID nodeUID, std::string_view propertyName, UIValidationDiagnostic* error) {
        UIDocumentDef candidate = m_Working;
        const size_t removed = std::erase_if(candidate.Bindings, [&](const UIBindingDef& b) {
            return b.TargetNodeUID == nodeUID && b.PropertyName == propertyName;
        });
        if (removed == 0) return false;
        return ValidateAndCommit(std::move(candidate), "Remove Binding", error);
    }

} // namespace Axle
