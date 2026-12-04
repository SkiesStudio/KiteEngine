#pragma once
#include <Kite/Export.hpp>

#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Scene.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SceneComponentCodec.hpp>

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite {

    class UIDocument;
    struct UIDocumentDef;
    class UIInstance;

    struct SceneEntityUndoRecord {
        UUID EntityUUID{ 0 };
        UUID ParentUUID{ 0 };
        u32 SiblingIndex = 0;
        bool InheritTransform = true;
        bool InheritScale = true;

        std::map<std::string, ComponentPropertyTree> Components;
        std::vector<UnknownComponentSection> PassiveSections;
        std::string ExtensionYaml;

        std::shared_ptr<UIDocument> CanvasDocument;
        std::shared_ptr<const UIDocumentDef> CanvasDefinition;
        std::shared_ptr<UIInstance> CanvasInstance;
    };

    struct SceneEntityComponentDiff {
        UUID EntityUUID{ 0 };

        bool HierarchyChanged = false;
        UUID BeforeParentUUID{ 0 };
        u32 BeforeSiblingIndex = 0;
        bool BeforeInheritTransform = true;
        bool BeforeInheritScale = true;

        UUID AfterParentUUID{ 0 };
        u32 AfterSiblingIndex = 0;
        bool AfterInheritTransform = true;
        bool AfterInheritScale = true;

        std::map<std::string, ComponentPropertyTree> AddedComponents;
        std::map<std::string, ComponentPropertyTree> RemovedComponents;
        std::vector<PropertyOverrideOp> ForwardPropertyOps;
        std::vector<PropertyOverrideOp> ReversePropertyOps;

        bool PassiveChanged = false;
        std::vector<UnknownComponentSection> BeforePassiveSections;
        std::vector<UnknownComponentSection> AfterPassiveSections;

        bool ExtensionChanged = false;
        std::string BeforeExtensionYaml;
        std::string AfterExtensionYaml;

        std::shared_ptr<UIDocument> BeforeCanvasDocument;
        std::shared_ptr<const UIDocumentDef> BeforeCanvasDefinition;
        std::shared_ptr<UIInstance> BeforeCanvasInstance;
        std::shared_ptr<UIDocument> AfterCanvasDocument;
        std::shared_ptr<const UIDocumentDef> AfterCanvasDefinition;
        std::shared_ptr<UIInstance> AfterCanvasInstance;
    };

    struct SceneCustomUndoCommand {
        std::function<bool()> UndoFn;
        std::function<bool()> RedoFn;
        size_t EstimatedBytes = 0;
    };

    struct SceneTransactionEntry {
        std::string Label;
        std::string CoalesceKey;
        u64 RevisionBefore = 0;
        u64 RevisionAfter = 0;

        std::vector<SceneEntityUndoRecord> CreatedEntities;
        std::vector<SceneEntityUndoRecord> DeletedEntities;
        std::vector<SceneEntityComponentDiff> ModifiedEntities;
        std::optional<SceneCustomUndoCommand> CustomCommand;
        size_t EstimatedBytes = 0;
    };

    class SceneTransactionHistory {
    public:
        static constexpr size_t DefaultMaxTransactions = 128;
        static constexpr size_t DefaultMaxRetainedBytes = 64ull * 1024ull * 1024ull;

        KITE_API void SetLimits(size_t maxTransactions, size_t maxRetainedBytes);
        size_t GetMaxTransactions() const { return m_MaxTransactions; }
        size_t GetMaxRetainedBytes() const { return m_MaxRetainedBytes; }

        KITE_API bool BeginTransaction(Scene& scene,
                              std::string label,
                              std::string coalesceKey = {},
                              PhysicsScene* physicsScene = nullptr,
                              const SceneSerializerContext* context = nullptr);

        KITE_API bool BeginEntityTransaction(Scene& scene,
                                    Entity targetEntity,
                                    std::string label,
                                    std::string coalesceKey = {},
                                    PhysicsScene* physicsScene = nullptr,
                                    const SceneSerializerContext* context = nullptr);

        KITE_API bool CommitTransaction(Scene& scene,
                               PhysicsScene* physicsScene = nullptr,
                               const SceneSerializerContext* context = nullptr,
                               bool allowCoalesce = false);

        KITE_API bool PushCustomCommand(std::string label,
                                        std::function<bool()> undoFn,
                                        std::function<bool()> redoFn,
                                        size_t estimatedBytes = 1024);

        KITE_API void CancelTransaction();
        bool IsTransactionOpen() const { return m_TransactionOpen; }

        KITE_API bool Undo(Scene& scene, PhysicsScene* physicsScene = nullptr, const SceneSerializerContext* context = nullptr);
        KITE_API bool Redo(Scene& scene, PhysicsScene* physicsScene = nullptr, const SceneSerializerContext* context = nullptr);

        bool CanUndo() const { return !m_UndoStack.empty(); }
        bool CanRedo() const { return !m_RedoStack.empty(); }
        size_t GetUndoCount() const { return m_UndoStack.size(); }
        size_t GetRedoCount() const { return m_RedoStack.size(); }
        KITE_API size_t GetRetainedBytes() const;

        std::string_view GetUndoLabel() const {
            return m_UndoStack.empty() ? std::string_view{} : std::string_view(m_UndoStack.back().Label);
        }
        std::string_view GetRedoLabel() const {
            return m_RedoStack.empty() ? std::string_view{} : std::string_view(m_RedoStack.back().Label);
        }

        KITE_API void Clear();
        void MarkSaved() { m_SavedRevision = m_WorkingRevision; }
        bool IsDirty() const { return m_WorkingRevision != m_SavedRevision; }
        u64 GetWorkingRevision() const { return m_WorkingRevision; }
        u64 GetSavedRevision() const { return m_SavedRevision; }

        KITE_API void SetRecordingSuspended(bool suspended);
        bool IsRecordingSuspended() const { return m_RecordingSuspended; }

    private:
        struct PendingTransaction {
            std::string Label;
            std::string CoalesceKey;
            bool Targeted = false;
            UUID TargetEntityUUID{ 0 };
            std::unordered_map<u64, SceneEntityUndoRecord> BeforeRecords;
        };

        KITE_API void EnforceBudget();
        KITE_API bool ApplyEntry(Scene& scene,
                        PhysicsScene* physicsScene,
                        const SceneTransactionEntry& entry,
                        bool isUndo,
                        const SceneSerializerContext* context);

    private:
        std::deque<SceneTransactionEntry> m_UndoStack;
        std::vector<SceneTransactionEntry> m_RedoStack;

        PendingTransaction m_Pending;
        bool m_TransactionOpen = false;
        bool m_RecordingSuspended = false;

        u64 m_NextRevision = 1;
        u64 m_WorkingRevision = 0;
        u64 m_SavedRevision = 0;

        size_t m_MaxTransactions = DefaultMaxTransactions;
        size_t m_MaxRetainedBytes = DefaultMaxRetainedBytes;
    };

} // namespace Kite
