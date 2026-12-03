#pragma once
#include <Kite/Export.hpp>

#include <Kite/AnimationDocumentCommon.hpp>
#include <functional>
#include <optional>
#include <memory>

namespace Kite {

    struct ControllerEditCommand {
        std::string Label;
        AnimatorControllerDefinition Before;
        AnimatorControllerDefinition After;
        AnimatorControllerSelection BeforeSelection;
        AnimatorControllerSelection AfterSelection;
        uint64_t BeforeRevision = 0;
        uint64_t AfterRevision = 0;
        size_t EstimatedSizeBytes = 0;
    };

    class AnimatorEditorDocument {
    public:
        KITE_API AnimatorEditorDocument();
        ~AnimatorEditorDocument() = default;

        // Non-copyable, movable
        AnimatorEditorDocument(const AnimatorEditorDocument&) = delete;
        AnimatorEditorDocument& operator=(const AnimatorEditorDocument&) = delete;
        AnimatorEditorDocument(AnimatorEditorDocument&&) noexcept = default;
        AnimatorEditorDocument& operator=(AnimatorEditorDocument&&) noexcept = default;

        // Lifecycle & File IO
        KITE_API LifecycleResult NewController(const std::string& controllerName = "NewController");
        KITE_API LifecycleResult OpenController(const std::string& filePath, std::string* outError = nullptr);
        KITE_API LifecycleResult Close();
        KITE_API LifecycleResult Reload(std::string* outError = nullptr);

        KITE_API LifecycleResult ConfirmDiscardAndProceed(std::string* outError = nullptr);
        KITE_API LifecycleResult SaveAndProceed(std::string* outError = nullptr);
        KITE_API LifecycleResult CancelPendingAction();

        KITE_API bool Save(std::string* outError = nullptr);
        KITE_API bool SaveAs(const std::string& newPath, std::string* outError = nullptr);

        // Document State Queries
        const AnimatorControllerDefinition& GetDefinition() const { return m_Definition; }
        const std::string& GetFilePath() const { return m_FilePath; }
        bool IsDirty() const { return m_CurrentRevision != m_SavedRevision; }
        uint64_t GetCurrentRevision() const { return m_CurrentRevision; }
        uint64_t GetSavedRevision() const { return m_SavedRevision; }
        DocumentPendingAction GetPendingAction() const { return m_PendingAction; }
        const std::string& GetPendingPath() const { return m_PendingPath; }
        KITE_API AnimationDocumentStats GetStats() const;

        // Selection by stable authored ID
        const AnimatorControllerSelection& GetSelection() const { return m_Selection; }
        KITE_API void SelectState(const AnimationId& stateId);
        KITE_API void SelectTransition(const AnimationId& transitionId);
        KITE_API void SelectParameter(const AnimationId& parameterId);
        KITE_API void ClearSelection();

        // Transactional History API
        KITE_API bool BeginTransaction();
        bool IsInTransaction() const { return m_InTransaction; }
        KITE_API AnimatorControllerDefinition* GetTransactionCandidate();
        KITE_API bool CommitTransaction(const std::string& label = "Edit Controller", std::string* outError = nullptr);
        KITE_API void CancelTransaction();
        KITE_API bool Modify(const std::string& label, const std::function<bool(AnimatorControllerDefinition&)>& mutator, std::string* outError = nullptr);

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

        // Controller-level editing helpers (work inside or outside transactions)
        KITE_API bool SetControllerProperties(const std::string& name, const std::string& skeletonRef, const std::string& signature = "");
        KITE_API bool SetEntryState(const AnimationId& stateId);

        KITE_API bool AddParameter(const ParameterDefinition& param);
        KITE_API bool RemoveParameter(const AnimationId& paramId);
        KITE_API bool UpdateParameter(const ParameterDefinition& param);
        KITE_API bool ReorderParameters(size_t fromIndex, size_t toIndex);

        KITE_API bool AddState(const StateDefinition& state);
        KITE_API bool RemoveState(const AnimationId& stateId);
        KITE_API bool UpdateState(const StateDefinition& state);
        KITE_API bool ReorderStates(size_t fromIndex, size_t toIndex);

        KITE_API bool AddTransition(const TransitionDefinition& trans);
        KITE_API bool RemoveTransition(const AnimationId& transId);
        KITE_API bool UpdateTransition(const TransitionDefinition& trans);
        KITE_API bool ReorderTransitions(size_t fromIndex, size_t toIndex);

        KITE_API bool AddMask(const AvatarMaskDefinition& mask);
        KITE_API bool RemoveMask(const AnimationId& maskId);
        KITE_API bool UpdateMask(const AvatarMaskDefinition& mask);

        KITE_API bool AddLayer(const AnimationLayerDefinition& layer);
        KITE_API bool RemoveLayer(const AnimationId& layerId);
        KITE_API bool UpdateLayer(const AnimationLayerDefinition& layer);
        KITE_API bool ReorderLayers(size_t fromIndex, size_t toIndex);

        KITE_API bool AddAction(const OneShotActionDefinition& action);
        KITE_API bool RemoveAction(const AnimationId& actionId);
        KITE_API bool UpdateAction(const OneShotActionDefinition& action);

    private:
        KITE_API static AnimatorControllerDefinition CreateNeutralController(const std::string& name);
        KITE_API static AnimatorControllerDefinition RelocateDefinition(const AnimatorControllerDefinition& def, const std::string& oldPath, const std::string& newPath);
        KITE_API void EnforceHistoryLimits();
        KITE_API void RepairSelection(const AnimatorControllerDefinition& def);
        KITE_API LifecycleResult ExecutePendingAction(std::string* outError);

    private:
        AnimatorControllerDefinition m_Definition;
        std::string m_FilePath;
        AnimatorControllerSelection m_Selection;

        uint64_t m_CurrentRevision = 1;
        uint64_t m_SavedRevision = 1;
        uint64_t m_NextRevisionToken = 1;

        DocumentPendingAction m_PendingAction = DocumentPendingAction::None;
        std::string m_PendingPath;
        std::string m_PendingName;
        uint64_t m_PendingRevision = 0;

        bool m_InTransaction = false;
        AnimatorControllerDefinition m_WorkingCandidate;
        AnimatorControllerDefinition m_TransactionBefore;
        AnimatorControllerSelection m_TransactionBeforeSelection;

        std::vector<ControllerEditCommand> m_UndoStack;
        std::vector<ControllerEditCommand> m_RedoStack;

        size_t m_MaxCommands = 100;
        size_t m_MaxMemoryBytes = 32 * 1024 * 1024; // 32 MB
        size_t m_MaxSingleCommandBytes = 8 * 1024 * 1024; // 8 MB
    };

}

