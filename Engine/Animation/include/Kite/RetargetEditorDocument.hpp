#pragma once
#include <Kite/Export.hpp>

#include <Kite/AnimationDocumentCommon.hpp>
#include <Kite/AnimationRetargeter.hpp>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Kite {

    struct RetargetProfileEditCommand {
        std::string Label;
        AnimationRetargetProfileDefinition Before;
        AnimationRetargetProfileDefinition After;
        uint64_t BeforeRevision = 0;
        uint64_t AfterRevision = 0;
        size_t EstimatedSizeBytes = 0;
    };

    class RetargetEditorDocument {
    public:
        KITE_API RetargetEditorDocument();
        ~RetargetEditorDocument() = default;

        RetargetEditorDocument(const RetargetEditorDocument&) = delete;
        RetargetEditorDocument& operator=(const RetargetEditorDocument&) = delete;
        RetargetEditorDocument(RetargetEditorDocument&&) noexcept = default;
        RetargetEditorDocument& operator=(RetargetEditorDocument&&) noexcept = default;

        // Lifecycle & File IO
        KITE_API LifecycleResult NewProfile(const std::string& name = "NewRetargetProfile");
        KITE_API LifecycleResult OpenProfile(const std::string& filePath, std::string* outError = nullptr);
        KITE_API LifecycleResult Close();
        KITE_API LifecycleResult Reload(std::string* outError = nullptr);

        KITE_API LifecycleResult ConfirmDiscardAndProceed(std::string* outError = nullptr);
        KITE_API LifecycleResult SaveAndProceed(std::string* outError = nullptr);
        KITE_API LifecycleResult CancelPendingAction();

        KITE_API bool Save(std::string* outError = nullptr);
        KITE_API bool SaveAs(const std::string& newPath, std::string* outError = nullptr);

        // Document Queries
        const AnimationRetargetProfileDefinition& GetDefinition() const { return m_Definition; }
        const std::string& GetFilePath() const { return m_FilePath; }
        bool IsDirty() const { return m_CurrentRevision != m_SavedRevision; }
        uint64_t GetCurrentRevision() const { return m_CurrentRevision; }
        uint64_t GetSavedRevision() const { return m_SavedRevision; }
        DocumentPendingAction GetPendingAction() const { return m_PendingAction; }
        KITE_API AnimationDocumentStats GetStats() const;

        // Transactional History API
        KITE_API bool Modify(const std::string& label,
                    const std::function<bool(AnimationRetargetProfileDefinition&)>& mutator,
                    std::string* outError = nullptr);
        KITE_API bool Undo();
        KITE_API bool Redo();
        bool CanUndo() const { return !m_UndoStack.empty(); }
        bool CanRedo() const { return !m_RedoStack.empty(); }

        // Retarget Mapping Helpers
        KITE_API bool AddMapping(const RetargetJointMapping& mapping, std::string* outError = nullptr);
        KITE_API bool RemoveMapping(const AnimationId& mappingId, std::string* outError = nullptr);
        KITE_API bool UpdateMapping(const RetargetJointMapping& mapping, std::string* outError = nullptr);

        // Preview & Publish with last-ready retention on invalid/failed operations
        KITE_API bool EvaluatePreviewBake(const AnimationClipDefinition& sourceClip,
                                 const SkeletonDefinition& sourceRig,
                                 const SkeletonDefinition& targetRig,
                                 const RetargetBakeOptions& options = {});
        KITE_API RetargetBakeResult BakeAndPublish(const std::string& outputClipPath,
                                          const AnimationClipDefinition& sourceClip,
                                          const SkeletonDefinition& sourceRig,
                                          const SkeletonDefinition& targetRig,
                                          const RetargetBakeOptions& options = {});

        const AnimationClipDefinition* GetLastReadyBakedClip() const {
            return m_LastReadyClip.has_value() ? &(*m_LastReadyClip) : nullptr;
        }
        const std::vector<std::string>& GetLastBakeErrors() const { return m_LastBakeErrors; }
        const std::vector<std::string>& GetLastBakeDiagnostics() const { return m_LastBakeDiagnostics; }

    private:
        KITE_API static AnimationRetargetProfileDefinition CreateDefaultProfile(const std::string& name);
        KITE_API static AnimationRetargetProfileDefinition RelocateDefinition(const AnimationRetargetProfileDefinition& def,
                                                                     const std::string& oldPath,
                                                                     const std::string& newPath);
        KITE_API void EnforceHistoryLimits();
        KITE_API LifecycleResult ExecutePendingAction(std::string* outError);

    private:
        AnimationRetargetProfileDefinition m_Definition;
        std::string m_FilePath;

        uint64_t m_CurrentRevision = 1;
        uint64_t m_SavedRevision = 1;
        uint64_t m_NextRevisionToken = 1;

        DocumentPendingAction m_PendingAction = DocumentPendingAction::None;
        std::string m_PendingPath;
        std::string m_PendingName;
        uint64_t m_PendingRevision = 0;

        std::vector<RetargetProfileEditCommand> m_UndoStack;
        std::vector<RetargetProfileEditCommand> m_RedoStack;

        size_t m_MaxCommands = 100;
        size_t m_MaxMemoryBytes = 16 * 1024 * 1024;
        size_t m_MaxSingleCommandBytes = 4 * 1024 * 1024;

        std::optional<AnimationClipDefinition> m_LastReadyClip;
        std::vector<std::string> m_LastBakeErrors;
        std::vector<std::string> m_LastBakeDiagnostics;
    };

}
