#include <Kite/UICanvasDesignerPanel.hpp>
#include <Kite/UI/UIParser.hpp>
#include <Kite/UI/UILayoutEngine.hpp>
#include <Kite/UIPalettePanel.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/Log.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/RHIViewportDescriptor.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Framebuffer.hpp>
#include <Kite/Window.hpp>

#include <imgui.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <system_error>
#include <unordered_set>

namespace Kite {

    namespace {

        constexpr const char* kHierarchyNodeDragPayload = "KITE_UI_NODE_UID";

        int InputTextStringCallback(ImGuiInputTextCallbackData* data) {
            if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
                auto* str = static_cast<std::string*>(data->UserData);
                str->resize(static_cast<size_t>(data->BufTextLen));
                data->Buf = str->data();
            }
            return 0;
        }

        std::string ToLowerCopy(std::string_view sv) {
            std::string out(sv);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        bool IsContainerNodeType(UINodeType type) noexcept {
            return type == UINodeType::Canvas ||
                   type == UINodeType::Panel ||
                   type == UINodeType::Row ||
                   type == UINodeType::Column ||
                   type == UINodeType::ScrollView;
        }

        const char* NodeTypeBadge(UINodeType type) noexcept {
            switch (type) {
                case UINodeType::Canvas:      return "CVS";
                case UINodeType::Panel:       return "PNL";
                case UINodeType::Text:        return "TXT";
                case UINodeType::Image:       return "IMG";
                case UINodeType::Button:      return "BTN";
                case UINodeType::ProgressBar: return "BAR";
                case UINodeType::RadialGauge: return "ARC";
                case UINodeType::Row:         return "ROW";
                case UINodeType::Column:      return "COL";
                case UINodeType::ScrollView:  return "SCR";
                default:                      return "UIN";
            }
        }

        std::vector<std::string_view> FontExtensions() {
            return { ".ttf", ".otf" };
        }

        std::vector<std::string_view> ImageExtensions() {
            return { ".png", ".jpg", ".jpeg", ".tga", ".bmp" };
        }

        struct AnchorPresetDef {
            const char* Name;
            glm::vec2 Min;
            glm::vec2 Max;
            glm::vec2 Pivot;
        };

        constexpr AnchorPresetDef kAnchorPresets[] = {
            { "Top-Left",      { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 0.0f, 0.0f } },
            { "Top-Center",    { 0.5f, 0.0f }, { 0.5f, 0.0f }, { 0.5f, 0.0f } },
            { "Top-Right",     { 1.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 0.0f } },
            { "Center-Left",   { 0.0f, 0.5f }, { 0.0f, 0.5f }, { 0.0f, 0.5f } },
            { "Center",        { 0.5f, 0.5f }, { 0.5f, 0.5f }, { 0.5f, 0.5f } },
            { "Center-Right",  { 1.0f, 0.5f }, { 1.0f, 0.5f }, { 1.0f, 0.5f } },
            { "Bottom-Left",   { 0.0f, 1.0f }, { 0.0f, 1.0f }, { 0.0f, 1.0f } },
            { "Bottom-Center", { 0.5f, 1.0f }, { 0.5f, 1.0f }, { 0.5f, 1.0f } },
            { "Bottom-Right",  { 1.0f, 1.0f }, { 1.0f, 1.0f }, { 1.0f, 1.0f } },
            { "Top-Stretch",   { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 0.5f, 0.0f } },
            { "Bot-Stretch",   { 0.0f, 1.0f }, { 1.0f, 1.0f }, { 0.5f, 1.0f } },
            { "Stretch All",   { 0.0f, 0.0f }, { 1.0f, 1.0f }, { 0.5f, 0.5f } }
        };

        template<typename TValue>
        void ApplySessionDrag(UICanvasSession& session,
                              UINodeUID uid,
                              const char* label,
                              bool changedNow,
                              bool activated,
                              bool deactivatedAfterEdit,
                              const std::function<void(UINodeDef&)>& apply) {
            if (activated) {
                session.BeginTransaction(label);
            }
            if (changedNow) {
                UIValidationDiagnostic diag;
                session.SetNodeProperty(uid, apply, label, &diag);
            }
            if (deactivatedAfterEdit && session.History().InTransaction()) {
                session.CommitTransaction(label);
            }
        }

    } // namespace

    UICanvasDesignerPanel::UICanvasDesignerPanel() {
        m_Canvas.Init();
        NewDocument("Canvas", { 1920.0f, 1080.0f });
    }

    UICanvasDesignerPanel::~UICanvasDesignerPanel() {
        ShutdownPreview();
    }

    void UICanvasDesignerPanel::SetImGuiLayer(ImGuiLayer* layer) {
        if (m_ImGuiLayer != layer) {
            ShutdownPreview();
            m_ImGuiLayer = layer;
        }
    }

    void UICanvasDesignerPanel::ShutdownPreview() {
        if (m_RHIPreview) {
            m_RHIPreview->Shutdown();
            m_RHIPreview.reset();
        }
        m_GLPreviewFBO.reset();
        m_Canvas.Shutdown();
    }

    void UICanvasDesignerPanel::NewDocument(std::string rootId, glm::vec2 refResolution) {
        m_FilePath.clear();
        m_Gizmo.ResetInteraction();
        m_Session.NewDocument(std::move(rootId), refResolution);
        m_PreviewInstance = std::make_shared<UIInstance>(m_Session.DocumentPtr());
        m_HasParseError = false;
        m_SourceHasUnappliedEdits = false;
        m_Diagnostics.clear();
        m_ActionLog.clear();
        OnSessionChanged(true);
        m_StatusMessage = "New Canvas initialized";
    }

    void UICanvasDesignerPanel::OpenDocument(const std::filesystem::path& path) {
        m_FilePath = path;
        m_Gizmo.ResetInteraction();
        m_ActionLog.clear();

        UIValidationDiagnostic diag;
        if (m_Session.OpenDocument(path, &diag)) {
            m_PreviewInstance = std::make_shared<UIInstance>(m_Session.DocumentPtr());
            m_HasParseError = false;
            m_SourceHasUnappliedEdits = false;
            m_Diagnostics.clear();
            OnSessionChanged(true);
            m_StatusMessage = "Loaded " + path.filename().string();
        } else {
            m_HasParseError = true;
            m_Diagnostics = { diag };
            if (!m_PreviewInstance) {
                m_PreviewInstance = std::make_shared<UIInstance>(m_Session.DocumentPtr());
            }
            std::string rawText = FileSystem::ReadTextFile(path);
            if (!rawText.empty()) {
                m_SourceBuffer = std::move(rawText);
            } else {
                m_SourceBuffer.clear();
            }
            m_SourceHasUnappliedEdits = false;
            m_StatusMessage = "Open failed: " + diag.Format();
        }
    }

    bool UICanvasDesignerPanel::SaveDocument(const std::filesystem::path& path) {
        if (m_SourceHasUnappliedEdits) {
            RecompileFromSourceBuffer();
        }
        if (m_HasParseError) {
            m_StatusMessage = "Save refused: fix source errors before saving";
            return false;
        }

        const std::filesystem::path target = path.empty() ? m_FilePath : path;
        if (target.empty()) {
            m_StatusMessage = "No target file path for Canvas Save";
            return false;
        }

        UIValidationDiagnostic diag;
        bool saved = false;
        if (m_Session.FilePath().has_value() && *m_Session.FilePath() == target) {
            saved = m_Session.Save(&diag);
        } else {
            saved = m_Session.SaveAs(target, &diag);
        }

        if (!saved) {
            m_StatusMessage = diag.Message.empty() ? "Save failed" : ("Save failed: " + diag.Format());
            return false;
        }

        m_FilePath = m_Session.FilePath().value_or(target);
        m_SourceHasUnappliedEdits = false;
        m_HasParseError = false;
        m_Diagnostics.clear();
        SyncSourceFromSession();
        m_StatusMessage = "Saved " + m_FilePath.filename().string();

        if (m_OnSavedCallback) {
            m_OnSavedCallback(m_FilePath, m_Session.DocumentPtr());
        }
        return true;
    }

    bool UICanvasDesignerPanel::SaveDocumentAs(const std::filesystem::path& path) {
        if (path.empty()) {
            m_StatusMessage = "Save As path cannot be empty";
            return false;
        }
        if (m_SourceHasUnappliedEdits) {
            RecompileFromSourceBuffer();
        }
        if (m_HasParseError) {
            m_StatusMessage = "Save As refused: fix source errors before saving";
            return false;
        }

        UIValidationDiagnostic diag;
        if (!m_Session.SaveAs(path, &diag)) {
            m_StatusMessage = diag.Message.empty() ? "Save As failed" : ("Save As failed: " + diag.Format());
            return false;
        }

        m_FilePath = m_Session.FilePath().value_or(path);
        m_SourceHasUnappliedEdits = false;
        m_HasParseError = false;
        m_Diagnostics.clear();
        SyncSourceFromSession();
        m_StatusMessage = "Saved as " + m_FilePath.filename().string();

        if (m_OnSavedCallback) {
            m_OnSavedCallback(m_FilePath, m_Session.DocumentPtr());
        }
        return true;
    }

    bool UICanvasDesignerPanel::ReloadDocument() {
        if (m_FilePath.empty()) return false;
        UIValidationDiagnostic diag;
        if (!m_Session.OpenDocument(m_FilePath, &diag)) {
            m_HasParseError = true;
            m_Diagnostics = { diag };
            m_StatusMessage = "Reload failed: " + diag.Format();
            return false;
        }
        m_FilePath = m_Session.FilePath().value_or(m_FilePath);
        m_HasParseError = false;
        m_SourceHasUnappliedEdits = false;
        m_Diagnostics.clear();
        m_Gizmo.ResetInteraction();
        OnSessionChanged(true);
        m_StatusMessage = "Reloaded " + m_FilePath.filename().string();
        return true;
    }

    bool UICanvasDesignerPanel::IsDirty() const {
        return m_Session.IsDirty() || m_SourceHasUnappliedEdits;
    }

    void UICanvasDesignerPanel::DiscardChanges() {
        m_Gizmo.ResetInteraction();
        m_SourceHasUnappliedEdits = false;
        m_HasParseError = false;
        m_Diagnostics.clear();

        UIValidationDiagnostic diag;
        m_Session.DiscardChanges(&diag);
        OnSessionChanged(true);
        m_StatusMessage = "Changes discarded";
    }

    bool UICanvasDesignerPanel::SetSourceForTesting(const std::string& source) {
        m_SourceBuffer = source;
        m_SourceHasUnappliedEdits = true;
        RecompileFromSourceBuffer();
        return !m_HasParseError;
    }

    void UICanvasDesignerPanel::RelocateCleanDocument(const std::filesystem::path& path) {
        if (!IsDirty()) {
            m_FilePath = path;
            m_Session.RelocateCleanPath(path);
        }
    }

    UINodeUID UICanvasDesignerPanel::CreateNode(UINodeType type, UINodeUID parentUID, std::string id) {
        UIValidationDiagnostic diag;
        const UINodeUID created = m_Session.CreateNode(type, parentUID, std::nullopt, std::move(id), &diag);
        if (created == kInvalidNodeUID) {
            m_StatusMessage = diag.Format();
            return kInvalidNodeUID;
        }
        m_Session.SetSelection({ created });
        OnSessionChanged(true);
        m_StatusMessage = std::string("Created ") + UINodeTypeToString(type);
        return created;
    }

    bool UICanvasDesignerPanel::DeleteSelectedNodes() {
        const auto selected = m_Session.SelectedNodeUIDs();
        if (selected.empty()) return false;
        UIValidationDiagnostic diag;
        if (!m_Session.DeleteNodes(selected, &diag)) {
            m_StatusMessage = diag.Format();
            return false;
        }
        OnSessionChanged(true);
        m_StatusMessage = "Deleted selection";
        return true;
    }

    std::vector<UINodeUID> UICanvasDesignerPanel::DuplicateSelectedNodes() {
        const auto selected = m_Session.SelectedNodeUIDs();
        if (selected.empty()) return {};
        UIValidationDiagnostic diag;
        auto created = m_Session.DuplicateNodes(selected, &diag);
        if (created.empty()) {
            if (!diag.Message.empty()) m_StatusMessage = diag.Format();
            return {};
        }
        m_Session.SetSelection(created);
        OnSessionChanged(true);
        m_StatusMessage = "Duplicated selection";
        return created;
    }

    bool UICanvasDesignerPanel::ReparentNode(UINodeUID nodeUID, UINodeUID newParentUID, std::optional<size_t> insertIndex) {
        UIValidationDiagnostic diag;
        if (!m_Session.ReparentNode(nodeUID, newParentUID, insertIndex, &diag)) {
            m_StatusMessage = diag.Format();
            return false;
        }
        OnSessionChanged(true);
        return true;
    }

    bool UICanvasDesignerPanel::ReorderNode(UINodeUID nodeUID, size_t newIndex) {
        UIValidationDiagnostic diag;
        if (!m_Session.ReorderNode(nodeUID, newIndex, &diag)) {
            m_StatusMessage = diag.Format();
            return false;
        }
        OnSessionChanged(true);
        return true;
    }

    void UICanvasDesignerPanel::SelectNode(UINodeUID uid) {
        if (uid == kInvalidNodeUID || !m_Session.FindNode(uid)) {
            m_Session.SetSelection({});
            return;
        }
        m_Session.SetSelection({ uid });
    }

    bool UICanvasDesignerPanel::Undo() {
        if (!m_Session.Undo()) return false;
        m_Gizmo.ResetInteraction();
        OnSessionChanged(true);
        m_StatusMessage = "Undo";
        return true;
    }

    bool UICanvasDesignerPanel::Redo() {
        if (!m_Session.Redo()) return false;
        m_Gizmo.ResetInteraction();
        OnSessionChanged(true);
        m_StatusMessage = "Redo";
        return true;
    }

    void UICanvasDesignerPanel::TriggerPreviewActionForTesting(std::string_view actionName) {
        if (actionName.empty()) return;
        RefreshDetectedBindings();
        m_MockContext.TriggerAction(actionName);
    }

    void UICanvasDesignerPanel::SetResolutionPreset(int preset) {
        m_ResolutionPreset = std::clamp(preset, 0, 5);
    }

    void UICanvasDesignerPanel::SetDPIScalePreset(float dpiScale) {
        m_PreviewDPIScale = (std::isfinite(dpiScale) && dpiScale > 0.0f) ? std::clamp(dpiScale, 0.5f, 4.0f) : 1.0f;
    }

    RHI::RHITexture* UICanvasDesignerPanel::GetRHIPreviewTexture() const {
        return m_RHIPreview ? m_RHIPreview->GetColorTexture() : nullptr;
    }

    std::vector<std::string> UICanvasDesignerPanel::DiscoverAssetFiles(std::span<const std::string_view> extensions) {
        std::vector<std::string> results;
        const auto& assetRoot = FileSystem::GetAssetDirectory();
        if (assetRoot.empty()) return results;

        std::error_code ec;
        if (!std::filesystem::exists(assetRoot, ec)) return results;

        for (std::filesystem::recursive_directory_iterator it(
                 assetRoot, std::filesystem::directory_options::skip_permission_denied, ec), end;
             it != end && !ec;
             it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            const std::string extLower = ToLowerCopy(it->path().extension().string());
            const bool matched = std::any_of(extensions.begin(), extensions.end(), [&](std::string_view targetExt) {
                return extLower == targetExt;
            });
            if (!matched) continue;

            const auto rel = it->path().lexically_relative(assetRoot);
            if (!rel.empty()) {
                results.push_back(PathToUtf8(rel));
            }
        }
        std::sort(results.begin(), results.end());
        results.erase(std::unique(results.begin(), results.end()), results.end());
        return results;
    }

    bool UICanvasDesignerPanel::InputTextMultilineString(const char* label, std::string& text, float width, float height) {
        if (text.capacity() < text.size() + 256) {
            text.reserve(text.size() + 1024);
        }
        return ImGui::InputTextMultiline(
            label,
            text.data(),
            text.capacity() + 1,
            ImVec2(width, height),
            ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_AllowTabInput,
            InputTextStringCallback,
            &text
        );
    }

    void UICanvasDesignerPanel::OnSessionChanged(bool syncSourceBuffer) {
        if (!m_PreviewInstance) {
            m_PreviewInstance = std::make_shared<UIInstance>(m_Session.DocumentPtr());
        } else {
            m_PreviewInstance->SetDefinition(m_Session.DocumentPtr());
        }

        if (syncSourceBuffer) {
            SyncSourceFromSession();
            m_SourceHasUnappliedEdits = false;
            m_HasParseError = false;
            m_Diagnostics.clear();
        }
        RefreshDetectedBindings();
        if (m_LastPreviewMapping.IsValid) {
            m_PreviewInstance->EvaluateBindings(m_MockContext);
            m_PreviewInstance->UpdateLayout(m_LastPreviewMapping, true);
        }
    }

    void UICanvasDesignerPanel::SyncSourceFromSession() {
        m_SourceBuffer = m_Session.Serialize();
    }

    void UICanvasDesignerPanel::RefreshDetectedBindings() {
        m_DetectedKeys.clear();
        m_ActionBindSources.clear();
        std::unordered_set<std::string> seen;

        auto pushKey = [&](const std::string& key, const std::string& propName, UIBindingType bindType) {
            if (key.empty() || !seen.insert(key).second) return;
            m_DetectedKeys.push_back(key);
            if (!m_DynamicMockValues.contains(key)) {
                const std::string keyLower = ToLowerCopy(key);
                const std::string propLower = ToLowerCopy(propName);
                if (propLower == "visible" || propLower == "enabled" || bindType == UIBindingType::Ternary ||
                    keyLower.find("is") == 0 || keyLower.find("show") != std::string::npos) {
                    m_DynamicMockValues[key] = true;
                } else if (propLower == "value" || keyLower.find("hp") != std::string::npos ||
                           keyLower.find("ratio") != std::string::npos || keyLower.find("progress") != std::string::npos ||
                           keyLower.find("fps") != std::string::npos) {
                    m_DynamicMockValues[key] = 0.72f;
                } else if (propLower.find("color") != std::string::npos) {
                    m_DynamicMockValues[key] = glm::vec4(0.18f, 0.72f, 0.90f, 1.0f);
                } else if (keyLower.find("score") != std::string::npos || keyLower.find("speed") != std::string::npos ||
                           keyLower.find("count") != std::string::npos || keyLower.find("gear") != std::string::npos) {
                    m_DynamicMockValues[key] = int32_t(42);
                } else {
                    m_DynamicMockValues[key] = std::string("Sample");
                }
            }
        };

        for (const auto& binding : m_Session.Document().Bindings) {
            pushKey(binding.SourceKey, binding.PropertyName, binding.Type);
            for (const auto& k : binding.SourceKeys) {
                pushKey(k, binding.PropertyName, binding.Type);
            }
        }

        for (const auto& node : m_Session.Document().Nodes) {
            if (node.Type == UINodeType::Button && !node.OnClickAction.empty()) {
                if (!m_ActionBindSources.contains(node.OnClickAction)) {
                    m_ActionBindSources[node.OnClickAction] = node.ID.empty() ? std::format("#{}", node.UID) : node.ID;
                }
            }
        }

        SyncMockContext();
    }

    void UICanvasDesignerPanel::SyncMockContext() {
        m_MockContext.Clear();
        for (const auto& key : m_DetectedKeys) {
            auto it = m_DynamicMockValues.find(key);
            if (it == m_DynamicMockValues.end()) continue;
            std::visit([&](const auto& val) {
                using T = std::decay_t<decltype(val)>;
                if constexpr (std::is_same_v<T, int32_t>) m_MockContext.SetInt(key, val);
                else if constexpr (std::is_same_v<T, float>) m_MockContext.SetFloat(key, val);
                else if constexpr (std::is_same_v<T, bool>) m_MockContext.SetBool(key, val);
                else if constexpr (std::is_same_v<T, std::string>) m_MockContext.SetString(key, val);
                else if constexpr (std::is_same_v<T, glm::vec4>) m_MockContext.SetColor(key, val);
            }, it->second);
        }

        for (const auto& [actionName, nodeLabel] : m_ActionBindSources) {
            m_MockContext.RegisterAction(actionName, [this, actionName, nodeLabel]() {
                m_ActionLog.push_back(std::format("[{}] {}", nodeLabel, actionName));
                if (m_ActionLog.size() > 64) {
                    m_ActionLog.erase(m_ActionLog.begin());
                }
            });
        }
    }

    void UICanvasDesignerPanel::RecompileFromSourceBuffer() {
        std::vector<UIValidationDiagnostic> diags;
        if (m_Session.ApplySourceCandidate(m_SourceBuffer, &diags)) {
            m_HasParseError = false;
            m_SourceHasUnappliedEdits = false;
            m_Diagnostics.clear();
            OnSessionChanged(false);
            m_StatusMessage = "Compiled cleanly";
        } else {
            m_HasParseError = true;
            m_Diagnostics = std::move(diags);
            if (!m_PreviewInstance) {
                m_PreviewInstance = std::make_shared<UIInstance>(m_Session.DocumentPtr());
            }
            m_StatusMessage = m_Diagnostics.empty()
                ? "Source error"
                : ("Parse error: " + m_Diagnostics[0].Format());
        }
    }

    UICanvasMapping UICanvasDesignerPanel::BuildPreviewMapping(float availW, float availH, float winX, float winY) const {
        const auto* root = m_Session.FindNode(m_Session.Document().RootUID);
        const glm::vec2 refRes = root ? root->ReferenceResolution : glm::vec2(1920.0f, 1080.0f);
        const UICanvasScaleMode mode = root ? root->ScaleMode : UICanvasScaleMode::ScaleWithScreenSize;
        const float match = root ? root->MatchWidthOrHeight : 0.5f;

        glm::vec2 simSize = refRes;
        switch (m_ResolutionPreset) {
            case 0: simSize = { 1920.0f, 1080.0f }; break;
            case 1: simSize = { 3840.0f, 2160.0f }; break;
            case 2: simSize = { 1280.0f, 720.0f }; break;
            case 3: simSize = { 2560.0f, 1080.0f }; break;
            case 4: simSize = { 720.0f, 1280.0f }; break;
            case 5: simSize = { std::max(1.0f, availW), std::max(1.0f, availH) }; break;
            default: break;
        }

        const float safeAvailW = std::max(64.0f, availW);
        const float safeAvailH = std::max(64.0f, availH);
        const float fitScale = std::min(safeAvailW / simSize.x, safeAvailH / simSize.y);
        const float fittedW = std::max(32.0f, std::floor(simSize.x * fitScale));
        const float fittedH = std::max(32.0f, std::floor(simSize.y * fitScale));
        const float originX = winX + (safeAvailW - fittedW) * 0.5f;
        const float originY = winY + (safeAvailH - fittedH) * 0.5f;

        UICanvasMappingDesc desc;
        desc.ReferenceResolution = refRes;
        desc.ScaleMode = mode;
        desc.MatchWidthOrHeight = match;
        desc.ViewportOrigin = { originX, originY };
        desc.ViewportSize = { fittedW, fittedH };
        desc.DPIScale = m_PreviewDPIScale;
        return UICanvasMapping::Build(desc);
    }

    void UICanvasDesignerPanel::RenderPreviewTexture(const UICanvasMapping& mapping, void* drawListVoid,
                                                     float minX, float minY, float maxX, float maxY) {
        if (!m_PreviewInstance || !mapping.IsValid || !drawListVoid) return;
        auto* drawList = static_cast<ImDrawList*>(drawListVoid);

        const uint32_t width = static_cast<uint32_t>(std::clamp(std::round(mapping.PhysicalSize.x), 1.0f, 4096.0f));
        const uint32_t height = static_cast<uint32_t>(std::clamp(std::round(mapping.PhysicalSize.y), 1.0f, 4096.0f));

        m_PreviewInstance->EvaluateBindings(m_MockContext);
        m_PreviewInstance->UpdateLayout(mapping);

        // Skip GPU render target creation in pure-CPU headless unit tests where no RHI/GL context is active
        auto& device = RHI::RHIDevice::Get();
        if (!device.IsNativeReady() && !Window::HasActiveContext()) {
            return;
        }

        m_Canvas.Init();
        m_Canvas.BeginCanvas(glm::vec2(static_cast<float>(width), static_cast<float>(height)),
                             mapping.LogicalToPhysicalScale);
        m_PreviewInstance->Render(m_Canvas);
        m_Canvas.EndCanvas();

        if (device.IsNativeReady() && m_ImGuiLayer) {
            if (!m_RHIPreview || !m_RHIPreview->IsValid()) {
                m_RHIPreview = std::make_unique<RHIViewportDescriptor>();
                RHIViewportDesc desc;
                desc.Width = width;
                desc.Height = height;
                desc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
                desc.EnableDepth = false;
                desc.DebugName = "UICanvasDesignerPreview";
                if (!m_RHIPreview->Init(m_ImGuiLayer, desc)) {
                    m_RHIPreview.reset();
                    return;
                }
            } else if (m_RHIPreview->GetWidth() != width || m_RHIPreview->GetHeight() != height) {
                if (!m_RHIPreview->Resize(width, height)) return;
            }

            if (auto* target = m_RHIPreview->GetColorTexture()) {
                if (m_Canvas.Submit(target, true, glm::vec4(0.0f))) {
                    const glm::vec2 uv0 = m_RHIPreview->GetUV0();
                    const glm::vec2 uv1 = m_RHIPreview->GetUV1();
                    drawList->AddImage(
                        static_cast<ImTextureID>(static_cast<uintptr_t>(m_RHIPreview->GetImTextureID())),
                        ImVec2(minX, minY), ImVec2(maxX, maxY),
                        ImVec2(uv0.x, uv0.y), ImVec2(uv1.x, uv1.y));
                }
            }
        } else if (Window::HasActiveContext()) {
            if (!m_GLPreviewFBO || m_GLPreviewFBO->GetWidth() != width || m_GLPreviewFBO->GetHeight() != height) {
                m_GLPreviewFBO = Framebuffer::Create({ width, height, 1, false });
            }
            if (m_GLPreviewFBO) {
                m_GLPreviewFBO->Bind();
                const bool submitted = m_Canvas.Submit(nullptr, true, glm::vec4(0.0f));
                m_GLPreviewFBO->Unbind();
                if (submitted) {
                    drawList->AddImage(
                        static_cast<ImTextureID>(static_cast<uintptr_t>(m_GLPreviewFBO->GetColorAttachmentRendererID())),
                        ImVec2(minX, minY), ImVec2(maxX, maxY),
                        ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f));
                }
            }
        }
    }

    void UICanvasDesignerPanel::OnImGuiRender(bool* p_open) {
        if (p_open) m_IsOpen = *p_open;
        if (!m_IsOpen) return;

        ImGui::SetNextWindowSize(ImVec2(1380.0f, 840.0f), ImGuiCond_FirstUseEver);
        std::string title = "UI Canvas Designer Studio";
        if (!m_FilePath.empty()) {
            title += " - " + m_FilePath.filename().string();
        }
        if (IsDirty()) {
            title += " *";
        }
        title += "###UICanvasDesignerStudio";

        if (!ImGui::Begin(title.c_str(), p_open ? p_open : &m_IsOpen)) {
            ImGui::End();
            return;
        }

        RenderWorkspaceContents();
        ImGui::End();
    }

    void UICanvasDesignerPanel::RenderWorkspaceView(const ImVec2& pos, const ImVec2& size, std::string_view windowID) {
        m_IsOpen = true;

        std::string title = "##CanvasStudioWorkspace";
        if (!windowID.empty()) {
            title.push_back('_');
            title.append(windowID);
        }

        ImGui::SetNextWindowPos(pos);
        ImGui::SetNextWindowSize(ImVec2(std::max(1.0f, size.x), std::max(1.0f, size.y)));
        if (const ImGuiViewport* mainVp = ImGui::GetMainViewport()) {
            ImGui::SetNextWindowViewport(mainVp->ID);
        }

        const ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoDocking |
            ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoBringToFrontOnFocus |
            ImGuiWindowFlags_NoSavedSettings;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorTheme::BgVoid);
        if (ImGui::Begin(title.c_str(), nullptr, flags)) {
            RenderWorkspaceContents();
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(3);
    }

    void UICanvasDesignerPanel::RenderWorkspaceContents() {
        // Studio keyboard shortcuts (guarded against text input focus)
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput) {
            const bool ctrl = ImGui::GetIO().KeyCtrl;
            const bool shift = ImGui::GetIO().KeyShift;
            if (ctrl && !shift && ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
                Undo();
            } else if ((ctrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) ||
                       (ctrl && shift && ImGui::IsKeyPressed(ImGuiKey_Z, false))) {
                Redo();
            } else if (ctrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) {
                DuplicateSelectedNodes();
            } else if (ctrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
                if (m_FilePath.empty()) m_OpenSaveAsPopup = true;
                else SaveDocument();
            } else if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
                DeleteSelectedNodes();
            }
        }

        DrawToolbar();
        ImGui::Separator();

        const ImVec2 contentAvail = ImGui::GetContentRegionAvail();
        const float totalWidth = std::max(600.0f, contentAvail.x);
        const float bodyHeight = std::max(260.0f, contentAvail.y - 24.0f);
        const float leftWidth = std::clamp(totalWidth * 0.22f, 220.0f, 320.0f);
        const float rightWidth = std::clamp(totalWidth * 0.26f, 260.0f, 380.0f);
        const float centerWidth = std::max(240.0f, totalWidth - leftWidth - rightWidth - 16.0f);

        ImGui::BeginChild("##StudioLeftPane", ImVec2(leftWidth, bodyHeight), ImGuiChildFlags_Borders);
        DrawHierarchyAndPalette();
        ImGui::EndChild();

        ImGui::SameLine();

        ImGui::BeginChild("##StudioCenterPane", ImVec2(centerWidth, bodyHeight), ImGuiChildFlags_Borders);
        DrawCenterWorkspace();
        ImGui::EndChild();

        ImGui::SameLine();

        ImGui::BeginChild("##StudioRightPane", ImVec2(rightWidth, bodyHeight), ImGuiChildFlags_Borders);
        DrawRightInspector();
        ImGui::EndChild();

        // Bottom status strip
        ImGui::PushStyleColor(ImGuiCol_Text, m_HasParseError ? EditorTheme::ErrorRed : EditorTheme::TextSecondary);
        ImGui::TextUnformatted(m_StatusMessage.c_str());
        ImGui::PopStyleColor();

        if (m_OpenSaveAsPopup) {
            ImGui::OpenPopup("Save Canvas As");
            m_OpenSaveAsPopup = false;
        }
        if (ImGui::BeginPopupModal("Save Canvas As", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            char buf[512] = { 0 };
            std::strncpy(buf, m_SaveAsPathInput.c_str(), sizeof(buf) - 1);
            if (ImGui::InputText("Asset Path", buf, sizeof(buf))) {
                m_SaveAsPathInput = buf;
            }
            if (ImGui::Button("Save", ImVec2(120.0f, 0.0f))) {
                std::filesystem::path target = PathFromUtf8(m_SaveAsPathInput);
                if (target.is_relative() && !FileSystem::GetAssetDirectory().empty() &&
                    !m_SaveAsPathInput.starts_with("assets")) {
                    target = FileSystem::GetAssetDirectory() / target;
                }
                if (SaveDocumentAs(target)) {
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f))) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }

    void UICanvasDesignerPanel::DrawToolbar() {
        if (ImGui::Button("New")) {
            NewDocument();
        }
        ImGui::SameLine();
        if (ImGui::Button("Save")) {
            if (m_FilePath.empty()) m_OpenSaveAsPopup = true;
            else SaveDocument();
        }
        ImGui::SameLine();
        if (ImGui::Button("Save As...")) {
            if (!m_FilePath.empty()) {
                m_SaveAsPathInput = PathToUtf8(m_FilePath);
            }
            m_OpenSaveAsPopup = true;
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(m_FilePath.empty());
        if (ImGui::Button("Reload")) {
            ReloadDocument();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!IsDirty());
        if (ImGui::Button("Discard")) {
            DiscardChanges();
        }
        ImGui::EndDisabled();

        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();

        ImGui::BeginDisabled(!m_Session.CanUndo());
        if (ImGui::Button("Undo")) {
            Undo();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!m_Session.CanRedo());
        if (ImGui::Button("Redo")) {
            Redo();
        }
        ImGui::EndDisabled();

        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();

        const char* resLabels[] = {
            "16:9 (1920x1080)",
            "4K UHD (3840x2160)",
            "720p HD (1280x720)",
            "21:9 (2560x1080)",
            "Portrait (720x1280)",
            "Fit Window"
        };
        ImGui::SetNextItemWidth(155.0f);
        if (ImGui::Combo("##StudioResPreset", &m_ResolutionPreset, resLabels, IM_ARRAYSIZE(resLabels))) {
            m_Gizmo.ResetInteraction();
        }

        ImGui::SameLine();
        const char* dpiLabels[] = { "1.0x DPI", "1.5x DPI", "2.0x DPI" };
        int dpiIdx = (m_PreviewDPIScale > 1.75f) ? 2 : (m_PreviewDPIScale > 1.25f ? 1 : 0);
        ImGui::SetNextItemWidth(88.0f);
        if (ImGui::Combo("##StudioDPI", &dpiIdx, dpiLabels, IM_ARRAYSIZE(dpiLabels))) {
            constexpr float kDpiValues[] = { 1.0f, 1.5f, 2.0f };
            SetDPIScalePreset(kDpiValues[dpiIdx]);
        }

        ImGui::SameLine();
        auto& gs = m_Gizmo.GetSettings();
        ImGui::Checkbox("Grid", &m_ShowGrid);
        ImGui::SameLine();
        ImGui::Checkbox("Snap", &gs.SnapToGrid);
        if (gs.SnapToGrid) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(60.0f);
            if (gs.SnapIsPercentage) {
                ImGui::DragFloat("##SnapVal", &gs.SnapPercent, 0.5f, 1.0f, 50.0f, "%.0f%%");
            } else {
                ImGui::DragFloat("##SnapVal", &gs.SnapIncrement, 1.0f, 1.0f, 200.0f, "%.0fpx");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(gs.SnapIsPercentage ? "%" : "px")) {
                gs.SnapIsPercentage = !gs.SnapIsPercentage;
            }
        }

        ImGui::SameLine();
        const ImVec4 modeColor = m_InteractiveMode ? EditorTheme::PlayGreen : EditorTheme::AccentBlue;
        ImGui::PushStyleColor(ImGuiCol_Button, modeColor);
        if (ImGui::Button(m_InteractiveMode ? "Mode: Test UI" : "Mode: Design")) {
            m_InteractiveMode = !m_InteractiveMode;
            m_Gizmo.ResetInteraction();
            if (!m_InteractiveMode && m_PreviewInstance) {
                m_PreviewInstance->ClearInteractionState();
            }
        }
        ImGui::PopStyleColor();
    }

    void UICanvasDesignerPanel::DrawHierarchyAndPalette() {
        const float totalH = std::max(200.0f, ImGui::GetContentRegionAvail().y);
        const float hierH = totalH * 0.55f;

        ImGui::TextUnformatted("Hierarchy");
        ImGui::SameLine();
        if (ImGui::SmallButton("Dup") && PrimarySelectedUID() != kInvalidNodeUID) {
            DuplicateSelectedNodes();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Del") && PrimarySelectedUID() != kInvalidNodeUID &&
            PrimarySelectedUID() != m_Session.Document().RootUID) {
            DeleteSelectedNodes();
        }

        EditorWidgets::SearchInput("##HierSearch", m_HierarchyFilter, sizeof(m_HierarchyFilter), "Filter nodes...");

        ImGui::BeginChild("##HierarchyTreeRegion", ImVec2(-1.0f, hierH), ImGuiChildFlags_Borders);
        if (m_Session.Document().RootUID != kInvalidNodeUID) {
            DrawHierarchyNode(m_Session.Document().RootUID);
        }
        ImGui::EndChild();

        ImGui::Spacing();
        ImGui::TextUnformatted("Palette (Click or Drag)");

        ImGui::BeginChild("##PaletteDrawerRegion", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Borders);
        const auto& widgets = UIPalettePanel::GetStockWidgets();
        UINodeUID targetParent = PrimarySelectedUID();
        if (const auto* sel = m_Session.FindNode(targetParent)) {
            if (!IsContainerNodeType(sel->Type)) {
                targetParent = sel->ParentUID != kInvalidNodeUID ? sel->ParentUID : m_Session.Document().RootUID;
            }
        } else {
            targetParent = m_Session.Document().RootUID;
        }
        UIRect parentRect{ 0.0f, 0.0f, 1920.0f, 1080.0f };
        if (m_PreviewInstance) {
            if (const auto* pr = m_PreviewInstance->FindNode(targetParent)) {
                parentRect = pr->ComputedRect;
            }
        }

        for (size_t i = 0; i < widgets.size(); ++i) {
            const auto& w = widgets[i];
            ImGui::PushID(static_cast<int>(i));
            const ImVec2 itemMin = ImGui::GetCursorScreenPos();
            const std::string label = "  " + (w.Icon.empty() ? std::string() : (w.Icon + "  ")) + w.Name;
            if (ImGui::Selectable(label.c_str(), false, 0, ImVec2(0.0f, 22.0f))) {
                const UINodeUID spawned = UIPalettePanel::SpawnWidgetInSession(
                    m_Session, w.Type, targetParent, { -1.0f, -1.0f }, parentRect);
                if (spawned != kInvalidNodeUID) {
                    m_Session.SetSelection({ spawned });
                    OnSessionChanged(true);
                }
            }
            if (auto* dl = ImGui::GetWindowDrawList()) {
                dl->AddRectFilled(
                    ImVec2(itemMin.x + 2.0f, itemMin.y + 3.0f),
                    ImVec2(itemMin.x + 5.0f, itemMin.y + 19.0f),
                    ImColor(w.AccentColor), 1.5f);
            }

            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                ImGui::SetDragDropPayload(UIPalettePanel::DRAG_DROP_PAYLOAD_ID, w.Name.c_str(), w.Name.size() + 1);
                ImGui::Text("Add %s", w.Name.c_str());
                ImGui::EndDragDropSource();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", w.Description.c_str());
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
    }

    void UICanvasDesignerPanel::DrawHierarchyNode(UINodeUID nodeUID) {
        const UINodeDef* node = m_Session.FindNode(nodeUID);
        if (!node) return;

        const std::string displayName = node->ID.empty() ? std::string(UINodeTypeToString(node->Type)) : node->ID;
        const std::string label = std::format("[{}] {}##uid{}", NodeTypeBadge(node->Type), displayName, node->UID);

        const bool filterActive = (m_HierarchyFilter[0] != '\0');
        if (filterActive && ToLowerCopy(label).find(ToLowerCopy(m_HierarchyFilter)) == std::string::npos) {
            for (UINodeUID childUID : node->ChildUIDs) {
                DrawHierarchyNode(childUID);
            }
            return;
        }

        const bool isSelected = std::find(
            m_Session.SelectedNodeUIDs().begin(),
            m_Session.SelectedNodeUIDs().end(),
            nodeUID) != m_Session.SelectedNodeUIDs().end();

        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen;
        if (node->ChildUIDs.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
        if (isSelected) flags |= ImGuiTreeNodeFlags_Selected;

        if (!node->Visible) {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::TextMuted);
        }
        const bool opened = ImGui::TreeNodeEx(label.c_str(), flags);
        if (!node->Visible) {
            ImGui::PopStyleColor();
        }

        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
            SelectNode(nodeUID);
        }

        // Drag-source for reparenting existing nodes
        if (nodeUID != m_Session.Document().RootUID && ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload(kHierarchyNodeDragPayload, &nodeUID, sizeof(UINodeUID));
            ImGui::Text("Move %s", displayName.c_str());
            ImGui::EndDragDropSource();
        }

        // Drop target for both existing nodes and palette stock widgets
        if (ImGui::BeginDragDropTarget()) {
            const UINodeUID targetParent = IsContainerNodeType(node->Type)
                ? nodeUID
                : (node->ParentUID != kInvalidNodeUID ? node->ParentUID : m_Session.Document().RootUID);

            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kHierarchyNodeDragPayload)) {
                if (payload->DataSize == sizeof(UINodeUID)) {
                    const UINodeUID draggedUID = *static_cast<const UINodeUID*>(payload->Data);
                    if (draggedUID != nodeUID) {
                        ReparentNode(draggedUID, targetParent);
                    }
                }
            }
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(UIPalettePanel::DRAG_DROP_PAYLOAD_ID)) {
                const char* widgetName = static_cast<const char*>(payload->Data);
                if (widgetName) {
                    const UINodeUID spawned = UIPalettePanel::SpawnWidgetByNameInSession(
                        m_Session, widgetName, targetParent, { -1.0f, -1.0f }, { 0.0f, 0.0f, 1920.0f, 1080.0f });
                    if (spawned != kInvalidNodeUID) {
                        m_Session.SetSelection({ spawned });
                        OnSessionChanged(true);
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }

        if (ImGui::BeginPopupContextItem()) {
            if (IsContainerNodeType(node->Type) && ImGui::BeginMenu("Add Child")) {
                const auto& widgets = UIPalettePanel::GetStockWidgets();
                for (const auto& w : widgets) {
                    if (ImGui::MenuItem(w.Name.c_str())) {
                        const UINodeUID spawned = UIPalettePanel::SpawnWidgetInSession(
                            m_Session, w.Type, nodeUID, { -1.0f, -1.0f }, { 0.0f, 0.0f, 1920.0f, 1080.0f });
                        if (spawned != kInvalidNodeUID) {
                            m_Session.SetSelection({ spawned });
                            OnSessionChanged(true);
                        }
                    }
                }
                ImGui::EndMenu();
            }

            if (nodeUID != m_Session.Document().RootUID) {
                if (ImGui::MenuItem("Duplicate")) {
                    SelectNode(nodeUID);
                    DuplicateSelectedNodes();
                }
                if (const auto* parent = m_Session.FindNode(node->ParentUID)) {
                    auto it = std::find(parent->ChildUIDs.begin(), parent->ChildUIDs.end(), nodeUID);
                    if (it != parent->ChildUIDs.end()) {
                        const size_t idx = static_cast<size_t>(std::distance(parent->ChildUIDs.begin(), it));
                        if (idx > 0 && ImGui::MenuItem("Move Up")) {
                            ReorderNode(nodeUID, idx - 1);
                        }
                        if (idx + 1 < parent->ChildUIDs.size() && ImGui::MenuItem("Move Down")) {
                            ReorderNode(nodeUID, idx + 1);
                        }
                    }
                }
                if (ImGui::MenuItem("Delete")) {
                    SelectNode(nodeUID);
                    DeleteSelectedNodes();
                    ImGui::EndPopup();
                    if (opened) ImGui::TreePop();
                    return;
                }
            }
            ImGui::EndPopup();
        }

        if (opened) {
            const auto childCopy = node->ChildUIDs;
            for (UINodeUID childUID : childCopy) {
                DrawHierarchyNode(childUID);
            }
            ImGui::TreePop();
        }
    }

    void UICanvasDesignerPanel::DrawCenterWorkspace() {
        if (ImGui::BeginTabBar("##StudioCenterTabs")) {
            if (ImGui::BeginTabItem("Canvas Preview")) {
                m_ActiveCenterTab = 0;
                DrawPreviewCanvas();
                ImGui::EndTabItem();
            }
            const std::string srcTabLabel = m_HasParseError
                ? "Source (.kiteasset) [!]###StudioSourceTab"
                : "Source (.kiteasset)###StudioSourceTab";
            if (ImGui::BeginTabItem(srcTabLabel.c_str())) {
                m_ActiveCenterTab = 1;
                DrawSourceEditor();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }

    void UICanvasDesignerPanel::DrawPreviewCanvas() {
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const ImVec2 winPos = ImGui::GetCursorScreenPos();
        const float safeW = std::max(64.0f, avail.x);
        const float safeH = std::max(64.0f, avail.y);

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->AddRectFilled(winPos, ImVec2(winPos.x + safeW, winPos.y + safeH), IM_COL32(15, 16, 20, 255));

        const UICanvasMapping mapping = BuildPreviewMapping(safeW, safeH, winPos.x, winPos.y);
        m_LastPreviewMapping = mapping;

        const ImVec2 cMin(mapping.ViewportOrigin.x, mapping.ViewportOrigin.y);
        const ImVec2 cMax(mapping.ViewportOrigin.x + mapping.ViewportSize.x,
                          mapping.ViewportOrigin.y + mapping.ViewportSize.y);

        // Checkerboard backing behind transparent UI canvas
        drawList->AddRectFilled(cMin, cMax, IM_COL32(22, 24, 30, 255));
        if (m_ShowGrid) {
            const float stepPx = 32.0f;
            for (float gx = cMin.x; gx < cMax.x; gx += stepPx) {
                drawList->AddLine(ImVec2(gx, cMin.y), ImVec2(gx, cMax.y), IM_COL32(255, 255, 255, 12));
            }
            for (float gy = cMin.y; gy < cMax.y; gy += stepPx) {
                drawList->AddLine(ImVec2(cMin.x, gy), ImVec2(cMax.x, gy), IM_COL32(255, 255, 255, 12));
            }
        }

        RenderPreviewTexture(mapping, drawList, cMin.x, cMin.y, cMax.x, cMax.y);

        // Interactive Canvas capture button
        ImGui::SetCursorScreenPos(winPos);
        ImGui::InvisibleButton("##CanvasInteractiveArea", ImVec2(safeW, safeH));
        const bool isCanvasHovered = ImGui::IsItemHovered();

        // Accept Palette drops directly onto Canvas surface at mapped cursor position
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(UIPalettePanel::DRAG_DROP_PAYLOAD_ID)) {
                const char* widgetName = static_cast<const char*>(payload->Data);
                if (widgetName) {
                    const ImVec2 mouseScreen = ImGui::GetIO().MousePos;
                    const glm::vec2 dropLogical = mapping.ViewportToLogical({ mouseScreen.x, mouseScreen.y });
                    UINodeUID targetParent = PrimarySelectedUID();
                    if (const auto* sel = m_Session.FindNode(targetParent)) {
                        if (!IsContainerNodeType(sel->Type)) {
                            targetParent = sel->ParentUID != kInvalidNodeUID ? sel->ParentUID : m_Session.Document().RootUID;
                        }
                    } else {
                        targetParent = m_Session.Document().RootUID;
                    }
                    UIRect parentRect{ 0.0f, 0.0f, mapping.LogicalSize.x, mapping.LogicalSize.y };
                    if (m_PreviewInstance) {
                        if (const auto* pr = m_PreviewInstance->FindNode(targetParent)) {
                            parentRect = pr->ComputedRect;
                        }
                    }
                    const UINodeUID spawned = UIPalettePanel::SpawnWidgetByNameInSession(
                        m_Session, widgetName, targetParent, dropLogical, parentRect);
                    if (spawned != kInvalidNodeUID) {
                        m_Session.SetSelection({ spawned });
                        OnSessionChanged(true);
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }

        if (m_InteractiveMode && m_PreviewInstance) {
            const ImVec2 mp = ImGui::GetIO().MousePos;
            const glm::vec2 logicalMouse = mapping.ViewportToLogical({ mp.x, mp.y });
            const bool mouseDown = isCanvasHovered && ImGui::IsMouseDown(ImGuiMouseButton_Left);
            const bool mouseJustPressed = isCanvasHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
            const bool mouseJustReleased = !mouseDown && m_PrevMouseDown;
            m_PrevMouseDown = mouseDown;

            UIPointerInput ptrInput;
            ptrInput.LogicalPos = logicalMouse;
            ptrInput.MouseDown = mouseDown;
            ptrInput.MouseJustPressed = mouseJustPressed;
            ptrInput.MouseJustReleased = mouseJustReleased;
            ptrInput.WheelDeltaY = isCanvasHovered ? ImGui::GetIO().MouseWheel : 0.0f;

            std::vector<QueuedUIAction> previewActions;
            m_PreviewInstance->ProcessPointer(ptrInput, &previewActions);
            for (const auto& act : previewActions) {
                m_MockContext.TriggerAction(act.ActionName);
            }
            m_Gizmo.DrawCanvasBoundsOutline(mapping, drawList);
        } else {
            m_PrevMouseDown = false;
            m_Gizmo.DrawCanvasBoundsOutline(mapping, drawList);

            const UINodeUID primaryUID = PrimarySelectedUID();
            bool gizmoCapturedClick = false;
            if (primaryUID != kInvalidNodeUID && primaryUID != m_Session.Document().RootUID) {
                if (const UINodeDef* selDef = m_Session.FindNode(primaryUID)) {
                    UIRect parentRect{ 0.0f, 0.0f, mapping.LogicalSize.x, mapping.LogicalSize.y };
                    if (m_PreviewInstance && selDef->ParentUID != kInvalidNodeUID) {
                        if (const auto* parentRt = m_PreviewInstance->FindNode(selDef->ParentUID)) {
                            parentRect = parentRt->ComputedRect;
                            if (const auto* parentDef = m_Session.FindNode(selDef->ParentUID)) {
                                parentRect = UILayoutEngine::InsetRect(parentRect, parentDef->Padding);
                            }
                        }
                    }
                    const bool overBefore = m_Gizmo.IsOver() || m_Gizmo.IsUsing();
                    if (m_Gizmo.DrawGizmoForSession(mapping, parentRect, primaryUID, m_Session, isCanvasHovered)) {
                        OnSessionChanged(true);
                    }
                    gizmoCapturedClick = overBefore || m_Gizmo.IsOver() || m_Gizmo.IsUsing();
                }
            }

            // Click selection on topmost hit node in reverse DisplayOrder
            if (isCanvasHovered && !gizmoCapturedClick && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && m_PreviewInstance) {
                const ImVec2 mp = ImGui::GetIO().MousePos;
                const glm::vec2 logicalMouse = mapping.ViewportToLogical({ mp.x, mp.y });
                UINodeUID hitUID = m_Session.Document().RootUID;
                const auto& order = m_PreviewInstance->GetDisplayOrder();
                for (size_t i = order.size(); i-- > 0;) {
                    const size_t nodeIdx = order[i];
                    if (nodeIdx >= m_Session.Document().Nodes.size()) continue;
                    const UINodeDef& defNode = m_Session.Document().Nodes[nodeIdx];
                    if (defNode.UID == m_Session.Document().RootUID) continue;
                    const UINodeInstance* rtNode = m_PreviewInstance->FindNode(defNode.UID);
                    if (!rtNode || !rtNode->VisibleInHierarchy) continue;
                    if (rtNode->HasClipRect && !rtNode->EffectiveClipRect.Contains(logicalMouse)) continue;
                    if (UILayoutEngine::ContainsPointOBB(rtNode->ComputedRect, defNode.Transform, logicalMouse)) {
                        hitUID = defNode.UID;
                        break;
                    }
                }
                SelectNode(hitUID);
            }
        }

        // Resolution readout pill at bottom-right of canvas viewport
        const std::string resOverlay = std::format(
            "Logical {:.0f}x{:.0f} | Physical {:.0f}x{:.0f} | DPI {:.1f}x",
            mapping.LogicalSize.x, mapping.LogicalSize.y,
            mapping.PhysicalSize.x, mapping.PhysicalSize.y,
            m_PreviewDPIScale);
        drawList->AddText(ImVec2(cMin.x + 8.0f, cMax.y - 18.0f), IM_COL32(200, 210, 225, 190), resOverlay.c_str());
    }

    void UICanvasDesignerPanel::DrawSourceEditor() {
        if (ImGui::Button("Apply Source")) {
            RecompileFromSourceBuffer();
        }
        ImGui::SameLine();
        if (ImGui::Button("Revert to Working")) {
            SyncSourceFromSession();
            m_SourceHasUnappliedEdits = false;
            m_HasParseError = false;
            m_Diagnostics.clear();
            m_StatusMessage = "Reverted source buffer";
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(%zu bytes, dynamic buffer)", m_SourceBuffer.size());

        if (!m_Diagnostics.empty()) {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.32f, 0.09f, 0.10f, 0.90f));
            ImGui::BeginChild("##SourceDiagBanner", ImVec2(-1.0f, 54.0f), ImGuiChildFlags_Borders);
            for (const auto& d : m_Diagnostics) {
                ImGui::TextWrapped("%s", d.Format().c_str());
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();
        }

        const ImVec2 avail = ImGui::GetContentRegionAvail();
        if (InputTextMultilineString("##CanvasSourceEditor", m_SourceBuffer, avail.x, std::max(180.0f, avail.y))) {
            m_SourceHasUnappliedEdits = true;
            RecompileFromSourceBuffer();
        }
    }

    void UICanvasDesignerPanel::DrawRightInspector() {
        const float totalH = std::max(200.0f, ImGui::GetContentRegionAvail().y);
        const float inspectorH = totalH * 0.62f;

        ImGui::BeginChild("##StudioNodeInspector", ImVec2(-1.0f, inspectorH), ImGuiChildFlags_Borders);
        const UINodeUID selectedUID = PrimarySelectedUID();
        const UINodeDef* nodePtr = (selectedUID != kInvalidNodeUID) ? m_Session.FindNode(selectedUID) : nullptr;
        if (!nodePtr) {
            ImGui::TextDisabled("Select a UI node in Hierarchy or Canvas.");
        } else {
            const UINodeDef node = *nodePtr;
            ImGui::Text("%s  [UID %llu]", UINodeTypeToString(node.Type), static_cast<unsigned long long>(node.UID));
            ImGui::Separator();

            char idBuf[256] = { 0 };
            std::strncpy(idBuf, node.ID.c_str(), sizeof(idBuf) - 1);
            if (ImGui::InputText("ID", idBuf, sizeof(idBuf), ImGuiInputTextFlags_EnterReturnsTrue) ||
                (ImGui::IsItemDeactivatedAfterEdit())) {
                UIValidationDiagnostic diag;
                const std::string nextID = idBuf;
                if (nextID != node.ID) {
                    if (m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.ID = nextID; }, "Rename Node", &diag)) {
                        OnSessionChanged(true);
                    } else {
                        m_StatusMessage = diag.Format();
                    }
                }
            }

            if (node.UID != m_Session.Document().RootUID) {
                bool vis = node.Visible;
                if (ImGui::Checkbox("Visible", &vis)) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.Visible = vis; }, "Toggle Visible");
                    OnSessionChanged(true);
                }
                ImGui::SameLine();
                bool en = node.Enabled;
                if (ImGui::Checkbox("Enabled", &en)) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.Enabled = en; }, "Toggle Enabled");
                    OnSessionChanged(true);
                }
                bool rc = node.RaycastTarget;
                if (ImGui::Checkbox("Raycast Target", &rc)) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.RaycastTarget = rc; }, "Toggle RaycastTarget");
                    OnSessionChanged(true);
                }
                ImGui::SameLine();
                bool clip = node.ClipChildren;
                if (ImGui::Checkbox("Clip Children", &clip)) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.ClipChildren = clip; }, "Toggle ClipChildren");
                    OnSessionChanged(true);
                }
                int z = node.ZIndex;
                if (ImGui::DragInt("Z-Index", &z, 1.0f, -1000, 1000)) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.ZIndex = z; }, "Set ZIndex");
                    OnSessionChanged(true);
                }
            }

            if (node.Type == UINodeType::Canvas && ImGui::CollapsingHeader("Canvas Settings", ImGuiTreeNodeFlags_DefaultOpen)) {
                glm::vec2 refRes = node.ReferenceResolution;
                const bool chRes = ImGui::DragFloat2("Ref Resolution", &refRes.x, 4.0f, 64.0f, 8192.0f, "%.0f");
                if (ImGui::IsItemActivated()) m_Session.BeginTransaction("Edit Reference Resolution");
                if (chRes) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.ReferenceResolution = refRes; }, "Edit Reference Resolution");
                    OnSessionChanged(true);
                }
                if (ImGui::IsItemDeactivatedAfterEdit() && m_Session.History().InTransaction()) {
                    m_Session.CommitTransaction("Edit Reference Resolution");
                }

                const char* scaleModes[] = { "ScaleWithScreenSize", "ConstantPixelSize", "LetterboxFit" };
                int modeIdx = static_cast<int>(node.ScaleMode);
                if (ImGui::Combo("Scale Mode", &modeIdx, scaleModes, IM_ARRAYSIZE(scaleModes))) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) {
                        d.ScaleMode = static_cast<UICanvasScaleMode>(modeIdx);
                    }, "Change ScaleMode");
                    OnSessionChanged(true);
                }
                float match = node.MatchWidthOrHeight;
                const bool chMatch = ImGui::SliderFloat("Match W/H", &match, 0.0f, 1.0f);
                if (ImGui::IsItemActivated()) m_Session.BeginTransaction("Adjust MatchWidthOrHeight");
                if (chMatch) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.MatchWidthOrHeight = match; }, "Adjust MatchWidthOrHeight");
                    OnSessionChanged(true);
                }
                if (ImGui::IsItemDeactivatedAfterEdit() && m_Session.History().InTransaction()) {
                    m_Session.CommitTransaction("Adjust MatchWidthOrHeight");
                }
            }

            if (node.UID != m_Session.Document().RootUID && ImGui::CollapsingHeader("RectTransform", ImGuiTreeNodeFlags_DefaultOpen)) {
                if (ImGui::BeginCombo("Anchor Preset", "Choose Preset...")) {
                    for (const auto& preset : kAnchorPresets) {
                        if (ImGui::Selectable(preset.Name)) {
                            RectTransform rt = node.Transform;
                            rt.AnchorMin = preset.Min;
                            rt.AnchorMax = preset.Max;
                            rt.Pivot = preset.Pivot;
                            m_Session.SetNodeTransform(node.UID, rt);
                            OnSessionChanged(true);
                        }
                    }
                    ImGui::EndCombo();
                }

                RectTransform rt = node.Transform;
                auto editVec2 = [&](const char* lbl, glm::vec2& field, float spd, float mn, float mx, const char* txLbl) {
                    const bool ch = ImGui::DragFloat2(lbl, &field.x, spd, mn, mx, "%.2f");
                    if (ImGui::IsItemActivated()) m_Session.BeginTransaction(txLbl);
                    if (ch) {
                        m_Session.SetNodeTransform(node.UID, rt);
                        OnSessionChanged(true);
                    }
                    if (ImGui::IsItemDeactivatedAfterEdit() && m_Session.History().InTransaction()) {
                        m_Session.CommitTransaction(txLbl);
                    }
                };
                editVec2("Anchored Pos", rt.AnchoredPosition, 1.0f, -10000.0f, 10000.0f, "Edit AnchoredPosition");
                editVec2("Size Delta", rt.SizeDelta, 1.0f, -10000.0f, 10000.0f, "Edit SizeDelta");
                editVec2("Anchor Min", rt.AnchorMin, 0.01f, 0.0f, 1.0f, "Edit AnchorMin");
                editVec2("Anchor Max", rt.AnchorMax, 0.01f, 0.0f, 1.0f, "Edit AnchorMax");
                editVec2("Pivot", rt.Pivot, 0.01f, 0.0f, 1.0f, "Edit Pivot");

                float rot = rt.Rotation;
                const bool chRot = ImGui::DragFloat("Rotation (deg)", &rot, 0.5f, -360.0f, 360.0f);
                if (ImGui::IsItemActivated()) m_Session.BeginTransaction("Edit Rotation");
                if (chRot) {
                    rt.Rotation = rot;
                    m_Session.SetNodeTransform(node.UID, rt);
                    OnSessionChanged(true);
                }
                if (ImGui::IsItemDeactivatedAfterEdit() && m_Session.History().InTransaction()) {
                    m_Session.CommitTransaction("Edit Rotation");
                }
                editVec2("Scale", rt.Scale, 0.01f, 0.01f, 10.0f, "Edit Scale");

                glm::vec4 margin = node.Margin;
                const bool chM = ImGui::DragFloat4("Margin (L,T,R,B)", &margin.x, 1.0f, -2000.0f, 2000.0f, "%.0f");
                ApplySessionDrag<glm::vec4>(m_Session, node.UID, "Edit Margin", chM, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.Margin = margin; });
                if (chM) OnSessionChanged(true);

                glm::vec4 pad = node.Padding;
                const bool chP = ImGui::DragFloat4("Padding (L,T,R,B)", &pad.x, 1.0f, 0.0f, 500.0f, "%.0f");
                ApplySessionDrag<glm::vec4>(m_Session, node.UID, "Edit Padding", chP, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.Padding = pad; });
                if (chP) OnSessionChanged(true);

                glm::vec2 minSz = node.MinSize;
                const bool chMin = ImGui::DragFloat2("Min Size", &minSz.x, 1.0f, 0.0f, 8192.0f, "%.0f");
                ApplySessionDrag<glm::vec2>(m_Session, node.UID, "Edit MinSize", chMin, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.MinSize = minSz; });
                if (chMin) OnSessionChanged(true);

                glm::vec2 maxSz = node.MaxSize;
                const bool chMax = ImGui::DragFloat2("Max Size", &maxSz.x, 1.0f, 0.0f, 8192.0f, "%.0f");
                ApplySessionDrag<glm::vec2>(m_Session, node.UID, "Edit MaxSize", chMax, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.MaxSize = maxSz; });
                if (chMax) OnSessionChanged(true);
            }

            // Type-specific sections
            if ((node.Type == UINodeType::Panel || node.Type == UINodeType::Row ||
                 node.Type == UINodeType::Column || node.Type == UINodeType::ScrollView) &&
                ImGui::CollapsingHeader("Style & Container", ImGuiTreeNodeFlags_DefaultOpen)) {
                UIStyle st = node.Style;
                const bool chBg = ImGui::ColorEdit4("Background", &st.BackgroundColor.x);
                ApplySessionDrag<UIStyle>(m_Session, node.UID, "Edit Style BG", chBg, ImGui::IsItemActivated(),
                                          ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.Style = st; });
                if (chBg) OnSessionChanged(true);

                const bool chBc = ImGui::ColorEdit4("Border Color", &st.BorderColor.x);
                ApplySessionDrag<UIStyle>(m_Session, node.UID, "Edit Style BorderColor", chBc, ImGui::IsItemActivated(),
                                          ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.Style = st; });
                if (chBc) OnSessionChanged(true);

                const bool chCr = ImGui::DragFloat("Corner Radius", &st.CornerRadius, 0.5f, 0.0f, 200.0f);
                ApplySessionDrag<UIStyle>(m_Session, node.UID, "Edit CornerRadius", chCr, ImGui::IsItemActivated(),
                                          ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.Style = st; });
                if (chCr) OnSessionChanged(true);

                const bool chBw = ImGui::DragFloat("Border Width", &st.BorderWidth, 0.2f, 0.0f, 50.0f);
                ApplySessionDrag<UIStyle>(m_Session, node.UID, "Edit BorderWidth", chBw, ImGui::IsItemActivated(),
                                          ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.Style = st; });
                if (chBw) OnSessionChanged(true);

                if (node.Type == UINodeType::Row || node.Type == UINodeType::Column) {
                    float sp = node.Spacing;
                    const bool chSp = ImGui::DragFloat("Spacing", &sp, 0.5f, 0.0f, 500.0f);
                    ApplySessionDrag<float>(m_Session, node.UID, "Edit Spacing", chSp, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.Spacing = sp; });
                    if (chSp) OnSessionChanged(true);
                }

                if (node.Type == UINodeType::ScrollView) {
                    bool hs = node.HorizontalScroll;
                    if (ImGui::Checkbox("Horizontal Scroll", &hs)) {
                        m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.HorizontalScroll = hs; }, "Toggle HScroll");
                        OnSessionChanged(true);
                    }
                    bool vs = node.VerticalScroll;
                    if (ImGui::Checkbox("Vertical Scroll", &vs)) {
                        m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.VerticalScroll = vs; }, "Toggle VScroll");
                        OnSessionChanged(true);
                    }
                    bool sb = node.ShowScrollbar;
                    if (ImGui::Checkbox("Show Scrollbar", &sb)) {
                        m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.ShowScrollbar = sb; }, "Toggle Scrollbar");
                        OnSessionChanged(true);
                    }
                    float sens = node.ScrollSensitivity;
                    const bool chSens = ImGui::DragFloat("Scroll Sensitivity", &sens, 1.0f, 1.0f, 200.0f);
                    ApplySessionDrag<float>(m_Session, node.UID, "Edit Scroll Sensitivity", chSens, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.ScrollSensitivity = sens; });
                    if (chSens) OnSessionChanged(true);
                }
            } else if (node.Type == UINodeType::Text && ImGui::CollapsingHeader("Text Properties", ImGuiTreeNodeFlags_DefaultOpen)) {
                std::string txt = node.Text;
                if (InputTextMultilineString("Text Content", txt, -1.0f, 60.0f)) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.Text = txt; }, "Edit Text");
                    OnSessionChanged(true);
                }

                char fontBuf[512] = { 0 };
                std::strncpy(fontBuf, node.FontPath.c_str(), sizeof(fontBuf) - 1);
                ImGui::SetNextItemWidth(std::max(100.0f, ImGui::GetContentRegionAvail().x - 135.0f));
                if (ImGui::InputText("Font", fontBuf, sizeof(fontBuf), ImGuiInputTextFlags_EnterReturnsTrue) ||
                    ImGui::IsItemDeactivatedAfterEdit()) {
                    const std::string fp = fontBuf;
                    if (fp != node.FontPath) {
                        m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.FontPath = fp; }, "Set FontPath");
                        OnSessionChanged(true);
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("Pick##PickFontBtn")) {
                    ImGui::OpenPopup("##FontAssetPickerPopup");
                }
                if (ImGui::BeginPopup("##FontAssetPickerPopup")) {
                    if (ImGui::Selectable("<Default Font>")) {
                        m_Session.SetNodeProperty(node.UID, [](UINodeDef& d) { d.FontPath.clear(); }, "Clear FontPath");
                        OnSessionChanged(true);
                        ImGui::CloseCurrentPopup();
                    }
                    for (const auto& f : DiscoverAssetFiles(FontExtensions())) {
                        if (ImGui::Selectable(f.c_str())) {
                            m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.FontPath = f; }, "Pick Font Asset");
                            OnSessionChanged(true);
                            ImGui::CloseCurrentPopup();
                        }
                    }
                    ImGui::EndPopup();
                }

                float fsz = node.FontSize;
                const bool chFsz = ImGui::DragFloat("Font Size", &fsz, 0.5f, 4.0f, 256.0f);
                ApplySessionDrag<float>(m_Session, node.UID, "Edit FontSize", chFsz, ImGui::IsItemActivated(),
                                        ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.FontSize = fsz; });
                if (chFsz) OnSessionChanged(true);

                glm::vec4 tc = node.TextColor;
                const bool chTc = ImGui::ColorEdit4("Text Color", &tc.x);
                ApplySessionDrag<glm::vec4>(m_Session, node.UID, "Edit TextColor", chTc, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.TextColor = tc; });
                if (chTc) OnSessionChanged(true);

                bool asz = node.AutoSize;
                if (ImGui::Checkbox("Auto Size", &asz)) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.AutoSize = asz; }, "Toggle AutoSize");
                    OnSessionChanged(true);
                }
                ImGui::SameLine();
                bool fopt = node.FontOptional;
                if (ImGui::Checkbox("Optional Font", &fopt)) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.FontOptional = fopt; }, "Toggle Font Optional");
                    OnSessionChanged(true);
                }
                const char* aligns[] = { "Left", "Center", "Right" };
                int al = static_cast<int>(node.TextAlign);
                if (ImGui::Combo("Text Align", &al, aligns, IM_ARRAYSIZE(aligns))) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.TextAlign = static_cast<UITextAlign>(al); }, "Set TextAlign");
                    OnSessionChanged(true);
                }
            } else if (node.Type == UINodeType::Image && ImGui::CollapsingHeader("Image Properties", ImGuiTreeNodeFlags_DefaultOpen)) {
                char texBuf[512] = { 0 };
                std::strncpy(texBuf, node.TexturePath.c_str(), sizeof(texBuf) - 1);
                ImGui::SetNextItemWidth(std::max(100.0f, ImGui::GetContentRegionAvail().x - 135.0f));
                if (ImGui::InputText("Texture", texBuf, sizeof(texBuf), ImGuiInputTextFlags_EnterReturnsTrue) ||
                    ImGui::IsItemDeactivatedAfterEdit()) {
                    const std::string tp = texBuf;
                    if (tp != node.TexturePath) {
                        m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.TexturePath = tp; }, "Set TexturePath");
                        OnSessionChanged(true);
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("Pick##PickImageBtn")) {
                    ImGui::OpenPopup("##ImageAssetPickerPopup");
                }
                if (ImGui::BeginPopup("##ImageAssetPickerPopup")) {
                    if (ImGui::Selectable("rt://minimap")) {
                        m_Session.SetNodeProperty(node.UID, [](UINodeDef& d) { d.TexturePath = "rt://minimap"; }, "Select RuntimeTarget");
                        OnSessionChanged(true);
                        ImGui::CloseCurrentPopup();
                    }
                    if (ImGui::Selectable("rt://rearview")) {
                        m_Session.SetNodeProperty(node.UID, [](UINodeDef& d) { d.TexturePath = "rt://rearview"; }, "Select RuntimeTarget");
                        OnSessionChanged(true);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::Separator();
                    for (const auto& img : DiscoverAssetFiles(ImageExtensions())) {
                        if (ImGui::Selectable(img.c_str())) {
                            m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.TexturePath = img; }, "Pick Image Asset");
                            OnSessionChanged(true);
                            ImGui::CloseCurrentPopup();
                        }
                    }
                    ImGui::EndPopup();
                }

                glm::vec4 tint = node.TintColor;
                const bool chTint = ImGui::ColorEdit4("Tint Color", &tint.x);
                ApplySessionDrag<glm::vec4>(m_Session, node.UID, "Edit TintColor", chTint, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.TintColor = tint; });
                if (chTint) OnSessionChanged(true);

                bool iopt = node.ImageOptional;
                if (ImGui::Checkbox("Optional Texture", &iopt)) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.ImageOptional = iopt; }, "Toggle Image Optional");
                    OnSessionChanged(true);
                }
            } else if (node.Type == UINodeType::Button && ImGui::CollapsingHeader("Button Properties", ImGuiTreeNodeFlags_DefaultOpen)) {
                char actBuf[256] = { 0 };
                std::strncpy(actBuf, node.OnClickAction.c_str(), sizeof(actBuf) - 1);
                if (ImGui::InputText("onClick", actBuf, sizeof(actBuf), ImGuiInputTextFlags_EnterReturnsTrue) ||
                    ImGui::IsItemDeactivatedAfterEdit()) {
                    const std::string act = actBuf;
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.OnClickAction = act; }, "Edit OnClickAction");
                    OnSessionChanged(true);
                }
                auto editNav = [&](const char* lbl, const std::string& cur, auto setter) {
                    char nb[256] = { 0 };
                    std::strncpy(nb, cur.c_str(), sizeof(nb) - 1);
                    if (ImGui::InputText(lbl, nb, sizeof(nb), ImGuiInputTextFlags_EnterReturnsTrue) ||
                        ImGui::IsItemDeactivatedAfterEdit()) {
                        const std::string s = nb;
                        if (s != cur) {
                            m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { setter(d, s); }, "Edit Button Nav");
                            OnSessionChanged(true);
                        }
                    }
                };
                editNav("navUp", node.NavUp, [](UINodeDef& d, const std::string& v) { d.NavUp = v; });
                editNav("navDown", node.NavDown, [](UINodeDef& d, const std::string& v) { d.NavDown = v; });
                editNav("navLeft", node.NavLeft, [](UINodeDef& d, const std::string& v) { d.NavLeft = v; });
                editNav("navRight", node.NavRight, [](UINodeDef& d, const std::string& v) { d.NavRight = v; });

                auto editBtnColor = [&](const char* lbl, glm::vec4 val, auto setter, const char* txLbl) {
                    const bool ch = ImGui::ColorEdit4(lbl, &val.x);
                    ApplySessionDrag<glm::vec4>(m_Session, node.UID, txLbl, ch, ImGui::IsItemActivated(),
                                                ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { setter(d, val); });
                    if (ch) OnSessionChanged(true);
                };
                editBtnColor("Normal Color", node.NormalColor, [](UINodeDef& d, const glm::vec4& v) { d.NormalColor = v; }, "Edit NormalColor");
                editBtnColor("Hover Color", node.HoverColor, [](UINodeDef& d, const glm::vec4& v) { d.HoverColor = v; }, "Edit HoverColor");
                editBtnColor("Pressed Color", node.PressedColor, [](UINodeDef& d, const glm::vec4& v) { d.PressedColor = v; }, "Edit PressedColor");
                editBtnColor("Disabled Color", node.DisabledColor, [](UINodeDef& d, const glm::vec4& v) { d.DisabledColor = v; }, "Edit DisabledColor");

                float cr = node.Style.CornerRadius;
                const bool chCr = ImGui::DragFloat("Corner Radius", &cr, 0.5f, 0.0f, 100.0f);
                ApplySessionDrag<float>(m_Session, node.UID, "Edit Button CornerRadius", chCr, ImGui::IsItemActivated(),
                                        ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.Style.CornerRadius = cr; });
                if (chCr) OnSessionChanged(true);

                float bw = node.Style.BorderWidth;
                const bool chBw = ImGui::DragFloat("Border Width", &bw, 0.2f, 0.0f, 32.0f);
                ApplySessionDrag<float>(m_Session, node.UID, "Edit Button BorderWidth", chBw, ImGui::IsItemActivated(),
                                        ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.Style.BorderWidth = bw; });
                if (chBw) OnSessionChanged(true);

                glm::vec4 bc = node.Style.BorderColor;
                const bool chBc = ImGui::ColorEdit4("Border Color", &bc.x);
                ApplySessionDrag<glm::vec4>(m_Session, node.UID, "Edit Button BorderColor", chBc, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.Style.BorderColor = bc; });
                if (chBc) OnSessionChanged(true);
            } else if (node.Type == UINodeType::ProgressBar && ImGui::CollapsingHeader("ProgressBar", ImGuiTreeNodeFlags_DefaultOpen)) {
                float pv = node.ProgressValue;
                const bool chPv = ImGui::SliderFloat("Value", &pv, 0.0f, 1.0f);
                ApplySessionDrag<float>(m_Session, node.UID, "Edit ProgressValue", chPv, ImGui::IsItemActivated(),
                                        ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.ProgressValue = pv; });
                if (chPv) OnSessionChanged(true);

                glm::vec4 fc = node.FillColor;
                const bool chFc = ImGui::ColorEdit4("Fill Color", &fc.x);
                ApplySessionDrag<glm::vec4>(m_Session, node.UID, "Edit FillColor", chFc, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.FillColor = fc; });
                if (chFc) OnSessionChanged(true);

                glm::vec4 bc = node.BackgroundColor;
                const bool chBc = ImGui::ColorEdit4("Back Color", &bc.x);
                ApplySessionDrag<glm::vec4>(m_Session, node.UID, "Edit BackColor", chBc, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.BackgroundColor = bc; });
                if (chBc) OnSessionChanged(true);

                float cr = node.CornerRadius;
                const bool chCr = ImGui::DragFloat("Corner Radius", &cr, 0.5f, 0.0f, 100.0f);
                ApplySessionDrag<float>(m_Session, node.UID, "Edit CornerRadius", chCr, ImGui::IsItemActivated(),
                                        ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.CornerRadius = cr; });
                if (chCr) OnSessionChanged(true);
            } else if (node.Type == UINodeType::RadialGauge && ImGui::CollapsingHeader("RadialGauge", ImGuiTreeNodeFlags_DefaultOpen)) {
                float gv = node.GaugeValue;
                const bool chGv = ImGui::SliderFloat("Value", &gv, 0.0f, 1.0f);
                ApplySessionDrag<float>(m_Session, node.UID, "Edit GaugeValue", chGv, ImGui::IsItemActivated(),
                                        ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.GaugeValue = gv; });
                if (chGv) OnSessionChanged(true);

                float sa = node.StartAngle;
                const bool chSa = ImGui::DragFloat("Start Angle", &sa, 1.0f, -360.0f, 360.0f);
                ApplySessionDrag<float>(m_Session, node.UID, "Edit StartAngle", chSa, ImGui::IsItemActivated(),
                                        ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.StartAngle = sa; });
                if (chSa) OnSessionChanged(true);

                float ea = node.EndAngle;
                const bool chEa = ImGui::DragFloat("End Angle", &ea, 1.0f, -360.0f, 360.0f);
                ApplySessionDrag<float>(m_Session, node.UID, "Edit EndAngle", chEa, ImGui::IsItemActivated(),
                                        ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.EndAngle = ea; });
                if (chEa) OnSessionChanged(true);

                float th = node.Thickness;
                const bool chTh = ImGui::DragFloat("Thickness", &th, 0.5f, 1.0f, 128.0f);
                ApplySessionDrag<float>(m_Session, node.UID, "Edit Thickness", chTh, ImGui::IsItemActivated(),
                                        ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.Thickness = th; });
                if (chTh) OnSessionChanged(true);

                bool ticks = node.ShowTicks;
                if (ImGui::Checkbox("Show Ticks", &ticks)) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.ShowTicks = ticks; }, "Toggle ShowTicks");
                    OnSessionChanged(true);
                }
                int tcnt = node.TickCount;
                if (ImGui::DragInt("Tick Count", &tcnt, 1.0f, 2, 64)) {
                    m_Session.SetNodeProperty(node.UID, [&](UINodeDef& d) { d.TickCount = tcnt; }, "Set TickCount");
                    OnSessionChanged(true);
                }

                glm::vec4 gc = node.GaugeColor;
                const bool chGc = ImGui::ColorEdit4("Gauge Color", &gc.x);
                ApplySessionDrag<glm::vec4>(m_Session, node.UID, "Edit GaugeColor", chGc, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.GaugeColor = gc; });
                if (chGc) OnSessionChanged(true);

                glm::vec4 tc = node.TrackColor;
                const bool chTc = ImGui::ColorEdit4("Track Color", &tc.x);
                ApplySessionDrag<glm::vec4>(m_Session, node.UID, "Edit TrackColor", chTc, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.TrackColor = tc; });
                if (chTc) OnSessionChanged(true);

                float tv = node.ThresholdValue;
                const bool chTv = ImGui::SliderFloat("Threshold Value", &tv, 0.0f, 1.0f);
                ApplySessionDrag<float>(m_Session, node.UID, "Edit ThresholdValue", chTv, ImGui::IsItemActivated(),
                                        ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.ThresholdValue = tv; });
                if (chTv) OnSessionChanged(true);

                glm::vec4 thc = node.ThresholdColor;
                const bool chThc = ImGui::ColorEdit4("Threshold Color", &thc.x);
                ApplySessionDrag<glm::vec4>(m_Session, node.UID, "Edit ThresholdColor", chThc, ImGui::IsItemActivated(),
                                            ImGui::IsItemDeactivatedAfterEdit(), [&](UINodeDef& d) { d.ThresholdColor = thc; });
                if (chThc) OnSessionChanged(true);
            }

            if (node.UID != m_Session.Document().RootUID) {
                DrawInspectorBindings(node);
            }
        }
        ImGui::EndChild();

        ImGui::Spacing();

        ImGui::BeginChild("##StudioMockAndActions", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Borders);
        DrawMockDataAndActionLog();
        ImGui::EndChild();
    }

    void UICanvasDesignerPanel::DrawInspectorBindings(const UINodeDef& node) {
        if (!ImGui::CollapsingHeader("Data Bindings", ImGuiTreeNodeFlags_DefaultOpen)) return;

        for (size_t i = 0; i < m_Session.Document().Bindings.size(); ++i) {
            const auto& b = m_Session.Document().Bindings[i];
            if (b.TargetNodeUID != node.UID) continue;

            ImGui::PushID(static_cast<int>(i));
            const std::string expr = b.Type == UIBindingType::Interpolated
                ? b.TemplateText
                : (b.Type == UIBindingType::Ternary
                    ? std::format("{} ? {} : {}", b.SourceKey, b.TrueValue, b.FalseValue)
                    : b.SourceKey);
            ImGui::TextWrapped("%s <- %s", b.PropertyName.c_str(), expr.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) {
                m_Session.RemoveNodeBinding(node.UID, b.PropertyName);
                OnSessionChanged(true);
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }

        ImGui::InputText("Bind Property", m_BindPropInput, sizeof(m_BindPropInput));
        ImGui::InputText("Bind Key / Tmpl", m_BindKeyInput, sizeof(m_BindKeyInput));
        if (ImGui::SmallButton("Add Direct Binding")) {
            UIBindingDef newBind;
            newBind.TargetNodeUID = node.UID;
            newBind.PropertyName = m_BindPropInput;
            newBind.Type = UIBindingType::Direct;
            std::string k = m_BindKeyInput;
            if (k.size() >= 2 && k.front() == '{' && k.back() == '}') {
                k = k.substr(1, k.size() - 2);
            }
            newBind.SourceKey = k;
            if (!newBind.PropertyName.empty() && !newBind.SourceKey.empty()) {
                m_Session.SetNodeBinding(node.UID, newBind);
                OnSessionChanged(true);
            }
        }
    }

    void UICanvasDesignerPanel::DrawMockDataAndActionLog() {
        if (ImGui::BeginTabBar("##MockAndActionTabs")) {
            if (ImGui::BeginTabItem("Sample Data")) {
                if (m_DetectedKeys.empty()) {
                    ImGui::TextDisabled("No data bindings in current Canvas.");
                } else {
                    for (size_t i = 0; i < m_DetectedKeys.size(); ++i) {
                        const std::string& key = m_DetectedKeys[i];
                        auto it = m_DynamicMockValues.find(key);
                        if (it == m_DynamicMockValues.end()) continue;
                        ImGui::PushID(static_cast<int>(i));
                        bool modified = false;
                        std::visit([&](auto& v) {
                            using T = std::decay_t<decltype(v)>;
                            if constexpr (std::is_same_v<T, bool>) {
                                modified = ImGui::Checkbox(key.c_str(), &v);
                            } else if constexpr (std::is_same_v<T, int32_t>) {
                                modified = ImGui::DragInt(key.c_str(), &v, 1.0f);
                            } else if constexpr (std::is_same_v<T, float>) {
                                modified = ImGui::DragFloat(key.c_str(), &v, 0.02f, -10000.0f, 10000.0f, "%.2f");
                            } else if constexpr (std::is_same_v<T, glm::vec4>) {
                                modified = ImGui::ColorEdit4(key.c_str(), &v.x);
                            } else if constexpr (std::is_same_v<T, std::string>) {
                                char buf[256] = { 0 };
                                std::strncpy(buf, v.c_str(), sizeof(buf) - 1);
                                if (ImGui::InputText(key.c_str(), buf, sizeof(buf))) {
                                    v = buf;
                                    modified = true;
                                }
                            }
                        }, it->second);
                        if (modified) {
                            SyncMockContext();
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Action Log")) {
                if (ImGui::SmallButton("Clear Log")) {
                    m_ActionLog.clear();
                }
                ImGui::Separator();
                if (m_ActionLog.empty()) {
                    ImGui::TextDisabled("Switch to 'Mode: Test UI' and click bound buttons.");
                } else {
                    for (size_t i = m_ActionLog.size(); i-- > 0;) {
                        ImGui::TextUnformatted(m_ActionLog[i].c_str());
                    }
                }
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }
    }

} // namespace Kite
