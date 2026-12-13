#pragma once
#include <Kite/Export.hpp>

#include <Kite/MaterialGraph.hpp>
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kite {

    enum class MaterialAssetFormat : uint8_t { Unknown, Flat, Graph, Instance, Function, Layer, LayerBlend };

    struct MaterialGraphDocumentSettings {
        std::string Name;
        std::string ShadingModel = "DefaultLit";
        std::string SurfaceType = "Opaque";
        std::string CullMode = "Back";
        bool DepthWrite = true;
    };

    class MaterialGraphHistory {
    public:
        struct Entry {
            std::string Label;
            MaterialGraphDocument Before;
            MaterialGraphDocument After;
            uint64_t BeforeRevision = 0;
            uint64_t AfterRevision = 0;
            std::vector<uint64_t> BeforeSelection;
            std::vector<uint64_t> AfterSelection;
        };

        void Reset(uint64_t savedRevision = 0);
        void ResetSavedRevision(uint64_t savedRevision);

        bool RecordChange(std::string label,
                          const MaterialGraphDocument& before,
                          const MaterialGraphDocument& after,
                          std::vector<uint64_t> beforeSelection,
                          std::vector<uint64_t> afterSelection);

        void BeginTransaction(std::string label,
                              const MaterialGraphDocument& before,
                              std::vector<uint64_t> beforeSelection);
        bool CommitTransaction(std::string labelOverride,
                               const MaterialGraphDocument& after,
                               std::vector<uint64_t> afterSelection);
        std::optional<std::pair<MaterialGraphDocument, std::vector<uint64_t>>> CancelTransaction();

        bool Undo(MaterialGraphDocument& outDocument, std::vector<uint64_t>& outSelection);
        bool Redo(MaterialGraphDocument& outDocument, std::vector<uint64_t>& outSelection);

        // Keeps stored snapshots synchronized after SaveAs assigns a new asset UUID.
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

        static bool DocumentsEqual(const MaterialGraphDocument& a, const MaterialGraphDocument& b);

    private:
        struct PendingTransaction {
            std::string Label;
            MaterialGraphDocument Before;
            std::vector<uint64_t> BeforeSelection;
        };

        uint64_t m_CurrentRevision = 0;
        uint64_t m_SavedRevision = 0;
        uint64_t m_NextRevision = 1;
        std::vector<Entry> m_UndoStack;
        std::vector<Entry> m_RedoStack;
        std::optional<PendingTransaction> m_Transaction;
    };

    // Transaction-safe editor backing session for Material Graph documents.
    // Owns the private working document revision, typed edit/layout history,
    // validation gate, and atomic .kiteasset persistence.
    class MaterialGraphSession {
    public:
        KITE_API explicit MaterialGraphSession(MaterialNodeRegistry registry = MaterialNodeRegistry::Builtins());

        KITE_API static MaterialAssetFormat InspectMaterialAssetSource(std::string_view source);
        KITE_API static MaterialAssetFormat InspectMaterialAssetFile(const std::filesystem::path& path);

        KITE_API void NewDocument(std::string name = "NewMaterial");
        KITE_API bool OpenDocument(const std::filesystem::path& path, MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool LoadDocument(MaterialGraphDocument document,
                          std::optional<std::filesystem::path> filePath = std::nullopt,
                          MaterialGraphDiagnostic* error = nullptr);

        KITE_API bool Save(MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool SaveAs(const std::filesystem::path& newPath, MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool DiscardChanges(MaterialGraphDiagnostic* error = nullptr);
        KITE_API void RelocateCleanPath(const std::filesystem::path& newPath);

        const MaterialGraphDocument& Document() const noexcept { return m_Working; }
        const MaterialGraphDocument& SavedDocument() const noexcept { return m_Saved; }
        const MaterialNodeRegistry& Registry() const noexcept { return m_Registry; }
        const std::optional<std::filesystem::path>& FilePath() const noexcept { return m_FilePath; }

        uint64_t WorkingRevision() const noexcept { return m_History.CurrentRevision(); }
        uint64_t SavedRevision() const noexcept { return m_History.SavedRevision(); }
        KITE_API bool IsDirty() const noexcept;
        bool CanSave() const noexcept { return m_FilePath.has_value(); }

        const std::vector<uint64_t>& SelectedNodeIDs() const noexcept { return m_SelectedNodes; }
        KITE_API void SetSelection(std::vector<uint64_t> nodeIDs);
        KITE_API const MaterialGraphNode* FindNode(uint64_t nodeID) const;
        KITE_API const MaterialGraphParameter* FindParameter(std::string_view name) const;

        KITE_API bool Validate(MaterialGraphIR& outIR, MaterialGraphDiagnostic* error = nullptr) const;
        KITE_API bool Serialize(std::string& outSource, MaterialGraphDiagnostic* error = nullptr) const;
        KITE_API bool CanConnect(const MaterialGraphEndpoint& from,
                        const MaterialGraphEndpoint& to,
                        MaterialGraphDiagnostic* reason = nullptr) const;

        KITE_API void BeginTransaction(std::string label = "Edit Graph");
        void BeginDrag(std::string label = "Move Nodes") { BeginTransaction(std::move(label)); }
        KITE_API bool CommitTransaction(std::string label = {});
        bool CommitDrag(std::string label = "Move Nodes") { return CommitTransaction(std::move(label)); }
        KITE_API bool CancelTransaction();

        KITE_API bool Undo();
        KITE_API bool Redo();
        bool CanUndo() const noexcept { return m_History.CanUndo(); }
        bool CanRedo() const noexcept { return m_History.CanRedo(); }
        const MaterialGraphHistory& History() const noexcept { return m_History; }

        KITE_API bool SetDocumentSettings(const MaterialGraphDocumentSettings& settings,
                                 MaterialGraphDiagnostic* error = nullptr);

        KITE_API uint64_t AddNode(std::string type,
                         std::array<float, 2> position,
                         std::optional<uint64_t> explicitID = std::nullopt,
                         std::vector<MaterialNodeProperty> properties = {},
                         std::vector<MaterialNodeProperty> attributes = {},
                         MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool RemoveNodes(std::span<const uint64_t> nodeIDs, MaterialGraphDiagnostic* error = nullptr);

        KITE_API bool SetNodePosition(uint64_t nodeID,
                             std::array<float, 2> position,
                             MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool SetNodePositions(std::span<const std::pair<uint64_t, std::array<float, 2>>> updates,
                              MaterialGraphDiagnostic* error = nullptr);

        KITE_API bool SetPinDefault(uint64_t nodeID,
                           std::string_view pinName,
                           MaterialValue value,
                           MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool SetNodeProperty(uint64_t nodeID,
                             std::string_view propertyName,
                             MaterialNodePropertyValue value,
                             MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool SetNodeAttribute(uint64_t nodeID,
                              std::string_view attributeName,
                              MaterialNodePropertyValue value,
                              MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool SetNodeSignature(uint64_t nodeID,
                              size_t signatureIndex,
                              MaterialGraphDiagnostic* error = nullptr);

        KITE_API bool ConnectPins(const MaterialGraphEndpoint& from,
                         const MaterialGraphEndpoint& to,
                         bool replaceExistingInput = true,
                         MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool DisconnectInput(const MaterialGraphEndpoint& to, MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool DisconnectConnection(const MaterialGraphConnection& connection, MaterialGraphDiagnostic* error = nullptr);

        KITE_API bool AddParameter(std::string name,
                          MaterialValue defaultValue,
                          MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool RemoveParameter(std::string_view name,
                             bool removeReferencingNodes = false,
                             MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool SetParameterDefault(std::string_view name,
                                 MaterialValue defaultValue,
                                 MaterialGraphDiagnostic* error = nullptr);
        KITE_API bool RenameParameter(std::string_view oldName,
                             std::string_view newName,
                             MaterialGraphDiagnostic* error = nullptr);

    private:
        KITE_API bool ValidateAndCommit(MaterialGraphDocument candidate,
                               std::string actionLabel,
                               MaterialGraphDiagnostic* error,
                               std::optional<std::vector<uint64_t>> nextSelection = std::nullopt);
        KITE_API void CommitLayoutChange(MaterialGraphDocument candidate, std::string actionLabel);
        KITE_API bool TryAdaptNodeForConnection(MaterialGraphDocument& candidate,
                                       const MaterialGraphEndpoint& from,
                                       const MaterialGraphEndpoint& to,
                                       MaterialGraphDiagnostic* error) const;
        KITE_API bool TryAdaptNodeForPin(MaterialGraphDocument& candidate,
                                uint64_t nodeID,
                                std::string_view pinName,
                                MaterialValueType requiredType,
                                MaterialGraphDiagnostic* error) const;
        KITE_API void ApplyNodeSignature(MaterialGraphNode& node, const MaterialNodeSignature& sig) const;
        KITE_API uint64_t AllocateNodeID(const MaterialGraphDocument& document) const;
        KITE_API bool PathsEquivalent(const std::filesystem::path& a, const std::filesystem::path& b) const;

        MaterialNodeRegistry m_Registry;
        MaterialGraphDocument m_Working;
        MaterialGraphDocument m_Saved;
        std::optional<std::filesystem::path> m_FilePath;
        std::vector<uint64_t> m_SelectedNodes;
        MaterialGraphHistory m_History;
    };

}
