#pragma once

#include <Axle/AnimationDocumentCommon.hpp>
#include <Axle/AnimationRetargeter.hpp>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Axle {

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
        RetargetEditorDocument();
        ~RetargetEditorDocument() = default;

        RetargetEditorDocument(const RetargetEditorDocument&) = delete;
        RetargetEditorDocument& operator=(const RetargetEditorDocument&) = delete;
        RetargetEditorDocument(RetargetEditorDocument&&) noexcept = default;
        RetargetEditorDocument& operator=(RetargetEditorDocument&&) noexcept = default;

        // Lifecycle & File IO
        LifecycleResult NewProfile(const std::string& name = "NewRetargetProfile");
        LifecycleResult OpenProfile(const std::string& filePath, std::string* outError = nullptr);
        LifecycleResult Close();
        LifecycleResult Reload(std::string* outError = nullptr);

        LifecycleResult ConfirmDiscardAndProceed(std::string* outError = nullptr);
        LifecycleResult SaveAndProceed(std::string* outError = nullptr);
        LifecycleResult CancelPendingAction();

        bool Save(std::string* outError = nullptr);
        bool SaveAs(const std::string& newPath, std::string* outError = nullptr);

        // Document Queries
        const AnimationRetargetProfileDefinition& GetDefinition() const { return m_Definition; }
        const std::string& GetFilePath() const { return m_FilePath; }
        bool IsDirty() const { return m_CurrentRevision != m_SavedRevision; }
        uint64_t GetCurrentRevision() const { return m_CurrentRevision; }
        uint64_t GetSavedRevision() const { return m_SavedRevision; }
        DocumentPendingAction GetPendingAction() const { return m_PendingAction; }
        AnimationDocumentStats GetStats() const;

        // Transactional History API
        bool Modify(const std::string& label,
                    const std::function<bool(AnimationRetargetProfileDefinition&)>& mutator,
                    std::string* outError = nullptr);
        bool Undo();
        bool Redo();
        bool CanUndo() const { return !m_UndoStack.empty(); }
        bool CanRedo() const { return !m_RedoStack.empty(); }

        // Retarget Mapping Helpers
        bool AddMapping(const RetargetJointMapping& mapping, std::string* outError = nullptr);
        bool RemoveMapping(const AnimationId& mappingId, std::string* outError = nullptr);
        bool UpdateMapping(const RetargetJointMapping& mapping, std::string* outError = nullptr);

        // Preview & Publish with last-ready retention on invalid/failed operations
        bool EvaluatePreviewBake(const AnimationClipDefinition& sourceClip,
                                 const SkeletonDefinition& sourceRig,
                                 const SkeletonDefinition& targetRig,
                                 const RetargetBakeOptions& options = {});
        RetargetBakeResult BakeAndPublish(const std::string& outputClipPath,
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
        static AnimationRetargetProfileDefinition CreateDefaultProfile(const std::string& name);
        static AnimationRetargetProfileDefinition RelocateDefinition(const AnimationRetargetProfileDefinition& def,
                                                                     const std::string& oldPath,
                                                                     const std::string& newPath);
        void EnforceHistoryLimits();
        LifecycleResult ExecutePendingAction(std::string* outError);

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
