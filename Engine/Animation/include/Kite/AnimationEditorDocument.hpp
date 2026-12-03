#pragma once
#include <Kite/Export.hpp>

#include <Kite/AnimationDocumentCommon.hpp>
#include <functional>
#include <optional>
#include <memory>

namespace Kite {

    struct ClipEditCommand {
        std::string Label;
        AnimationClipDefinition Before;
        AnimationClipDefinition After;
        AnimationClipSelection BeforeSelection;
        AnimationClipSelection AfterSelection;
        uint64_t BeforeRevision = 0;
        uint64_t AfterRevision = 0;
        size_t EstimatedSizeBytes = 0;
    };

    class AnimationEditorDocument {
    public:
        KITE_API AnimationEditorDocument();
        ~AnimationEditorDocument() = default;

        // Non-copyable, movable
        AnimationEditorDocument(const AnimationEditorDocument&) = delete;
        AnimationEditorDocument& operator=(const AnimationEditorDocument&) = delete;
        AnimationEditorDocument(AnimationEditorDocument&&) noexcept = default;
        AnimationEditorDocument& operator=(AnimationEditorDocument&&) noexcept = default;

        // Lifecycle & File IO
        KITE_API LifecycleResult NewClip(const std::string& clipName = "NewClip");
        KITE_API LifecycleResult OpenClip(const std::string& filePath, std::string* outError = nullptr);
        KITE_API LifecycleResult Close();
        KITE_API LifecycleResult Reload(std::string* outError = nullptr);

        KITE_API LifecycleResult ConfirmDiscardAndProceed(std::string* outError = nullptr);
        KITE_API LifecycleResult SaveAndProceed(std::string* outError = nullptr);
        KITE_API LifecycleResult CancelPendingAction();

        KITE_API bool Save(std::string* outError = nullptr);
        KITE_API bool SaveAs(const std::string& newPath, std::string* outError = nullptr);

        // Document State Queries
        const AnimationClipDefinition& GetDefinition() const { return m_Definition; }
        const std::string& GetFilePath() const { return m_FilePath; }
        bool IsDirty() const { return m_CurrentRevision != m_SavedRevision; }
        uint64_t GetCurrentRevision() const { return m_CurrentRevision; }
        uint64_t GetSavedRevision() const { return m_SavedRevision; }
        DocumentPendingAction GetPendingAction() const { return m_PendingAction; }
        const std::string& GetPendingPath() const { return m_PendingPath; }
        KITE_API AnimationDocumentStats GetStats() const;

        // Selection
        const AnimationClipSelection& GetSelection() const { return m_Selection; }
        KITE_API void SelectChannel(const std::string& boneName, AnimationChannelType channelType = AnimationChannelType::Translation);
        KITE_API void SelectEvent(const AnimationId& eventId);
        KITE_API void ClearSelection();

        // Transactional History API
        KITE_API bool BeginTransaction();
        bool IsInTransaction() const { return m_InTransaction; }
        KITE_API AnimationClipDefinition* GetTransactionCandidate();
        KITE_API bool CommitTransaction(const std::string& label = "Edit Clip", std::string* outError = nullptr);
        KITE_API void CancelTransaction();
        KITE_API bool Modify(const std::string& label, const std::function<bool(AnimationClipDefinition&)>& mutator, std::string* outError = nullptr);

        KITE_API bool Undo();
        KITE_API bool Redo();
        bool CanUndo() const { return !m_InTransaction && !m_UndoStack.empty(); }
        bool CanRedo() const { return !m_InTransaction && !m_RedoStack.empty(); }

        // History Limits
        KITE_API void SetHistoryLimits(size_t maxCommands, size_t maxMemoryBytes, size_t maxSingleCommandBytes);
        size_t GetMaxHistoryCommands() const { return m_MaxCommands; }
        size_t GetMaxHistoryMemoryBytes() const { return m_MaxMemoryBytes; }
        size_t GetMaxSingleCommandBytes() const { return m_MaxSingleCommandBytes; }
        KITE_API size_t GetHistoryMemoryUsage() const;

        // Clip-level editing helpers (work inside or outside transactions)
        KITE_API bool SetClipProperties(const std::string& name, float duration, float frameRate, const std::string& skeletonRef, const std::string& signature = "");
        KITE_API bool AddChannel(const AnimationChannel& channel);
        KITE_API bool RemoveChannel(const std::string& boneName);
        KITE_API bool ReorderChannels(size_t fromIndex, size_t toIndex);
        KITE_API bool UpdateChannel(const AnimationChannel& channel);
        KITE_API bool AddEvent(const AnimationEventDefinition& event);
        KITE_API bool RemoveEvent(const AnimationId& eventId);
        KITE_API bool ReorderEvents(size_t fromIndex, size_t toIndex);
        KITE_API bool UpdateEvent(const AnimationEventDefinition& event);
        KITE_API bool AddSyncMarker(const SyncMarkerDefinition& marker);
        KITE_API bool RemoveSyncMarker(const AnimationId& markerId);
        KITE_API bool UpdateSyncMarker(const SyncMarkerDefinition& marker);
        KITE_API bool AddCurve(const AnimationFloatCurve& curve);
        KITE_API bool RemoveCurve(const std::string& idOrName);
        KITE_API bool UpdateCurve(const AnimationFloatCurve& curve);

    private:
        KITE_API static AnimationClipDefinition CreateNeutralClip(const std::string& name);
        KITE_API static AnimationClipDefinition RelocateDefinition(const AnimationClipDefinition& def, const std::string& oldPath, const std::string& newPath);
        KITE_API void EnforceHistoryLimits();
        KITE_API void RepairSelection(const AnimationClipDefinition& def);
        KITE_API LifecycleResult ExecutePendingAction(std::string* outError);

    private:
        AnimationClipDefinition m_Definition;
        std::string m_FilePath;
        AnimationClipSelection m_Selection;

        uint64_t m_CurrentRevision = 1;
        uint64_t m_SavedRevision = 1;
        uint64_t m_NextRevisionToken = 1;

        DocumentPendingAction m_PendingAction = DocumentPendingAction::None;
        std::string m_PendingPath;
        std::string m_PendingName;
        uint64_t m_PendingRevision = 0;

        bool m_InTransaction = false;
        AnimationClipDefinition m_WorkingCandidate;
        AnimationClipDefinition m_TransactionBefore;
        AnimationClipSelection m_TransactionBeforeSelection;

        std::vector<ClipEditCommand> m_UndoStack;
        std::vector<ClipEditCommand> m_RedoStack;

        size_t m_MaxCommands = 100;
        size_t m_MaxMemoryBytes = 32 * 1024 * 1024; // 32 MB
        size_t m_MaxSingleCommandBytes = 8 * 1024 * 1024; // 8 MB
    };

}

