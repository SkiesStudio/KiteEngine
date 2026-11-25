#pragma once
#include <Axle/UI/UIDocumentDef.hpp>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Axle {

    class UICanvasHistory {
    public:
        struct Entry {
            std::string Label;
            UIDocumentDef Before;
            UIDocumentDef After;
            uint64_t BeforeRevision = 0;
            uint64_t AfterRevision = 0;
            std::vector<UINodeUID> BeforeSelection;
            std::vector<UINodeUID> AfterSelection;
        };

        void Reset(uint64_t savedRevision = 0);
        void ResetSavedRevision(uint64_t savedRevision);

        bool RecordChange(std::string label,
                          const UIDocumentDef& before,
                          const UIDocumentDef& after,
                          std::vector<UINodeUID> beforeSelection,
                          std::vector<UINodeUID> afterSelection);

        void BeginTransaction(std::string label,
                              const UIDocumentDef& before,
                              std::vector<UINodeUID> beforeSelection);
        bool CommitTransaction(std::string labelOverride,
                               const UIDocumentDef& after,
                               std::vector<UINodeUID> afterSelection);
        std::optional<std::pair<UIDocumentDef, std::vector<UINodeUID>>> CancelTransaction();

        bool Undo(UIDocumentDef& outDocument, std::vector<UINodeUID>& outSelection);
        bool Redo(UIDocumentDef& outDocument, std::vector<UINodeUID>& outSelection);

        void UpdateDocumentIdentity(uint64_t newIdentity);

        uint64_t CurrentRevision() const noexcept { return m_CurrentRevision; }
        uint64_t SavedRevision() const noexcept { return m_SavedRevision; }
        bool InTransaction() const noexcept { return m_Transaction.has_value(); }
        bool CanUndo() const noexcept { return !m_UndoStack.empty(); }
        bool CanRedo() const noexcept { return !m_RedoStack.empty(); }
        size_t UndoCount() const noexcept { return m_UndoStack.size(); }
        size_t RedoCount() const noexcept { return m_RedoStack.size(); }
        std::string_view UndoLabel() const noexcept;
        std::string_view RedoLabel() const noexcept;

        static bool DocumentsEqual(const UIDocumentDef& a, const UIDocumentDef& b);

    private:
        struct PendingTransaction {
            std::string Label;
            UIDocumentDef Before;
            std::vector<UINodeUID> BeforeSelection;
        };

        uint64_t m_CurrentRevision = 0;
        uint64_t m_SavedRevision = 0;
        uint64_t m_NextRevision = 1;
        std::vector<Entry> m_UndoStack;
        std::vector<Entry> m_RedoStack;
        std::optional<PendingTransaction> m_Transaction;
    };

    /// @brief Transaction-safe pure-CPU editor backing session for Canvas .axleasset documents.
    class UICanvasSession {
    public:
        UICanvasSession();

        void NewDocument(std::string rootId = "Canvas", glm::vec2 refResolution = { 1920.0f, 1080.0f });
        bool OpenDocument(const std::filesystem::path& path, UIValidationDiagnostic* error = nullptr);
        bool LoadDefinition(UIDocumentDef document,
                            std::optional<std::filesystem::path> filePath = std::nullopt,
                            UIValidationDiagnostic* error = nullptr);

        bool Save(UIValidationDiagnostic* error = nullptr);
        bool SaveAs(const std::filesystem::path& newPath, UIValidationDiagnostic* error = nullptr);
        bool DiscardChanges(UIValidationDiagnostic* error = nullptr);
        void RelocateCleanPath(const std::filesystem::path& newPath);

        const UIDocumentDef& Document() const noexcept { return m_Working; }
        const UIDocumentDef& SavedDocument() const noexcept { return m_Saved; }
        const std::shared_ptr<const UIDocumentDef>& DocumentPtr() const noexcept { return m_WorkingShared; }
        const std::optional<std::filesystem::path>& FilePath() const noexcept { return m_FilePath; }

        uint64_t WorkingRevision() const noexcept { return m_History.CurrentRevision(); }
        uint64_t SavedRevision() const noexcept { return m_History.SavedRevision(); }
        bool IsDirty() const noexcept;
        bool CanSave() const noexcept { return m_FilePath.has_value(); }

        const std::vector<UINodeUID>& SelectedNodeUIDs() const noexcept { return m_SelectedNodes; }
        UINodeUID PrimarySelectedUID() const noexcept;
        void SetSelection(std::vector<UINodeUID> nodeUIDs);

        const UINodeDef* FindNode(UINodeUID uid) const { return m_Working.FindNode(uid); }
        const UINodeDef* FindNodeByID(std::string_view id) const { return m_Working.FindNodeByID(id); }

        bool Validate(UIValidationDiagnostic* error = nullptr) const;
        std::string Serialize() const;
        bool ApplySourceCandidate(std::string_view candidateSource,
                                  std::vector<UIValidationDiagnostic>* outDiagnostics = nullptr);

        void BeginTransaction(std::string label = "Edit Canvas");
        bool CommitTransaction(std::string label = {});
        bool CancelTransaction();

        bool Undo();
        bool Redo();
        bool CanUndo() const noexcept { return m_History.CanUndo(); }
        bool CanRedo() const noexcept { return m_History.CanRedo(); }
        const UICanvasHistory& History() const noexcept { return m_History; }

        UINodeUID CreateNode(UINodeType type,
                             UINodeUID parentUID,
                             std::optional<size_t> insertIndex = std::nullopt,
                             std::string id = {},
                             UIValidationDiagnostic* error = nullptr);
        bool DeleteNodes(std::span<const UINodeUID> uids, UIValidationDiagnostic* error = nullptr);
        std::vector<UINodeUID> DuplicateNodes(std::span<const UINodeUID> uids, UIValidationDiagnostic* error = nullptr);
        bool ReparentNode(UINodeUID nodeUID,
                          UINodeUID newParentUID,
                          std::optional<size_t> insertIndex = std::nullopt,
                          UIValidationDiagnostic* error = nullptr);
        bool ReorderNode(UINodeUID nodeUID, size_t newIndex, UIValidationDiagnostic* error = nullptr);

        bool SetNodeTransform(UINodeUID nodeUID, const RectTransform& transform, UIValidationDiagnostic* error = nullptr);
        bool SetNodeProperty(UINodeUID nodeUID,
                             const std::function<void(UINodeDef&)>& mutator,
                             std::string actionLabel = "Edit Node Property",
                             UIValidationDiagnostic* error = nullptr);
        bool SetNodeBinding(UINodeUID nodeUID, const UIBindingDef& binding, UIValidationDiagnostic* error = nullptr);
        bool RemoveNodeBinding(UINodeUID nodeUID, std::string_view propertyName, UIValidationDiagnostic* error = nullptr);

    private:
        void RefreshSharedWorking();
        void PruneSelection();
        bool ValidateAndCommit(UIDocumentDef candidate,
                               std::string actionLabel,
                               UIValidationDiagnostic* error,
                               std::optional<std::vector<UINodeUID>> nextSelection = std::nullopt);

        UIDocumentDef m_Working;
        UIDocumentDef m_Saved;
        std::shared_ptr<const UIDocumentDef> m_WorkingShared;
        std::optional<std::filesystem::path> m_FilePath;
        UICanvasHistory m_History;
        std::vector<UINodeUID> m_SelectedNodes;
    };

} // namespace Axle
