#include <Kite/MaterialGraphSession.hpp>
#include <Kite/BlockText.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/UUID.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <unordered_set>

namespace Kite {
namespace {

    bool Fail(MaterialGraphDiagnostic* error,
              std::string code,
              std::string message,
              uint64_t nodeID = 0,
              std::string field = {}) {
        if (error) {
            *error = MaterialGraphDiagnostic{std::move(code), std::move(message), {}, nodeID, std::move(field)};
        }
        return false;
    }

    size_t ValueWidth(MaterialValueType type) {
        switch (type) {
            case MaterialValueType::Float: return 1;
            case MaterialValueType::Float2: return 2;
            case MaterialValueType::Float3: return 3;
            case MaterialValueType::Float4: return 4;
            case MaterialValueType::MaterialAttributes: return 0;
        }
        return 0;
    }

    bool FiniteValue(const MaterialValue& v) {
        if (v.Type == MaterialValueType::MaterialAttributes) return v.Components.empty();
        if (v.Components.size() != ValueWidth(v.Type)) return false;
        return std::all_of(v.Components.begin(), v.Components.end(), [](float c) { return std::isfinite(c); });
    }

    bool ParametersEqual(const MaterialGraphParameter& a, const MaterialGraphParameter& b) {
        return a.Name == b.Name && a.Default == b.Default;
    }

    bool PinsEqual(const MaterialGraphPin& a, const MaterialGraphPin& b) {
        return a.Name == b.Name && a.Type == b.Type && a.Default == b.Default;
    }

    bool PropertiesEqual(const MaterialNodeProperty& a, const MaterialNodeProperty& b) {
        return a.Name == b.Name && a.Value == b.Value;
    }

    bool NodesEqual(const MaterialGraphNode& a, const MaterialGraphNode& b) {
        if (a.ID != b.ID || a.Type != b.Type || a.EditorPosition != b.EditorPosition) return false;
        if (a.Attributes.size() != b.Attributes.size() || a.Properties.size() != b.Properties.size() ||
            a.Inputs.size() != b.Inputs.size() || a.Outputs.size() != b.Outputs.size()) {
            return false;
        }
        for (size_t i = 0; i < a.Attributes.size(); ++i)
            if (!PropertiesEqual(a.Attributes[i], b.Attributes[i])) return false;
        for (size_t i = 0; i < a.Properties.size(); ++i)
            if (!PropertiesEqual(a.Properties[i], b.Properties[i])) return false;
        for (size_t i = 0; i < a.Inputs.size(); ++i)
            if (!PinsEqual(a.Inputs[i], b.Inputs[i])) return false;
        for (size_t i = 0; i < a.Outputs.size(); ++i)
            if (!PinsEqual(a.Outputs[i], b.Outputs[i])) return false;
        return true;
    }

    bool ConnectionsEqual(const MaterialGraphConnection& a, const MaterialGraphConnection& b) {
        return a.From == b.From && a.To == b.To;
    }

    MaterialValue ConvertValueDefault(const MaterialValue& current,
                                      MaterialValueType targetType,
                                      const std::optional<MaterialValue>& schemaDefault) {
        MaterialValue out;
        out.Type = targetType;
        const size_t targetWidth = ValueWidth(targetType);
        if (current.Components.empty()) {
            if (schemaDefault && schemaDefault->Components.size() == targetWidth) {
                return *schemaDefault;
            }
            out.Components.assign(targetWidth, 0.0f);
            return out;
        }
        if (current.Components.size() == 1) {
            out.Components.assign(targetWidth, current.Components[0]);
            return out;
        }
        out.Components.reserve(targetWidth);
        for (size_t i = 0; i < targetWidth; ++i) {
            if (i < current.Components.size()) {
                out.Components.push_back(current.Components[i]);
            } else if (schemaDefault && i < schemaDefault->Components.size()) {
                out.Components.push_back(schemaDefault->Components[i]);
            } else {
                out.Components.push_back(i == 3 ? 1.0f : 0.0f);
            }
        }
        return out;
    }

    const MaterialGraphPin* FindNodePin(const std::vector<MaterialGraphPin>& pins, std::string_view name) {
        for (const auto& p : pins) if (p.Name == name) return &p;
        return nullptr;
    }

    MaterialGraphPin* FindNodePin(std::vector<MaterialGraphPin>& pins, std::string_view name) {
        for (auto& p : pins) if (p.Name == name) return &p;
        return nullptr;
    }

    const MaterialGraphNode* FindDocNode(const MaterialGraphDocument& doc, uint64_t id) {
        for (const auto& n : doc.Nodes) if (n.ID == id) return &n;
        return nullptr;
    }

    MaterialGraphNode* FindDocNode(MaterialGraphDocument& doc, uint64_t id) {
        for (auto& n : doc.Nodes) if (n.ID == id) return &n;
        return nullptr;
    }

    const MaterialGraphParameter* FindDocParameter(const MaterialGraphDocument& doc, std::string_view name) {
        for (const auto& p : doc.Parameters) if (p.Name == name) return &p;
        return nullptr;
    }

    MaterialGraphParameter* FindDocParameter(MaterialGraphDocument& doc, std::string_view name) {
        for (auto& p : doc.Parameters) if (p.Name == name) return &p;
        return nullptr;
    }

    MaterialNodeProperty* FindNodeProperty(std::vector<MaterialNodeProperty>& props, std::string_view name) {
        for (auto& p : props) if (p.Name == name) return &p;
        return nullptr;
    }

    const MaterialNodeProperty* FindNodeProperty(const std::vector<MaterialNodeProperty>& props, std::string_view name) {
        for (const auto& p : props) if (p.Name == name) return &p;
        return nullptr;
    }

    bool PinTypesCompatible(MaterialValueType fromType, MaterialValueType toType) {
        return fromType == toType || fromType == MaterialValueType::Float;
    }

    std::vector<uint64_t> PruneSelection(const MaterialGraphDocument& doc, std::vector<uint64_t> ids) {
        std::vector<uint64_t> out;
        out.reserve(ids.size());
        for (uint64_t id : ids) {
            if (FindDocNode(doc, id) && std::find(out.begin(), out.end(), id) == out.end()) {
                out.push_back(id);
            }
        }
        return out;
    }

    std::string StripOptionalFileIdentity(std::string_view source) {
        if (source.rfind("# KiteFileIdentity:", 0) == 0) {
            const auto nl = source.find('\n');
            if (nl == std::string_view::npos) return {};
            return std::string(source.substr(nl + 1));
        }
        return std::string(source);
    }

}

    // -------------------------------------------------------------------------
    // MaterialGraphHistory
    // -------------------------------------------------------------------------

    bool MaterialGraphHistory::DocumentsEqual(const MaterialGraphDocument& a, const MaterialGraphDocument& b) {
        if (a.Identity != b.Identity || a.SchemaVersion != b.SchemaVersion || a.Name != b.Name ||
            a.ShadingModel != b.ShadingModel || a.SurfaceType != b.SurfaceType ||
            a.CullMode != b.CullMode || a.DepthWrite != b.DepthWrite) {
            return false;
        }
        if (a.Parameters.size() != b.Parameters.size() || a.Nodes.size() != b.Nodes.size() ||
            a.Connections.size() != b.Connections.size()) {
            return false;
        }
        for (size_t i = 0; i < a.Parameters.size(); ++i)
            if (!ParametersEqual(a.Parameters[i], b.Parameters[i])) return false;
        for (size_t i = 0; i < a.Nodes.size(); ++i)
            if (!NodesEqual(a.Nodes[i], b.Nodes[i])) return false;
        for (size_t i = 0; i < a.Connections.size(); ++i)
            if (!ConnectionsEqual(a.Connections[i], b.Connections[i])) return false;
        return true;
    }

    void MaterialGraphHistory::Reset(uint64_t savedRevision) {
        m_CurrentRevision = savedRevision;
        m_SavedRevision = savedRevision;
        m_NextRevision = savedRevision + 1;
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_Transaction.reset();
    }

    void MaterialGraphHistory::ResetSavedRevision(uint64_t savedRevision) {
        m_SavedRevision = savedRevision;
    }

    bool MaterialGraphHistory::RecordChange(std::string label,
                                            const MaterialGraphDocument& before,
                                            const MaterialGraphDocument& after,
                                            std::vector<uint64_t> beforeSelection,
                                            std::vector<uint64_t> afterSelection) {
        if (DocumentsEqual(before, after)) return false;
        if (m_Transaction) {
            // Mutations inside an open transaction coalesce when CommitTransaction finishes.
            return true;
        }
        Entry entry;
        entry.Label = std::move(label);
        entry.Before = before;
        entry.After = after;
        entry.BeforeRevision = m_CurrentRevision;
        entry.AfterRevision = m_NextRevision++;
        entry.BeforeSelection = std::move(beforeSelection);
        entry.AfterSelection = std::move(afterSelection);
        m_CurrentRevision = entry.AfterRevision;
        m_UndoStack.push_back(std::move(entry));
        m_RedoStack.clear();
        return true;
    }

    void MaterialGraphHistory::BeginTransaction(std::string label,
                                                const MaterialGraphDocument& before,
                                                std::vector<uint64_t> beforeSelection) {
        if (m_Transaction) return;
        m_Transaction = PendingTransaction{std::move(label), before, std::move(beforeSelection)};
    }

    bool MaterialGraphHistory::CommitTransaction(std::string labelOverride,
                                                 const MaterialGraphDocument& after,
                                                 std::vector<uint64_t> afterSelection) {
        if (!m_Transaction) return false;
        auto pending = std::move(*m_Transaction);
        m_Transaction.reset();
        if (DocumentsEqual(pending.Before, after)) return false;
        std::string label = !labelOverride.empty() ? std::move(labelOverride) : std::move(pending.Label);
        return RecordChange(std::move(label),
                            pending.Before,
                            after,
                            std::move(pending.BeforeSelection),
                            std::move(afterSelection));
    }

    std::optional<std::pair<MaterialGraphDocument, std::vector<uint64_t>>> MaterialGraphHistory::CancelTransaction() {
        if (!m_Transaction) return std::nullopt;
        auto pending = std::move(*m_Transaction);
        m_Transaction.reset();
        return std::pair<MaterialGraphDocument, std::vector<uint64_t>>{
            std::move(pending.Before), std::move(pending.BeforeSelection)};
    }

    bool MaterialGraphHistory::Undo(MaterialGraphDocument& outDocument, std::vector<uint64_t>& outSelection) {
        if (m_Transaction || m_UndoStack.empty()) return false;
        auto entry = std::move(m_UndoStack.back());
        m_UndoStack.pop_back();
        outDocument = entry.Before;
        outSelection = entry.BeforeSelection;
        m_CurrentRevision = entry.BeforeRevision;
        m_RedoStack.push_back(std::move(entry));
        return true;
    }

    bool MaterialGraphHistory::Redo(MaterialGraphDocument& outDocument, std::vector<uint64_t>& outSelection) {
        if (m_Transaction || m_RedoStack.empty()) return false;
        auto entry = std::move(m_RedoStack.back());
        m_RedoStack.pop_back();
        outDocument = entry.After;
        outSelection = entry.AfterSelection;
        m_CurrentRevision = entry.AfterRevision;
        m_UndoStack.push_back(std::move(entry));
        return true;
    }

    void MaterialGraphHistory::UpdateDocumentIdentity(uint64_t newIdentity) {
        for (auto& e : m_UndoStack) {
            e.Before.Identity = newIdentity;
            e.After.Identity = newIdentity;
        }
        for (auto& e : m_RedoStack) {
            e.Before.Identity = newIdentity;
            e.After.Identity = newIdentity;
        }
        if (m_Transaction) {
            m_Transaction->Before.Identity = newIdentity;
        }
    }

    std::string_view MaterialGraphHistory::UndoLabel() const noexcept {
        return m_UndoStack.empty() ? std::string_view{} : std::string_view{m_UndoStack.back().Label};
    }

    std::string_view MaterialGraphHistory::RedoLabel() const noexcept {
        return m_RedoStack.empty() ? std::string_view{} : std::string_view{m_RedoStack.back().Label};
    }

    // -------------------------------------------------------------------------
    // MaterialGraphSession
    // -------------------------------------------------------------------------

    MaterialGraphSession::MaterialGraphSession(MaterialNodeRegistry registry)
        : m_Registry(std::move(registry)) {
        NewDocument("NewMaterial");
    }

    MaterialAssetFormat MaterialGraphSession::InspectMaterialAssetSource(std::string_view source) {
        const std::string body = StripOptionalFileIdentity(source);
        if (body.empty()) return MaterialAssetFormat::Unknown;
        AssetDocument doc;
        if (!AssetDSL::ParseSource(body, doc) || !doc.Root) {
            return MaterialAssetFormat::Unknown;
        }
        if (doc.Kind == AssetKind::MaterialInstance) {
            return MaterialAssetFormat::Instance;
        }
        if (doc.Kind == AssetKind::MaterialFunction) {
            return MaterialAssetFormat::Function;
        }
        if (doc.Kind == AssetKind::MaterialLayer) {
            return MaterialAssetFormat::Layer;
        }
        if (doc.Kind == AssetKind::MaterialLayerBlend) {
            return MaterialAssetFormat::LayerBlend;
        }
        if (doc.Kind != AssetKind::Material) {
            return MaterialAssetFormat::Unknown;
        }
        if (doc.Root->GetString("type") == "Graph") {
            return MaterialAssetFormat::Graph;
        }
        if (BlockText::IsUnversionedFlatDocument(body, "Material")) {
            return MaterialAssetFormat::Flat;
        }
        return MaterialAssetFormat::Unknown;
    }

    MaterialAssetFormat MaterialGraphSession::InspectMaterialAssetFile(const std::filesystem::path& path) {
        const std::string text = FileSystem::ReadTextFile(path);
        if (text.empty()) return MaterialAssetFormat::Unknown;
        return InspectMaterialAssetSource(text);
    }

    void MaterialGraphSession::NewDocument(std::string name) {
        if (name.empty()) name = "NewMaterial";
        m_Working = MaterialGraph::Create(std::move(name));
        m_Saved = m_Working;
        m_FilePath.reset();
        m_SelectedNodes.clear();
        m_History.Reset(0);
    }

    bool MaterialGraphSession::OpenDocument(const std::filesystem::path& path, MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        MaterialGraphDocument loaded;
        if (!MaterialGraph::Load(path, loaded, error, m_Registry)) {
            return false;
        }
        return LoadDocument(std::move(loaded), path, error);
    }

    bool MaterialGraphSession::LoadDocument(MaterialGraphDocument document,
                                            std::optional<std::filesystem::path> filePath,
                                            MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        MaterialGraphIR ir;
        if (!MaterialGraph::Validate(document, ir, error, m_Registry)) {
            return false;
        }
        m_Working = std::move(document);
        m_Saved = m_Working;
        m_FilePath = std::move(filePath);
        m_SelectedNodes.clear();
        m_History.Reset(0);
        return true;
    }

    bool MaterialGraphSession::Save(MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        if (m_History.InTransaction()) {
            return Fail(error, "MG_SESSION_TRANSACTION", "Finish active graph transaction before saving");
        }
        if (!m_FilePath) {
            return Fail(error, "MG_IO", "Cannot save Material Graph without an authored file path; use SaveAs");
        }
        return SaveAs(*m_FilePath, error);
    }

    bool MaterialGraphSession::SaveAs(const std::filesystem::path& newPath, MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        if (m_History.InTransaction()) {
            return Fail(error, "MG_SESSION_TRANSACTION", "Finish active graph transaction before saving");
        }
        if (newPath.empty()) {
            return Fail(error, "MG_IO", "Target Material Graph path cannot be empty");
        }

        const bool samePath = m_FilePath && PathsEquivalent(*m_FilePath, newPath);
        const bool rotateIdentity = m_FilePath.has_value() && !samePath;

        MaterialGraphDocument toWrite = m_Working;
        if (rotateIdentity) {
            uint64_t freshID = 0;
            while (freshID == 0 || freshID == m_Working.Identity) {
                freshID = static_cast<uint64_t>(UUID());
            }
            toWrite.Identity = freshID;
        } else if (toWrite.Identity == 0) {
            toWrite.Identity = static_cast<uint64_t>(UUID());
        }

        if (!MaterialGraph::Save(newPath, toWrite, error, m_Registry)) {
            return false;
        }

        m_Working.Identity = toWrite.Identity;
        if (rotateIdentity) {
            m_History.UpdateDocumentIdentity(toWrite.Identity);
        }
        m_FilePath = newPath;
        m_Saved = m_Working;
        m_History.ResetSavedRevision(m_History.CurrentRevision());
        return true;
    }

    bool MaterialGraphSession::DiscardChanges(MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        if (m_History.InTransaction()) {
            m_History.CancelTransaction();
        }
        m_Working = m_Saved;
        m_SelectedNodes = PruneSelection(m_Working, std::move(m_SelectedNodes));
        m_History.Reset(0);
        return true;
    }

    void MaterialGraphSession::RelocateCleanPath(const std::filesystem::path& newPath) {
        if (!IsDirty()) {
            m_FilePath = newPath;
        }
    }

    bool MaterialGraphSession::IsDirty() const noexcept {
        if (m_History.InTransaction()) {
            return true;
        }
        if (m_History.CurrentRevision() != m_History.SavedRevision()) {
            return true;
        }
        return !MaterialGraphHistory::DocumentsEqual(m_Working, m_Saved);
    }

    void MaterialGraphSession::SetSelection(std::vector<uint64_t> nodeIDs) {
        m_SelectedNodes = PruneSelection(m_Working, std::move(nodeIDs));
    }

    const MaterialGraphNode* MaterialGraphSession::FindNode(uint64_t nodeID) const {
        return FindDocNode(m_Working, nodeID);
    }

    const MaterialGraphParameter* MaterialGraphSession::FindParameter(std::string_view name) const {
        return FindDocParameter(m_Working, name);
    }

    bool MaterialGraphSession::Validate(MaterialGraphIR& outIR, MaterialGraphDiagnostic* error) const {
        return MaterialGraph::Validate(m_Working, outIR, error, m_Registry);
    }

    bool MaterialGraphSession::Serialize(std::string& outSource, MaterialGraphDiagnostic* error) const {
        return MaterialGraph::Serialize(m_Working, outSource, error, m_Registry);
    }

    void MaterialGraphSession::BeginTransaction(std::string label) {
        m_History.BeginTransaction(std::move(label), m_Working, m_SelectedNodes);
    }

    bool MaterialGraphSession::CommitTransaction(std::string label) {
        return m_History.CommitTransaction(std::move(label), m_Working, m_SelectedNodes);
    }

    bool MaterialGraphSession::CancelTransaction() {
        auto reverted = m_History.CancelTransaction();
        if (!reverted) return false;
        m_Working = std::move(reverted->first);
        m_SelectedNodes = PruneSelection(m_Working, std::move(reverted->second));
        return true;
    }

    bool MaterialGraphSession::Undo() {
        return m_History.Undo(m_Working, m_SelectedNodes);
    }

    bool MaterialGraphSession::Redo() {
        return m_History.Redo(m_Working, m_SelectedNodes);
    }

    bool MaterialGraphSession::ValidateAndCommit(MaterialGraphDocument candidate,
                                                 std::string actionLabel,
                                                 MaterialGraphDiagnostic* error,
                                                 std::optional<std::vector<uint64_t>> nextSelection) {
        if (error) *error = {};
        MaterialGraphIR ir;
        if (!MaterialGraph::Validate(candidate, ir, error, m_Registry)) {
            return false;
        }
        if (MaterialGraphHistory::DocumentsEqual(m_Working, candidate)) {
            return true;
        }
        auto before = std::move(m_Working);
        auto beforeSel = m_SelectedNodes;
        m_Working = std::move(candidate);
        m_SelectedNodes = nextSelection
            ? PruneSelection(m_Working, std::move(*nextSelection))
            : PruneSelection(m_Working, std::move(m_SelectedNodes));
        m_History.RecordChange(std::move(actionLabel),
                               before,
                               m_Working,
                               std::move(beforeSel),
                               m_SelectedNodes);
        return true;
    }

    void MaterialGraphSession::CommitLayoutChange(MaterialGraphDocument candidate, std::string actionLabel) {
        if (MaterialGraphHistory::DocumentsEqual(m_Working, candidate)) return;
        auto before = std::move(m_Working);
        auto beforeSel = m_SelectedNodes;
        m_Working = std::move(candidate);
        m_History.RecordChange(std::move(actionLabel),
                               before,
                               m_Working,
                               std::move(beforeSel),
                               m_SelectedNodes);
    }

    bool MaterialGraphSession::SetDocumentSettings(const MaterialGraphDocumentSettings& settings,
                                                   MaterialGraphDiagnostic* error) {
        MaterialGraphDocument candidate = m_Working;
        candidate.Name = settings.Name;
        candidate.ShadingModel = settings.ShadingModel;
        candidate.SurfaceType = settings.SurfaceType;
        candidate.CullMode = settings.CullMode;
        candidate.DepthWrite = settings.DepthWrite;
        return ValidateAndCommit(std::move(candidate), "Edit Document Settings", error);
    }

    uint64_t MaterialGraphSession::AllocateNodeID(const MaterialGraphDocument& document) const {
        uint64_t maxID = 0;
        for (const auto& node : document.Nodes) {
            maxID = std::max(maxID, node.ID);
        }
        return maxID + 1;
    }

    uint64_t MaterialGraphSession::AddNode(std::string type,
                                           std::array<float, 2> position,
                                           std::optional<uint64_t> explicitID,
                                           std::vector<MaterialNodeProperty> properties,
                                           std::vector<MaterialNodeProperty> attributes,
                                           MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        if (!std::isfinite(position[0]) || !std::isfinite(position[1])) {
            Fail(error, "MG_POSITION", "Node editor position must be finite");
            return 0;
        }
        const auto* def = m_Registry.Find(type);
        if (!def) {
            Fail(error, "MG_NODE_TYPE", "Unknown Material Graph node type: " + type);
            return 0;
        }
        if (def->Role == MaterialNodeRole::SurfaceOutput) {
            Fail(error, "MG_OUTPUT", "Cannot create duplicate surface-output node");
            return 0;
        }

        const uint64_t newID = explicitID.value_or(AllocateNodeID(m_Working));
        if (newID == 0) {
            Fail(error, "MG_NODE_ID", "Node ID must be nonzero");
            return 0;
        }

        MaterialGraphNode node;
        node.ID = newID;
        node.Type = std::move(type);
        node.EditorPosition = position;
        node.Attributes = std::move(attributes);
        node.Properties = std::move(properties);

        // Fill default attributes/properties declared by the node definition if omitted.
        for (const auto& attrDef : def->Attributes) {
            if (!FindNodeProperty(node.Attributes, attrDef.Name)) {
                if (attrDef.Default) {
                    node.Attributes.push_back({attrDef.Name, *attrDef.Default, {}});
                } else if (def->ParameterAttribute && attrDef.Name == *def->ParameterAttribute &&
                           !m_Working.Parameters.empty()) {
                    node.Attributes.push_back({attrDef.Name, m_Working.Parameters.front().Name, {}});
                }
            }
        }
        for (const auto& propDef : def->Properties) {
            if (!FindNodeProperty(node.Properties, propDef.Name)) {
                if (propDef.Default) {
                    node.Properties.push_back({propDef.Name, *propDef.Default, {}});
                } else if (propDef.Kind == MaterialPropertyKind::Number && propDef.AllowAnyNumberType) {
                    node.Properties.push_back({propDef.Name, MaterialValue{MaterialValueType::Float, {0.0f}}, {}});
                } else if (propDef.Kind == MaterialPropertyKind::Number) {
                    node.Properties.push_back({
                        propDef.Name,
                        MaterialValue{propDef.NumberType, std::vector<float>(ValueWidth(propDef.NumberType), 0.0f)},
                        {}
                    });
                } else if (propDef.Kind == MaterialPropertyKind::Boolean) {
                    node.Properties.push_back({propDef.Name, false, {}});
                } else if (!propDef.AllowedStrings.empty()) {
                    node.Properties.push_back({propDef.Name, propDef.AllowedStrings.front(), {}});
                } else if (propDef.Kind == MaterialPropertyKind::String && propDef.AssetPath && propDef.Required) {
                    node.Properties.push_back({propDef.Name, std::string("textures/default.png"), {}});
                }
            }
        }

        if (def->Signatures.empty()) {
            Fail(error, "MG_SIGNATURE", "Node definition exposes no signatures", newID);
            return 0;
        }

        // Resolve initial signature, honoring ParameterRef type or Constant "value" property width.
        std::optional<MaterialValueType> boundParamType;
        if (def->ParameterAttribute) {
            if (const auto* attr = FindNodeProperty(node.Attributes, *def->ParameterAttribute)) {
                if (const auto* paramName = std::get_if<std::string>(&attr->Value)) {
                    if (const auto* param = FindDocParameter(m_Working, *paramName)) {
                        boundParamType = param->Default.Type;
                    }
                }
            }
        }

        const MaterialNodeSignature* chosenSig = &def->Signatures.front();
        if (node.Type == "Constant") {
            if (const auto* valProp = FindNodeProperty(node.Properties, "value")) {
                if (const auto* mv = std::get_if<MaterialValue>(&valProp->Value)) {
                    for (const auto& sig : def->Signatures) {
                        if (sig.Outputs.size() == 1 && sig.Outputs[0].Type == mv->Type) {
                            chosenSig = &sig;
                            break;
                        }
                    }
                }
            }
        }

        for (const auto& pinDef : chosenSig->Inputs) {
            const auto pinType = pinDef.Type.value_or(boundParamType.value_or(MaterialValueType::Float));
            MaterialValue defVal = pinDef.Default.value_or(
                MaterialValue{pinType, std::vector<float>(ValueWidth(pinType), 0.0f)});
            node.Inputs.push_back({pinDef.Name, pinType, std::move(defVal), {}});
        }
        for (const auto& pinDef : chosenSig->Outputs) {
            const auto pinType = pinDef.Type.value_or(boundParamType.value_or(MaterialValueType::Float));
            node.Outputs.push_back({pinDef.Name, pinType, std::nullopt, {}});
        }

        MaterialGraphDocument candidate = m_Working;
        candidate.Nodes.push_back(std::move(node));
        if (!ValidateAndCommit(std::move(candidate), "Add " + def->Type, error, std::vector<uint64_t>{newID})) {
            return 0;
        }
        return newID;
    }

    bool MaterialGraphSession::RemoveNodes(std::span<const uint64_t> nodeIDs, MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        if (nodeIDs.empty()) return true;

        std::unordered_set<uint64_t> removeSet(nodeIDs.begin(), nodeIDs.end());
        MaterialGraphDocument candidate = m_Working;
        bool foundAny = false;
        for (const auto& node : candidate.Nodes) {
            if (!removeSet.contains(node.ID)) continue;
            foundAny = true;
            if (const auto* def = m_Registry.Find(node.Type);
                def && def->Role == MaterialNodeRole::SurfaceOutput) {
                return Fail(error, "MG_OUTPUT", "Surface output node cannot be deleted", node.ID);
            }
        }
        if (!foundAny) {
            return Fail(error, "MG_NODE_ID", "No matching nodes found to remove");
        }

        candidate.Nodes.erase(
            std::remove_if(candidate.Nodes.begin(), candidate.Nodes.end(),
                           [&](const auto& n) { return removeSet.contains(n.ID); }),
            candidate.Nodes.end());
        candidate.Connections.erase(
            std::remove_if(candidate.Connections.begin(), candidate.Connections.end(),
                           [&](const auto& c) {
                               return removeSet.contains(c.From.NodeID) || removeSet.contains(c.To.NodeID);
                           }),
            candidate.Connections.end());

        std::vector<uint64_t> nextSel;
        for (uint64_t id : m_SelectedNodes) {
            if (!removeSet.contains(id)) nextSel.push_back(id);
        }
        return ValidateAndCommit(std::move(candidate), "Delete Nodes", error, std::move(nextSel));
    }

    bool MaterialGraphSession::SetNodePosition(uint64_t nodeID,
                                               std::array<float, 2> position,
                                               MaterialGraphDiagnostic* error) {
        const std::pair<uint64_t, std::array<float, 2>> single{nodeID, position};
        return SetNodePositions(std::span{&single, 1}, error);
    }

    bool MaterialGraphSession::SetNodePositions(std::span<const std::pair<uint64_t, std::array<float, 2>>> updates,
                                                MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        if (updates.empty()) return true;
        MaterialGraphDocument candidate = m_Working;
        for (const auto& [id, pos] : updates) {
            if (!std::isfinite(pos[0]) || !std::isfinite(pos[1])) {
                return Fail(error, "MG_POSITION", "Node editor position must be finite", id);
            }
            auto* node = FindDocNode(candidate, id);
            if (!node) {
                return Fail(error, "MG_NODE_ID", "Unknown node ID for position update", id);
            }
            node->EditorPosition = pos;
        }
        CommitLayoutChange(std::move(candidate), updates.size() > 1 ? "Move Nodes" : "Move Node");
        return true;
    }

    bool MaterialGraphSession::SetPinDefault(uint64_t nodeID,
                                             std::string_view pinName,
                                             MaterialValue value,
                                             MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        if (!FiniteValue(value)) {
            return Fail(error, "MG_VALUE", "Pin default must have finite components matching its width", nodeID, std::string(pinName));
        }
        MaterialGraphDocument candidate = m_Working;
        auto* node = FindDocNode(candidate, nodeID);
        if (!node) {
            return Fail(error, "MG_NODE_ID", "Unknown node ID", nodeID);
        }
        auto* pin = FindNodePin(node->Inputs, pinName);
        if (!pin) {
            if (!TryAdaptNodeForPin(candidate, nodeID, pinName, value.Type, error)) {
                return false;
            }
            node = FindDocNode(candidate, nodeID);
            pin = FindNodePin(node->Inputs, pinName);
        }
        if (!pin) {
            return Fail(error, "MG_PIN", "Unknown input pin '" + std::string(pinName) + "'", nodeID, std::string(pinName));
        }
        if (pin->Type != value.Type) {
            return Fail(error, "MG_PIN_TYPE", "Pin default type does not match input pin type", nodeID, std::string(pinName));
        }
        pin->Default = std::move(value);
        return ValidateAndCommit(std::move(candidate), "Edit Pin Default", error);
    }

    bool MaterialGraphSession::SetNodeProperty(uint64_t nodeID,
                                               std::string_view propertyName,
                                               MaterialNodePropertyValue value,
                                               MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        MaterialGraphDocument candidate = m_Working;
        auto* node = FindDocNode(candidate, nodeID);
        if (!node) {
            return Fail(error, "MG_NODE_ID", "Unknown node ID", nodeID);
        }
        const auto* def = m_Registry.Find(node->Type);
        if (!def) {
            return Fail(error, "MG_NODE_TYPE", "Unknown node definition", nodeID);
        }

        if (auto* existing = FindNodeProperty(node->Properties, propertyName)) {
            existing->Value = std::move(value);
        } else {
            node->Properties.push_back({std::string(propertyName), std::move(value), {}});
        }

        // For polymorphic Constant nodes, changing "value" synchronizes the output pin width
        // before full-graph validation verifies downstream connections.
        if (node->Type == "Constant" && propertyName == "value" && node->Outputs.size() == 1) {
            if (const auto* updated = FindNodeProperty(node->Properties, "value")) {
                if (const auto* mv = std::get_if<MaterialValue>(&updated->Value)) {
                    node->Outputs[0].Type = mv->Type;
                }
            }
        }

        return ValidateAndCommit(std::move(candidate), "Edit Node Property", error);
    }

    bool MaterialGraphSession::SetNodeAttribute(uint64_t nodeID,
                                                std::string_view attributeName,
                                                MaterialNodePropertyValue value,
                                                MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        MaterialGraphDocument candidate = m_Working;
        auto* node = FindDocNode(candidate, nodeID);
        if (!node) {
            return Fail(error, "MG_NODE_ID", "Unknown node ID", nodeID);
        }
        const auto* def = m_Registry.Find(node->Type);
        if (!def) {
            return Fail(error, "MG_NODE_TYPE", "Unknown node definition", nodeID);
        }

        if (auto* existing = FindNodeProperty(node->Attributes, attributeName)) {
            existing->Value = std::move(value);
        } else {
            node->Attributes.push_back({std::string(attributeName), std::move(value), {}});
        }

        if (def->ParameterAttribute && attributeName == *def->ParameterAttribute && node->Outputs.size() == 1) {
            if (const auto* attr = FindNodeProperty(node->Attributes, attributeName)) {
                if (const auto* pname = std::get_if<std::string>(&attr->Value)) {
                    if (const auto* param = FindDocParameter(candidate, *pname)) {
                        node->Outputs[0].Type = param->Default.Type;
                    }
                }
            }
        }

        return ValidateAndCommit(std::move(candidate), "Edit Node Attribute", error);
    }

    void MaterialGraphSession::ApplyNodeSignature(MaterialGraphNode& node, const MaterialNodeSignature& sig) const {
        std::vector<MaterialGraphPin> rebuiltInputs;
        rebuiltInputs.reserve(sig.Inputs.size());
        for (const auto& sIn : sig.Inputs) {
            const MaterialValueType newType = *sIn.Type;
            const auto* oldPin = FindNodePin(node.Inputs, sIn.Name);
            MaterialValue defVal = oldPin && oldPin->Default
                ? ConvertValueDefault(*oldPin->Default, newType, sIn.Default)
                : sIn.Default.value_or(MaterialValue{newType, std::vector<float>(ValueWidth(newType), 0.0f)});
            rebuiltInputs.push_back({sIn.Name, newType, std::move(defVal), {}});
        }

        std::vector<MaterialGraphPin> rebuiltOutputs;
        rebuiltOutputs.reserve(sig.Outputs.size());
        for (const auto& sOut : sig.Outputs) {
            rebuiltOutputs.push_back({sOut.Name, *sOut.Type, std::nullopt, {}});
        }

        node.Inputs = std::move(rebuiltInputs);
        node.Outputs = std::move(rebuiltOutputs);
    }

    bool MaterialGraphSession::SetNodeSignature(uint64_t nodeID,
                                                size_t signatureIndex,
                                                MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        MaterialGraphDocument candidate = m_Working;
        auto* node = FindDocNode(candidate, nodeID);
        if (!node) {
            return Fail(error, "MG_NODE_ID", "Unknown node ID", nodeID);
        }
        const auto* def = m_Registry.Find(node->Type);
        if (!def || signatureIndex >= def->Signatures.size() || def->ParameterAttribute.has_value()) {
            return Fail(error, "MG_SIGNATURE", "Invalid signature index for node", nodeID);
        }
        ApplyNodeSignature(*node, def->Signatures[signatureIndex]);
        return ValidateAndCommit(std::move(candidate), "Change Node Signature", error);
    }

    bool MaterialGraphSession::TryAdaptNodeForPin(MaterialGraphDocument& candidate,
                                                  uint64_t nodeID,
                                                  std::string_view pinName,
                                                  MaterialValueType requiredType,
                                                  MaterialGraphDiagnostic* error) const {
        auto* node = FindDocNode(candidate, nodeID);
        if (!node) {
            return Fail(error, "MG_NODE_ID", "Unknown node ID", nodeID);
        }
        const auto* def = m_Registry.Find(node->Type);
        if (!def || def->Signatures.size() <= 1 || def->ParameterAttribute.has_value()) {
            return Fail(error, "MG_ENDPOINT", "Unknown destination input pin '" + std::string(pinName) + "'", nodeID, std::string(pinName));
        }

        auto signatureFits = [&](const MaterialNodeSignature& sig) -> int {
            const MaterialNodePinDefinition* targetIn = nullptr;
            for (const auto& sIn : sig.Inputs) {
                if (sIn.Name == pinName) {
                    targetIn = &sIn;
                    break;
                }
            }
            if (!targetIn || !targetIn->Type || !PinTypesCompatible(requiredType, *targetIn->Type)) {
                return -1;
            }
            for (const auto& conn : candidate.Connections) {
                if (conn.To.NodeID == nodeID && conn.To.Pin != pinName) {
                    const auto* otherFrom = FindDocNode(candidate, conn.From.NodeID);
                    const auto* otherOut = otherFrom ? FindNodePin(otherFrom->Outputs, conn.From.Pin) : nullptr;
                    const MaterialNodePinDefinition* sigIn = nullptr;
                    for (const auto& candidateIn : sig.Inputs) {
                        if (candidateIn.Name == conn.To.Pin) {
                            sigIn = &candidateIn;
                            break;
                        }
                    }
                    if (!otherOut || !sigIn || !sigIn->Type || !PinTypesCompatible(otherOut->Type, *sigIn->Type)) {
                        return -1;
                    }
                }
                if (conn.From.NodeID == nodeID) {
                    const auto* downstream = FindDocNode(candidate, conn.To.NodeID);
                    const auto* downstreamIn = downstream ? FindNodePin(downstream->Inputs, conn.To.Pin) : nullptr;
                    const MaterialNodePinDefinition* sigOut = nullptr;
                    for (const auto& candidateOut : sig.Outputs) {
                        if (candidateOut.Name == conn.From.Pin) {
                            sigOut = &candidateOut;
                            break;
                        }
                    }
                    if (!downstreamIn || !sigOut || !sigOut->Type || !PinTypesCompatible(*sigOut->Type, downstreamIn->Type)) {
                        return -1;
                    }
                }
            }
            int score = (*targetIn->Type == requiredType) ? 0 : 100;
            for (const auto& existingPin : node->Inputs) {
                const bool kept = std::any_of(sig.Inputs.begin(), sig.Inputs.end(),
                    [&](const MaterialNodePinDefinition& s) { return s.Name == existingPin.Name; });
                if (!kept) score += 50;
            }
            for (const auto& candidateIn : sig.Inputs) {
                if (candidateIn.Name == pinName) continue;
                const auto* cur = FindNodePin(node->Inputs, candidateIn.Name);
                if (!cur) score += 2;
                else if (!candidateIn.Type || cur->Type != *candidateIn.Type) score += 10;
            }
            for (const auto& candidateOut : sig.Outputs) {
                const auto* cur = FindNodePin(node->Outputs, candidateOut.Name);
                if (!cur || !candidateOut.Type || cur->Type != *candidateOut.Type) score += 10;
            }
            return score;
        };

        const MaterialNodeSignature* best = nullptr;
        int bestScore = std::numeric_limits<int>::max();
        for (const auto& sig : def->Signatures) {
            const int score = signatureFits(sig);
            if (score >= 0 && score < bestScore) {
                bestScore = score;
                best = &sig;
            }
        }
        if (!best) {
            return Fail(error, "MG_ENDPOINT", "No compatible signature exposing pin '" + std::string(pinName) + "'", nodeID, std::string(pinName));
        }

        ApplyNodeSignature(*node, *best);
        return true;
    }

    bool MaterialGraphSession::TryAdaptNodeForConnection(MaterialGraphDocument& candidate,
                                                         const MaterialGraphEndpoint& from,
                                                         const MaterialGraphEndpoint& to,
                                                         MaterialGraphDiagnostic* error) const {
        const auto* fromNode = FindDocNode(candidate, from.NodeID);
        auto* toNode = FindDocNode(candidate, to.NodeID);
        if (!fromNode || !toNode) {
            return Fail(error, "MG_ENDPOINT", "Connection endpoint refers to unknown node");
        }
        const auto* fromPin = FindNodePin(fromNode->Outputs, from.Pin);
        if (!fromPin) {
            return Fail(error, "MG_ENDPOINT", "Unknown source output pin '" + from.Pin + "'", from.NodeID, from.Pin);
        }
        if (from.NodeID == to.NodeID) {
            return Fail(error, "MG_CYCLE", "Cannot connect a node output to itself", to.NodeID, to.Pin);
        }
        const auto* toPin = FindNodePin(toNode->Inputs, to.Pin);
        if (toPin && PinTypesCompatible(fromPin->Type, toPin->Type)) {
            return true;
        }
        return TryAdaptNodeForPin(candidate, to.NodeID, to.Pin, fromPin->Type, error);
    }

    bool MaterialGraphSession::CanConnect(const MaterialGraphEndpoint& from,
                                          const MaterialGraphEndpoint& to,
                                          MaterialGraphDiagnostic* reason) const {
        if (reason) *reason = {};
        MaterialGraphDocument candidate = m_Working;
        if (!TryAdaptNodeForConnection(candidate, from, to, reason)) {
            return false;
        }
        candidate.Connections.erase(
            std::remove_if(candidate.Connections.begin(), candidate.Connections.end(),
                           [&](const auto& c) { return c.To == to; }),
            candidate.Connections.end());
        candidate.Connections.push_back({from, to, {}});
        MaterialGraphIR ir;
        return MaterialGraph::Validate(candidate, ir, reason, m_Registry);
    }

    bool MaterialGraphSession::ConnectPins(const MaterialGraphEndpoint& from,
                                           const MaterialGraphEndpoint& to,
                                           bool replaceExistingInput,
                                           MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        MaterialGraphDocument candidate = m_Working;

        const bool hasExisting = std::any_of(candidate.Connections.begin(), candidate.Connections.end(),
                                             [&](const auto& c) { return c.To == to; });
        if (hasExisting) {
            for (const auto& c : candidate.Connections) {
                if (c.To == to && c.From == from) {
                    return true;
                }
            }
            if (!replaceExistingInput) {
                return Fail(error, "MG_MULTI_INPUT", "Input pin is already connected", to.NodeID, to.Pin);
            }
            candidate.Connections.erase(
                std::remove_if(candidate.Connections.begin(), candidate.Connections.end(),
                               [&](const auto& c) { return c.To == to; }),
                candidate.Connections.end());
        }

        if (!TryAdaptNodeForConnection(candidate, from, to, error)) {
            return false;
        }
        candidate.Connections.push_back({from, to, {}});
        return ValidateAndCommit(std::move(candidate), "Connect Pins", error);
    }

    bool MaterialGraphSession::DisconnectInput(const MaterialGraphEndpoint& to, MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        MaterialGraphDocument candidate = m_Working;
        const auto beforeCount = candidate.Connections.size();
        candidate.Connections.erase(
            std::remove_if(candidate.Connections.begin(), candidate.Connections.end(),
                           [&](const auto& c) { return c.To == to; }),
            candidate.Connections.end());
        if (candidate.Connections.size() == beforeCount) {
            return Fail(error, "MG_ENDPOINT", "No connection attached to input pin", to.NodeID, to.Pin);
        }
        return ValidateAndCommit(std::move(candidate), "Disconnect Pin", error);
    }

    bool MaterialGraphSession::DisconnectConnection(const MaterialGraphConnection& connection,
                                                    MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        MaterialGraphDocument candidate = m_Working;
        const auto beforeCount = candidate.Connections.size();
        candidate.Connections.erase(
            std::remove_if(candidate.Connections.begin(), candidate.Connections.end(),
                           [&](const auto& c) {
                               return c.From == connection.From && c.To == connection.To;
                           }),
            candidate.Connections.end());
        if (candidate.Connections.size() == beforeCount) {
            return Fail(error, "MG_ENDPOINT", "Matching connection does not exist");
        }
        return ValidateAndCommit(std::move(candidate), "Remove Wire", error);
    }

    bool MaterialGraphSession::AddParameter(std::string name,
                                            MaterialValue defaultValue,
                                            MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        if (name.empty()) {
            return Fail(error, "MG_PARAMETER", "Parameter name must not be empty");
        }
        if (!FiniteValue(defaultValue)) {
            return Fail(error, "MG_PARAMETER", "Parameter default must be finite and match its declared type", 0, name);
        }
        if (FindDocParameter(m_Working, name)) {
            return Fail(error, "MG_PARAMETER", "Parameter '" + name + "' already exists", 0, name);
        }
        MaterialGraphDocument candidate = m_Working;
        candidate.Parameters.push_back({std::move(name), std::move(defaultValue), {}});
        return ValidateAndCommit(std::move(candidate), "Add Parameter", error);
    }

    bool MaterialGraphSession::RemoveParameter(std::string_view name,
                                               bool removeReferencingNodes,
                                               MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        const std::string key(name);
        if (!FindDocParameter(m_Working, key)) {
            return Fail(error, "MG_PARAMETER", "Unknown parameter '" + key + "'", 0, key);
        }
        MaterialGraphDocument candidate = m_Working;
        candidate.Parameters.erase(
            std::remove_if(candidate.Parameters.begin(), candidate.Parameters.end(),
                           [&](const auto& p) { return p.Name == key; }),
            candidate.Parameters.end());

        if (removeReferencingNodes) {
            std::unordered_set<uint64_t> toRemove;
            for (const auto& node : candidate.Nodes) {
                const auto* def = m_Registry.Find(node.Type);
                if (!def || !def->ParameterAttribute) continue;
                if (const auto* attr = FindNodeProperty(node.Attributes, *def->ParameterAttribute)) {
                    if (const auto* val = std::get_if<std::string>(&attr->Value); val && *val == key) {
                        toRemove.insert(node.ID);
                    }
                }
            }
            if (!toRemove.empty()) {
                candidate.Nodes.erase(
                    std::remove_if(candidate.Nodes.begin(), candidate.Nodes.end(),
                                   [&](const auto& n) { return toRemove.contains(n.ID); }),
                    candidate.Nodes.end());
                candidate.Connections.erase(
                    std::remove_if(candidate.Connections.begin(), candidate.Connections.end(),
                                   [&](const auto& c) {
                                       return toRemove.contains(c.From.NodeID) || toRemove.contains(c.To.NodeID);
                                   }),
                    candidate.Connections.end());
            }
        }
        return ValidateAndCommit(std::move(candidate), "Remove Parameter", error);
    }

    bool MaterialGraphSession::SetParameterDefault(std::string_view name,
                                                   MaterialValue defaultValue,
                                                   MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        if (!FiniteValue(defaultValue)) {
            return Fail(error, "MG_PARAMETER", "Parameter default must be finite and match its declared type", 0, std::string(name));
        }
        MaterialGraphDocument candidate = m_Working;
        auto* param = FindDocParameter(candidate, name);
        if (!param) {
            return Fail(error, "MG_PARAMETER", "Unknown parameter '" + std::string(name) + "'", 0, std::string(name));
        }
        const bool typeChanged = param->Default.Type != defaultValue.Type;
        param->Default = std::move(defaultValue);
        if (typeChanged) {
            for (auto& node : candidate.Nodes) {
                const auto* def = m_Registry.Find(node.Type);
                if (!def || !def->ParameterAttribute || node.Outputs.size() != 1) continue;
                if (const auto* attr = FindNodeProperty(node.Attributes, *def->ParameterAttribute)) {
                    if (const auto* ref = std::get_if<std::string>(&attr->Value); ref && *ref == name) {
                        node.Outputs[0].Type = param->Default.Type;
                    }
                }
            }
        }
        return ValidateAndCommit(std::move(candidate), "Edit Parameter Default", error);
    }

    bool MaterialGraphSession::RenameParameter(std::string_view oldName,
                                               std::string_view newName,
                                               MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        const std::string oldKey(oldName), newKey(newName);
        if (newKey.empty() || !FindDocParameter(m_Working, oldKey)) {
            return Fail(error, "MG_RENAME", "Rename requires an existing parameter and a nonempty destination");
        }
        if (oldKey == newKey) return true;
        if (FindDocParameter(m_Working, newKey)) {
            return Fail(error, "MG_RENAME", "Rename destination already exists", 0, newKey);
        }

        MaterialGraphDocument candidate = m_Working;
        for (auto& parameter : candidate.Parameters) {
            if (parameter.Name == oldKey) {
                parameter.Name = newKey;
            }
        }
        for (auto& node : candidate.Nodes) {
            const auto* def = m_Registry.Find(node.Type);
            if (!def || !def->ParameterAttribute) continue;
            if (auto* attr = FindNodeProperty(node.Attributes, *def->ParameterAttribute)) {
                if (const auto* val = std::get_if<std::string>(&attr->Value); val && *val == oldKey) {
                    attr->Value = newKey;
                }
            }
        }
        return ValidateAndCommit(std::move(candidate), "Rename Parameter", error);
    }

    bool MaterialGraphSession::PathsEquivalent(const std::filesystem::path& a, const std::filesystem::path& b) const {
        std::error_code ec;
        if (std::filesystem::exists(a, ec) && std::filesystem::exists(b, ec)) {
            const bool eq = std::filesystem::equivalent(a, b, ec);
            if (!ec) return eq;
        }
        return a.lexically_normal() == b.lexically_normal();
    }

}
