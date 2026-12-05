#include <Kite/ConsolePanel.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorIconAtlas.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/UIVectorIcons.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/Log.hpp>
#include <imgui.h>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <algorithm>
#include <cctype>

namespace Kite {

    ConsolePanel::ConsolePanel() {
        m_SinkHandle = Log::AddCallbackSink([this](LogLevel level, std::string_view loggerName, std::string_view message) {
            AppendMessage(level, loggerName, message);
        });
    }

    ConsolePanel::~ConsolePanel() {
        if (m_SinkHandle != 0) {
            Log::RemoveCallbackSink(m_SinkHandle);
            m_SinkHandle = 0;
        }
    }

    void ConsolePanel::Clear() {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Messages.clear();
        m_SelectedMessageIndex = -1;
    }

    void ConsolePanel::AppendMessage(LogLevel level, std::string_view loggerName, std::string_view message) {
        ConsoleMessage consoleMsg;
        consoleMsg.Level = level;
        consoleMsg.LoggerName.assign(loggerName.data(), loggerName.size());
        consoleMsg.Message.assign(message.data(), message.size());

        const auto now = std::chrono::system_clock::now();
        const auto duration = now.time_since_epoch();
        const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(duration).count() % 1000;
        const std::time_t timeT = std::chrono::system_clock::to_time_t(now);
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

        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Messages.size() >= m_MaxMessages) {
            m_Messages.erase(m_Messages.begin(), m_Messages.begin() + (m_MaxMessages / 4));
        }
        m_Messages.push_back(std::move(consoleMsg));
    }

    std::vector<ConsoleMessage> ConsolePanel::SnapshotMessages() const {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Messages;
    }

    void ConsolePanel::GetMessageCounts(size_t& outInfos, size_t& outWarnings, size_t& outErrors) const {
        outInfos = outWarnings = outErrors = 0;
        for (const auto& msg : SnapshotMessages()) {
            if (msg.Level == LogLevel::Warn) ++outWarnings;
            else if (msg.Level == LogLevel::Error || msg.Level == LogLevel::Critical) ++outErrors;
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

        const auto messages = SnapshotMessages();

        // 1. Calculate category counts
        size_t infoCount = 0;
        size_t warnCount = 0;
        size_t errorCount = 0;
        for (const auto& msg : messages) {
            if (msg.Level == LogLevel::Warn) {
                warnCount++;
            } else if (msg.Level == LogLevel::Error || msg.Level == LogLevel::Critical) {
                errorCount++;
            } else {
                infoCount++;
            }
        }

        // Calm matte toggle pills & severity filter pills
        auto DrawToggleButton = [](const char* label, bool* state, ImVec2 size = ImVec2(0.0f, 24.0f)) -> bool {
            const bool active = *state;
            ImGui::PushStyleColor(ImGuiCol_Button, active ? EditorTheme::AccentPrimaryDim : EditorTheme::BgElevated);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active ? EditorTheme::WithAlpha(EditorTheme::AccentPrimary, 0.24f) : EditorTheme::BgHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::AccentPrimarySoft);
            ImGui::PushStyleColor(ImGuiCol_Border, active ? EditorTheme::WithAlpha(EditorTheme::AccentPrimary, 0.55f) : EditorTheme::BorderSubtle);
            ImGui::PushStyleColor(ImGuiCol_Text, active ? EditorTheme::TextPrimary : EditorTheme::TextSecondary);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            bool clicked = ImGui::Button(label, size);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(5);
            if (clicked) {
                *state = !(*state);
            }
            return clicked;
        };

        auto DrawSeverityPill = [](const char* id, EditorIconId iconId, size_t count, bool* state,
                                   const ImVec4& iconAccent, float width) -> bool {
            const bool active = *state;
            const ImVec2 pMin = ImGui::GetCursorScreenPos();
            const ImVec2 pMax(pMin.x + width, pMin.y + 24.0f);
            const bool clicked = ImGui::InvisibleButton(id, ImVec2(width, 24.0f));
            const bool hovered = ImGui::IsItemHovered();
            const bool held = ImGui::IsItemActive();
            if (clicked) *state = !active;

            const ImVec4 bg = active
                ? EditorTheme::WithAlpha(iconAccent, held ? 0.26f : (hovered ? 0.22f : 0.16f))
                : (hovered ? EditorTheme::BgHover : EditorTheme::BgElevated);
            const ImVec4 border = active ? EditorTheme::WithAlpha(iconAccent, 0.48f) : EditorTheme::BorderSubtle;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            EditorWidgets::DrawElevatedSurface(dl, pMin, pMax, bg, 4.0f, false, true, &border);

            const std::string countStr = std::to_string(count);
            const float iconSz = 13.0f;
            const ImVec2 txtSz = ImGui::CalcTextSize(countStr.c_str());
            const float totalW = iconSz + 5.0f + txtSz.x;
            const float startX = pMin.x + (std::max)(6.0f, (width - totalW) * 0.5f);
            const float midY = (pMin.y + pMax.y) * 0.5f;

            const ImVec4 finalIconCol = active ? iconAccent : EditorTheme::WithAlpha(iconAccent, 0.45f);
            const ImVec4 finalTxtCol = active ? EditorTheme::TextPrimary : EditorTheme::TextMuted;
            EditorIconAtlas::Get().Draw(dl, ImVec2(startX, midY - iconSz * 0.5f), iconSz, iconId, EditorTheme::ToU32(finalIconCol));
            dl->AddText(ImVec2(startX + iconSz + 5.0f, midY - txtSz.y * 0.5f), EditorTheme::ToU32(finalTxtCol), countStr.c_str());
            return clicked;
        };

        // --- 2. CONSOLE TOOLBAR ---
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::BgElevated);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::BgActive);
        if (ImGui::Button(KITE_ICON_CODICON_CLEAR " Clear", ImVec2(64.0f, 24.0f))) {
            Clear();
        }
        ImGui::PopStyleColor(3);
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
        const std::string infoCountStr = std::to_string(infoCount);
        const std::string warnCountStr = std::to_string(warnCount);
        const std::string errCountStr  = std::to_string(errorCount);
        const float infoW = std::max(52.0f, ImGui::CalcTextSize(infoCountStr.c_str()).x + 30.0f);
        const float warnW = std::max(52.0f, ImGui::CalcTextSize(warnCountStr.c_str()).x + 30.0f);
        const float errW  = std::max(52.0f, ImGui::CalcTextSize(errCountStr.c_str()).x + 30.0f);
        const float rightClusterWidth = infoW + warnW + errW + 18.0f;

        float rightTargetX = ImGui::GetWindowWidth() - rightClusterWidth;
        if (ImGui::GetCursorPosX() + 6.0f < rightTargetX) {
            ImGui::SameLine(rightTargetX);
        } else {
            ImGui::SameLine(0.0f, 8.0f);
        }

        bool infoState = m_ShowInfo;
        if (DrawSeverityPill("##ConsoleFilterInfo", EditorIconId::Info, infoCount, &infoState, EditorTheme::InfoBlue, infoW)) {
            m_ShowInfo = infoState;
            m_ShowTrace = infoState;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("Toggle Information Logs (%zu)", infoCount);

        ImGui::SameLine(0.0f, 4.0f);
        DrawSeverityPill("##ConsoleFilterWarn", EditorIconId::Warning, warnCount, &m_ShowWarn, EditorTheme::WarningAmber, warnW);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("Toggle Warning Logs (%zu)", warnCount);

        ImGui::SameLine(0.0f, 4.0f);
        DrawSeverityPill("##ConsoleFilterErr", EditorIconId::Error, errorCount, &m_ShowError, EditorTheme::ErrorRed, errW);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("Toggle Error Logs (%zu)", errorCount);

        ImGui::Separator();

        // --- 3. PREPARE DISPLAY LIST (Handle Collapse & Filters) ---
        struct DisplayEntry {
            size_t OriginalIndex;
            std::string Timestamp;
            std::string LoggerName;
            std::string Message;
            LogLevel Level;
            int Count;
        };

        std::vector<DisplayEntry> displayEntries;
        displayEntries.reserve(messages.size());

        for (size_t i = 0; i < messages.size(); ++i) {
            const auto& msg = messages[i];

            // Filter check
            if ((msg.Level == LogLevel::Trace || msg.Level == LogLevel::Info) && !m_ShowInfo) continue;
            if (msg.Level == LogLevel::Warn && !m_ShowWarn) continue;
            if ((msg.Level == LogLevel::Error || msg.Level == LogLevel::Critical) && !m_ShowError) continue;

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

            // Alternating Matte Graphite row surface
            ImVec4 rowBg = (i % 2 == 0) ? EditorTheme::WithAlpha(EditorTheme::BgPanel, 0.70f)
                                        : EditorTheme::WithAlpha(EditorTheme::BgElevated, 0.45f);
            if (isSelected) {
                rowBg = EditorTheme::AccentPrimarySoft;
            }

            ImGui::PushStyleColor(ImGuiCol_Header, rowBg);
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, EditorTheme::WithAlpha(EditorTheme::BgHover, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, EditorTheme::WithAlpha(EditorTheme::AccentPrimary, 0.35f));

            ImVec4 levelCol = EditorTheme::TextPrimary;
            EditorIconId severityIcon = EditorIconId::Info;
            ImVec4 severityTint = EditorTheme::IconMuted;
            switch (entry.Level) {
                case LogLevel::Trace:
                    levelCol = EditorTheme::TextMuted;
                    severityIcon = EditorIconId::Info;
                    severityTint = EditorTheme::TextMuted;
                    break;
                case LogLevel::Info:
                    levelCol = EditorTheme::TextPrimary;
                    severityIcon = EditorIconId::Info;
                    severityTint = EditorTheme::InfoBlue;
                    break;
                case LogLevel::Warn:
                    levelCol = EditorTheme::WarningAmber;
                    severityIcon = EditorIconId::Warning;
                    severityTint = EditorTheme::WarningAmber;
                    break;
                case LogLevel::Error:
                case LogLevel::Critical:
                    levelCol = EditorTheme::ErrorRed;
                    severityIcon = EditorIconId::Error;
                    severityTint = EditorTheme::ErrorRed;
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

            EditorIconAtlas::Get().Draw(ImGui::GetWindowDrawList(), ImVec2(rowMin.x + 6.0f, rowMin.y + 3.5f),
                                        14.0f, severityIcon, EditorTheme::ToU32(severityTint));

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
                EditorWidgets::CategoryBadge(countStr.c_str(), EditorTheme::AccentPrimary, false);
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
            if (ImGui::SmallButton(KITE_ICON_CLOSE "##CloseDetail")) {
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
