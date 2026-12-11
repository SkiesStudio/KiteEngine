#include <Kite/MaterialInstanceEditorPanel.hpp>

#include <Kite/EditorTheme.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIMaterialConstants.hpp>
#include <Kite/Types.hpp>

#include <imgui.h>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace Kite {
    namespace {
        struct ReliefScalarSpec {
            std::string_view Name;
            float MinValue;
            float MaxValue;
            bool IsInteger;
            const char* Format;
        };

        constexpr std::array<ReliefScalarSpec, 7> kReliefScalarSpecs{{
            {"HeightScale",            MaterialParameterBounds::MinHeightScale,            MaterialParameterBounds::MaxHeightScale,            false, "%.3f"},
            {"ParallaxMinSteps",       float(MaterialParameterBounds::MinParallaxSteps), float(MaterialParameterBounds::MaxParallaxSteps), true,  "%.0f"},
            {"ParallaxMaxSteps",       float(MaterialParameterBounds::MinParallaxSteps), float(MaterialParameterBounds::MaxParallaxSteps), true,  "%.0f"},
            {"ParallaxReferencePlane", MaterialParameterBounds::MinParallaxReferencePlane, MaterialParameterBounds::MaxParallaxReferencePlane, false, "%.2f"},
            {"POMSelfShadowStrength",  MaterialParameterBounds::MinPOMSelfShadowStrength,  MaterialParameterBounds::MaxPOMSelfShadowStrength,  false, "%.2f"},
            {"DisplacementMagnitude",  MaterialParameterBounds::MinDisplacementMagnitude,  MaterialParameterBounds::MaxDisplacementMagnitude,  false, "%.3f"},
            {"DisplacementCenter",     MaterialParameterBounds::MinDisplacementCenter,     MaterialParameterBounds::MaxDisplacementCenter,     false, "%.2f"},
        }};

        const ReliefScalarSpec* FindReliefScalarSpec(std::string_view name) noexcept {
            for (const auto& spec : kReliefScalarSpecs) {
                if (spec.Name == name) return &spec;
            }
            return nullptr;
        }

        bool IsReliefTextureOrSwitchName(std::string_view name) noexcept {
            return name == "HeightMap" || name == "Height" ||
                   name == "EnableParallaxOcclusion" || name == "EnableHeightParallax" ||
                   name == "EnablePOM" || name == "EnableDisplacement";
        }
    } // namespace

    bool MaterialInstanceEditorPanel::OpenFile(const std::filesystem::path& path) {
        MaterialInstanceDocument loaded;
        MaterialGraphDiagnostic diag;
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(path);
        const std::filesystem::path targetPath = resolved.empty() ? path : resolved;
        if (!MaterialInstanceCodec::Load(targetPath, loaded, &diag)) {
            m_Diagnostic = diag.Code.empty() ? diag.Message : (diag.Code + ": " + diag.Message);
            m_Loaded = false;
            m_ResolvedValid = false;
            return false;
        }
        SetDocument(loaded, targetPath, nullptr);
        m_Open = true;
        return true;
    }

    void MaterialInstanceEditorPanel::SetDocument(const MaterialInstanceDocument& doc,
                                                  std::optional<std::filesystem::path> filePath,
                                                  const MaterialInstanceLookupFn& lookupFn) {
        m_Document = doc;
        m_SavedDocument = doc;
        m_FilePath = std::move(filePath);
        m_LookupFn = lookupFn;
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_Loaded = true;
        RefreshResolved();
    }

    void MaterialInstanceEditorPanel::Clear() {
        m_Loaded = false;
        m_ResolvedValid = false;
        m_FilePath.reset();
        m_Document = {};
        m_SavedDocument = {};
        m_Resolved = {};
        m_Diagnostic.clear();
        m_UndoStack.clear();
        m_RedoStack.clear();
    }

    bool MaterialInstanceEditorPanel::Save(std::string* outError) {
        if (!m_Loaded || !m_FilePath || m_FilePath->empty()) {
            if (outError) *outError = "No file path assigned to MaterialInstance document.";
            return false;
        }
        std::string err;
        if (!MaterialInstanceCodec::Save(*m_FilePath, m_Document, &err)) {
            if (outError) *outError = err;
            m_Diagnostic = err;
            return false;
        }
        m_SavedDocument = m_Document;
        if (m_OnSavedCallback) {
            m_OnSavedCallback(*m_FilePath);
        }
        return true;
    }

    void MaterialInstanceEditorPanel::RefreshResolved() {
        MaterialGraphDiagnostic diag;
        std::string pathUtf8 = m_FilePath ? PathToUtf8(*m_FilePath) : std::string{};
        if (MaterialInstanceResolver::Resolve(m_Document, pathUtf8, m_LookupFn, m_Resolved, &diag)) {
            m_ResolvedValid = true;
            m_Diagnostic.clear();
        } else {
            m_ResolvedValid = false;
            m_Diagnostic = diag.Code.empty() ? diag.Message : (diag.Code + ": " + diag.Message);
        }
    }

    void MaterialInstanceEditorPanel::PushUndoAndApply(std::string label, const MaterialInstanceDocument& nextDoc) {
        if (nextDoc == m_Document) return;
        m_UndoStack.push_back(UndoCommand{std::move(label), m_Document, nextDoc});
        m_RedoStack.clear();
        m_Document = nextDoc;
        RefreshResolved();
    }

    bool MaterialInstanceEditorPanel::SetScalarOverride(const std::string& paramName,
                                                        const MaterialValue& value,
                                                        std::string label) {
        if (!m_Loaded || paramName.empty()) return false;
        auto next = m_Document;
        next.ScalarOverrides[paramName] = value;
        PushUndoAndApply(std::move(label), next);
        return true;
    }

    bool MaterialInstanceEditorPanel::ClearScalarOverride(const std::string& paramName) {
        if (!m_Loaded || !m_Document.ScalarOverrides.contains(paramName)) return false;
        auto next = m_Document;
        next.ScalarOverrides.erase(paramName);
        PushUndoAndApply("Reset Scalar Override: " + paramName, next);
        return true;
    }

    bool MaterialInstanceEditorPanel::SetTextureOverride(const std::string& slotName,
                                                         const std::string& texturePath) {
        if (!m_Loaded || slotName.empty()) return false;
        auto next = m_Document;
        next.TextureOverrides[slotName] = texturePath;
        PushUndoAndApply("Edit Texture Override: " + slotName, next);
        return true;
    }

    bool MaterialInstanceEditorPanel::ClearTextureOverride(const std::string& slotName) {
        if (!m_Loaded || !m_Document.TextureOverrides.contains(slotName)) return false;
        auto next = m_Document;
        next.TextureOverrides.erase(slotName);
        PushUndoAndApply("Reset Texture Override: " + slotName, next);
        return true;
    }

    bool MaterialInstanceEditorPanel::SetStaticSwitchOverride(const std::string& switchName, bool value) {
        if (!m_Loaded || switchName.empty()) return false;
        auto next = m_Document;
        next.StaticSwitchOverrides[switchName] = value;
        PushUndoAndApply("Toggle StaticSwitch: " + switchName, next);
        return true;
    }

    bool MaterialInstanceEditorPanel::ClearStaticSwitchOverride(const std::string& switchName) {
        if (!m_Loaded || !m_Document.StaticSwitchOverrides.contains(switchName)) return false;
        auto next = m_Document;
        next.StaticSwitchOverrides.erase(switchName);
        PushUndoAndApply("Reset StaticSwitch: " + switchName, next);
        return true;
    }

    bool MaterialInstanceEditorPanel::ResetAllToParent() {
        if (!m_Loaded) return false;
        if (m_Document.ScalarOverrides.empty() &&
            m_Document.TextureOverrides.empty() &&
            m_Document.StaticSwitchOverrides.empty() &&
            !m_Document.SurfaceTypeOverride.has_value() &&
            !m_Document.CullModeOverride.has_value() &&
            !m_Document.DepthWriteOverride.has_value()) {
            return false;
        }
        auto next = m_Document;
        next.ScalarOverrides.clear();
        next.TextureOverrides.clear();
        next.StaticSwitchOverrides.clear();
        next.SurfaceTypeOverride.reset();
        next.CullModeOverride.reset();
        next.DepthWriteOverride.reset();
        PushUndoAndApply("Reset All Overrides to Parent", next);
        return true;
    }

    bool MaterialInstanceEditorPanel::Undo() {
        if (m_UndoStack.empty()) return false;
        UndoCommand cmd = std::move(m_UndoStack.back());
        m_UndoStack.pop_back();
        m_Document = cmd.Before;
        m_RedoStack.push_back(std::move(cmd));
        RefreshResolved();
        return true;
    }

    bool MaterialInstanceEditorPanel::Redo() {
        if (m_RedoStack.empty()) return false;
        UndoCommand cmd = std::move(m_RedoStack.back());
        m_RedoStack.pop_back();
        m_Document = cmd.After;
        m_UndoStack.push_back(std::move(cmd));
        RefreshResolved();
        return true;
    }

    void MaterialInstanceEditorPanel::OnImGuiRender(bool* pOpen) {
        if (pOpen && !*pOpen) return;
        std::string title = "Material Instance Editor";
        if (m_Loaded) {
            title += " - " + (m_Document.Name.empty() ? std::string("Untitled") : m_Document.Name);
            if (IsDirty()) title += "*";
        }
        title += "###MaterialInstanceEditorPanel";

        ImGui::SetNextWindowSize(ImVec2(520.0f, 640.0f), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(title.c_str(), pOpen)) {
            ImGui::End();
            return;
        }

        if (!m_Loaded) {
            ImGui::TextDisabled("No Material Instance asset loaded.");
            if (!m_Diagnostic.empty()) {
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s", m_Diagnostic.c_str());
            }
            ImGui::End();
            return;
        }

        // Toolbar
        if (ImGui::Button("Save", ImVec2(72.0f, 24.0f))) {
            std::string err;
            Save(&err);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!CanUndo());
        if (ImGui::Button("Undo", ImVec2(64.0f, 24.0f))) Undo();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!CanRedo());
        if (ImGui::Button("Redo", ImVec2(64.0f, 24.0f))) Redo();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Reset All", ImVec2(88.0f, 24.0f))) {
            ResetAllToParent();
        }
        if (m_ResolvedValid && !m_Resolved.RootMasterPath.empty() && m_OnOpenMasterCallback) {
            ImGui::SameLine();
            if (ImGui::Button("Open Master", ImVec2(105.0f, 24.0f))) {
                m_OnOpenMasterCallback(FileSystem::ResolveAssetPath(PathFromUtf8(m_Resolved.RootMasterPath)));
            }
        }

        ImGui::Separator();

        // Parent Chain Breadcrumb
        if (!m_Diagnostic.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s", m_Diagnostic.c_str());
            ImGui::Separator();
        }

        if (m_ResolvedValid && !m_Resolved.ParentChainPaths.empty()) {
            ImGui::TextDisabled("Inheritance Chain:");
            for (size_t idx = m_Resolved.ParentChainPaths.size(); idx > 0; --idx) {
                const auto& p = m_Resolved.ParentChainPaths[idx - 1u];
                const std::string shortName = PathToUtf8(PathFromUtf8(p).filename());
                ImGui::SameLine();
                ImGui::TextUnformatted(shortName.c_str());
                if (idx > 1) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("->");
                }
            }
            if (!m_Resolved.PermutationKey.empty()) {
                ImGui::TextDisabled("Permutation: %s", m_Resolved.PermutationKey.c_str());
            }
            ImGui::Separator();
        }

        if (!m_ResolvedValid) {
            ImGui::TextWrapped("Fix the parent chain above to inspect and override master parameters.");
            ImGui::End();
            return;
        }

        auto drawScalarOverrideRow = [&](const MaterialGraphParameter& param, const ReliefScalarSpec* reliefSpec) {
            ImGui::PushID(param.Name.c_str());
            const bool isOverridden = m_Document.ScalarOverrides.contains(param.Name);
            bool checked = isOverridden;
            if (ImGui::Checkbox("##OverrideScalar", &checked)) {
                if (checked) {
                    auto effIt = m_Resolved.EffectiveScalarOverrides.find(param.Name);
                    MaterialValue initVal = (effIt != m_Resolved.EffectiveScalarOverrides.end()) ? effIt->second : param.Default;
                    SetScalarOverride(param.Name, initVal, "Enable Override: " + param.Name);
                } else {
                    ClearScalarOverride(param.Name);
                }
            }
            ImGui::SameLine();
            ImGui::Text("%s", param.Name.c_str());
            ImGui::SameLine(200.0f);

            auto effIt = m_Resolved.EffectiveScalarOverrides.find(param.Name);
            MaterialValue cur = (effIt != m_Resolved.EffectiveScalarOverrides.end()) ? effIt->second : param.Default;
            const size_t width = static_cast<size_t>(param.Default.Type) + 1u;
            cur.Components.resize(width, 0.0f);
            cur.Type = param.Default.Type;

            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 55.0f);
            bool edited = false;
            if (param.Default.Type == MaterialValueType::Float) {
                if (reliefSpec) {
                    if (reliefSpec->IsInteger) {
                        int iv = std::clamp(static_cast<int>(std::lround(cur.Components[0])),
                                            static_cast<int>(reliefSpec->MinValue),
                                            static_cast<int>(reliefSpec->MaxValue));
                        edited = ImGui::SliderInt("##Val", &iv,
                                                  static_cast<int>(reliefSpec->MinValue),
                                                  static_cast<int>(reliefSpec->MaxValue));
                        if (edited) {
                            cur.Components[0] = static_cast<float>(iv);
                        }
                    } else {
                        float fv = std::clamp(cur.Components[0], reliefSpec->MinValue, reliefSpec->MaxValue);
                        edited = ImGui::SliderFloat("##Val", &fv, reliefSpec->MinValue, reliefSpec->MaxValue, reliefSpec->Format);
                        if (edited) {
                            cur.Components[0] = std::clamp(fv, reliefSpec->MinValue, reliefSpec->MaxValue);
                        }
                    }
                } else {
                    edited = ImGui::DragFloat("##Val", &cur.Components[0], 0.01f);
                }
            } else if (param.Default.Type == MaterialValueType::Float2) {
                edited = ImGui::DragFloat2("##Val", cur.Components.data(), 0.01f);
            } else if (param.Default.Type == MaterialValueType::Float3) {
                edited = ImGui::ColorEdit3("##Val", cur.Components.data(), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
            } else {
                edited = ImGui::ColorEdit4("##Val", cur.Components.data(), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
            }
            if (edited) {
                SetScalarOverride(param.Name, cur);
            }

            ImGui::SameLine();
            ImGui::BeginDisabled(!isOverridden);
            if (ImGui::Button("Reset", ImVec2(48.0f, 0.0f))) {
                ClearScalarOverride(param.Name);
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        };

        // Surface Relief & Displacement inspection + bounded relief parameter overrides
        {
            const auto& masterGraph = m_Resolved.EffectiveMasterGraph;
            bool hasPomNode = false;
            uint64_t outputNodeId = 0;
            for (const auto& node : masterGraph.Nodes) {
                if (node.Type == "ParallaxOcclusionMapping" || node.Type == "ParallaxOcclusion") hasPomNode = true;
                if (node.Type == "PBRMasterOutput") outputNodeId = node.ID;
            }
            bool hasDisplacementLink = false;
            if (outputNodeId != 0) {
                for (const auto& conn : masterGraph.Connections) {
                    if (conn.To.NodeID == outputNodeId && conn.To.Pin == "Displacement") {
                        hasDisplacementLink = true;
                        break;
                    }
                }
            }
            int reliefParamCount = 0;
            for (const auto& param : masterGraph.Parameters) {
                if (FindReliefScalarSpec(param.Name)) ++reliefParamCount;
            }
            for (const auto& node : masterGraph.Nodes) {
                if (node.Type == "TextureParameter2D" || node.Type == "StaticSwitch") {
                    for (const auto& prop : node.Properties) {
                        if (prop.Name == "name") {
                            if (const auto* s = std::get_if<std::string>(&prop.Value);
                                s && IsReliefTextureOrSwitchName(*s)) {
                                ++reliefParamCount;
                            }
                        }
                    }
                }
            }
            const bool showReliefSection = hasPomNode || hasDisplacementLink || reliefParamCount > 0;
            if (showReliefSection &&
                ImGui::CollapsingHeader("Surface Relief & Displacement", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::TextDisabled("Graph Relief: POM Node=%s | Output.Displacement=%s",
                                    hasPomNode ? "Yes" : "No",
                                    hasDisplacementLink ? "Connected" : "Unlinked");
                ImGui::PushID("SurfaceReliefSection");
                for (const auto& param : masterGraph.Parameters) {
                    if (const auto* spec = FindReliefScalarSpec(param.Name)) {
                        drawScalarOverrideRow(param, spec);
                    }
                }
                ImGui::PopID();
                ImGui::TextDisabled("Relief texture/switch overrides (HeightMap, EnableParallaxOcclusion) are listed below.");
            }
        }

        // Scalar / Vector Parameters
        if (ImGui::CollapsingHeader("Scalar & Vector Parameters", ImGuiTreeNodeFlags_DefaultOpen)) {
            int nonReliefCount = 0;
            for (const auto& param : m_Resolved.EffectiveMasterGraph.Parameters) {
                if (FindReliefScalarSpec(param.Name)) continue;
                ++nonReliefCount;
                drawScalarOverrideRow(param, nullptr);
            }
            if (nonReliefCount == 0) {
                ImGui::TextDisabled(m_Resolved.EffectiveMasterGraph.Parameters.empty()
                    ? "Master MaterialGraph exposes no scalar parameters."
                    : "All exposed scalar parameters are grouped under Surface Relief & Displacement above.");
            }
        }

        // TextureParameter2D Slots
        if (ImGui::CollapsingHeader("Texture Parameter Overrides", ImGuiTreeNodeFlags_DefaultOpen)) {
            int texCount = 0;
            for (const auto& node : m_Resolved.EffectiveMasterGraph.Nodes) {
                if (node.Type != "TextureParameter2D") continue;
                std::string slotName;
                std::string defaultPath;
                for (const auto& prop : node.Properties) {
                    if (prop.Name == "parameterName") {
                        if (const auto* s = std::get_if<std::string>(&prop.Value)) slotName = *s;
                    } else if (prop.Name == "texturePath") {
                        if (const auto* s = std::get_if<std::string>(&prop.Value)) defaultPath = *s;
                    }
                }
                if (slotName.empty()) continue;
                ++texCount;

                ImGui::PushID(slotName.c_str());
                const bool isOverridden = m_Document.TextureOverrides.contains(slotName);
                bool checked = isOverridden;
                auto effIt = m_Resolved.EffectiveTextureOverrides.find(slotName);
                std::string activePath = (effIt != m_Resolved.EffectiveTextureOverrides.end()) ? effIt->second : defaultPath;

                if (ImGui::Checkbox("##OverrideTex", &checked)) {
                    if (checked) {
                        SetTextureOverride(slotName, activePath);
                    } else {
                        ClearTextureOverride(slotName);
                    }
                }
                ImGui::SameLine();
                ImGui::Text("%s", slotName.c_str());
                ImGui::SameLine(200.0f);

                char buf[512]{};
                const size_t copyLen = std::min(activePath.size(), sizeof(buf) - 1);
                std::memcpy(buf, activePath.data(), copyLen);
                ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 55.0f);
                if (ImGui::InputText("##TexPath", buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    SetTextureOverride(slotName, std::string(buf));
                }
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                        const char* dropped = static_cast<const char*>(payload->Data);
                        if (dropped && dropped[0] != '\0') {
                            std::error_code ec;
                            std::filesystem::path droppedPath = PathFromUtf8(dropped);
                            std::filesystem::path rel = std::filesystem::relative(droppedPath, FileSystem::GetAssetDirectory(), ec);
                            const std::string stored = (!ec && !rel.empty() && !PathToUtf8(rel).starts_with(".."))
                                ? PathToUtf8(rel.lexically_normal()) : std::string(dropped);
                            SetTextureOverride(slotName, stored);
                        }
                    }
                    ImGui::EndDragDropTarget();
                }

                ImGui::SameLine();
                ImGui::BeginDisabled(!isOverridden);
                if (ImGui::Button("Reset", ImVec2(48.0f, 0.0f))) {
                    ClearTextureOverride(slotName);
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            if (texCount == 0) {
                ImGui::TextDisabled("Master MaterialGraph declares no TextureParameter2D nodes.");
            }
        }

        // StaticSwitch Overrides
        if (ImGui::CollapsingHeader("StaticSwitch Overrides", ImGuiTreeNodeFlags_DefaultOpen)) {
            int switchCount = 0;
            for (const auto& node : m_Resolved.EffectiveMasterGraph.Nodes) {
                if (node.Type != "StaticSwitch") continue;
                std::string swName;
                bool effVal = false;
                for (const auto& prop : node.Properties) {
                    if (prop.Name == "name") {
                        if (const auto* s = std::get_if<std::string>(&prop.Value)) swName = *s;
                    } else if (prop.Name == "defaultValue") {
                        if (const auto* b = std::get_if<bool>(&prop.Value)) effVal = *b;
                    }
                }
                if (swName.empty()) continue;
                ++switchCount;

                ImGui::PushID(swName.c_str());
                const bool isOverridden = m_Document.StaticSwitchOverrides.contains(swName);
                bool checked = isOverridden;
                if (ImGui::Checkbox("##OverrideSW", &checked)) {
                    if (checked) {
                        SetStaticSwitchOverride(swName, effVal);
                    } else {
                        ClearStaticSwitchOverride(swName);
                    }
                }
                ImGui::SameLine();
                bool swState = effVal;
                if (ImGui::Checkbox(swName.c_str(), &swState)) {
                    SetStaticSwitchOverride(swName, swState);
                }
                ImGui::SameLine(ImGui::GetContentRegionAvail().x - 50.0f);
                ImGui::BeginDisabled(!isOverridden);
                if (ImGui::Button("Reset", ImVec2(48.0f, 0.0f))) {
                    ClearStaticSwitchOverride(swName);
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            if (switchCount == 0) {
                ImGui::TextDisabled("Master MaterialGraph declares no StaticSwitch nodes.");
            }
        }

        ImGui::End();
    }

} // namespace Kite
