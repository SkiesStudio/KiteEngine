#include <Axle/UICanvasDesignerPanel.hpp>
#include <Axle/EditorTheme.hpp>
#include <Axle/EditorIcons.hpp>
#include <Axle/EditorWidgets.hpp>
#include <Axle/ImGuiLayer.hpp>
#include <Axle/RHIViewportDescriptor.hpp>
#include <Axle/Framebuffer.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/Window.hpp>
#include <Axle/UI/UIParser.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/Path.hpp>
#include <Axle/PlatformUtils.hpp>
#include <imgui.h>
#include <glm/gtc/type_ptr.hpp>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace Axle {

    UICanvasDesignerPanel::UICanvasDesignerPanel() {
        m_Document = std::make_shared<UIDocument>();
        m_Canvas.Init();
        RefreshDetectedBindings();
        SyncMockContext();
    }

    UICanvasDesignerPanel::~UICanvasDesignerPanel() {
        ShutdownPreview();
    }

    void UICanvasDesignerPanel::SetImGuiLayer(ImGuiLayer* layer) {
        if (m_ImGuiLayer == layer) return;
        if (!layer && m_RHIPreview) {
            m_RHIPreview->Shutdown();
            m_RHIPreview.reset();
        }
        m_ImGuiLayer = layer;
    }

    void UICanvasDesignerPanel::ShutdownPreview() {
        m_Canvas.Shutdown();
        if (m_RHIPreview) {
            m_RHIPreview->Shutdown();
            m_RHIPreview.reset();
        }
        m_GLPreviewFBO.reset();
        m_ImGuiLayer = nullptr;
    }

    void UICanvasDesignerPanel::RefreshDetectedBindings() {
        m_DetectedKeys.clear();
        if (!m_Document) {
            m_DynamicMockValues.clear();
            SyncMockContext();
            return;
        }

        std::unordered_set<std::string> activeKeys;
        for (const auto& binding : m_Document->GetBindings()) {
            if (binding.SourceKey.empty()) continue;
            if (!activeKeys.insert(binding.SourceKey).second) continue;
            m_DetectedKeys.push_back(binding.SourceKey);

            if (!m_DynamicMockValues.contains(binding.SourceKey)) {
                if (binding.Type == UIBindingType::Ternary || binding.PropertyName == "visible") {
                    m_DynamicMockValues[binding.SourceKey] = false;
                } else if (binding.PropertyName == "value") {
                    m_DynamicMockValues[binding.SourceKey] = 0.5f;
                } else if (binding.PropertyName == "color" || binding.PropertyName == "fillColor" ||
                           binding.PropertyName == "backgroundColor" || binding.PropertyName == "tintColor") {
                    m_DynamicMockValues[binding.SourceKey] = glm::vec4(0.22f, 0.74f, 0.97f, 1.0f);
                } else if (binding.SourceKey.ends_with(".FPS") || binding.SourceKey.ends_with("FPS") ||
                           binding.SourceKey.ends_with("Count")) {
                    m_DynamicMockValues[binding.SourceKey] = int32_t(60);
                } else {
                    m_DynamicMockValues[binding.SourceKey] = std::string("Sample");
                }
            }
        }

        for (auto it = m_DynamicMockValues.begin(); it != m_DynamicMockValues.end();) {
            if (!activeKeys.contains(it->first)) {
                it = m_DynamicMockValues.erase(it);
            } else {
                ++it;
            }
        }
        SyncMockContext();
    }

    void UICanvasDesignerPanel::SyncMockContext() {
        m_MockContext.Clear();
        for (const auto& [key, value] : m_DynamicMockValues) {
            std::visit([&](const auto& arg) {
                m_MockContext.Set(key, arg);
            }, value);
        }
    }

    bool UICanvasDesignerPanel::SetSourceForTesting(const std::string& source) {
        if (source.size() >= sizeof(m_TextEditBuffer)) return false;
        m_TextBuffer = source;
        std::strncpy(m_TextEditBuffer, source.c_str(), sizeof(m_TextEditBuffer) - 1);
        m_TextEditBuffer[sizeof(m_TextEditBuffer) - 1] = '\0';
        RecompileFromBuffer();
        return !m_HasParseError;
    }

    void UICanvasDesignerPanel::OpenDocument(const std::filesystem::path& path) {
        const auto previous = m_FilePath;
        m_FilePath = path;
        m_IsOpen = true;
        if (!ReloadDocument()) m_FilePath = previous;
    }

    bool UICanvasDesignerPanel::ReloadDocument() {
        try {
        if (m_FilePath.empty()) return false;

        std::filesystem::path fullPath = m_FilePath;
        if (!std::filesystem::exists(fullPath)) {
            fullPath = FileSystem::ResolveAssetPath(m_FilePath);
        }

        std::ifstream file(fullPath);
        if (file.is_open()) {
            std::stringstream ss;
            ss << file.rdbuf();
            const auto text = ss.str();
            if (file.bad() || text.size() >= sizeof(m_TextEditBuffer)) { m_StatusMessage = "Document cannot be loaded completely into the source editor."; return false; }
            m_TextBuffer = text;

            std::strncpy(m_TextEditBuffer, m_TextBuffer.c_str(), sizeof(m_TextEditBuffer) - 1);
            m_TextEditBuffer[sizeof(m_TextEditBuffer) - 1] = '\0';

            RecompileFromBuffer();
            m_StatusMessage = "Loaded: " + PathToUtf8(fullPath.filename());
            return true;
        } else {
            m_StatusMessage = "Failed to open: " + PathToUtf8(fullPath);
            m_HasParseError = true;
            m_ErrorMessage = "File could not be opened";
            return false;
        }
        } catch (const std::exception& error) { m_StatusMessage = error.what(); return false; }
    }

    bool UICanvasDesignerPanel::SaveDocument(const std::filesystem::path& path) {
        try {
        std::filesystem::path fullPath = path.empty() ? m_FilePath : path;
        if (fullPath.empty()) {
            const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
            const auto selected = FileDialogs::SaveFile("UI Canvas (*.axleasset)\0*.axleasset\0All Files (*.*)\0*.*\0", root.c_str(), "axleasset");
            if (selected.empty()) return false;
            fullPath = PathFromUtf8(selected);
        }
        if (!std::filesystem::exists(fullPath)) {
            fullPath = FileSystem::ResolveAssetPath(fullPath);
        }

        if (fullPath.has_parent_path() && !std::filesystem::exists(fullPath.parent_path())) {
            std::filesystem::create_directories(fullPath.parent_path());
        }

        std::string error;
        if (FileSystem::WriteIdentifiedTextFile(fullPath, m_TextEditBuffer, &error)) {
            m_FilePath = fullPath;
            m_StatusMessage = "Saved: " + PathToUtf8(fullPath.filename());
            m_TextBuffer = m_TextEditBuffer;
            RecompileFromBuffer();
            return true;
        } else {
            m_StatusMessage = "Failed to save: " + error;
            return false;
        }
        } catch (const std::exception& error) { m_StatusMessage = error.what(); return false; }
    }
    void UICanvasDesignerPanel::DiscardChanges() {
        std::strncpy(m_TextEditBuffer, m_TextBuffer.c_str(), sizeof(m_TextEditBuffer) - 1);
        m_TextEditBuffer[sizeof(m_TextEditBuffer) - 1] = '\0'; RecompileFromBuffer();
    }

    void UICanvasDesignerPanel::RecompileFromBuffer() {
        std::string err;
        auto newDoc = std::make_shared<UIDocument>();
        bool ok = UIParser::ParseSource(m_TextEditBuffer, *newDoc, &err);
        if (ok) {
            m_Document = newDoc;
            m_Document->SetFilePath(PathToUtf8(m_FilePath));
            m_HasParseError = false;
            m_ErrorMessage.clear();
            m_StatusMessage = "Parsed successfully (" + std::to_string(m_Document->GetNodeCount()) + " nodes)";
            RefreshDetectedBindings();
        } else {
            m_HasParseError = true;
            m_ErrorMessage = err;
            m_StatusMessage = "Syntax Error in Canvas .axleasset source";
        }
    }

    void UICanvasDesignerPanel::RenderPreviewTexture(uint32_t width, uint32_t height, void* drawListVoid,
                                                     float minX, float minY, float maxX, float maxY) {
        if (!m_Document || !m_Document->GetRootNode() || width == 0 || height == 0 || !drawListVoid) return;
        auto* drawList = static_cast<ImDrawList*>(drawListVoid);

        const glm::vec2 previewSize(static_cast<float>(width), static_cast<float>(height));
        m_Document->EvaluateBindings(m_MockContext);
        m_Document->UpdateLayout(previewSize);

        m_Canvas.Init();
        m_Canvas.BeginCanvas(previewSize, m_Document->GetComputedDPIScale());
        m_Document->Render(m_Canvas);
        m_Canvas.EndCanvas();

        auto& device = RHI::RHIDevice::Get();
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
        } else if (!device.IsNativeReady() && Window::HasActiveContext()) {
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
        if (p_open && !*p_open) {
            m_IsOpen = false;
            return;
        }

        if (!m_IsOpen) return;

        ImGui::SetNextWindowSize(ImVec2(1060.0f, 680.0f), ImGuiCond_FirstUseEver);
        std::string windowTitle = "UI Canvas Designer: " + (m_FilePath.empty() ? std::string("[No File]") : m_FilePath.filename().string()) + "###UICanvasDesigner";

        if (ImGui::Begin(windowTitle.c_str(), p_open ? p_open : &m_IsOpen, ImGuiWindowFlags_MenuBar)) {

            if (ImGui::BeginMenuBar()) {
                if (ImGui::BeginMenu("File")) {
                    if (ImGui::MenuItem("Save", "Ctrl+S")) {
                        SaveDocument();
                    }
                    if (ImGui::MenuItem("Reload from Disk", "Ctrl+R")) {
                        ReloadDocument();
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Close Designer")) {
                        m_IsOpen = false;
                    }
                    ImGui::EndMenu();
                }
                ImGui::EndMenuBar();
            }

            if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S)) {
                SaveDocument();
            }

            // 1. Top Action Toolbar
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            if (ImGui::Button(AXLE_ICON_SAVE " Save Document (Ctrl+S)", ImVec2(188.0f, 26.0f))) {
                SaveDocument();
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (ImGui::Button(AXLE_ICON_REFRESH " Reload", ImVec2(92.0f, 26.0f))) {
                ReloadDocument();
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (EditorWidgets::AccentButton(AXLE_ICON_ZAP " Recompile Live", EditorTheme::CompileCyan, ImVec2(138.0f, 26.0f))) {
                RecompileFromBuffer();
            }

            ImGui::SameLine(0.0f, 6.0f);
            ImGui::SetNextItemWidth(150.0f);
            const char* presets[] = { "1080p (1920x1080)", "4K (3840x2160)", "720p (1280x720)", "Fit Window" };
            ImGui::Combo("##ResolutionPreset", &m_ResolutionPreset, presets, IM_ARRAYSIZE(presets));

            ImGui::SameLine(0.0f, 8.0f);
            if (m_HasParseError) {
                ImGui::TextColored(EditorTheme::ErrorRed, AXLE_ICON_ERROR " %s", m_ErrorMessage.c_str());
            } else {
                ImGui::TextColored(EditorTheme::PlayGreen, AXLE_ICON_CIRCLE_CHECK " %s", m_StatusMessage.c_str());
            }
            ImGui::PopStyleVar();

            ImGui::Separator();

            // 2. Dual Split Workspace: Left = Live GPU Canvas Preview, Right = Dynamic Binding Inspector + Source Code Editor
            float availW = ImGui::GetContentRegionAvail().x;
            float availH = ImGui::GetContentRegionAvail().y;
            float previewW = std::max(360.0f, availW * 0.58f);
            float editorW = availW - previewW - 12.0f;

            // --- Left: Live Canvas Viewport ---
            ImGui::BeginChild("CanvasPreviewViewport", ImVec2(previewW, availH), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            {
                ImVec2 pMin = ImGui::GetCursorScreenPos();
                ImVec2 pSize = ImGui::GetContentRegionAvail();
                ImDrawList* drawList = ImGui::GetWindowDrawList();

                drawList->AddRectFilled(pMin, ImVec2(pMin.x + pSize.x, pMin.y + pSize.y), IM_COL32(11, 14, 20, 255));
                const float checkSize = 18.0f;
                for (float y = 0; y < pSize.y; y += checkSize) {
                    for (float x = 0; x < pSize.x; x += checkSize) {
                        int ix = static_cast<int>(x / checkSize);
                        int iy = static_cast<int>(y / checkSize);
                        if ((ix + iy) % 2 == 1) {
                            drawList->AddRectFilled(
                                ImVec2(pMin.x + x, pMin.y + y),
                                ImVec2(std::min(pMin.x + x + checkSize, pMin.x + pSize.x), std::min(pMin.y + y + checkSize, pMin.y + pSize.y)),
                                IM_COL32(16, 20, 28, 255)
                            );
                        }
                    }
                }

                glm::vec2 targetRes(1920.0f, 1080.0f);
                if (m_ResolutionPreset == 1) targetRes = glm::vec2(3840.0f, 2160.0f);
                else if (m_ResolutionPreset == 2) targetRes = glm::vec2(1280.0f, 720.0f);

                float aspect = (m_ResolutionPreset == 3) ? (pSize.x / std::max(1.0f, pSize.y)) : (targetRes.x / targetRes.y);
                float fitW = pSize.x;
                float fitH = fitW / aspect;
                if (fitH > pSize.y) {
                    fitH = pSize.y;
                    fitW = fitH * aspect;
                }

                ImVec2 cMin(pMin.x + (pSize.x - fitW) * 0.5f, pMin.y + (pSize.y - fitH) * 0.5f);
                ImVec2 cMax(cMin.x + fitW, cMin.y + fitH);

                drawList->AddRect(cMin, cMax, IM_COL32(56, 189, 248, 120), 2.0f, 0, 1.5f);

                const uint32_t previewPxW = static_cast<uint32_t>(std::max(1.0f, std::floor(fitW)));
                const uint32_t previewPxH = static_cast<uint32_t>(std::max(1.0f, std::floor(fitH)));
                RenderPreviewTexture(previewPxW, previewPxH, drawList, cMin.x, cMin.y, cMax.x, cMax.y);

                char badgeStr[64];
                std::snprintf(badgeStr, sizeof(badgeStr), "GPU Preview: %.0fx%.0f (Scale: %.2fx)", fitW, fitH, fitW / targetRes.x);
                drawList->AddText(ImVec2(cMin.x + 8.0f, cMin.y + 8.0f), IM_COL32(148, 163, 184, 180), badgeStr);
            }
            ImGui::EndChild();

            ImGui::SameLine();

            // --- Right: Auto-Detected Bindings + Source Code Text Editor ---
            ImGui::BeginChild("SourceCodeEditorPanel", ImVec2(editorW, availH), true);
            {
                if (ImGui::CollapsingHeader("Auto-Detected Bindings", ImGuiTreeNodeFlags_DefaultOpen)) {
                    if (m_DetectedKeys.empty()) {
                        ImGui::TextDisabled("No dynamic {Key} bindings found in document.");
                    } else {
                        bool modified = false;
                        for (const auto& key : m_DetectedKeys) {
                            auto it = m_DynamicMockValues.find(key);
                            if (it == m_DynamicMockValues.end()) continue;
                            ImGui::PushID(key.c_str());
                            std::visit([&](auto& arg) {
                                using T = std::decay_t<decltype(arg)>;
                                if constexpr (std::is_same_v<T, bool>) {
                                    if (ImGui::Checkbox(key.c_str(), &arg)) modified = true;
                                } else if constexpr (std::is_same_v<T, float>) {
                                    if (ImGui::SliderFloat(key.c_str(), &arg, 0.0f, 1.0f)) modified = true;
                                } else if constexpr (std::is_same_v<T, int32_t>) {
                                    if (ImGui::DragInt(key.c_str(), &arg, 1.0f)) modified = true;
                                } else if constexpr (std::is_same_v<T, glm::vec4>) {
                                    if (ImGui::ColorEdit4(key.c_str(), glm::value_ptr(arg))) modified = true;
                                } else if constexpr (std::is_same_v<T, std::string>) {
                                    char buf[256];
                                    std::strncpy(buf, arg.c_str(), sizeof(buf) - 1);
                                    buf[sizeof(buf) - 1] = '\0';
                                    if (ImGui::InputText(key.c_str(), buf, sizeof(buf))) {
                                        arg = buf;
                                        modified = true;
                                    }
                                }
                            }, it->second);
                            ImGui::PopID();
                        }
                        if (modified) {
                            SyncMockContext();
                        }
                    }
                    ImGui::Separator();
                }

                ImGui::Text(AXLE_ICON_FILE_CODE " Canvas (.axleasset) Source:");
                ImGui::Separator();

                ImVec2 editSize(ImGui::GetContentRegionAvail().x, std::max(120.0f, ImGui::GetContentRegionAvail().y - 36.0f));
                ImGuiInputTextFlags editFlags = ImGuiInputTextFlags_AllowTabInput;
                ImFont* codeFont = ImGuiLayer::GetCodeFont();
                if (codeFont) ImGui::PushFont(codeFont);
                ImGui::InputTextMultiline("##SourceCode", m_TextEditBuffer, sizeof(m_TextEditBuffer), editSize, editFlags);
                if (codeFont) ImGui::PopFont();

                if (EditorWidgets::AccentButton(AXLE_ICON_ZAP " Recompile & Update Preview",
                        EditorTheme::AccentBlue, ImVec2(ImGui::GetContentRegionAvail().x, 28.0f))) {
                    RecompileFromBuffer();
                }
            }
            ImGui::EndChild();
        }
        ImGui::End();
    }

} // namespace Axle
