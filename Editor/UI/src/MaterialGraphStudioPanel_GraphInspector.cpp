#include "MaterialGraphStudioInternal.hpp"

namespace Kite {
using namespace Kite::MaterialGraphStudioInternal;

    void MaterialGraphStudioPanel::FocusDiagnostic(size_t index) {
        if (index >= m_Diagnostics.size()) return;
        const auto& diag = m_Diagnostics[index];
        m_FocusedDiagnosticField = diag.Field;
        if (diag.NodeID != 0 && m_Session.FindNode(diag.NodeID)) {
            m_Session.SetSelection({diag.NodeID});
            m_Canvas.SetSelection({diag.NodeID});
            m_Canvas.FocusNode(diag.NodeID, 1.0f);
        } else {
            m_StatusBanner = "[" + (diag.Stage.empty() ? std::string("Diagnostic") : diag.Stage) +
                             " rev " + std::to_string(diag.Revision) + "] " + diag.Message;
            m_StatusIsError = (diag.Severity == "Error");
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
        if (payloadType == "KITE_MAT_PARAM") {
            const std::string paramName(payloadData);
            if (!m_Session.FindParameter(paramName)) {
                m_StatusBanner = "Unknown dropped parameter '" + paramName + "'";
                m_StatusIsError = true;
                return 0;
            }
            NodeCanvasCreateEntry entry{"ParameterRef", "Param: " + paramName, "Parameters", {}, paramName};
            return CreateNodeFromEntry(entry, graphPos, std::nullopt);
        }
        if (payloadType == "KITE_NODE_TYPE") {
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
            } else if (node.Type == "CommentBox") {
                for (const auto& p : node.Properties) {
                    if (p.Name == "title") {
                        if (const auto* s = std::get_if<std::string>(&p.Value); s && !s->empty()) {
                            view.Title = "Comment: " + *s;
                        }
                    }
                }
            } else if (node.Type == "NamedRerouteDeclaration" || node.Type == "NamedRerouteUsage") {
                for (const auto& p : node.Properties) {
                    if (p.Name == "name") {
                        if (const auto* s = std::get_if<std::string>(&p.Value); s && !s->empty()) {
                            view.Title = (node.Type == "NamedRerouteDeclaration" ? "Reroute Decl: " : "Reroute Use: ") + *s;
                        }
                    }
                }
            } else if (node.Type == "CollectionParameter") {
                for (const auto& p : node.Properties) {
                    if (p.Name == "parameterName") {
                        if (const auto* s = std::get_if<std::string>(&p.Value); s && !s->empty()) {
                            view.Title = "MPC: " + *s;
                        }
                    }
                }
            }
            if (m_PreviewingNodeID && *m_PreviewingNodeID == node.ID) {
                view.Title = "[Solo] " + view.Title;
            }

            view.Position = node.EditorPosition;
            view.HeaderColor = (m_PreviewingNodeID && *m_PreviewingNodeID == node.ID)
                ? IM_COL32(215, 145, 36, 255)
                : HeaderColorForNode(node, m_Session.Registry());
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

    void MaterialGraphStudioPanel::TriggerSaveOrSaveAs() {
        if (m_Session.FilePath()) {
            SaveDocument();
            return;
        }
        const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
        std::string chosen = FileDialogs::SaveFile("Material Graph (*.kiteasset)\0*.kiteasset\0", root.c_str(), "kiteasset");
        if (!chosen.empty()) {
            SaveDocumentAs(PathFromUtf8(chosen));
        } else {
            CopyBufferSafe(m_SavePathBuf, sizeof(m_SavePathBuf),
                           PathToUtf8(FileSystem::GetAssetDirectory() / (m_Session.Document().Name + ".kiteasset")));
            m_OpenSaveAsPopup = true;
        }
    }

    void MaterialGraphStudioPanel::RenderToolbar() {
        if (ImGui::Button(KITE_ICON_SAVE " Save")) {
            TriggerSaveOrSaveAs();
        }
        ImGui::SameLine();
        if (ImGui::Button(KITE_ICON_SAVE_ALL " Save As")) {
            const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
            std::string chosen = FileDialogs::SaveFile("Material Graph (*.kiteasset)\0*.kiteasset\0", root.c_str(), "kiteasset");
            if (!chosen.empty()) {
                SaveDocumentAs(PathFromUtf8(chosen));
            } else {
                CopyBufferSafe(m_SavePathBuf, sizeof(m_SavePathBuf),
                               m_Session.FilePath() ? PathToUtf8(*m_Session.FilePath()) : "NewMaterialGraph.kiteasset");
                m_OpenSaveAsPopup = true;
            }
        }
        ImGui::SameLine();
        if (EditorWidgets::AccentButton(KITE_ICON_CHECK " Apply", EditorTheme::PlayGreen)) {
            Apply(EffectiveTarget().Format);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!m_Session.CanUndo());
        if (ImGui::Button(KITE_ICON_UNDO " Undo")) {
            if (m_Session.Undo()) {
                m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
                RebuildCatalog();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!m_Session.CanRedo());
        if (ImGui::Button(KITE_ICON_REDO " Redo")) {
            if (m_Session.Redo()) {
                m_Canvas.SetSelection(m_Session.SelectedNodeIDs());
                RebuildCatalog();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(KITE_ICON_MAXIMIZE " Frame All")) {
            m_Canvas.FrameAll(BuildCanvasModel());
        }
        ImGui::SameLine();
        const char* compilerItems[] = {"DXC", "Slang"};
        int compilerIdx = (m_Target.Compiler == MaterialGraphCompilerBackend::Slang) ? 1 : 0;
        ImGui::SetNextItemWidth(72.0f);
        if (ImGui::Combo("##MGCompiler", &compilerIdx, compilerItems, 2)) {
            SetCompilerBackend(compilerIdx == 1 ? MaterialGraphCompilerBackend::Slang
                                                : MaterialGraphCompilerBackend::DXC);
        }
        ImGui::SameLine();
        const auto activeTarget = EffectiveTarget();
        ImGui::TextDisabled("[%s]", TargetFormatLabel(activeTarget.Format));
        ImGui::SameLine();
        if (m_IsCompiling) {
            ImGui::TextColored(ImVec4(0.45f, 0.78f, 0.98f, 1.0f),
                               "[Compiling rev %llu...]",
                               static_cast<unsigned long long>(m_PendingCompileRevision));
        } else if (m_LastFailedRevision) {
            if (m_ActivePreviewGeneration) {
                ImGui::TextColored(ImVec4(0.96f, 0.56f, 0.34f, 1.0f),
                                   "[Failed rev %llu | Retained rev %llu]",
                                   static_cast<unsigned long long>(*m_LastFailedRevision),
                                   static_cast<unsigned long long>(m_ActivePreviewRevision));
            } else {
                ImGui::TextColored(ImVec4(0.95f, 0.40f, 0.40f, 1.0f),
                                   "[Failed rev %llu]",
                                   static_cast<unsigned long long>(*m_LastFailedRevision));
            }
        } else if (m_ActivePreviewGeneration) {
            ImGui::TextColored(ImVec4(0.45f, 0.86f, 0.56f, 1.0f),
                               "[Ready rev %llu]",
                               static_cast<unsigned long long>(m_ActivePreviewRevision));
        } else {
            ImGui::TextDisabled("[Idle]");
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
        if (m_PreviewingNodeID) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.98f, 0.72f, 0.24f, 1.0f),
                               "[Solo Preview: #%llu.%s]",
                               static_cast<unsigned long long>(*m_PreviewingNodeID),
                               m_PreviewingPinName.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Stop Preview")) {
                StopPreviewingNode();
            }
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
                        ImGui::SetDragDropPayload("KITE_MAT_PARAM", param.Name.c_str(), param.Name.size() + 1);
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
                if (editVal.Type == MaterialValueType::Float && editVal.Components.size() >= 1u) {
                    edited = ImGui::DragFloat("##ParamVal", &editVal.Components[0], 0.01f, -1e6f, 1e6f, "%.3f");
                } else if (editVal.Type == MaterialValueType::Float2 && editVal.Components.size() >= 2u) {
                    edited = ImGui::DragFloat2("##ParamVal", editVal.Components.data(), 0.01f, -1e6f, 1e6f, "%.3f");
                } else if (editVal.Type == MaterialValueType::Float3 && editVal.Components.size() >= 3u) {
                    edited = ImGui::DragFloat3("##ParamVal", editVal.Components.data(), 0.01f, -1e6f, 1e6f, "%.3f");
                } else if (editVal.Type == MaterialValueType::Float4 && editVal.Components.size() >= 4u) {
                    edited = ImGui::DragFloat4("##ParamVal", editVal.Components.data(), 0.01f, -1e6f, 1e6f, "%.3f");
                } else if (editVal.Type == MaterialValueType::MaterialAttributes) {
                    ImGui::TextDisabled("(MaterialAttributes)");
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
                    ImGui::SetDragDropPayload("KITE_NODE_TYPE", entry.TypeID.c_str(), entry.TypeID.size() + 1);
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
        const float rightReserved = 290.0f + ImGui::GetStyle().ItemSpacing.x;
        if (!ImGui::BeginChild("##MGCenterPane", ImVec2(-rightReserved, 0.0f), ImGuiChildFlags_None)) {
            ImGui::EndChild();
            return;
        }

        const float canvasAvailH = std::max(120.0f, ImGui::GetContentRegionAvail().y - diagHeight - 6.0f);
        if (ImGui::BeginChild("##MGCavasHost", ImVec2(0.0f, canvasAvailH), ImGuiChildFlags_Borders,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove)) {
            const ImVec2 hostOrigin = ImGui::GetCursorScreenPos();
            const ImVec2 hostSize = ImGui::GetContentRegionAvail();
            const ImVec2 hostMax(hostOrigin.x + std::max(1.0f, hostSize.x),
                                 hostOrigin.y + std::max(1.0f, hostSize.y));
            const auto model = BuildCanvasModel();
            const auto callbacks = BuildCanvasCallbacks();
            m_Canvas.Draw("##MaterialGraphCanvas", model, callbacks);
            RenderFloatingPreviewOverlay(hostOrigin, hostMax);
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
                    std::string rowText = "[Rev " + std::to_string(d.Revision) + "]";
                    if (!d.Stage.empty()) rowText += " [" + d.Stage + "]";
                    rowText += " [" + d.Code + "] ";
                    if (d.NodeID != 0) {
                        rowText += "Node #" + std::to_string(d.NodeID);
                        if (!d.Field.empty()) rowText += "." + d.Field;
                        rowText += ": ";
                    } else if (!d.Field.empty()) {
                        rowText += d.Field + ": ";
                    }
                    rowText += d.Message;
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

        const char* surfaceItems[] = {"Opaque", "Cutout", "Transparent", "Additive"};
        int surfaceIdx = 0;
        for (int i = 0; i < 4; ++i) {
            if (settings.SurfaceType == surfaceItems[i]) { surfaceIdx = i; break; }
        }
        if (ImGui::Combo("Surface Type", &surfaceIdx, surfaceItems, 4)) {
            settings.SurfaceType = surfaceItems[surfaceIdx];
            if (settings.SurfaceType == "Transparent" || settings.SurfaceType == "Additive") {
                settings.DepthWrite = false;
            }
            changed = true;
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
        ImGui::TextDisabled("Nodes: %zu | Wires: %zu | Params: %zu",
                            doc.Nodes.size(), doc.Connections.size(), doc.Parameters.size());

        if (ImGui::CollapsingHeader("M28 Route & Decal Diagnostics", ImGuiTreeNodeFlags_DefaultOpen)) {
            const auto& er = m_LastPreviewResult.EffectiveRoute;
            if (!er.EffectiveGeometryRoute.empty()) {
                ImGui::Text("Route: %s", er.EffectiveGeometryRoute.c_str());
                ImGui::TextDisabled("Light: %s | Mat: %s", er.EffectiveLightingRoute.c_str(), er.EffectiveMaterialRoute.c_str());
                ImGui::Text("Probes: %s", er.EffectiveProbeStorageMode.c_str());
                if (!er.ProbeStorageSummary.empty()) {
                    ImGui::TextDisabled("  %s", er.ProbeStorageSummary.c_str());
                }
                if (!er.ProbeStorageReason.empty()) {
                    ImGui::TextDisabled("  Reason: %s", er.ProbeStorageReason.c_str());
                }
                ImGui::Text("Decals: %s (%s)", er.EffectiveDecalRoute.c_str(), er.DecalRouteReason.c_str());
            } else {
                ImGui::TextDisabled("Preview route not rendered yet.");
            }
            DecalMaterialEligibility eligibility{};
            std::string decalSummary;
            const bool decalOk = EvaluateCurrentDecalEligibility(eligibility, &decalSummary);
            ImGui::TextColored(
                decalOk ? ImVec4(0.46f, 0.86f, 0.56f, 1.0f) : ImVec4(0.96f, 0.62f, 0.34f, 1.0f),
                "Decal Eligibility: %s", decalSummary.c_str());
        }

        if (ImGui::CollapsingHeader("Shader Stats & Pipeline Diagnostics", ImGuiTreeNodeFlags_DefaultOpen)) {
            const MaterialGraphShaderStats stats = ComputeCurrentShaderStats();
            ImGui::Text("StaticSwitch Nodes: %u (%u permutations)", stats.StaticSwitchCount, stats.StaticSwitchPermutations);
            if (!stats.HasCompiledProgram) {
                ImGui::TextDisabled("Reflected Stats / Bytecode / Pipeline Layout: Unavailable (uncompiled)");
            } else {
                ImGui::Text("Target: %s | Active Variant: %s",
                            stats.TargetFormatLabel.c_str(),
                            stats.ActiveVariantLabel.c_str());
                ImGui::TextColored(
                    stats.VisBufferEligible ? ImVec4(0.46f, 0.86f, 0.56f, 1.0f) : ImVec4(0.96f, 0.68f, 0.34f, 1.0f),
                    "VisBuffer: %s", stats.VisBufferReason.c_str());
                ImGui::TextDisabled("Bindless: %s%s", stats.BindlessReason.c_str(),
                                    stats.SoloPreviewActive ? " | [Solo Preview Active]" : "");

                ImGui::SeparatorText("Bytecode (Exact)");
                ImGui::Text("VS=%zu B | PS=%zu B | BindlessPS=%zu B | VisCS=%zu B",
                            stats.VertexBytecodeBytes,
                            stats.FragmentBytecodeBytes,
                            stats.BindlessFragmentBytecodeBytes,
                            stats.VisEvalBytecodeBytes);

                ImGui::SeparatorText("Pipeline Layout (Reflected)");
                if (stats.ActiveLayout.Available) {
                    ImGui::Text("[%s] Textures=%u | Samplers=%u | CBVs=%u | Storage=%u | Sets=%u",
                                stats.ActiveLayout.LayoutLabel.c_str(),
                                stats.ActiveLayout.ReflectedTextures,
                                stats.ActiveLayout.ReflectedSamplers,
                                stats.ActiveLayout.ReflectedConstantBuffers,
                                stats.ActiveLayout.ReflectedStorageResources,
                                stats.ActiveLayout.DescriptorSetCount);
                    ImGui::Text("Root Signature: %u / %u DWORDs (Reflected)",
                                stats.ActiveLayout.RootSignatureDwords,
                                stats.ActiveLayout.MaxRootSignatureDwords);
                } else {
                    ImGui::TextDisabled("Reflected Pipeline Layout: Unavailable");
                }

                ImGui::SeparatorText("Compiler Counters (Bytecode)");
                auto drawBytecodeStatsRow = [](const char* stageLabel, const RHI::RHIShaderBytecodeStats& bs) {
                    if (!bs.InstructionStatsAvailable) {
                        ImGui::TextDisabled("%s: Instructions Unavailable", stageLabel);
                        return;
                    }
                    if (bs.TempRegisterCountAvailable && bs.InputParameterCountAvailable) {
                        ImGui::Text("%s [%s]: %u instr | %u tex ops | %u temp regs | %u inputs",
                                    stageLabel, bs.InstructionCounterKind.c_str(),
                                    bs.InstructionCount, bs.TextureSampleInstructions,
                                    bs.TempRegisterCount, bs.InputParameterCount);
                    } else if (bs.InputParameterCountAvailable) {
                        ImGui::Text("%s [%s]: %u instr | %u tex ops | Temp Regs: Unavailable | %u inputs",
                                    stageLabel, bs.InstructionCounterKind.c_str(),
                                    bs.InstructionCount, bs.TextureSampleInstructions,
                                    bs.InputParameterCount);
                    } else {
                        ImGui::Text("%s [%s]: %u instr | %u tex ops",
                                    stageLabel, bs.InstructionCounterKind.c_str(),
                                    bs.InstructionCount, bs.TextureSampleInstructions);
                    }
                };
                drawBytecodeStatsRow("Fragment PS", stats.FragmentStats);
                if (stats.VisEvalBytecodeBytes > 0u) {
                    drawBytecodeStatsRow("VisBuffer CS", stats.VisEvalStats);
                }

                ImGui::SeparatorText("Measured Pass Timings");
                if (stats.MeasuredTimingsAvailable) {
                    ImGui::Text("Preview CPU Render: %.3f ms | Draws: %u | GPU Pass Timers: %s",
                                stats.PreviewCpuMs, stats.PreviewDrawCallCount,
                                stats.GpuPassTimingsAvailable ? "Measured" : "Unavailable");
                } else {
                    ImGui::TextDisabled("Measured Preview Timings: Unavailable (render preview to measure)");
                }
            }
        }
    }

    bool MaterialGraphStudioPanel::EvaluateCurrentDecalEligibility(DecalMaterialEligibility& outEligibility,
                                                                       std::string* outSummary) const {
        MaterialGraphDiagnostic mgDiag{};
        const bool ok = MaterialGraphHLSL::ValidateDecalMaterialEligibility(
            m_Session.Document(), outEligibility, &mgDiag) && outEligibility.Eligible;
        if (outSummary) {
            if (ok) {
                std::string s = "Eligible";
                bool anyMap = false;
                auto addMap = [&](bool present, const char* label) {
                    if (!present) return;
                    s += anyMap ? "+" : " | Maps: ";
                    s += label;
                    anyMap = true;
                };
                addMap(!outEligibility.Extracted.AlbedoTexturePath.empty(), "Albedo");
                addMap(!outEligibility.Extracted.NormalTexturePath.empty(), "Normal");
                addMap(!outEligibility.Extracted.RoughnessTexturePath.empty(), "Rough");
                addMap(!outEligibility.Extracted.MetallicTexturePath.empty(), "Metal");
                if (!anyMap) s += " | ConstantsOnly";
                *outSummary = std::move(s);
            } else {
                const std::string code = !outEligibility.DiagnosticCode.empty()
                    ? outEligibility.DiagnosticCode
                    : (!mgDiag.Code.empty() ? mgDiag.Code : "DECAL_MAT_INELIGIBLE");
                const std::string reason = !outEligibility.Reason.empty()
                    ? outEligibility.Reason
                    : (!mgDiag.Message.empty() ? mgDiag.Message : "Unsupported for projected decals");
                *outSummary = "Ineligible [" + code + "]: " + reason;
            }
        }
        return ok;
    }

    void MaterialGraphStudioPanel::RenderNodeInspector(uint64_t nodeID) {
        const auto* node = m_Session.FindNode(nodeID);
        if (!node) return;
        const auto* def = m_Session.Registry().Find(node->Type);

        ImGui::Text("Node #%llu (%s)", static_cast<unsigned long long>(node->ID), node->Type.c_str());
        if (node->Type != "PBRMasterOutput" && !node->Outputs.empty()) {
            const bool isPreviewingThis = m_PreviewingNodeID && *m_PreviewingNodeID == node->ID;
            if (isPreviewingThis) {
                if (ImGui::Button("Stop Previewing Node")) {
                    StopPreviewingNode();
                }
            } else {
                if (ImGui::Button("Start Previewing Node")) {
                    StartPreviewingNode(node->ID, node->Outputs.front().Name);
                }
            }
            if (node->Outputs.size() > 1u) {
                for (size_t oi = 0; oi < node->Outputs.size(); ++oi) {
                    const auto& op = node->Outputs[oi];
                    ImGui::SameLine();
                    if (ImGui::SmallButton(op.Name.c_str())) {
                        StartPreviewingNode(node->ID, op.Name);
                    }
                }
            }
        }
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
                if (!m_FocusedDiagnosticField.empty() && m_FocusedDiagnosticField == propDef.Name) {
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(0.96f, 0.46f, 0.36f, 1.0f), "[Diagnostic]");
                }
                ImGui::PopID();
            }
        }

        // SurfaceOutput signature profile switcher (Core vs Clearcoat/Anisotropy vs All)
        if (def && def->Role == MaterialNodeRole::SurfaceOutput && def->Signatures.size() > 1) {
            int currentProfile = 0;
            for (size_t i = 0; i < def->Signatures.size(); ++i) {
                if (def->Signatures[i].Inputs.size() == node->Inputs.size()) {
                    currentProfile = static_cast<int>(i);
                    break;
                }
            }
            auto profileLabel = [](size_t idx, size_t pinCount) -> const char* {
                if (idx == 0) return "Core PBR (6 pins)";
                if (idx == 1) return "Sheen, SSS & Optical (13 pins)";
                if (idx == 2) return "Coat & Anisotropy (10 pins)";
                if (idx == 3) return "Extended PBR (All 17 pins)";
                if (idx == 4) return "Optical & Refractive (21 pins)";
                return pinCount > 17 ? "Optical & Translucent (All pins)" : "Custom";
            };
            if (ImGui::BeginCombo("Surface Pins", profileLabel(static_cast<size_t>(currentProfile), node->Inputs.size()))) {
                for (size_t i = 0; i < def->Signatures.size(); ++i) {
                    const bool selected = (static_cast<int>(i) == currentProfile);
                    if (ImGui::Selectable(profileLabel(i, def->Signatures[i].Inputs.size()), selected)) {
                        MaterialGraphDiagnostic diag;
                        if (!m_Session.SetNodeSignature(nodeID, i, &diag)) {
                            m_StatusBanner = diag.Message;
                            m_StatusIsError = true;
                        }
                    }
                }
                ImGui::EndCombo();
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
            if (!m_FocusedDiagnosticField.empty() && m_FocusedDiagnosticField == pin.Name) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.96f, 0.46f, 0.36f, 1.0f), "[Diagnostic]");
            }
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


} // namespace Kite
