#pragma once

#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEffectSerializer.hpp>
#include <string>
#include <vector>
#include <memory>
#include <optional>

namespace Kite {

    struct EffectEditCommand {
        std::string Label;
        ParticleEffectDefinition Before;
        ParticleEffectDefinition After;
        std::string BeforeSelection, AfterSelection;
        uint64_t BeforeRevision = 0, AfterRevision = 0;
    };

    class VFXEditorDocument {
    public:
        VFXEditorDocument();
        ~VFXEditorDocument() = default;

        // Lifecycle & File IO
        void NewEffect(const std::string& effectName = "NewEffect");
        bool OpenEffect(const std::string& filePath, std::vector<VFXDiagnostic>& diagnostics);
        bool Save(std::vector<VFXDiagnostic>& diagnostics);
        bool SaveAs(const std::string& newPath, std::vector<VFXDiagnostic>& diagnostics);

        const std::string& GetFilePath() const { return m_FilePath; }
        uint64_t GetIdentityUUID() const { return m_IdentityUUID; }
        uint64_t GetSemanticHash() const { return m_Definition.ComputeSemanticHash(); }
        void RelocateCleanDocument(const std::string& path) { if (!m_IsDirty) m_FilePath = path; }
        void MakeUnique();
        bool ApplyToAsset(std::vector<VFXDiagnostic>& diagnostics) { return Save(diagnostics); }
        void DiscardChanges();
        bool IsDirty() const { return m_IsDirty; }
        uint64_t GetCurrentRevision() const { return m_CurrentRevision; }
        uint64_t GetSemanticRevision() const { return m_SemanticRevision; }

        // Effect Definition Access
        const ParticleEffectDefinition& GetDefinition() const { return m_Definition; }
        ParticleEffectDefinition& GetDefinition() { return m_Definition; }
        void LoadDefinition(const ParticleEffectDefinition& definition);
        bool ReplaceDefinition(const ParticleEffectDefinition& definition, const std::string& label = "Edit Effect");
        void SetEffectName(const std::string& name);

        // Emitter Operations
        const std::string& GetSelectedEmitterId() const { return m_SelectedEmitterId; }
        void SelectEmitter(const std::string& id);
        EmitterDefinition* GetSelectedEmitter();
        const EmitterDefinition* GetSelectedEmitter() const;
        EmitterDefinition* FindEmitterById(const std::string& id);
        const EmitterDefinition* FindEmitterById(const std::string& id) const;

        std::string AddEmitter(const std::string& name = "New Emitter", const ParticleEmitterConfig& cfg = ParticleEmitterConfig::CreateNeutral());
        std::string DuplicateEmitter(const std::string& id);
        bool RemoveEmitter(const std::string& id, std::vector<VFXDiagnostic>& diagnostics);
        bool RenameEmitter(const std::string& id, const std::string& newName);
        bool ReorderEmitter(size_t fromIndex, size_t toIndex);
        bool SetEmitterEnabled(const std::string& id, bool enabled);
        bool ReplaceEmitterConfig(const std::string& id, const ParticleEmitterConfig& cfg);
        bool SetEmitterResources(const std::string& id, const EmitterResources& res);

        // Exposed Blackboard Parameters & Property Bindings (Undoable)
        bool AddExposedParameter(const VFXExposedParameter& param);
        bool RemoveExposedParameter(const std::string& paramId);
        bool RenameExposedParameter(const std::string& oldParamId, const std::string& newParamId);
        bool SetExposedParameterDefault(const std::string& paramId, const VFXTypedValue& defaultValue);
        bool AddParameterBinding(const VFXParameterBinding& binding);
        bool RemoveParameterBinding(const std::string& paramId, const std::string& emitterId, VFXBindableTarget target);

        // Visual Effect Graph & Sub-Emitter EventLink Authoring (Undoable, Layout-Isolated)
        bool EnsureEmitterGraphInitialized(const std::string& emitterId);
        std::string AddGraphNode(const std::string& emitterId, VFXGraphNode node);
        bool RemoveGraphNodes(const std::string& emitterId, const std::vector<std::string>& nodeIds);
        bool MoveGraphNodes(const std::string& emitterId, const std::vector<std::pair<std::string, glm::vec2>>& moves);
        bool AddGraphLink(const std::string& emitterId, const VFXGraphLink& link);
        bool RemoveGraphLink(const std::string& emitterId, const std::string& linkId);
        bool RemoveGraphLinkByDestPin(const std::string& emitterId, const std::string& toNodeId, const std::string& toPinId);
        bool SetGraphNodeConstant(const std::string& emitterId, const std::string& nodeId, const VFXTypedValue& value);
        bool AddEventLink(const VFXEventLink& link);
        bool RemoveEventLink(const std::string& channelId);

        // Undo / Redo
        void BeginTransaction();
        void CommitTransaction(const std::string& label);
        void CancelTransaction();
        bool Undo();
        bool Redo();
        bool CanUndo() const { return !m_UndoStack.empty(); }
        bool CanRedo() const { return !m_RedoStack.empty(); }

    private:
        void RecordChange(const std::string& label, const ParticleEffectDefinition& before, const std::string& beforeSelection);
        void MarkDirty();

    private:
        ParticleEffectDefinition m_Definition;
        ParticleEffectDefinition m_SavedDefinition;
        std::string m_FilePath;
        uint64_t m_IdentityUUID = 0;
        std::string m_SelectedEmitterId;

        bool m_IsDirty = false;
        uint64_t m_CurrentRevision = 0;
        uint64_t m_SavedRevision = 0;
        uint64_t m_NextRevision = 1;
        uint64_t m_SemanticRevision = 0;
        uint64_t m_LastSemanticHash = 0;
        std::string m_TransactionSelection;

        std::optional<ParticleEffectDefinition> m_TransactionBefore;

        std::vector<EffectEditCommand> m_UndoStack;
        std::vector<EffectEditCommand> m_RedoStack;
    };

}

