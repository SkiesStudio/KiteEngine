#include <Axle/VFXEditorDocument.hpp>
#include <Axle/VFXAssetCodec.hpp>
#include <algorithm>

namespace Axle {

    VFXEditorDocument::VFXEditorDocument() {
        NewEffect();
    }

    void VFXEditorDocument::NewEffect(const std::string& effectName) {
        m_Definition = ParticleEffectDefinition();
        m_Definition.Name = effectName;

        m_SelectedEmitterId.clear();
        m_FilePath.clear();
        m_IdentityUUID = 0;
        m_IsDirty = false;
        m_CurrentRevision = 0;
        m_SavedRevision = 0;
        m_NextRevision = 1;
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_TransactionBefore.reset();
        m_SavedDefinition = m_Definition;
    }

    bool VFXEditorDocument::OpenEffect(const std::string& filePath, std::vector<VFXDiagnostic>& diagnostics) {
        ParticleEffectDefinition candidate;
        uint64_t loadedUUID = 0;
        if (!VFXAssetCodec::LoadFromFile(filePath, candidate, &loadedUUID, &diagnostics, false)) {
            return false;
        }

        m_Definition = std::move(candidate);
        m_FilePath = filePath;
        m_IdentityUUID = loadedUUID;
        m_IsDirty = false;
        m_CurrentRevision = 0;
        m_SavedRevision = 0;
        m_NextRevision = 1;
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_TransactionBefore.reset();
        m_SavedDefinition = m_Definition;

        if (!m_Definition.Emitters.empty()) {
            m_SelectedEmitterId = m_Definition.Emitters[0].Id;
        } else {
            m_SelectedEmitterId.clear();
        }

        return true;
    }

    bool VFXEditorDocument::Save(std::vector<VFXDiagnostic>& diagnostics) {
        if (m_FilePath.empty()) {
            diagnostics.push_back(VFXDiagnostic{
                VFXDiagnosticSeverity::Error,
                "ERR_VFX_SAVE_NO_PATH",
                "",
                "Cannot save document without an authored file path. Use SaveAs."
            });
            return false;
        }
        std::vector<std::string> valErrors;
        if (!ValidateParticleEffectDefinition(m_Definition, valErrors)) {
            for (const auto& err : valErrors) {
                diagnostics.push_back(VFXDiagnostic{
                    VFXDiagnosticSeverity::Error,
                    "ERR_VFX_VALIDATION",
                    "",
                    err
                });
            }
            return false;
        }
        uint64_t savedUUID = 0;
        if (!VFXAssetCodec::SaveToFile(m_FilePath, m_Definition, &savedUUID, &diagnostics, /*forceNewUUID=*/false)) {
            diagnostics.push_back(VFXDiagnostic{
                VFXDiagnosticSeverity::Error,
                "ERR_VFX_WRITE_FAILED",
                "",
                "Failed to write particle effect asset to file: " + m_FilePath
            });
            return false;
        }
        m_IdentityUUID = savedUUID;
        m_SavedRevision = m_CurrentRevision;
        m_SavedDefinition = m_Definition;
        m_IsDirty = false;
        return true;
    }

    bool VFXEditorDocument::SaveAs(const std::string& newPath, std::vector<VFXDiagnostic>& diagnostics) {
        std::vector<std::string> valErrors;
        if (!ValidateParticleEffectDefinition(m_Definition, valErrors)) {
            for (const auto& err : valErrors) {
                diagnostics.push_back(VFXDiagnostic{
                    VFXDiagnosticSeverity::Error,
                    "ERR_VFX_VALIDATION",
                    "",
                    err
                });
            }
            return false;
        }

        uint64_t savedUUID = 0;
        if (!VFXAssetCodec::SaveToFile(newPath, m_Definition, &savedUUID, &diagnostics, /*forceNewUUID=*/true)) {
            diagnostics.push_back(VFXDiagnostic{
                VFXDiagnosticSeverity::Error,
                "ERR_VFX_WRITE_FAILED",
                "",
                "Failed to write particle effect asset to file: " + newPath
            });
            return false;
        }

        m_FilePath = newPath;
        m_IdentityUUID = savedUUID;
        m_SavedRevision = m_CurrentRevision;
        m_SavedDefinition = m_Definition;
        m_IsDirty = false;
        return true;
    }

    void VFXEditorDocument::MakeUnique() {
        m_FilePath.clear();
        m_IdentityUUID = 0;
        m_IsDirty = true;
    }

    void VFXEditorDocument::SetEffectName(const std::string& name) {
        if (m_Definition.Name != name) {
            ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
            m_Definition.Name = name;
            RecordChange("Rename Effect", before, beforeSelection);
        }
    }

    void VFXEditorDocument::SelectEmitter(const std::string& id) {
        if (FindEmitterById(id)) {
            m_SelectedEmitterId = id;
        }
    }

    EmitterDefinition* VFXEditorDocument::GetSelectedEmitter() {
        return FindEmitterById(m_SelectedEmitterId);
    }

    const EmitterDefinition* VFXEditorDocument::GetSelectedEmitter() const {
        return FindEmitterById(m_SelectedEmitterId);
    }

    EmitterDefinition* VFXEditorDocument::FindEmitterById(const std::string& id) {
        for (auto& emitter : m_Definition.Emitters) {
            if (emitter.Id == id) return &emitter;
        }
        return nullptr;
    }

    const EmitterDefinition* VFXEditorDocument::FindEmitterById(const std::string& id) const {
        for (const auto& emitter : m_Definition.Emitters) {
            if (emitter.Id == id) return &emitter;
        }
        return nullptr;
    }

    std::string VFXEditorDocument::AddEmitter(const std::string& name, const ParticleEmitterConfig& cfg) {
        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;

        EmitterDefinition emitter;
        do { emitter.Id = GenerateUniqueEmitterId(); } while (m_Definition.HasEmitter(emitter.Id));
        emitter.Name = name;
        emitter.Config = cfg;
        emitter.Config.Name = name;
        emitter.Enabled = true;

        std::string newId = emitter.Id;
        m_Definition.Emitters.push_back(std::move(emitter));
        m_SelectedEmitterId = newId;

        RecordChange("Add Emitter", before, beforeSelection);
        return newId;
    }

    std::string VFXEditorDocument::DuplicateEmitter(const std::string& id) {
        const auto* src = FindEmitterById(id);
        if (!src) return "";

        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;

        EmitterDefinition dup = *src;
        do { dup.Id = GenerateUniqueEmitterId(); } while (m_Definition.HasEmitter(dup.Id));
        dup.Name = src->Name + " (Copy)";
        dup.Config.Name = dup.Name;

        std::string newId = dup.Id;
        m_Definition.Emitters.push_back(std::move(dup));
        m_SelectedEmitterId = newId;

        RecordChange("Duplicate Emitter", before, beforeSelection);
        return newId;
    }

    bool VFXEditorDocument::RemoveEmitter(const std::string& id, std::vector<VFXDiagnostic>& diagnostics) {
        auto it = std::find_if(m_Definition.Emitters.begin(), m_Definition.Emitters.end(),
                               [&](const EmitterDefinition& e) { return e.Id == id; });
        if (it == m_Definition.Emitters.end()) return false;

        // Check if any other emitter references this target in sub-emitters
        for (const auto& emitter : m_Definition.Emitters) {
            if (emitter.Id == id) continue;
            for (const auto& sub : emitter.Config.SubEmitters) {
                if (sub.TargetEmitterName == id || sub.TargetEmitterName == it->Name) {
                    diagnostics.push_back(VFXDiagnostic{
                        VFXDiagnosticSeverity::Warning,
                        "WARN_VFX_DANGLING_LINK",
                        emitter.Id,
                        "Emitter '" + emitter.Name + "' references removed emitter '" + it->Name + "'."
                    });
                }
            }
        }

        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
        const auto removedName = it->Name;
        m_Definition.Emitters.erase(it);
        for (auto& source : m_Definition.Emitters)
            std::erase_if(source.Config.SubEmitters, [&](const auto& link) { return link.TargetEmitterName == id || link.TargetEmitterName == removedName; });

        if (m_SelectedEmitterId == id) {
            m_SelectedEmitterId = m_Definition.Emitters.empty() ? "" : m_Definition.Emitters[0].Id;
        }

        RecordChange("Remove Emitter", before, beforeSelection);
        return true;
    }

    bool VFXEditorDocument::RenameEmitter(const std::string& id, const std::string& newName) {
        auto* emitter = FindEmitterById(id);
        if (!emitter || emitter->Name == newName) return false;

        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
        for (auto& source : m_Definition.Emitters)
            for (auto& link : source.Config.SubEmitters)
                if (link.TargetEmitterName == emitter->Name) link.TargetEmitterName = id;
        emitter->Name = newName;
        emitter->Config.Name = newName;
        RecordChange("Rename Emitter", before, beforeSelection);
        return true;
    }

    bool VFXEditorDocument::ReorderEmitter(size_t fromIndex, size_t toIndex) {
        if (fromIndex >= m_Definition.Emitters.size() || toIndex >= m_Definition.Emitters.size() || fromIndex == toIndex) {
            return false;
        }

        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
        auto elem = std::move(m_Definition.Emitters[fromIndex]);
        m_Definition.Emitters.erase(m_Definition.Emitters.begin() + fromIndex);
        m_Definition.Emitters.insert(m_Definition.Emitters.begin() + toIndex, std::move(elem));

        RecordChange("Reorder Emitters", before, beforeSelection);
        return true;
    }

    bool VFXEditorDocument::SetEmitterEnabled(const std::string& id, bool enabled) {
        auto* emitter = FindEmitterById(id);
        if (!emitter || emitter->Enabled == enabled) return false;

        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
        emitter->Enabled = enabled;
        RecordChange("Toggle Emitter Enabled", before, beforeSelection);
        return true;
    }

    bool VFXEditorDocument::ReplaceEmitterConfig(const std::string& id, const ParticleEmitterConfig& cfg) {
        auto* emitter = FindEmitterById(id);
        if (!emitter) return false;

        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
        emitter->Config = cfg;
        RecordChange("Edit Emitter Config", before, beforeSelection);
        return true;
    }

    bool VFXEditorDocument::SetEmitterResources(const std::string& id, const EmitterResources& res) {
        auto* emitter = FindEmitterById(id);
        if (!emitter) return false;

        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
        emitter->Resources = res;
        RecordChange("Edit Emitter Resources", before, beforeSelection);
        return true;
    }

    bool VFXEditorDocument::AddExposedParameter(const VFXExposedParameter& param) {
        if (param.ParamId.empty()) return false;
        for (const auto& existing : m_Definition.ExposedParameters) {
            if (existing.ParamId == param.ParamId) return false;
        }
        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
        m_Definition.ExposedParameters.push_back(param);
        RecordChange("Add Exposed Parameter", before, beforeSelection);
        return true;
    }

    bool VFXEditorDocument::RemoveExposedParameter(const std::string& paramId) {
        auto it = std::find_if(m_Definition.ExposedParameters.begin(), m_Definition.ExposedParameters.end(),
                               [&](const VFXExposedParameter& p) { return p.ParamId == paramId; });
        if (it == m_Definition.ExposedParameters.end()) return false;
        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
        m_Definition.ExposedParameters.erase(it);
        std::erase_if(m_Definition.ParameterBindings,
                      [&](const VFXParameterBinding& b) { return b.ParamId == paramId; });
        RecordChange("Remove Exposed Parameter", before, beforeSelection);
        return true;
    }

    bool VFXEditorDocument::RenameExposedParameter(const std::string& oldParamId, const std::string& newParamId) {
        if (oldParamId.empty() || newParamId.empty() || oldParamId == newParamId) return false;
        auto targetIt = std::find_if(m_Definition.ExposedParameters.begin(), m_Definition.ExposedParameters.end(),
                                     [&](const VFXExposedParameter& p) { return p.ParamId == oldParamId; });
        if (targetIt == m_Definition.ExposedParameters.end()) return false;
        for (const auto& existing : m_Definition.ExposedParameters) {
            if (existing.ParamId == newParamId) return false;
        }
        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
        targetIt->ParamId = newParamId;
        if (targetIt->DisplayName == oldParamId || targetIt->DisplayName.empty()) {
            targetIt->DisplayName = newParamId;
        }
        for (auto& binding : m_Definition.ParameterBindings) {
            if (binding.ParamId == oldParamId) {
                binding.ParamId = newParamId;
            }
        }
        RecordChange("Rename Exposed Parameter", before, beforeSelection);
        return true;
    }

    bool VFXEditorDocument::SetExposedParameterDefault(const std::string& paramId, const VFXTypedValue& defaultValue) {
        auto it = std::find_if(m_Definition.ExposedParameters.begin(), m_Definition.ExposedParameters.end(),
                               [&](const VFXExposedParameter& p) { return p.ParamId == paramId; });
        if (it == m_Definition.ExposedParameters.end() || it->Type != defaultValue.Type) return false;
        if (it->DefaultValue == defaultValue) return false;
        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
        it->DefaultValue = defaultValue;
        RecordChange("Edit Exposed Parameter Default", before, beforeSelection);
        return true;
    }

    bool VFXEditorDocument::AddParameterBinding(const VFXParameterBinding& binding) {
        if (binding.ParamId.empty()) return false;
        const auto paramIt = std::find_if(m_Definition.ExposedParameters.begin(), m_Definition.ExposedParameters.end(),
                                          [&](const VFXExposedParameter& p) { return p.ParamId == binding.ParamId; });
        if (paramIt == m_Definition.ExposedParameters.end()) return false;
        for (const auto& existing : m_Definition.ParameterBindings) {
            if (existing == binding) return false;
        }
        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
        m_Definition.ParameterBindings.push_back(binding);
        RecordChange("Add Parameter Binding", before, beforeSelection);
        return true;
    }

    bool VFXEditorDocument::RemoveParameterBinding(const std::string& paramId,
                                                   const std::string& emitterId,
                                                   VFXBindableTarget target) {
        const size_t prevCount = m_Definition.ParameterBindings.size();
        ParticleEffectDefinition before = m_Definition;
        const auto beforeSelection = m_SelectedEmitterId;
        std::erase_if(m_Definition.ParameterBindings, [&](const VFXParameterBinding& b) {
            return b.ParamId == paramId && b.EmitterId == emitterId && b.Target == target;
        });
        if (m_Definition.ParameterBindings.size() == prevCount) return false;
        RecordChange("Remove Parameter Binding", before, beforeSelection);
        return true;
    }

    void VFXEditorDocument::LoadDefinition(const ParticleEffectDefinition& definition) {
        auto value = definition;
        NewEffect(value.Name);
        m_Definition = std::move(value);
        m_SavedDefinition = m_Definition;
        m_SelectedEmitterId = m_Definition.Emitters.empty() ? "" : m_Definition.Emitters.front().Id;
    }

    void VFXEditorDocument::DiscardChanges() {
        auto file = m_FilePath;
        LoadDefinition(m_SavedDefinition);
        m_FilePath = std::move(file);
    }

    bool VFXEditorDocument::ReplaceDefinition(const ParticleEffectDefinition& definition, const std::string& label) {
        if (m_Definition == definition) return false;
        auto before = m_Definition;
        auto selection = m_SelectedEmitterId;
        m_Definition = definition;
        if (!FindEmitterById(m_SelectedEmitterId))
            m_SelectedEmitterId = definition.Emitters.empty() ? "" : definition.Emitters.front().Id;
        RecordChange(label, before, selection);
        return true;
    }

    void VFXEditorDocument::BeginTransaction() {
        if (!m_TransactionBefore) {
            m_TransactionBefore = m_Definition;
            m_TransactionSelection = m_SelectedEmitterId;
        }
    }

    void VFXEditorDocument::CommitTransaction(const std::string& label) {
        if (m_TransactionBefore) {
            auto before = std::move(*m_TransactionBefore);
            m_TransactionBefore.reset();
            RecordChange(label, before, m_TransactionSelection);
        }
    }

    void VFXEditorDocument::RecordChange(const std::string& label, const ParticleEffectDefinition& before, const std::string& selection) {
        if (before == m_Definition) return;
        if (m_TransactionBefore) { MarkDirty(); return; }
        EffectEditCommand cmd;
        cmd.Label = label;
        cmd.Before = before;
        cmd.After = m_Definition;
        cmd.BeforeSelection = selection;
        cmd.AfterSelection = m_SelectedEmitterId;
        cmd.BeforeRevision = m_CurrentRevision;
        cmd.AfterRevision = m_NextRevision++;
        m_CurrentRevision = cmd.AfterRevision;
        m_UndoStack.push_back(std::move(cmd));
        m_RedoStack.clear();
        MarkDirty();
    }

    bool VFXEditorDocument::Undo() {
        if (m_UndoStack.empty()) return false;
        auto cmd = std::move(m_UndoStack.back());
        m_UndoStack.pop_back();
        m_Definition = cmd.Before;
        m_SelectedEmitterId = cmd.BeforeSelection;
        m_CurrentRevision = cmd.BeforeRevision;
        m_RedoStack.push_back(std::move(cmd));
        MarkDirty();
        return true;
    }

    bool VFXEditorDocument::Redo() {
        if (m_RedoStack.empty()) return false;
        auto cmd = std::move(m_RedoStack.back());
        m_RedoStack.pop_back();
        m_Definition = cmd.After;
        m_SelectedEmitterId = cmd.AfterSelection;
        m_CurrentRevision = cmd.AfterRevision;
        m_UndoStack.push_back(std::move(cmd));
        MarkDirty();
        return true;
    }

    void VFXEditorDocument::MarkDirty() {
        m_IsDirty = (m_CurrentRevision != m_SavedRevision) || (m_TransactionBefore && *m_TransactionBefore != m_Definition);
    }
}
