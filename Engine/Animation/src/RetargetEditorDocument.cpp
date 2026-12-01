#include <Kite/RetargetEditorDocument.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <algorithm>

namespace Kite {

    AnimationRetargetProfileDefinition RetargetEditorDocument::CreateDefaultProfile(const std::string& name) {
        AnimationRetargetProfileDefinition def;
        def.SchemaVersion = 1;
        def.Id = GenerateAnimationId();
        def.Name = name.empty() ? "NewRetargetProfile" : name;
        def.SourceSkeletonRef = "Source.kiteasset";
        def.TargetSkeletonRef = "Target.kiteasset";
        def.JointMappings.push_back({ GenerateAnimationId(), "Root", "", "Root", "", RetargetChainRole::Root, false });
        return def;
    }

    AnimationRetargetProfileDefinition RetargetEditorDocument::RelocateDefinition(
        const AnimationRetargetProfileDefinition& def,
        const std::string& oldPath,
        const std::string& newPath) {
        AnimationRetargetProfileDefinition relocated = def;
        relocated.SourceSkeletonRef = RelocateReferencePath(def.SourceSkeletonRef, oldPath, newPath);
        relocated.TargetSkeletonRef = RelocateReferencePath(def.TargetSkeletonRef, oldPath, newPath);
        return relocated;
    }

    RetargetEditorDocument::RetargetEditorDocument()
        : m_Definition(CreateDefaultProfile("NewRetargetProfile"))
        , m_CurrentRevision(1)
        , m_SavedRevision(1)
        , m_NextRevisionToken(1) {
    }

    AnimationDocumentStats RetargetEditorDocument::GetStats() const {
        AnimationDocumentStats stats;
        stats.UndoCount = m_UndoStack.size();
        stats.RedoCount = m_RedoStack.size();
        for (const auto& cmd : m_UndoStack) stats.HistoryMemoryBytes += cmd.EstimatedSizeBytes;
        for (const auto& cmd : m_RedoStack) stats.HistoryMemoryBytes += cmd.EstimatedSizeBytes;
        stats.CurrentRevision = m_CurrentRevision;
        stats.SavedRevision = m_SavedRevision;
        stats.IsDirty = IsDirty();
        stats.PendingAction = m_PendingAction;
        return stats;
    }

    LifecycleResult RetargetEditorDocument::NewProfile(const std::string& name) {
        if (IsDirty()) {
            m_PendingAction = DocumentPendingAction::New;
            m_PendingName = name;
            m_PendingRevision = m_CurrentRevision;
            return LifecycleResult::PendingConfirmation;
        }
        m_Definition = CreateDefaultProfile(name);
        m_FilePath.clear();
        m_CurrentRevision = ++m_NextRevisionToken;
        m_SavedRevision = m_CurrentRevision;
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_LastReadyClip.reset();
        m_LastBakeErrors.clear();
        m_LastBakeDiagnostics.clear();
        m_PendingAction = DocumentPendingAction::None;
        m_PendingPath.clear();
        m_PendingName.clear();
        return LifecycleResult::Executed;
    }

    LifecycleResult RetargetEditorDocument::OpenProfile(const std::string& filePath, std::string* outError) {
        if (filePath.empty()) {
            if (outError) *outError = "File path cannot be empty";
            return LifecycleResult::LoadFailed;
        }
        if (IsDirty()) {
            m_PendingAction = DocumentPendingAction::Open;
            m_PendingPath = filePath;
            m_PendingRevision = m_CurrentRevision;
            return LifecycleResult::PendingConfirmation;
        }
        AnimationRetargetProfileDefinition loaded;
        if (!AnimationAssetCodec::LoadRetargetProfile(filePath, loaded, outError)) {
            return LifecycleResult::LoadFailed;
        }
        m_Definition = std::move(loaded);
        m_FilePath = filePath;
        m_CurrentRevision = ++m_NextRevisionToken;
        m_SavedRevision = m_CurrentRevision;
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_PendingAction = DocumentPendingAction::None;
        m_PendingPath.clear();
        m_PendingName.clear();
        return LifecycleResult::Executed;
    }

    LifecycleResult RetargetEditorDocument::Close() {
        if (IsDirty()) {
            m_PendingAction = DocumentPendingAction::Close;
            m_PendingRevision = m_CurrentRevision;
            return LifecycleResult::PendingConfirmation;
        }
        m_Definition = CreateDefaultProfile("Closed");
        m_FilePath.clear();
        m_CurrentRevision = ++m_NextRevisionToken;
        m_SavedRevision = m_CurrentRevision;
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_LastReadyClip.reset();
        m_PendingAction = DocumentPendingAction::None;
        m_PendingPath.clear();
        m_PendingName.clear();
        return LifecycleResult::Executed;
    }

    LifecycleResult RetargetEditorDocument::Reload(std::string* outError) {
        if (m_FilePath.empty()) {
            if (outError) *outError = "Document is not backed by a file on disk";
            return LifecycleResult::LoadFailed;
        }
        if (IsDirty()) {
            m_PendingAction = DocumentPendingAction::Reload;
            m_PendingPath = m_FilePath;
            m_PendingRevision = m_CurrentRevision;
            return LifecycleResult::PendingConfirmation;
        }
        AnimationRetargetProfileDefinition loaded;
        if (!AnimationAssetCodec::LoadRetargetProfile(m_FilePath, loaded, outError)) {
            return LifecycleResult::LoadFailed;
        }
        m_Definition = std::move(loaded);
        m_CurrentRevision = ++m_NextRevisionToken;
        m_SavedRevision = m_CurrentRevision;
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_PendingAction = DocumentPendingAction::None;
        return LifecycleResult::Executed;
    }

    LifecycleResult RetargetEditorDocument::ExecutePendingAction(std::string* outError) {
        const DocumentPendingAction act = m_PendingAction;
        const std::string p = m_PendingPath;
        const std::string n = m_PendingName;
        m_PendingAction = DocumentPendingAction::None;
        m_PendingPath.clear();
        m_PendingName.clear();
        m_SavedRevision = m_CurrentRevision;
        switch (act) {
            case DocumentPendingAction::New: return NewProfile(n);
            case DocumentPendingAction::Open: return OpenProfile(p, outError);
            case DocumentPendingAction::Close: return Close();
            case DocumentPendingAction::Reload: return Reload(outError);
            default: return LifecycleResult::NoPendingAction;
        }
    }

    LifecycleResult RetargetEditorDocument::ConfirmDiscardAndProceed(std::string* outError) {
        if (m_PendingAction == DocumentPendingAction::None) return LifecycleResult::NoPendingAction;
        if (m_PendingRevision != m_CurrentRevision) {
            m_PendingAction = DocumentPendingAction::None;
            m_PendingPath.clear();
            m_PendingName.clear();
            if (outError) *outError = "Stale discard confirmation rejected";
            return LifecycleResult::StaleResponseRejected;
        }
        return ExecutePendingAction(outError);
    }

    LifecycleResult RetargetEditorDocument::SaveAndProceed(std::string* outError) {
        if (m_PendingAction == DocumentPendingAction::None) return LifecycleResult::NoPendingAction;
        if (m_PendingRevision != m_CurrentRevision) {
            m_PendingAction = DocumentPendingAction::None;
            m_PendingPath.clear();
            m_PendingName.clear();
            if (outError) *outError = "Stale save confirmation rejected";
            return LifecycleResult::StaleResponseRejected;
        }
        if (!Save(outError)) return LifecycleResult::SaveFailed;
        return ExecutePendingAction(outError);
    }

    LifecycleResult RetargetEditorDocument::CancelPendingAction() {
        if (m_PendingAction == DocumentPendingAction::None) return LifecycleResult::NoPendingAction;
        m_PendingAction = DocumentPendingAction::None;
        m_PendingPath.clear();
        m_PendingName.clear();
        return LifecycleResult::Cancelled;
    }

    bool RetargetEditorDocument::Save(std::string* outError) {
        if (m_FilePath.empty() || IsPackageOrReadOnlyPath(m_FilePath)) {
            if (outError) *outError = m_FilePath.empty() ? "No target path set for Save" : "Cannot overwrite read-only package asset";
            return false;
        }
        std::vector<std::string> errs;
        if (!m_Definition.Validate(&errs)) {
            if (outError) *outError = errs.empty() ? "Retarget profile failed validation" : errs.front();
            return false;
        }
        if (!AnimationAssetCodec::SaveRetargetProfile(m_FilePath, m_Definition, outError)) {
            return false;
        }
        m_SavedRevision = m_CurrentRevision;
        return true;
    }

    bool RetargetEditorDocument::SaveAs(const std::string& newPath, std::string* outError) {
        if (newPath.empty() || IsPackageOrReadOnlyPath(newPath)) {
            if (outError) *outError = "Invalid SaveAs path";
            return false;
        }
        AnimationRetargetProfileDefinition candidate = m_FilePath.empty()
            ? m_Definition
            : RelocateDefinition(m_Definition, m_FilePath, newPath);
        std::vector<std::string> errs;
        if (!candidate.Validate(&errs)) {
            if (outError) *outError = errs.empty() ? "Retarget profile failed validation" : errs.front();
            return false;
        }
        if (!AnimationAssetCodec::SaveRetargetProfile(newPath, candidate, outError)) {
            return false;
        }
        m_Definition = std::move(candidate);
        m_FilePath = newPath;
        m_SavedRevision = m_CurrentRevision;
        return true;
    }

    bool RetargetEditorDocument::Modify(const std::string& label,
                                        const std::function<bool(AnimationRetargetProfileDefinition&)>& mutator,
                                        std::string* outError) {
        if (!mutator) return false;
        AnimationRetargetProfileDefinition before = m_Definition;
        AnimationRetargetProfileDefinition candidate = before;
        if (!mutator(candidate)) {
            if (outError) *outError = "Retarget profile mutator declined change";
            return false;
        }
        std::vector<std::string> errs;
        if (!candidate.Validate(&errs)) {
            if (outError) *outError = errs.empty() ? "Candidate retarget profile failed validation" : errs.front();
            return false;
        }
        if (candidate == before) {
            return true;
        }
        const size_t cmdBytes = EstimateRetargetProfileMemory(before) + EstimateRetargetProfileMemory(candidate) + label.capacity();
        if (cmdBytes > m_MaxSingleCommandBytes) {
            if (outError) *outError = "Edit exceeds single undo command memory limit";
            return false;
        }
        const uint64_t nextRev = ++m_NextRevisionToken;
        RetargetProfileEditCommand cmd;
        cmd.Label = label;
        cmd.Before = std::move(before);
        cmd.After = candidate;
        cmd.BeforeRevision = m_CurrentRevision;
        cmd.AfterRevision = nextRev;
        cmd.EstimatedSizeBytes = cmdBytes;

        m_Definition = std::move(candidate);
        m_CurrentRevision = nextRev;
        m_RedoStack.clear();
        m_UndoStack.push_back(std::move(cmd));
        EnforceHistoryLimits();
        return true;
    }

    bool RetargetEditorDocument::Undo() {
        if (m_UndoStack.empty()) return false;
        RetargetProfileEditCommand cmd = std::move(m_UndoStack.back());
        m_UndoStack.pop_back();
        m_Definition = cmd.Before;
        m_CurrentRevision = cmd.BeforeRevision;
        m_RedoStack.push_back(std::move(cmd));
        return true;
    }

    bool RetargetEditorDocument::Redo() {
        if (m_RedoStack.empty()) return false;
        RetargetProfileEditCommand cmd = std::move(m_RedoStack.back());
        m_RedoStack.pop_back();
        m_Definition = cmd.After;
        m_CurrentRevision = cmd.AfterRevision;
        m_UndoStack.push_back(std::move(cmd));
        return true;
    }

    void RetargetEditorDocument::EnforceHistoryLimits() {
        while (m_UndoStack.size() > m_MaxCommands) {
            m_UndoStack.erase(m_UndoStack.begin());
        }
        size_t total = 0;
        for (const auto& cmd : m_UndoStack) total += cmd.EstimatedSizeBytes;
        while (total > m_MaxMemoryBytes && !m_UndoStack.empty()) {
            total -= m_UndoStack.front().EstimatedSizeBytes;
            m_UndoStack.erase(m_UndoStack.begin());
        }
    }

    bool RetargetEditorDocument::AddMapping(const RetargetJointMapping& mapping, std::string* outError) {
        return Modify("Add Retarget Mapping", [&](AnimationRetargetProfileDefinition& def) {
            RetargetJointMapping copy = mapping;
            if (copy.MappingId.empty()) copy.MappingId = GenerateAnimationId();
            def.JointMappings.push_back(std::move(copy));
            return true;
        }, outError);
    }

    bool RetargetEditorDocument::RemoveMapping(const AnimationId& mappingId, std::string* outError) {
        return Modify("Remove Retarget Mapping", [&](AnimationRetargetProfileDefinition& def) {
            const auto oldSize = def.JointMappings.size();
            def.JointMappings.erase(
                std::remove_if(def.JointMappings.begin(), def.JointMappings.end(),
                               [&](const RetargetJointMapping& m) { return m.MappingId == mappingId; }),
                def.JointMappings.end());
            return def.JointMappings.size() != oldSize;
        }, outError);
    }

    bool RetargetEditorDocument::UpdateMapping(const RetargetJointMapping& mapping, std::string* outError) {
        return Modify("Update Retarget Mapping", [&](AnimationRetargetProfileDefinition& def) {
            for (auto& existing : def.JointMappings) {
                if (existing.MappingId == mapping.MappingId) {
                    existing = mapping;
                    return true;
                }
            }
            return false;
        }, outError);
    }

    bool RetargetEditorDocument::EvaluatePreviewBake(const AnimationClipDefinition& sourceClip,
                                                     const SkeletonDefinition& sourceRig,
                                                     const SkeletonDefinition& targetRig,
                                                     const RetargetBakeOptions& options) {
        RetargetBakeOptions opts = options;
        if (opts.RetargetProfileRef.empty() && !m_FilePath.empty()) {
            opts.RetargetProfileRef = m_FilePath;
        }
        RetargetBakeResult res = AnimationRetargeter::BakeClip(sourceClip, sourceRig, targetRig, m_Definition, opts);
        m_LastBakeDiagnostics = std::move(res.Diagnostics);
        if (!res.Success) {
            m_LastBakeErrors = std::move(res.Errors);
            // Retain m_LastReadyClip unchanged!
            return false;
        }
        m_LastBakeErrors.clear();
        m_LastReadyClip = std::move(res.TargetClip);
        return true;
    }

    RetargetBakeResult RetargetEditorDocument::BakeAndPublish(const std::string& outputClipPath,
                                                              const AnimationClipDefinition& sourceClip,
                                                              const SkeletonDefinition& sourceRig,
                                                              const SkeletonDefinition& targetRig,
                                                              const RetargetBakeOptions& options) {
        RetargetBakeOptions opts = options;
        if (opts.RetargetProfileRef.empty() && !m_FilePath.empty()) {
            opts.RetargetProfileRef = m_FilePath;
        }
        RetargetBakeResult res = AnimationRetargeter::BakeAndPublishToFile(outputClipPath, sourceClip, sourceRig, targetRig, m_Definition, opts);
        m_LastBakeDiagnostics = res.Diagnostics;
        if (!res.Success) {
            m_LastBakeErrors = res.Errors;
            return res;
        }
        m_LastBakeErrors.clear();
        m_LastReadyClip = res.TargetClip;
        return res;
    }

}
