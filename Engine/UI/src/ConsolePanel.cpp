#include <Axle/ConsolePanel.hpp>
#include <Axle/EditorTheme.hpp>
#include <Axle/EditorIcons.hpp>
#include <Axle/EditorWidgets.hpp>
#include <Axle/UIVectorIcons.hpp>
#include <Axle/ImGuiLayer.hpp>
#include <Axle/Log.hpp>
#include <imgui.h>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <algorithm>
#include <cctype>

namespace Axle {

    EditorConsoleSink::EditorConsoleSink(size_t maxMessages)
        : m_MaxMessages(maxMessages) {
    }

    void EditorConsoleSink::sink_it_(const spdlog::details::log_msg& msg) {
        ConsoleMessage consoleMsg;
        consoleMsg.Level = msg.level;
        consoleMsg.LoggerName = std::string(msg.logger_name.data(), msg.logger_name.size());
        consoleMsg.Message = std::string(msg.payload.data(), msg.payload.size());

        // Format timestamp: HH:MM:SS.mmm
        auto duration = msg.time.time_since_epoch();
        auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(duration).count() % 1000;
        std::time_t timeT = std::chrono::system_clock::to_time_t(msg.time);
        std::tm tmTime{};
#if defined(_WIN32)
        localtime_s(&tmTime, &timeT);
#else
        localtime_r(&timeT, &tmTime);
#endif
        std::ostringstream ss;
        ss << std::setfill('0')
           << std::setw(2) << tmTime.tm_hour << ":"
           << std::setw(2) << tmTime.tm_min << ":"
           << std::setw(2) << tmTime.tm_sec << "."
           << std::setw(3) << millis;
        consoleMsg.Timestamp = ss.str();

        if (m_Messages.size() >= m_MaxMessages) {
            m_Messages.erase(m_Messages.begin(), m_Messages.begin() + (m_MaxMessages / 4));
        }
        m_Messages.push_back(std::move(consoleMsg));
    }

    std::vector<ConsoleMessage> EditorConsoleSink::GetMessages() {
        std::lock_guard<std::mutex> lock(mutex_);
        return m_Messages;
    }

    void EditorConsoleSink::Clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        m_Messages.clear();
    }

    ConsolePanel::ConsolePanel() {
        m_Sink = std::make_shared<EditorConsoleSink>(1000);
        Log::AddSink(m_Sink);
    }

    void ConsolePanel::GetMessageCounts(size_t& outInfos, size_t& outWarnings, size_t& outErrors) const {
        outInfos = outWarnings = outErrors = 0;
        if (!m_Sink) return;
        for (const auto& msg : m_Sink->GetMessages()) {
            if (msg.Level == spdlog::level::warn) ++outWarnings;
            else if (msg.Level == spdlog::level::err || msg.Level == spdlog::level::critical) ++outErrors;
            else ++outInfos;
        }
    }

    static bool CaseInsensitiveFind(const std::string& str, const std::string& query) {
        if (query.empty()) return true;
        auto it = std::search(
            str.begin(), str.end(),
            query.begin(), query.end(),
            [](char c1, char c2) { return std::tolower(c1) == std::tolower(c2); }
        );
        return it != str.end();
    }

    void ConsolePanel::OnImGuiRender(bool* p_open) {
        if (p_open && !*p_open) return;

        ImGui::SetNextWindowSize(ImVec2(680.0f, 280.0f), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Console", nullptr)) {
            ImGui::End();
            return;
        }

        const auto messages = m_Sink->GetMessages();

        // 1. Calculate category counts
        size_t infoCount = 0;
        size_t warnCount = 0;
        size_t errorCount = 0;
        for (const auto& msg : messages) {
            if (msg.Level == spdlog::level::warn) {
                warnCount++;
            } else if (msg.Level == spdlog::level::err || msg.Level == spdlog::level::critical) {
                errorCount++;
            } else {
                infoCount++;
            }
        }

        // Helper lambda for UE5 Slate toggle pills
        auto DrawToggleButton = [](const char* label, bool* state, ImVec2 size = ImVec2(0.0f, 24.0f),
                                   const ImVec4& accent = EditorTheme::AccentBlue) -> bool {
            const bool active = *state;
            ImGui::PushStyleColor(ImGuiCol_Button, active ? EditorTheme::WithAlpha(accent, 0.24f) : EditorTheme::BgElevated);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active ? EditorTheme::WithAlpha(accent, 0.36f) : EditorTheme::BgHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::WithAlpha(accent, 0.50f));
            ImGui::PushStyleColor(ImGuiCol_Border, active ? accent : EditorTheme::BorderSubtle);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            bool clicked = ImGui::Button(label, size);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(4);
            if (clicked) {
                *state = !(*state);
            }
            return clicked;
        };

        // --- 2. UE5 CONSOLE TOOLBAR ---
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
        if (ImGui::Button(AXLE_ICON_CODICON_CLEAR " Clear", ImVec2(64.0f, 24.0f))) {
            m_Sink->Clear();
            m_SelectedMessageIndex = -1;
        }
        ImGui::PopStyleVar();

        ImGui::SameLine(0.0f, 4.0f);
        DrawToggleButton("Collapse", &m_Collapse, ImVec2(66.0f, 24.0f));

        ImGui::SameLine(0.0f, 4.0f);
        DrawToggleButton("Clear on Play", &m_ClearOnPlay, ImVec2(88.0f, 24.0f));

        ImGui::SameLine(0.0f, 4.0f);
        DrawToggleButton("Auto-Scroll", &m_AutoScroll, ImVec2(80.0f, 24.0f));

        ImGui::SameLine(0.0f, 6.0f);
        EditorWidgets::SearchInput("##ConsoleSearch", m_SearchFilter, sizeof(m_SearchFilter), "Search logs...", 175.0f);

        // Dynamic-width severity pills on the right (never clips 4-digit counts)
        const std::string infoLabel = std::string(AXLE_ICON_INFO " ") + std::to_string(infoCount);
        const std::string warnLabel = std::string(AXLE_ICON_WARNING " ") + std::to_string(warnCount);
        const std::string errLabel  = std::string(AXLE_ICON_ERROR " ") + std::to_string(errorCount);
        const float infoW = std::max(54.0f, ImGui::CalcTextSize(infoLabel.c_str()).x + 16.0f);
        const float warnW = std::max(54.0f, ImGui::CalcTextSize(warnLabel.c_str()).x + 16.0f);
        const float errW  = std::max(54.0f, ImGui::CalcTextSize(errLabel.c_str()).x + 16.0f);
        const float rightClusterWidth = infoW + warnW + errW + 18.0f;

        float rightTargetX = ImGui::GetWindowWidth() - rightClusterWidth;
        if (ImGui::GetCursorPosX() + 6.0f < rightTargetX) {
            ImGui::SameLine(rightTargetX);
        } else {
            ImGui::SameLine(0.0f, 8.0f);
        }

        bool infoState = m_ShowInfo;
        if (DrawToggleButton(infoLabel.c_str(), &infoState, ImVec2(infoW, 24.0f), EditorTheme::InfoBlue)) {
            m_ShowInfo = infoState;
            m_ShowTrace = infoState;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("Toggle Information Logs (%zu)", infoCount);

        ImGui::SameLine(0.0f, 4.0f);
        DrawToggleButton(warnLabel.c_str(), &m_ShowWarn, ImVec2(warnW, 24.0f), EditorTheme::WarningAmber);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("Toggle Warning Logs (%zu)", warnCount);

        ImGui::SameLine(0.0f, 4.0f);
        DrawToggleButton(errLabel.c_str(), &m_ShowError, ImVec2(errW, 24.0f), EditorTheme::ErrorRed);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("Toggle Error Logs (%zu)", errorCount);

        ImGui::Separator();

        // --- 3. PREPARE DISPLAY LIST (Handle Collapse & Filters) ---
        struct DisplayEntry {
            size_t OriginalIndex;
            std::string Timestamp;
            std::string LoggerName;
            std::string Message;
            spdlog::level::level_enum Level;
            int Count;
        };

        std::vector<DisplayEntry> displayEntries;
        displayEntries.reserve(messages.size());

        for (size_t i = 0; i < messages.size(); ++i) {
            const auto& msg = messages[i];

            // Filter check
            if ((msg.Level == spdlog::level::trace || msg.Level == spdlog::level::info) && !m_ShowInfo) continue;
            if (msg.Level == spdlog::level::warn && !m_ShowWarn) continue;
            if ((msg.Level == spdlog::level::err || msg.Level == spdlog::level::critical) && !m_ShowError) continue;

            if (m_SearchFilter[0] != '\0' && !CaseInsensitiveFind(msg.Message, m_SearchFilter)) {
                continue;
            }

            if (m_Collapse && !displayEntries.empty()) {
                auto& last = displayEntries.back();
                if (last.Level == msg.Level && last.Message == msg.Message) {
                    last.Count++;
                    last.Timestamp = msg.Timestamp; // latest timestamp
                    continue;
                }
            }

            displayEntries.push_back({ i, msg.Timestamp, msg.LoggerName, msg.Message, msg.Level, 1 });
        }

        // --- 4. MESSAGE LIST & DETAIL SPLIT PANE ---
        float totalHeight = ImGui::GetContentRegionAvail().y;
        bool hasSelection = (m_SelectedMessageIndex >= 0 && m_SelectedMessageIndex < (int)messages.size());
        float detailPaneHeight = hasSelection ? 92.0f : 0.0f;
        float listHeight = totalHeight - detailPaneHeight;
        if (listHeight < 50.0f) listHeight = 50.0f;

        ImGui::BeginChild("LogScrollingRegion", ImVec2(0.0f, listHeight), false);

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 2.0f));

        for (size_t i = 0; i < displayEntries.size(); ++i) {
            const auto& entry = displayEntries[i];
            bool isSelected = (m_SelectedMessageIndex == (int)entry.OriginalIndex);

            // Alternating Slate Obsidian row surface
            ImVec4 rowBg = (i % 2 == 0) ? EditorTheme::WithAlpha(EditorTheme::BgPanel, 0.70f)
                                        : EditorTheme::WithAlpha(EditorTheme::BgElevated, 0.45f);
            if (isSelected) {
                rowBg = EditorTheme::WithAlpha(EditorTheme::AccentBlue, 0.28f);
            }

            ImGui::PushStyleColor(ImGuiCol_Header, rowBg);
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, EditorTheme::WithAlpha(EditorTheme::BgHover, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, EditorTheme::WithAlpha(EditorTheme::AccentBlue, 0.42f));

            ImVec4 levelCol = EditorTheme::TextPrimary;
            int severity = 0; // Info
            switch (entry.Level) {
                case spdlog::level::trace:
                    levelCol = EditorTheme::TextMuted;
                    severity = 0;
                    break;
                case spdlog::level::info:
                    levelCol = EditorTheme::TextPrimary;
                    severity = 0;
                    break;
                case spdlog::level::warn:
                    levelCol = EditorTheme::WarningAmber;
                    severity = 1;
                    break;
                case spdlog::level::err:
                case spdlog::level::critical:
                    levelCol = EditorTheme::ErrorRed;
                    severity = 2;
                    break;
                default:
                    break;
            }

            // Render selectable row
            std::string selectableID = "##LogEntry_" + std::to_string(i);
            const ImVec2 rowMin = ImGui::GetCursorScreenPos();
            ImGuiSelectableFlags flags = ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap;
            if (ImGui::Selectable(selectableID.c_str(), isSelected, flags, ImVec2(0.0f, 21.0f))) {
                m_SelectedMessageIndex = (int)entry.OriginalIndex;
            }

            UIIcons::DrawLogSeverityIcon(ImGui::GetWindowDrawList(), ImVec2(rowMin.x + 6.0f, rowMin.y + 3.5f), 14.0f, severity);

            ImGui::SameLine(26.0f);
            ImFont* codeFont = ImGuiLayer::GetCodeFont();
            if (codeFont) ImGui::PushFont(codeFont);
            ImGui::TextColored(EditorTheme::TextMuted, "[%s]", entry.Timestamp.c_str());
            if (codeFont) ImGui::PopFont();
            ImGui::SameLine(0.0f, 8.0f);

            // Truncate first line of message for concise list display
            std::string singleLine = entry.Message;
            auto newlinePos = singleLine.find('\n');
            if (newlinePos != std::string::npos) {
                singleLine = singleLine.substr(0, newlinePos) + "...";
            }
            ImGui::TextColored(levelCol, "%s", singleLine.c_str());

            // Right side count badge if collapsed
            if (entry.Count > 1) {
                std::string countStr = std::to_string(entry.Count);
                float countW = ImGui::CalcTextSize(countStr.c_str()).x + 16.0f;
                ImGui::SameLine(ImGui::GetWindowWidth() - countW - 20.0f);
                EditorWidgets::CategoryBadge(countStr.c_str(), EditorTheme::AccentBlue, false);
            }

            ImGui::PopStyleColor(3);
        }

        ImGui::PopStyleVar();

        if (m_AutoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
            ImGui::SetScrollHereY(1.0f);
        }

        ImGui::EndChild();

        // --- 5. BOTTOM DETAIL PANE (Selected Message Stack/Payload) ---
        if (hasSelection) {
            ImGui::Separator();
            const auto& selMsg = messages[m_SelectedMessageIndex];

            ImGui::BeginChild("LogDetailRegion", ImVec2(0.0f, detailPaneHeight - 6.0f), false);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.50f, 0.50f, 0.50f, 1.0f));
            ImGui::Text("Timestamp: %s | Logger: %s", selMsg.Timestamp.c_str(), selMsg.LoggerName.c_str());
            ImGui::PopStyleColor();

            ImGui::SameLine(ImGui::GetWindowWidth() - 30.0f);
            if (ImGui::SmallButton(AXLE_ICON_CLOSE "##CloseDetail")) {
                m_SelectedMessageIndex = -1;
            }

            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.92f, 0.92f, 0.92f, 1.0f));
            ImGui::TextWrapped("%s", selMsg.Message.c_str());
            ImGui::PopStyleColor();

            ImGui::EndChild();
        }

        ImGui::End();
    }

}
