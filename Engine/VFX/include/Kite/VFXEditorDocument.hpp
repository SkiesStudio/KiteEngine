#pragma once
#include <Kite/Export.hpp>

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
        KITE_API VFXEditorDocument();
        ~VFXEditorDocument() = default;

        // Lifecycle & File IO
        KITE_API void NewEffect(const std::string& effectName = "NewEffect");
        KITE_API bool OpenEffect(const std::string& filePath, std::vector<VFXDiagnostic>& diagnostics);
        KITE_API bool Save(std::vector<VFXDiagnostic>& diagnostics);
        KITE_API bool SaveAs(const std::string& newPath, std::vector<VFXDiagnostic>& diagnostics);

        const std::string& GetFilePath() const { return m_FilePath; }
        uint64_t GetIdentityUUID() const { return m_IdentityUUID; }
        uint64_t GetSemanticHash() const { return m_Definition.ComputeSemanticHash(); }
        void RelocateCleanDocument(const std::string& path) { if (!m_IsDirty) m_FilePath = path; }
        KITE_API void MakeUnique();
        bool ApplyToAsset(std::vector<VFXDiagnostic>& diagnostics) { return Save(diagnostics); }
        KITE_API void DiscardChanges();
        bool IsDirty() const { return m_IsDirty; }
        uint64_t GetCurrentRevision() const { return m_CurrentRevision; }
        uint64_t GetSemanticRevision() const { return m_SemanticRevision; }

        // Effect Definition Access
        const ParticleEffectDefinition& GetDefinition() const { return m_Definition; }
        ParticleEffectDefinition& GetDefinition() { return m_Definition; }
        KITE_API void LoadDefinition(const ParticleEffectDefinition& definition);
        KITE_API bool ReplaceDefinition(const ParticleEffectDefinition& definition, const std::string& label = "Edit Effect");
        KITE_API void SetEffectName(const std::string& name);

        // Emitter Operations
        const std::string& GetSelectedEmitterId() const { return m_SelectedEmitterId; }
        KITE_API void SelectEmitter(const std::string& id);
        KITE_API EmitterDefinition* GetSelectedEmitter();
        KITE_API const EmitterDefinition* GetSelectedEmitter() const;
        KITE_API EmitterDefinition* FindEmitterById(const std::string& id);
        KITE_API const EmitterDefinition* FindEmitterById(const std::string& id) const;

        KITE_API std::string AddEmitter(const std::string& name = "New Emitter", const ParticleEmitterConfig& cfg = ParticleEmitterConfig::CreateNeutral());
        KITE_API std::string DuplicateEmitter(const std::string& id);
        KITE_API bool RemoveEmitter(const std::string& id, std::vector<VFXDiagnostic>& diagnostics);
        KITE_API bool RenameEmitter(const std::string& id, const std::string& newName);
        KITE_API bool ReorderEmitter(size_t fromIndex, size_t toIndex);
        KITE_API bool SetEmitterEnabled(const std::string& id, bool enabled);
        KITE_API bool ReplaceEmitterConfig(const std::string& id, const ParticleEmitterConfig& cfg);
        KITE_API bool SetEmitterResources(const std::string& id, const EmitterResources& res);

        // Exposed Blackboard Parameters & Property Bindings (Undoable)
        KITE_API bool AddExposedParameter(const VFXExposedParameter& param);
        KITE_API bool RemoveExposedParameter(const std::string& paramId);
        KITE_API bool RenameExposedParameter(const std::string& oldParamId, const std::string& newParamId);
        KITE_API bool SetExposedParameterDefault(const std::string& paramId, const VFXTypedValue& defaultValue);
        KITE_API bool AddParameterBinding(const VFXParameterBinding& binding);
        KITE_API bool RemoveParameterBinding(const std::string& paramId, const std::string& emitterId, VFXBindableTarget target);

        // Visual Effect Graph & Sub-Emitter EventLink Authoring (Undoable, Layout-Isolated)
        KITE_API bool EnsureEmitterGraphInitialized(const std::string& emitterId);
        KITE_API std::string AddGraphNode(const std::string& emitterId, VFXGraphNode node);
        KITE_API bool RemoveGraphNodes(const std::string& emitterId, const std::vector<std::string>& nodeIds);
        KITE_API bool MoveGraphNodes(const std::string& emitterId, const std::vector<std::pair<std::string, glm::vec2>>& moves);
        KITE_API bool AddGraphLink(const std::string& emitterId, const VFXGraphLink& link);
        KITE_API bool RemoveGraphLink(const std::string& emitterId, const std::string& linkId);
        KITE_API bool RemoveGraphLinkByDestPin(const std::string& emitterId, const std::string& toNodeId, const std::string& toPinId);
        KITE_API bool SetGraphNodeConstant(const std::string& emitterId, const std::string& nodeId, const VFXTypedValue& value);
        KITE_API bool AddEventLink(const VFXEventLink& link);
        KITE_API bool RemoveEventLink(const std::string& channelId);

        // Undo / Redo
        KITE_API void BeginTransaction();
        KITE_API void CommitTransaction(const std::string& label);
        KITE_API void CancelTransaction();
        KITE_API bool Undo();
        KITE_API bool Redo();
        bool CanUndo() const { return !m_UndoStack.empty(); }
        bool CanRedo() const { return !m_RedoStack.empty(); }

    private:
        KITE_API void RecordChange(const std::string& label, const ParticleEffectDefinition& before, const std::string& beforeSelection);
        KITE_API void MarkDirty();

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

