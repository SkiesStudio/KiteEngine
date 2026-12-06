#include "EditorPreferences.hpp"

#include <Kite/FileSystem.hpp>
#include <Kite/Window.hpp>
#include <imgui.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace Kite {
    namespace {
        std::filesystem::path PreferencesPath() {
#ifdef _WIN32
            if (const auto* directory = _wgetenv(L"LOCALAPPDATA"); directory && *directory)
                return std::filesystem::path(directory) / "KiteEngine" / "EditorPreferences.ini";
#else
            if (const auto* directory = std::getenv("XDG_CONFIG_HOME"); directory && *directory)
                return std::filesystem::path(directory) / "KiteEngine" / "EditorPreferences.ini";
            if (const auto* directory = std::getenv("HOME"); directory && *directory)
                return std::filesystem::path(directory) / ".config" / "KiteEngine" / "EditorPreferences.ini";
#endif
            return {};
        }
    }

    bool EditorPreferences::LoadVSync() {
        const auto path = PreferencesPath();
        if (path.empty()) return true;

        std::ifstream file(path);
        std::string line;
        while (std::getline(file, line)) {
            if (line == "VSync=false") return false;
            if (line == "VSync=true") return true;
        }
        return true;
    }

    bool EditorPreferences::LoadUseAsyncRenderThread() {
        const auto path = PreferencesPath();
        if (path.empty()) return true;

        std::ifstream file(path);
        std::string line;
        while (std::getline(file, line)) {
            if (line == "UseAsyncRenderThread=false") return false;
            if (line == "UseAsyncRenderThread=true") return true;
        }
        return true;
    }

    void EditorPreferences::Save(const Window& window) {
        std::string content;
        content += window.IsVSync() ? "VSync=true\n" : "VSync=false\n";
        content += m_UseAsyncRenderThread ? "UseAsyncRenderThread=true\n" : "UseAsyncRenderThread=false\n";
        FileSystem::WriteTextFileAtomically(PreferencesPath(), content, &m_SaveError);
    }

    void EditorPreferences::Draw(Window& window) {
        if (!m_Open) return;

        ImGui::SetNextWindowSize(ImVec2(420.0f, 180.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Editor Preferences", &m_Open, ImGuiWindowFlags_NoCollapse)) {
            ImGui::SeparatorText("Performance");
            bool vsync = window.IsVSync();
            if (ImGui::Checkbox("Enable VSync", &vsync)) {
                window.SetVSync(vsync);
                Save(window);
            }
            bool useAsync = m_UseAsyncRenderThread;
            if (ImGui::Checkbox("Use Async Render Thread", &useAsync)) {
                m_UseAsyncRenderThread = useAsync;
                if (m_OnAsyncRenderChanged) {
                    m_OnAsyncRenderChanged(m_UseAsyncRenderThread);
                }
                Save(window);
            }
            if (!m_SaveError.empty())
                ImGui::TextWrapped("Preference changed for this session. Saving failed: %s", m_SaveError.c_str());
        }
        ImGui::End();
    }
}
