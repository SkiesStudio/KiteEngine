#include <Axle/MaterialGraphStudioPanel.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/MaterialGraphHLSL.hpp>
#include <Axle/Path.hpp>
#include <Axle/PlatformUtils.hpp>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace Axle {
namespace {

    const char* ValueTypeLabel(MaterialValueType type) {
        switch (type) {
            case MaterialValueType::Float: return "Float";
            case MaterialValueType::Float2: return "Float2";
            case MaterialValueType::Float3: return "Float3";
            case MaterialValueType::Float4: return "Float4";
        }
        return "Float";
    }

    MaterialValueType ValueTypeFromIndex(int idx) {
        switch (idx) {
            case 1: return MaterialValueType::Float2;
            case 2: return MaterialValueType::Float3;
            case 3: return MaterialValueType::Float4;
            default: return MaterialValueType::Float;
        }
    }

    int IndexFromValueType(MaterialValueType type) {
        switch (type) {
            case MaterialValueType::Float: return 0;
            case MaterialValueType::Float2: return 1;
            case MaterialValueType::Float3: return 2;
            case MaterialValueType::Float4: return 3;
        }
        return 0;
    }

    size_t ValueWidth(MaterialValueType type) {
        switch (type) {
            case MaterialValueType::Float: return 1;
            case MaterialValueType::Float2: return 2;
            case MaterialValueType::Float3: return 3;
            case MaterialValueType::Float4: return 4;
        }
        return 1;
    }

    std::string FormatDefaultSummary(const MaterialValue& val) {
        char buf[96]{};
        if (val.Components.empty()) return {};
        if (val.Components.size() == 1) {
            std::snprintf(buf, sizeof(buf), "%.2f", val.Components[0]);
        } else if (val.Components.size() == 2) {
            std::snprintf(buf, sizeof(buf), "(%.2f, %.2f)", val.Components[0], val.Components[1]);
        } else if (val.Components.size() == 3) {
            std::snprintf(buf, sizeof(buf), "(%.2f, %.2f, %.2f)",
                          val.Components[0], val.Components[1], val.Components[2]);
        } else {
            std::snprintf(buf, sizeof(buf), "(%.2f, %.2f, %.2f, %.2f)",
                          val.Components[0], val.Components[1], val.Components[2], val.Components[3]);
        }
        return std::string(buf);
    }

    bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle) {
        if (needle.empty()) return true;
        auto it = std::search(
            haystack.begin(), haystack.end(),
            needle.begin(), needle.end(),
            [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) ==
                       std::tolower(static_cast<unsigned char>(b));
            });
        return it != haystack.end();
    }

    ImU32 HeaderColorForNode(const MaterialGraphNode& node, const MaterialNodeRegistry& registry) {
        const auto* def = registry.Find(node.Type);
        if (def && def->Role == MaterialNodeRole::SurfaceOutput) return IM_COL32(108, 54, 48, 255);
        if (node.Type == "ParameterRef" || node.Type == "Constant" || node.Type == "InputUV") {
            return IM_COL32(46, 92, 84, 255);
        }
        if (node.Type == "SampleTexture2D") return IM_COL32(96, 76, 44, 255);
        if (node.Type == "BlendNormal" || node.Type == "UnpackNormal" || node.Type == "Fresnel") {
            return IM_COL32(72, 66, 114, 255);
        }
        return IM_COL32(46, 78, 116, 255);
    }

    void CopyBufferSafe(char* dst, size_t dstSize, std::string_view src) {
        if (dstSize == 0) return;
        const size_t n = std::min(dstSize - 1, src.size());
        std::memcpy(dst, src.data(), n);
        dst[n] = '\0';
    }

}

    MaterialGraphStudioPanel::MaterialGraphStudioPanel()
        : MaterialGraphStudioPanel(MaterialNodeRegistry::Builtins()) {
    }

    MaterialGraphStudioPanel::MaterialGraphStudioPanel(MaterialNodeRegistry registry)
        : m_Session(std::move(registry)) {
        RebuildCatalog();
        RefreshValidationIfNeeded();
    }

    void MaterialGraphStudioPanel::RebuildCatalog() {
        m_Catalog.clear();
        struct Seed { const char* type; const char* cat; const char* kw; };
        const Seed builtins[] = {
            {"InputUV", "Input", "texcoord uv0"},
            {"Constant", "Input", "literal scalar vector color"},
            {"ParameterRef", "Parameters", "parameter uniform"},
            {"Add", "Math", "plus sum"},
            {"Subtract", "Math", "minus diff"},
            {"Multiply", "Math", "mul product"},
            {"OneMinus", "Math", "invert 1-x"},
            {"Clamp", "Math", "saturate bounds"},
            {"Power", "Math", "pow exponent"},
            {"Lerp", "Math", "mix blend linear"},
            {"Split", "Channel", "break components xyzw rgba"},
            {"Combine", "Channel", "make float2 float3 float4"},
            {"TilingAndOffset", "UV", "scale pan repeat"},
            {"SampleTexture2D", "Texture", "image map albedo normal"},
            {"UnpackNormal", "Normal", "tangent"},
            {"BlendNormal", "Normal", "rnm detail strength"},
            {"Fresnel", "Surface", "rim view grazing"}
        };
        for (const auto& seed : builtins) {
            if (m_Session.Registry().Find(seed.type)) {
                m_Catalog.push_back({seed.type, seed.type, seed.cat, seed.kw, std::nullopt});
            }
        }
        for (const auto& param : m_Session.Document().Parameters) {
            if (m_Session.Registry().Find("ParameterRef")) {
                m_Catalog.push_back({"ParameterRef", "Param: " + param.Name, "Parameters",
                                     param.Name + " parameter ref", param.Name});
            }
        }
    }

    void MaterialGraphStudioPanel::NewDocument(const std::string& name) {
        m_Session.NewDocument(name);
        m_Canvas.SetSelection({});
        m_LastProgram.reset();
        m_HasValidationRun = false;
        m_LastValidatedRevision = UINT64_MAX;
        m_StatusBanner = "Created new Material Graph";
        m_StatusIsError = false;
        RebuildCatalog();
        RefreshValidationIfNeeded();
        m_Canvas.FocusNode(1, 1.0f);
    }

    bool MaterialGraphStudioPanel::OpenDocument(const std::filesystem::path& path, std::string* outError) {
        MaterialGraphDiagnostic diag;
        if (!m_Session.OpenDocument(path, &diag)) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            m_Diagnostics = {{"Error", diag.Code, diag.Message, diag.NodeID, diag.Field}};
            if (outError) *outError = m_StatusBanner;
            return false;
        }
        m_Canvas.SetSelection({});
        m_LastProgram.reset();
        m_HasValidationRun = false;
        m_LastValidatedRevision = UINT64_MAX;
        m_StatusBanner = "Opened " + PathToUtf8(path.filename());
        m_StatusIsError = false;
        RebuildCatalog();
        RefreshValidationIfNeeded();
        if (!m_Session.Document().Nodes.empty()) {
            m_Canvas.FrameAll(BuildCanvasModel());
        }
        return true;
    }

    bool MaterialGraphStudioPanel::SaveDocument(std::string* outError) {
        MaterialGraphDiagnostic diag;
        if (!m_Session.Save(&diag)) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            if (outError) *outError = m_StatusBanner;
            return false;
        }
        m_StatusBanner = m_Session.FilePath()
            ? ("Saved " + PathToUtf8(m_Session.FilePath()->filename()))
            : "Saved";
        m_StatusIsError = false;
        return true;
    }

    bool MaterialGraphStudioPanel::SaveDocumentAs(const std::filesystem::path& path, std::string* outError) {
        MaterialGraphDiagnostic diag;
        if (!m_Session.SaveAs(path, &diag)) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            if (outError) *outError = m_StatusBanner;
            return false;
        }
        m_StatusBanner = "Saved " + PathToUtf8(path.filename());
        m_StatusIsError = false;
        return true;
    }

    bool MaterialGraphStudioPanel::DiscardChanges(std::string* outError) {
        MaterialGraphDiagnostic diag;
        if (!m_Session.DiscardChanges(&diag)) {
            if (outError) *outError = diag.Message;
            return false;
        }
        m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
        m_HasValidationRun = false;
        m_LastValidatedRevision = UINT64_MAX;
        m_StatusBanner = "Discarded unsaved changes";
        m_StatusIsError = false;
        RebuildCatalog();
        RefreshValidationIfNeeded();
        return true;
    }

    void MaterialGraphStudioPanel::RelocateCleanDocument(const std::filesystem::path& path) {
        m_Session.RelocateCleanPath(path);
    }

    void MaterialGraphStudioPanel::RefreshValidationIfNeeded() {
        const uint64_t rev = m_Session.WorkingRevision();
        if (m_HasValidationRun && rev == m_LastValidatedRevision) return;
        m_HasValidationRun = true;
        m_LastValidatedRevision = rev;
        m_Diagnostics.clear();

        MaterialGraphIR ir;
        MaterialGraphDiagnostic diag;
        if (!m_Session.Validate(ir, &diag)) {
            m_Diagnostics.push_back({"Error", diag.Code, diag.Message, diag.NodeID, diag.Field});
            return;
        }

        MaterialHLSLSource hlsl;
        if (!MaterialGraphHLSL::Lower(m_Session.Document(), hlsl, &diag, m_Session.Registry())) {
            m_Diagnostics.push_back({"Error", diag.Code, diag.Message, diag.NodeID, diag.Field});
            return;
        }
        for (const auto& w : hlsl.Warnings) {
            m_Diagnostics.push_back({"Warning", w.Code, w.Message, w.NodeID, w.Field});
        }
    }

    bool MaterialGraphStudioPanel::Apply(RHI::RHIShaderFormat format) {
        m_Diagnostics.clear();
        CompiledMaterialGraphProgram compiled;
        MaterialGraphDiagnostic diag;
        if (!MaterialGraphProgram::Compile(m_Session.Document(), format, compiled, &diag,
                                           m_Session.Registry())) {
            m_Diagnostics.push_back({"Error", diag.Code, diag.Message, diag.NodeID, diag.Field});
            m_StatusBanner = "Compile failed: " + diag.Code + " - " + diag.Message;
            m_StatusIsError = true;
            return false;
        }

        for (const auto& w : compiled.Graph.Warnings) {
            m_Diagnostics.push_back({"Warning", w.Code, w.Message, w.NodeID, w.Field});
        }
        m_LastProgram = std::move(compiled);
        m_HasValidationRun = true;
        m_LastValidatedRevision = m_Session.WorkingRevision();
        m_StatusBanner = "Applied compiled program (" + std::to_string(m_LastProgram->Graph.Parameters.size()) + " params)";
        m_StatusIsError = false;
        if (m_OnApplied) {
            m_OnApplied(*m_LastProgram);
        }
        return true;
    }

    bool MaterialGraphStudioPanel::RenameParameterAtomic(std::string_view oldName,
                                                         std::string_view newName,
                                                         std::string* outError) {
        MaterialGraphDocument checkDoc = m_Session.Document();
        std::vector<MaterialGraphInstance> checkInstances = m_PreviewInstances;
        MaterialGraphDiagnostic diag;
        if (!RenameMaterialGraphParameter(checkDoc, oldName, newName, checkInstances, &diag, m_Session.Registry())) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            if (outError) *outError = m_StatusBanner;
            return false;
        }
        if (!m_Session.RenameParameter(oldName, newName, &diag)) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            if (outError) *outError = m_StatusBanner;
            return false;
        }
        m_PreviewInstances = std::move(checkInstances);
        RebuildCatalog();
        m_StatusBanner = "Renamed parameter '" + std::string(oldName) + "' -> '" + std::string(newName) + "'";
        m_StatusIsError = false;
        return true;
    }

    bool MaterialGraphStudioPanel::TrySetNodeProperty(uint64_t nodeID,
                                                      std::string_view propertyName,
                                                      MaterialNodePropertyValue value) {
        MaterialGraphDiagnostic diag;
        if (!m_Session.SetNodeProperty(nodeID, propertyName, std::move(value), &diag)) {
            const uint64_t targetNode = diag.NodeID ? diag.NodeID : nodeID;
            m_Diagnostics = {{"Error", diag.Code, diag.Message, targetNode, diag.Field}};
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            m_HasValidationRun = true;
            m_LastValidatedRevision = m_Session.WorkingRevision();
            return false;
        }
        return true;
    }

    void MaterialGraphStudioPanel::FocusDiagnostic(size_t index) {
        if (index >= m_Diagnostics.size()) return;
        const uint64_t nodeID = m_Diagnostics[index].NodeID;
        if (nodeID != 0 && m_Session.FindNode(nodeID)) {
            m_Session.SetSelection({nodeID});
            m_Canvas.SetSelection({nodeID});
            m_Canvas.FocusNode(nodeID, 1.0f);
        }
    }

    uint64_t MaterialGraphStudioPanel::DropPayloadAtScreenPos(std::string_view payloadType,
                                                              std::string_view payloadData,
                                                              ImVec2 screenPos) {
        const ImVec2 gp = m_Canvas.ScreenToGraph(screenPos);
        return HandleDropPayload(payloadType, payloadData, {gp.x, gp.y});
    }

    uint64_t MaterialGraphStudioPanel::CreateNodeFromEntry(const NodeCanvasCreateEntry& entry,
                                                           std::array<float, 2> graphPos,
                                                           const std::optional<NodeCanvasPendingLink>& pendingLink) {
        std::vector<MaterialNodeProperty> attrs;
        if (entry.ParameterName) {
            attrs.push_back({"parameter", *entry.ParameterName, {}});
        } else if (entry.TypeID == "ParameterRef" && !m_Session.Document().Parameters.empty()) {
            attrs.push_back({"parameter", m_Session.Document().Parameters.front().Name, {}});
        }

        MaterialGraphDiagnostic diag;
        const uint64_t createdID = m_Session.AddNode(entry.TypeID, graphPos, std::nullopt, {}, std::move(attrs), &diag);
        if (!createdID) {
            m_StatusBanner = diag.Code + ": " + diag.Message;
            m_StatusIsError = true;
            return 0;
        }
        m_Canvas.SetSelection({createdID});

        if (pendingLink) {
            if (const auto* node = m_Session.FindNode(createdID)) {
                if (pendingLink->SourceIsOutput && !node->Inputs.empty()) {
                    m_Session.ConnectPins({pendingLink->SourceNodeID, pendingLink->SourcePin},
                                          {createdID, node->Inputs.front().Name}, true, &diag);
                } else if (!pendingLink->SourceIsOutput && !node->Outputs.empty()) {
                    m_Session.ConnectPins({createdID, node->Outputs.front().Name},
                                          {pendingLink->SourceNodeID, pendingLink->SourcePin}, true, &diag);
                }
            }
        }
        return createdID;
    }

    uint64_t MaterialGraphStudioPanel::HandleDropPayload(std::string_view payloadType,
                                                         std::string_view payloadData,
                                                         std::array<float, 2> graphPos) {
        if (payloadType == "AXLE_MAT_PARAM") {
            const std::string paramName(payloadData);
            if (!m_Session.FindParameter(paramName)) {
                m_StatusBanner = "Unknown dropped parameter '" + paramName + "'";
                m_StatusIsError = true;
                return 0;
            }
            NodeCanvasCreateEntry entry{"ParameterRef", "Param: " + paramName, "Parameters", {}, paramName};
            return CreateNodeFromEntry(entry, graphPos, std::nullopt);
        }
        if (payloadType == "AXLE_NODE_TYPE") {
            NodeCanvasCreateEntry entry{std::string(payloadData), std::string(payloadData), {}, {}, std::nullopt};
            return CreateNodeFromEntry(entry, graphPos, std::nullopt);
        }
        return 0;
    }

    NodeCanvasModel MaterialGraphStudioPanel::BuildCanvasModel() const {
        NodeCanvasModel model;
        const auto& doc = m_Session.Document();
        const auto& sel = m_Canvas.SelectedNodeIDs();

        for (const auto& node : doc.Nodes) {
            NodeCanvasNode view;
            view.ID = node.ID;
            view.Title = node.Type;
            if (node.Type == "ParameterRef") {
                for (const auto& a : node.Attributes) {
                    if (a.Name == "parameter") {
                        if (const auto* s = std::get_if<std::string>(&a.Value)) {
                            view.Title = "Param: " + *s;
                        }
                    }
                }
            } else if (node.Type == "SampleTexture2D") {
                for (const auto& p : node.Properties) {
                    if (p.Name == "texturePath") {
                        if (const auto* s = std::get_if<std::string>(&p.Value); s && !s->empty()) {
                            view.Title = "Tex: " + PathToUtf8(PathFromUtf8(*s).filename());
                        }
                    }
                }
            }

            view.Position = node.EditorPosition;
            view.HeaderColor = HeaderColorForNode(node, m_Session.Registry());
            view.Selected = std::find(sel.begin(), sel.end(), node.ID) != sel.end();

            for (const auto& d : m_Diagnostics) {
                if (d.NodeID == node.ID && d.Severity == "Error") {
                    view.HasError = true;
                    view.DiagnosticText = d.Message;
                    break;
                }
            }

            for (const auto& pin : node.Inputs) {
                const bool connected = std::any_of(doc.Connections.begin(), doc.Connections.end(),
                    [&](const auto& c) { return c.To.NodeID == node.ID && c.To.Pin == pin.Name; });
                const char* tag = ValueTypeLabel(pin.Type);
                NodeCanvasPin np;
                np.Name = pin.Name;
                np.TypeTag = tag;
                np.Color = NodeCanvasWidget::ColorForValueTypeTag(tag);
                np.Connected = connected;
                if (!connected && pin.Default && !pin.Default->Components.empty()) {
                    np.InlineSummary = FormatDefaultSummary(*pin.Default);
                    np.EditableDefault = true;
                    np.ComponentCount = static_cast<int>(pin.Default->Components.size());
                    for (size_t k = 0; k < std::min<size_t>(4, pin.Default->Components.size()); ++k) {
                        np.DefaultValues[k] = pin.Default->Components[k];
                    }
                }
                view.Inputs.push_back(std::move(np));
            }

            for (const auto& pin : node.Outputs) {
                const bool connected = std::any_of(doc.Connections.begin(), doc.Connections.end(),
                    [&](const auto& c) { return c.From.NodeID == node.ID && c.From.Pin == pin.Name; });
                const char* tag = ValueTypeLabel(pin.Type);
                view.Outputs.push_back({pin.Name, tag, NodeCanvasWidget::ColorForValueTypeTag(tag), connected, {}, false, 0, {}});
            }
            model.Nodes.push_back(std::move(view));
        }

        for (const auto& conn : doc.Connections) {
            ImU32 wireCol = IM_COL32(208, 214, 224, 255);
            if (const auto* fromNode = m_Session.FindNode(conn.From.NodeID)) {
                for (const auto& outPin : fromNode->Outputs) {
                    if (outPin.Name == conn.From.Pin) {
                        wireCol = NodeCanvasWidget::ColorForValueTypeTag(ValueTypeLabel(outPin.Type));
                        break;
                    }
                }
            }
            model.Wires.push_back({conn.From.NodeID, conn.From.Pin, conn.To.NodeID, conn.To.Pin, wireCol, false});
        }

        model.Catalog = m_Catalog;
        return model;
    }

    NodeCanvasCallbacks MaterialGraphStudioPanel::BuildCanvasCallbacks() {
        NodeCanvasCallbacks cb;
        cb.OnBeginMove = [this] { m_Session.BeginDrag("Move Nodes"); };
        cb.OnMoveNodes = [this](const auto& updates) { m_Session.SetNodePositions(updates); };
        cb.OnEndMove = [this](bool cancelled) {
            if (cancelled) m_Session.CancelTransaction();
            else m_Session.CommitDrag();
        };
        cb.OnSelectionChanged = [this](const auto& ids) { m_Session.SetSelection(ids); };
        cb.OnDeleteSelected = [this](const auto& ids) {
            MaterialGraphDiagnostic diag;
            if (!m_Session.RemoveNodes(ids, &diag)) {
                m_StatusBanner = diag.Message;
                m_StatusIsError = true;
            } else {
                m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
            }
        };
        cb.CanConnect = [this](uint64_t fromNode, std::string_view fromPin,
                               uint64_t toNode, std::string_view toPin,
                               std::string* outReason) {
            MaterialGraphDiagnostic diag;
            const bool ok = m_Session.CanConnect({fromNode, std::string(fromPin)},
                                                 {toNode, std::string(toPin)}, &diag);
            if (!ok && outReason) *outReason = diag.Message;
            return ok;
        };
        cb.OnConnect = [this](uint64_t fromNode, std::string_view fromPin,
                              uint64_t toNode, std::string_view toPin,
                              std::string* outReason) {
            MaterialGraphDiagnostic diag;
            const bool ok = m_Session.ConnectPins({fromNode, std::string(fromPin)},
                                                  {toNode, std::string(toPin)}, true, &diag);
            if (!ok && outReason) *outReason = diag.Message;
            return ok;
        };
        cb.OnDisconnectPin = [this](uint64_t nodeID, bool isOutput, std::string_view pinName) {
            if (isOutput) return false;
            return m_Session.DisconnectInput({nodeID, std::string(pinName)});
        };
        cb.OnBeginPinEdit = [this] { m_Session.BeginTransaction("Edit Pin Default"); };
        cb.OnEditPinDefault = [this](uint64_t nodeID, std::string_view pinName,
                                     std::array<float, 4> vals, int componentCount) {
            const MaterialValueType type = ValueTypeFromIndex(std::clamp(componentCount - 1, 0, 3));
            std::vector<float> comps(vals.begin(), vals.begin() + std::clamp(componentCount, 1, 4));
            m_Session.SetPinDefault(nodeID, pinName, MaterialValue{type, std::move(comps)});
        };
        cb.OnEndPinEdit = [this](bool cancelled) {
            if (cancelled) m_Session.CancelTransaction();
            else m_Session.CommitTransaction();
        };
        cb.OnCreateNode = [this](const NodeCanvasCreateEntry& entry,
                                 std::array<float, 2> graphPos,
                                 std::optional<NodeCanvasPendingLink> pendingLink) {
            return CreateNodeFromEntry(entry, graphPos, pendingLink);
        };
        cb.OnDropPayload = [this](std::string_view type,
                                  std::string_view data,
                                  std::array<float, 2> graphPos) {
            return HandleDropPayload(type, data, graphPos);
        };
        return cb;
    }

    void MaterialGraphStudioPanel::RenderToolbar() {
        if (ImGui::Button("Save")) {
            if (m_Session.FilePath()) {
                SaveDocument();
            } else {
                const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
                std::string chosen = FileDialogs::SaveFile("Material Graph (*.axleasset)\0*.axleasset\0", root.c_str(), "axleasset");
                if (!chosen.empty()) {
                    SaveDocumentAs(PathFromUtf8(chosen));
                } else {
                    CopyBufferSafe(m_SavePathBuf, sizeof(m_SavePathBuf),
                                   PathToUtf8(FileSystem::GetAssetDirectory() / (m_Session.Document().Name + ".axleasset")));
                    m_OpenSaveAsPopup = true;
                }
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Save As")) {
            const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
            std::string chosen = FileDialogs::SaveFile("Material Graph (*.axleasset)\0*.axleasset\0", root.c_str(), "axleasset");
            if (!chosen.empty()) {
                SaveDocumentAs(PathFromUtf8(chosen));
            } else {
                CopyBufferSafe(m_SavePathBuf, sizeof(m_SavePathBuf),
                               m_Session.FilePath() ? PathToUtf8(*m_Session.FilePath()) : "NewMaterialGraph.axleasset");
                m_OpenSaveAsPopup = true;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Apply")) {
            Apply();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!m_Session.CanUndo());
        if (ImGui::Button("Undo")) {
            if (m_Session.Undo()) {
                m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
                RebuildCatalog();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!m_Session.CanRedo());
        if (ImGui::Button("Redo")) {
            if (m_Session.Redo()) {
                m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
                RebuildCatalog();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Frame All")) {
            m_Canvas.FrameAll(BuildCanvasModel());
        }
        ImGui::SameLine();
        ImGui::TextColored(m_Session.IsDirty() ? ImVec4(0.98f, 0.76f, 0.34f, 1.0f) : ImVec4(0.45f, 0.86f, 0.56f, 1.0f),
                           m_Session.IsDirty() ? "[Modified]" : "[Clean]");
        if (m_Session.FilePath()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", PathToUtf8(m_Session.FilePath()->filename()).c_str());
        }
        if (!m_StatusBanner.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(m_StatusIsError ? ImVec4(0.95f, 0.42f, 0.42f, 1.0f) : ImVec4(0.68f, 0.82f, 0.96f, 1.0f),
                               "| %s", m_StatusBanner.c_str());
        }

        if (m_OpenSaveAsPopup) {
            ImGui::OpenPopup("Save Material Graph As###MGStudioSaveAs");
            m_OpenSaveAsPopup = false;
        }
        if (ImGui::BeginPopupModal("Save Material Graph As###MGStudioSaveAs", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::InputText("Path", m_SavePathBuf, sizeof(m_SavePathBuf));
            if (ImGui::Button("Save File")) {
                if (SaveDocumentAs(PathFromUtf8(m_SavePathBuf))) {
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }

    void MaterialGraphStudioPanel::RenderBlackboardAndPalette() {
        if (!ImGui::BeginChild("##MGLeftPane", ImVec2(260.0f, 0.0f), ImGuiChildFlags_Borders)) {
            ImGui::EndChild();
            return;
        }

        if (ImGui::CollapsingHeader("Blackboard (Parameters)", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::SetNextItemWidth(135.0f);
            ImGui::InputTextWithHint("##NewParamName", "Parameter...", m_NewParamName, sizeof(m_NewParamName));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(68.0f);
            const char* typeItems[] = {"Float", "Float2", "Float3", "Float4"};
            ImGui::Combo("##NewParamType", &m_NewParamTypeIdx, typeItems, 4);
            if (ImGui::Button("Add Parameter")) {
                const MaterialValueType vt = ValueTypeFromIndex(m_NewParamTypeIdx);
                MaterialValue def{vt, std::vector<float>(ValueWidth(vt), 0.0f)};
                MaterialGraphDiagnostic diag;
                if (m_Session.AddParameter(m_NewParamName, std::move(def), &diag)) {
                    RebuildCatalog();
                    m_StatusBanner = "Added parameter '" + std::string(m_NewParamName) + "'";
                    m_StatusIsError = false;
                } else {
                    m_StatusBanner = diag.Message;
                    m_StatusIsError = true;
                }
            }

            ImGui::Separator();
            const auto paramsCopy = m_Session.Document().Parameters;
            for (size_t i = 0; i < paramsCopy.size(); ++i) {
                const auto& param = paramsCopy[i];
                ImGui::PushID(static_cast<int>(i));

                if (m_RenamingParam == param.Name) {
                    ImGui::SetNextItemWidth(160.0f);
                    const bool commit = ImGui::InputText("##RenameParam", m_RenameParamBuf, sizeof(m_RenameParamBuf),
                                                         ImGuiInputTextFlags_EnterReturnsTrue);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("OK") || commit) {
                        RenameParameterAtomic(param.Name, m_RenameParamBuf);
                        m_RenamingParam.clear();
                    }
                } else {
                    const std::string label = param.Name + " (" + ValueTypeLabel(param.Default.Type) + ")";
                    ImGui::Selectable(label.c_str(), false);
                    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                        ImGui::SetDragDropPayload("AXLE_MAT_PARAM", param.Name.c_str(), param.Name.size() + 1);
                        ImGui::Text("Parameter: %s", param.Name.c_str());
                        ImGui::EndDragDropSource();
                    }
                    if (ImGui::BeginPopupContextItem("##ParamCtx")) {
                        if (ImGui::MenuItem("Rename")) {
                            m_RenamingParam = param.Name;
                            CopyBufferSafe(m_RenameParamBuf, sizeof(m_RenameParamBuf), param.Name);
                        }
                        if (ImGui::MenuItem("Add ParameterRef to Graph")) {
                            CreateNodeFromEntry({"ParameterRef", param.Name, "Parameters", {}, param.Name},
                                                {180.0f, 100.0f + static_cast<float>(i) * 40.0f}, std::nullopt);
                        }
                        if (ImGui::MenuItem("Remove (with Refs)")) {
                            MaterialGraphDiagnostic diag;
                            if (!m_Session.RemoveParameter(param.Name, true, &diag)) {
                                m_StatusBanner = diag.Message;
                                m_StatusIsError = true;
                            } else {
                                RebuildCatalog();
                            }
                        }
                        ImGui::EndPopup();
                    }
                }

                // Inline default value editor for Parameter
                MaterialValue editVal = param.Default;
                bool edited = false;
                ImGui::SetNextItemWidth(-1.0f);
                if (editVal.Type == MaterialValueType::Float) {
                    edited = ImGui::DragFloat("##ParamVal", &editVal.Components[0], 0.01f, -1e6f, 1e6f, "%.3f");
                } else if (editVal.Type == MaterialValueType::Float2) {
                    edited = ImGui::DragFloat2("##ParamVal", editVal.Components.data(), 0.01f, -1e6f, 1e6f, "%.3f");
                } else if (editVal.Type == MaterialValueType::Float3) {
                    edited = ImGui::DragFloat3("##ParamVal", editVal.Components.data(), 0.01f, -1e6f, 1e6f, "%.3f");
                } else if (editVal.Type == MaterialValueType::Float4) {
                    edited = ImGui::DragFloat4("##ParamVal", editVal.Components.data(), 0.01f, -1e6f, 1e6f, "%.3f");
                }
                if (ImGui::IsItemActivated()) m_Session.BeginTransaction("Edit Parameter Default");
                if (edited) m_Session.SetParameterDefault(param.Name, editVal);
                if (ImGui::IsItemDeactivatedAfterEdit() || ImGui::IsItemDeactivated()) m_Session.CommitTransaction();

                ImGui::PopID();
            }
        }

        ImGui::Separator();
        if (ImGui::CollapsingHeader("Node Palette", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint("##PaletteFilter", "Filter nodes...", m_PaletteFilter, sizeof(m_PaletteFilter));
            const std::string_view filter{m_PaletteFilter};
            for (size_t i = 0; i < m_Catalog.size(); ++i) {
                const auto& entry = m_Catalog[i];
                if (entry.ParameterName) continue;
                if (!ContainsCaseInsensitive(entry.DisplayName, filter) &&
                    !ContainsCaseInsensitive(entry.Category, filter) &&
                    !ContainsCaseInsensitive(entry.Keywords, filter)) {
                    continue;
                }
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::Selectable((entry.DisplayName + "##Pal").c_str())) {
                    CreateNodeFromEntry(entry, {260.0f, 120.0f + static_cast<float>(m_Session.Document().Nodes.size()) * 24.0f},
                                        std::nullopt);
                }
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                    ImGui::SetDragDropPayload("AXLE_NODE_TYPE", entry.TypeID.c_str(), entry.TypeID.size() + 1);
                    ImGui::Text("Add %s", entry.DisplayName.c_str());
                    ImGui::EndDragDropSource();
                }
                ImGui::PopID();
            }
        }

        ImGui::EndChild();
    }

    void MaterialGraphStudioPanel::RenderCanvasAndDiagnostics() {
        const float diagHeight = 112.0f;
        if (!ImGui::BeginChild("##MGCenterPane", ImVec2(-290.0f, 0.0f), ImGuiChildFlags_None)) {
            ImGui::EndChild();
            return;
        }

        const float canvasAvailH = std::max(120.0f, ImGui::GetContentRegionAvail().y - diagHeight - 6.0f);
        if (ImGui::BeginChild("##MGCavasHost", ImVec2(0.0f, canvasAvailH), ImGuiChildFlags_Borders,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove)) {
            const auto model = BuildCanvasModel();
            const auto callbacks = BuildCanvasCallbacks();
            m_Canvas.Draw("##MaterialGraphCanvas", model, callbacks);
        }
        ImGui::EndChild();

        if (ImGui::BeginChild("##MGDiagPane", ImVec2(0.0f, diagHeight), ImGuiChildFlags_Borders)) {
            ImGui::TextDisabled("Diagnostics (%zu)", m_Diagnostics.size());
            ImGui::Separator();
            if (m_Diagnostics.empty()) {
                ImGui::TextColored(ImVec4(0.46f, 0.86f, 0.56f, 1.0f), "No errors or warnings.");
            } else {
                for (size_t i = 0; i < m_Diagnostics.size(); ++i) {
                    const auto& d = m_Diagnostics[i];
                    ImGui::PushID(static_cast<int>(i));
                    const ImVec4 col = (d.Severity == "Error")
                        ? ImVec4(0.95f, 0.40f, 0.40f, 1.0f)
                        : ImVec4(0.96f, 0.78f, 0.36f, 1.0f);
                    ImGui::PushStyleColor(ImGuiCol_Text, col);
                    const std::string rowText = "[" + d.Code + "] " +
                        (d.NodeID ? ("Node " + std::to_string(d.NodeID) + ": ") : "") + d.Message;
                    if (ImGui::Selectable(rowText.c_str())) {
                        FocusDiagnostic(i);
                    }
                    ImGui::PopStyleColor();
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();
        ImGui::EndChild();
    }

    void MaterialGraphStudioPanel::RenderDocumentInspector() {
        const auto& doc = m_Session.Document();
        MaterialGraphDocumentSettings settings{doc.Name, doc.ShadingModel, doc.SurfaceType, doc.CullMode, doc.DepthWrite};
        bool changed = false;

        char nameBuf[128]{};
        CopyBufferSafe(nameBuf, sizeof(nameBuf), settings.Name);
        if (ImGui::InputText("Graph Name", nameBuf, sizeof(nameBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
            if (nameBuf[0] != '\0') {
                settings.Name = nameBuf;
                changed = true;
            }
        }

        const char* cullItems[] = {"Back", "Front", "None"};
        int cullIdx = (settings.CullMode == "Front") ? 1 : (settings.CullMode == "None") ? 2 : 0;
        if (ImGui::Combo("Cull Mode", &cullIdx, cullItems, 3)) {
            settings.CullMode = cullItems[cullIdx];
            changed = true;
        }

        if (ImGui::Checkbox("Depth Write", &settings.DepthWrite)) {
            changed = true;
        }

        if (changed) {
            MaterialGraphDiagnostic diag;
            if (!m_Session.SetDocumentSettings(settings, &diag)) {
                m_StatusBanner = diag.Message;
                m_StatusIsError = true;
            }
        }

        ImGui::Separator();
        ImGui::TextDisabled("Shading Model: %s", doc.ShadingModel.c_str());
        ImGui::TextDisabled("Surface Type: %s", doc.SurfaceType.c_str());
        ImGui::TextDisabled("Nodes: %zu | Wires: %zu | Params: %zu",
                            doc.Nodes.size(), doc.Connections.size(), doc.Parameters.size());
    }

    void MaterialGraphStudioPanel::RenderNodeInspector(uint64_t nodeID) {
        const auto* node = m_Session.FindNode(nodeID);
        if (!node) return;
        const auto* def = m_Session.Registry().Find(node->Type);

        ImGui::Text("Node #%llu (%s)", static_cast<unsigned long long>(node->ID), node->Type.c_str());
        ImGui::Separator();

        // Node Attributes (e.g. ParameterRef.parameter selector)
        if (def && def->ParameterAttribute) {
            std::string currentParam;
            for (const auto& a : node->Attributes) {
                if (a.Name == *def->ParameterAttribute) {
                    if (const auto* s = std::get_if<std::string>(&a.Value)) currentParam = *s;
                }
            }
            if (ImGui::BeginCombo("Parameter", currentParam.empty() ? "<None>" : currentParam.c_str())) {
                for (const auto& param : m_Session.Document().Parameters) {
                    const bool selected = (param.Name == currentParam);
                    if (ImGui::Selectable(param.Name.c_str(), selected)) {
                        MaterialGraphDiagnostic diag;
                        if (!m_Session.SetNodeAttribute(nodeID, *def->ParameterAttribute, param.Name, &diag)) {
                            m_StatusBanner = diag.Message;
                            m_StatusIsError = true;
                        }
                    }
                }
                ImGui::EndCombo();
            }
        }

        // Node Properties
        if (def) {
            for (const auto& propDef : def->Properties) {
                const MaterialNodePropertyValue* currentVal = nullptr;
                for (const auto& p : node->Properties) {
                    if (p.Name == propDef.Name) {
                        currentVal = &p.Value;
                        break;
                    }
                }
                ImGui::PushID(propDef.Name.c_str());
                if (propDef.AssetPath) {
                    std::string pathStr = (currentVal && std::holds_alternative<std::string>(*currentVal))
                        ? std::get<std::string>(*currentVal) : std::string{};
                    bool enabled = true;
                    m_TextureControls.TextureSlot(
                        propDef.Name.c_str(), pathStr, enabled,
                        [&](const std::string& picked) {
                            TrySetNodeProperty(nodeID, propDef.Name, picked);
                        },
                        false);
                } else if (propDef.Kind == MaterialPropertyKind::String && !propDef.AllowedStrings.empty()) {
                    std::string cur = (currentVal && std::holds_alternative<std::string>(*currentVal))
                        ? std::get<std::string>(*currentVal) : propDef.AllowedStrings.front();
                    if (ImGui::BeginCombo(propDef.Name.c_str(), cur.c_str())) {
                        for (const auto& opt : propDef.AllowedStrings) {
                            if (ImGui::Selectable(opt.c_str(), opt == cur)) {
                                TrySetNodeProperty(nodeID, propDef.Name, opt);
                            }
                        }
                        ImGui::EndCombo();
                    }
                } else if (propDef.Kind == MaterialPropertyKind::Boolean) {
                    bool b = (currentVal && std::holds_alternative<bool>(*currentVal)) ? std::get<bool>(*currentVal) : false;
                    if (ImGui::Checkbox(propDef.Name.c_str(), &b)) {
                        TrySetNodeProperty(nodeID, propDef.Name, b);
                    }
                } else if (propDef.Kind == MaterialPropertyKind::Number) {
                    MaterialValue mv = (currentVal && std::holds_alternative<MaterialValue>(*currentVal))
                        ? std::get<MaterialValue>(*currentVal)
                        : MaterialValue{propDef.NumberType, std::vector<float>(ValueWidth(propDef.NumberType), 0.0f)};
                    if (propDef.AllowAnyNumberType) {
                        const char* typeItems[] = {"Float", "Float2", "Float3", "Float4"};
                        int typeIdx = IndexFromValueType(mv.Type);
                        if (ImGui::Combo("Value Type", &typeIdx, typeItems, 4)) {
                            const MaterialValueType newT = ValueTypeFromIndex(typeIdx);
                            const size_t nw = ValueWidth(newT);
                            MaterialValue resized{newT, std::vector<float>(nw, mv.Components.empty() ? 0.0f : mv.Components[0])};
                            for (size_t k = 0; k < std::min(nw, mv.Components.size()); ++k) resized.Components[k] = mv.Components[k];
                            TrySetNodeProperty(nodeID, propDef.Name, std::move(resized));
                        }
                    }
                    bool changed = false;
                    if (mv.Type == MaterialValueType::Float) changed = ImGui::DragFloat(propDef.Name.c_str(), &mv.Components[0], 0.01f);
                    else if (mv.Type == MaterialValueType::Float2) changed = ImGui::DragFloat2(propDef.Name.c_str(), mv.Components.data(), 0.01f);
                    else if (mv.Type == MaterialValueType::Float3) changed = ImGui::DragFloat3(propDef.Name.c_str(), mv.Components.data(), 0.01f);
                    else changed = ImGui::DragFloat4(propDef.Name.c_str(), mv.Components.data(), 0.01f);
                    if (ImGui::IsItemActivated()) m_Session.BeginTransaction("Edit Node Property");
                    if (changed) TrySetNodeProperty(nodeID, propDef.Name, mv);
                    if (ImGui::IsItemDeactivatedAfterEdit() || ImGui::IsItemDeactivated()) m_Session.CommitTransaction();
                }
                ImGui::PopID();
            }
        }

        // Unconnected Input Defaults
        ImGui::Separator();
        ImGui::TextDisabled("Pin Defaults");
        for (const auto& pin : node->Inputs) {
            if (!pin.Default || pin.Default->Components.empty()) continue;
            const bool connected = std::any_of(m_Session.Document().Connections.begin(),
                                               m_Session.Document().Connections.end(),
                                               [&](const auto& c) { return c.To.NodeID == nodeID && c.To.Pin == pin.Name; });
            if (connected) continue;
            ImGui::PushID(pin.Name.c_str());
            MaterialValue mv = *pin.Default;
            bool changed = false;
            if (mv.Type == MaterialValueType::Float) changed = ImGui::DragFloat(pin.Name.c_str(), &mv.Components[0], 0.01f);
            else if (mv.Type == MaterialValueType::Float2) changed = ImGui::DragFloat2(pin.Name.c_str(), mv.Components.data(), 0.01f);
            else if (mv.Type == MaterialValueType::Float3) changed = ImGui::DragFloat3(pin.Name.c_str(), mv.Components.data(), 0.01f);
            else changed = ImGui::DragFloat4(pin.Name.c_str(), mv.Components.data(), 0.01f);
            if (ImGui::IsItemActivated()) m_Session.BeginTransaction("Edit Pin Default");
            if (changed) m_Session.SetPinDefault(nodeID, pin.Name, mv);
            if (ImGui::IsItemDeactivatedAfterEdit() || ImGui::IsItemDeactivated()) m_Session.CommitTransaction();
            ImGui::PopID();
        }
    }

    void MaterialGraphStudioPanel::RenderInspector() {
        if (!ImGui::BeginChild("##MGRightInspector", ImVec2(290.0f, 0.0f), ImGuiChildFlags_Borders)) {
            ImGui::EndChild();
            return;
        }
        ImGui::TextDisabled("Graph Inspector");
        ImGui::Separator();
        RenderDocumentInspector();
        const auto& sel = m_Session.SelectedNodeIDs();
        if (sel.size() == 1) {
            ImGui::Separator();
            RenderNodeInspector(sel.front());
        } else if (sel.size() > 1) {
            ImGui::Separator();
            ImGui::TextDisabled("%zu nodes selected", sel.size());
        }
        ImGui::EndChild();
    }

    void MaterialGraphStudioPanel::OnImGuiRender(bool* p_open) {
        if (p_open && !*p_open) {
            m_IsOpen = false;
            return;
        }
        m_IsOpen = true;
        RefreshValidationIfNeeded();

        std::string title = "Material Graph Studio - " + m_Session.Document().Name;
        if (m_Session.IsDirty()) title += "*";
        title += "###MaterialGraphStudio";

        ImGui::SetNextWindowSize(ImVec2(1280.0f, 760.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(title.c_str(), p_open)) {
            const ImGuiIO& io = ImGui::GetIO();
            if (!io.WantTextInput && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
                if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)) {
                    if (m_Session.Undo()) {
                        m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
                        RebuildCatalog();
                    }
                } else if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Y) || (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)))) {
                    if (m_Session.Redo()) {
                        m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
                        RebuildCatalog();
                    }
                } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S)) {
                    if (m_Session.FilePath()) SaveDocument();
                }
            }

            RenderToolbar();
            ImGui::Separator();
            RenderBlackboardAndPalette();
            ImGui::SameLine();
            RenderCanvasAndDiagnostics();
            ImGui::SameLine();
            RenderInspector();
            RefreshValidationIfNeeded();
        }
        ImGui::End();

        if (p_open && !*p_open) {
            m_IsOpen = false;
        }
    }

}
