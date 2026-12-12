#include <Kite/ProfilerPanel.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorIcons.hpp>
#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite {

    namespace {

        bool ContainsCaseInsensitive(std::string_view text, std::string_view filter) {
            if (filter.empty()) {
                return true;
            }
            const auto it = std::search(
                text.begin(), text.end(),
                filter.begin(), filter.end(),
                [](char a, char b) {
                    return std::tolower(static_cast<unsigned char>(a)) ==
                           std::tolower(static_cast<unsigned char>(b));
                });
            return it != text.end();
        }

        const char* ValidityToLabel(DiagnosticValidity v) {
            switch (v) {
                case DiagnosticValidity::Valid: return "Valid";
                case DiagnosticValidity::Unavailable: return "Unavailable";
                case DiagnosticValidity::Invalid: return "Invalid";
                case DiagnosticValidity::Unknown:
                default: return "Unknown";
            }
        }

        const char* StatusToLabel(DiagnosticStatus s) {
            switch (s) {
                case DiagnosticStatus::Success: return "OK";
                case DiagnosticStatus::Fallback: return "Fallback";
                case DiagnosticStatus::Failed: return "Failed";
                case DiagnosticStatus::NotRun:
                default: return "NotRun";
            }
        }

        ImU32 ColorFromHash(std::string_view label) {
            uint32_t h = 2166136261u;
            for (unsigned char c : label) {
                h = (h ^ c) * 16777619u;
            }
            const float hue = static_cast<float>(h % 360u) / 360.0f;
            float r = 0.0f, g = 0.0f, b = 0.0f;
            ImGui::ColorConvertHSVtoRGB(hue, 0.58f, 0.82f, r, g, b);
            return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 0.92f));
        }

        double BytesToMB(uint64_t bytes) {
            return static_cast<double>(bytes) / (1024.0 * 1024.0);
        }

        double BytesToKB(uint64_t bytes) {
            return static_cast<double>(bytes) / 1024.0;
        }

    } // namespace

    void ProfilerPanel::OnImGuiRender(ProfilerTelemetryData& telemetry, bool* p_open) {
        if (p_open && !*p_open) {
            return;
        }

        ImGui::SetNextWindowPos(ImVec2(24.0f, 48.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(820.0f, 560.0f), ImGuiCond_FirstUseEver);

        if (!ImGui::Begin("Profiler & Diagnostics", p_open)) {
            ImGui::End();
            return;
        }

        const RenderFrameDiagnostics renderDiag = RenderService::Get().GetLastFrameDiagnostics();

        // 1. Header controls bar (Profiler capture + JSON export + live FPS/Frame/GPU strip)
#if KITE_ENABLE_PROFILER
        auto& profiler = ProfilerSession::Get();
        bool enabled = profiler.IsEnabled();
        if (ImGui::Checkbox("Capture", &enabled)) {
            profiler.SetEnabled(enabled);
        }
        ImGui::SameLine();
        bool paused = profiler.IsPaused();
        if (ImGui::Checkbox("Pause", &paused)) {
            profiler.SetPaused(paused);
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear")) {
            profiler.ClearHistory();
            m_SelectedFrameIndex = 0;
            m_LastExportMessage.clear();
        }
        ImGui::SameLine();
        if (ImGui::Button("Export Trace JSON")) {
            const std::filesystem::path outPath = std::filesystem::current_path() / "profiler_trace.json";
            m_LastExportOk = profiler.ExportChromeTraceJson(outPath);
            m_LastExportMessage = m_LastExportOk
                ? ("Exported Chrome Trace: " + outPath.string())
                : "Failed to export Chrome Trace JSON";
        }
        ImGui::SameLine();
        if (ImGui::Button("Export Summary JSON")) {
            const std::filesystem::path outPath = std::filesystem::current_path() / "profiler_summary.json";
            m_LastExportOk = profiler.ExportSummaryJson(outPath);
            m_LastExportMessage = m_LastExportOk
                ? ("Exported Summary JSON: " + outPath.string())
                : "Failed to export Summary JSON";
        }
        const uint64_t totalDropped = profiler.GetTotalDroppedEvents();
        if (totalDropped > 0) {
            ImGui::SameLine();
            ImGui::TextColored(EditorTheme::WarningAmber, "DroppedEvents: %llu",
                               static_cast<unsigned long long>(totalDropped));
        }
        if (!m_LastExportMessage.empty()) {
            ImGui::TextColored(m_LastExportOk ? EditorTheme::PlayGreen : EditorTheme::ErrorRed,
                               "%s", m_LastExportMessage.c_str());
        }
#else
        ImGui::TextDisabled("CPU Ring Profiler compiled out (KITE_ENABLE_PROFILER=0)");
#endif

        const ImVec4 fpsColor = telemetry.FPS >= 55.0f ? EditorTheme::PlayGreen
                              : (telemetry.FPS >= 30.0f ? EditorTheme::PauseAmber
                                                        : EditorTheme::ErrorRed);
        ImGui::TextColored(fpsColor, KITE_ICON_GAUGE " %.1f FPS", telemetry.FPS);
        ImGui::SameLine();
        ImGui::Text("| Frame CPU: %.2f ms", telemetry.DeltaTime * 1000.0f);
        ImGui::SameLine();
        if (renderDiag.GPUValidity == DiagnosticValidity::Valid) {
            ImGui::Text("| GPU: %.2f ms (Frame #%llu)",
                        renderDiag.GPUTimeMilliseconds,
                        static_cast<unsigned long long>(renderDiag.ResolvedGPUFrameIndex));
        } else {
            ImGui::TextDisabled("| GPU: N/A (%s)", ValidityToLabel(renderDiag.GPUValidity));
        }
        ImGui::SameLine();
        ImGui::TextDisabled("| Cam: (%.1f, %.1f, %.1f)",
                            telemetry.CameraPosition.x,
                            telemetry.CameraPosition.y,
                            telemetry.CameraPosition.z);

        // 2. 240-Frame Interactive Timeline Strip
#if KITE_ENABLE_PROFILER
        const std::vector<ProfilerFrameRecord> recentFrames =
            profiler.GetRecentFrames(ProfilerSession::FrameHistoryCapacity);
        if (!recentFrames.empty()) {
            ImGui::Separator();
            if (m_SelectedFrameIndex != 0) {
                ImGui::Text("Timeline (%zu/240 frames) | Pinned Frame #%llu",
                            recentFrames.size(),
                            static_cast<unsigned long long>(m_SelectedFrameIndex));
                ImGui::SameLine();
                if (ImGui::SmallButton("Follow Latest")) {
                    m_SelectedFrameIndex = 0;
                }
            } else {
                ImGui::TextDisabled("Timeline (%zu/240 frames, click bar to pin frame)", recentFrames.size());
            }

            const ImVec2 canvasAvail = ImVec2(std::max(120.0f, ImGui::GetContentRegionAvail().x), 68.0f);
            const ImVec2 canvasPos = ImGui::GetCursorScreenPos();
            ImDrawList* drawList = ImGui::GetWindowDrawList();
            drawList->AddRectFilled(canvasPos,
                                    ImVec2(canvasPos.x + canvasAvail.x, canvasPos.y + canvasAvail.y),
                                    ImGui::ColorConvertFloat4ToU32(EditorTheme::BgInput));
            drawList->AddRect(canvasPos,
                              ImVec2(canvasPos.x + canvasAvail.x, canvasPos.y + canvasAvail.y),
                              ImGui::ColorConvertFloat4ToU32(EditorTheme::BorderSubtle));

            constexpr double kMaxScaleMs = 33.33;
            auto msToY = [&](double ms) -> float {
                const double norm = std::clamp(ms / kMaxScaleMs, 0.0, 1.0);
                return canvasPos.y + canvasAvail.y - static_cast<float>(norm) * (canvasAvail.y - 4.0f) - 2.0f;
            };
            const float y16 = msToY(16.67);
            drawList->AddLine(ImVec2(canvasPos.x, y16), ImVec2(canvasPos.x + canvasAvail.x, y16),
                              IM_COL32(90, 200, 120, 90), 1.0f);

            const float slotW = canvasAvail.x / static_cast<float>(recentFrames.size());
            const float barW = std::max(1.5f, slotW - 1.0f);
            ImGui::InvisibleButton("##TimelineCanvas", canvasAvail);
            const bool canvasHovered = ImGui::IsItemHovered();
            const ImVec2 mousePos = ImGui::GetMousePos();

            for (size_t i = 0; i < recentFrames.size(); ++i) {
                const auto& f = recentFrames[i];
                const float x0 = canvasPos.x + static_cast<float>(i) * slotW;
                const float x1 = x0 + barW;
                const float yTop = msToY(f.TotalCPUMs);
                const float yBot = canvasPos.y + canvasAvail.y - 2.0f;

                const bool selected = (m_SelectedFrameIndex == f.FrameIndex) ||
                                      (m_SelectedFrameIndex == 0 && i + 1 == recentFrames.size());
                ImU32 col = (f.TotalCPUMs > 16.67)
                    ? IM_COL32(230, 170, 60, 220)
                    : IM_COL32(65, 165, 245, 220);
                if (selected) {
                    col = IM_COL32(255, 255, 255, 245);
                }
                drawList->AddRectFilled(ImVec2(x0, yTop), ImVec2(x1, yBot), col);

                if (f.HasGPUTiming && f.GPUTiming.Valid) {
                    const float gpuY = msToY(f.GPUTiming.TotalGPUTimeMs);
                    drawList->AddLine(ImVec2(x0, gpuY), ImVec2(x1, gpuY), IM_COL32(80, 235, 145, 235), 2.0f);
                }

                if (canvasHovered && mousePos.x >= x0 && mousePos.x <= x0 + slotW) {
                    ImGui::SetTooltip("Frame #%llu\nCPU: %.2f ms\nGPU: %s\nScopes: %zu | Dropped: %llu",
                                      static_cast<unsigned long long>(f.FrameIndex),
                                      f.TotalCPUMs,
                                      (f.HasGPUTiming && f.GPUTiming.Valid)
                                          ? (std::to_string(f.GPUTiming.TotalGPUTimeMs) + " ms").c_str()
                                          : "N/A",
                                      f.Scopes.size(),
                                      static_cast<unsigned long long>(f.DroppedEvents));
                    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                        m_SelectedFrameIndex = f.FrameIndex;
                    }
                }
            }
        }
#endif

        ImGui::Separator();

        // 3. 4-Tab Diagnostics Workspace
        if (ImGui::BeginTabBar("ProfilerTabs")) {
            auto tabFlagsFor = [&](ProfilerPanelTab tab) -> ImGuiTabItemFlags {
                return (m_RequestedTab == static_cast<int>(tab)) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
            };

            // -----------------------------------------------------------------
            // TAB 0: CPU FLAMEGRAPH & THREAD SCOPES
            // -----------------------------------------------------------------
            if (ImGui::BeginTabItem(KITE_ICON_CPU " CPU Flamegraph", nullptr, tabFlagsFor(ProfilerPanelTab::CPUFlamegraph))) {
#if KITE_ENABLE_PROFILER
                ProfilerFrameRecord selectedFrame{};
                bool hasFrame = false;
                if (m_SelectedFrameIndex != 0) {
                    hasFrame = profiler.GetFrameByIndex(m_SelectedFrameIndex, selectedFrame);
                } else if (!recentFrames.empty()) {
                    selectedFrame = recentFrames.back();
                    hasFrame = true;
                }

                if (!hasFrame) {
                    ImGui::TextDisabled("No captured CPU profiler frames yet. Enable Capture above to inspect thread scopes.");
                } else {
                    ImGui::InputTextWithHint("##ScopeFilter", "Filter scope / category...", m_ScopeFilter, sizeof(m_ScopeFilter));
                    ImGui::SameLine();
                    ImGui::Text("Frame #%llu | CPU: %.2f ms | Scopes: %zu | Dropped: %llu",
                                static_cast<unsigned long long>(selectedFrame.FrameIndex),
                                selectedFrame.TotalCPUMs,
                                selectedFrame.Scopes.size(),
                                static_cast<unsigned long long>(selectedFrame.DroppedEvents));

                    std::unordered_map<uint32_t, std::string> threadLabels;
                    for (const auto& [tid, tname] : selectedFrame.ThreadNames) {
                        threadLabels[tid] = tname;
                    }

                    std::map<uint32_t, std::vector<const ProfilerScopeSample*>> byThread;
                    uint16_t maxDepthSeen = 1;
                    for (const auto& sc : selectedFrame.Scopes) {
                        const std::string_view n = sc.Name ? std::string_view(sc.Name) : std::string_view{};
                        const std::string_view c = sc.Category ? std::string_view(sc.Category) : std::string_view{};
                        if (!ContainsCaseInsensitive(n, m_ScopeFilter) &&
                            !ContainsCaseInsensitive(c, m_ScopeFilter)) {
                            continue;
                        }
                        byThread[sc.ThreadId].push_back(&sc);
                        maxDepthSeen = std::max<uint16_t>(maxDepthSeen, static_cast<uint16_t>(sc.Depth + 1u));
                    }

                    const int64_t frameSpanNs = std::max<int64_t>(1ll, selectedFrame.FrameEndNs - selectedFrame.FrameStartNs);
                    ImGui::BeginChild("FlamegraphCanvasScroll", ImVec2(0.0f, 220.0f), true);
                    for (const auto& [tid, samples] : byThread) {
                        std::string tLabel = "Thread " + std::to_string(tid);
                        if (auto it = threadLabels.find(tid); it != threadLabels.end() && !it->second.empty()) {
                            tLabel = it->second + " (" + std::to_string(tid) + ")";
                        }
                        ImGui::TextColored(EditorTheme::CompileCyan, "%s (%zu scopes)", tLabel.c_str(), samples.size());

                        uint16_t laneDepths = 1;
                        for (const auto* s : samples) {
                            laneDepths = std::max<uint16_t>(laneDepths, static_cast<uint16_t>(s->Depth + 1u));
                        }
                        const float rowH = 16.0f;
                        const float laneH = static_cast<float>(std::min<uint16_t>(laneDepths, 10u)) * rowH + 4.0f;
                        const float laneW = std::max(160.0f, ImGui::GetContentRegionAvail().x);
                        const ImVec2 p0 = ImGui::GetCursorScreenPos();
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        dl->AddRectFilled(p0, ImVec2(p0.x + laneW, p0.y + laneH), IM_COL32(20, 22, 28, 255));
                        ImGui::Dummy(ImVec2(laneW, laneH));
                        const ImVec2 mp = ImGui::GetMousePos();
                        const bool winHovered = ImGui::IsWindowHovered();

                        for (const auto* s : samples) {
                            if (s->Depth >= 10u) continue;
                            const double relStart = static_cast<double>(s->StartNs - selectedFrame.FrameStartNs) / static_cast<double>(frameSpanNs);
                            const double relDur = static_cast<double>(s->DurationNs) / static_cast<double>(frameSpanNs);
                            const float x0 = p0.x + static_cast<float>(std::clamp(relStart, 0.0, 1.0)) * laneW;
                            const float w = std::max(2.0f, static_cast<float>(std::clamp(relDur, 0.0, 1.0)) * laneW);
                            const float y0 = p0.y + 2.0f + static_cast<float>(s->Depth) * rowH;
                            const char* scopeName = s->Name ? s->Name : "<unnamed>";
                            const char* catName = s->Category ? s->Category : "Engine";
                            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + rowH - 2.0f), ColorFromHash(scopeName), 2.0f);
                            if (w > 48.0f) {
                                dl->PushClipRect(ImVec2(x0 + 2.0f, y0), ImVec2(x0 + w - 2.0f, y0 + rowH - 2.0f), true);
                                dl->AddText(ImVec2(x0 + 3.0f, y0 + 1.0f), IM_COL32(245, 245, 245, 255), scopeName);
                                dl->PopClipRect();
                            }
                            if (winHovered && mp.x >= x0 && mp.x <= x0 + w && mp.y >= y0 && mp.y <= y0 + rowH - 2.0f) {
                                const double ms = static_cast<double>(s->DurationNs) * 1.0e-6;
                                ImGui::SetTooltip("%s [%s]\n%.3f ms (depth %u)", scopeName, catName, ms, s->Depth);
                            }
                        }
                    }
                    ImGui::EndChild();

                    // Aggregated Scope Summary + Simulation Phases
                    if (!selectedFrame.SimulationPhases.empty()) {
                        ImGui::Spacing();
                        ImGui::TextColored(EditorTheme::PlayGreen, "Simulation Phase Deltas (Non-Resetting)");
                        if (ImGui::BeginTable("SimPhasesTable", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                            ImGui::TableSetupColumn("Phase");
                            ImGui::TableSetupColumn("Delta Calls");
                            ImGui::TableSetupColumn("Delta Time (ms)");
                            ImGui::TableHeadersRow();
                            for (const auto& sp : selectedFrame.SimulationPhases) {
                                ImGui::TableNextRow();
                                ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(sp.Name.c_str());
                                ImGui::TableSetColumnIndex(1); ImGui::Text("%llu", static_cast<unsigned long long>(sp.DeltaInvocations));
                                ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f", sp.DeltaMilliseconds);
                            }
                            ImGui::EndTable();
                        }
                    }
                }
#else
                ImGui::TextDisabled("Profiler disabled at compile time (KITE_ENABLE_PROFILER=0).");
#endif
                ImGui::EndTabItem();
            }

            // -----------------------------------------------------------------
            // TAB 1: GPU & GROUPED RENDER PASSES
            // -----------------------------------------------------------------
            if (ImGui::BeginTabItem(KITE_ICON_ACTIVITY " GPU & Passes", nullptr, tabFlagsFor(ProfilerPanelTab::GPUPasses))) {
                ImGui::Text("Main Frame: #%llu | Resolved GPU Frame: #%llu | Passes: %zu",
                            static_cast<unsigned long long>(renderDiag.FrameIndex),
                            static_cast<unsigned long long>(renderDiag.ResolvedGPUFrameIndex),
                            renderDiag.Passes.size());
                if (renderDiag.FrameIndex > 0 && renderDiag.ResolvedGPUFrameIndex > 0 &&
                    renderDiag.FrameIndex > renderDiag.ResolvedGPUFrameIndex) {
                    ImGui::SameLine();
                    ImGui::TextColored(EditorTheme::PauseAmber, "(GPU Lag: %llu frame(s))",
                                       static_cast<unsigned long long>(renderDiag.FrameIndex - renderDiag.ResolvedGPUFrameIndex));
                }

                ImGui::Text("Totals: CPU %.3f ms | GPU %s | Draws %u (Indirect %u) | Dispatches %u | Tris Submitted %llu",
                            renderDiag.TotalCPUTimeMilliseconds,
                            (renderDiag.GPUValidity == DiagnosticValidity::Valid)
                                ? (std::to_string(renderDiag.GPUTimeMilliseconds) + " ms").c_str()
                                : "N/A",
                            renderDiag.DrawCalls,
                            renderDiag.IndirectDrawCalls,
                            renderDiag.Dispatches,
                            static_cast<unsigned long long>(renderDiag.TotalTrianglesSubmitted));
                if (renderDiag.TotalTrianglesRendered > 0) {
                    ImGui::SameLine();
                    ImGui::Text("| Tris Rendered %llu", static_cast<unsigned long long>(renderDiag.TotalTrianglesRendered));
                } else {
                    ImGui::SameLine();
                    ImGui::TextDisabled("| Tris Rendered N/A");
                }

                if (ImGui::BeginTable("PercentilesTable", 7, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
                    ImGui::TableSetupColumn("Metric (120f)");
                    ImGui::TableSetupColumn("Samples");
                    ImGui::TableSetupColumn("p50 (ms)");
                    ImGui::TableSetupColumn("p95 (ms)");
                    ImGui::TableSetupColumn("p99 (ms)");
                    ImGui::TableSetupColumn("Max (ms)");
                    ImGui::TableSetupColumn("Avg (ms)");
                    ImGui::TableHeadersRow();

                    auto emitPctRow = [](const char* label, const PercentileStats& p) {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(label);
                        ImGui::TableSetColumnIndex(1); ImGui::Text("%u", p.SampleCount);
                        ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f", p.P50);
                        ImGui::TableSetColumnIndex(3); ImGui::Text("%.3f", p.P95);
                        ImGui::TableSetColumnIndex(4); ImGui::Text("%.3f", p.P99);
                        ImGui::TableSetColumnIndex(5); ImGui::Text("%.3f", p.Max);
                        ImGui::TableSetColumnIndex(6); ImGui::Text("%.3f", p.Avg);
                    };
                    emitPctRow("CPU Frame", renderDiag.CPUPercentiles);
                    emitPctRow("GPU Frame", renderDiag.GPUPercentiles);
                    ImGui::EndTable();
                }

                ImGui::Checkbox("Group by Pass Category", &m_GroupGPUPasses);

                if (ImGui::BeginTable("PassBreakdownTable", 10,
                                      ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                                      ImVec2(0.0f, 220.0f))) {
                    ImGui::TableSetupColumn("Pass");
                    ImGui::TableSetupColumn("Group");
                    ImGui::TableSetupColumn("CPU ms");
                    ImGui::TableSetupColumn("GPU ms");
                    ImGui::TableSetupColumn("Validity");
                    ImGui::TableSetupColumn("Draws");
                    ImGui::TableSetupColumn("Indirect");
                    ImGui::TableSetupColumn("Dispatches");
                    ImGui::TableSetupColumn("Tris Sub");
                    ImGui::TableSetupColumn("Status");
                    ImGui::TableHeadersRow();

                    auto emitPassRow = [](const RenderPassDiagnostic& p, bool indented) {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        if (indented) {
                            ImGui::Text("  %s", p.Name.c_str());
                        } else {
                            ImGui::TextUnformatted(p.Name.c_str());
                        }
                        ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(p.Group.empty() ? "Other" : p.Group.c_str());
                        ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f", p.CPUTimeMilliseconds);
                        ImGui::TableSetColumnIndex(3);
                        if (p.GPUValidity == DiagnosticValidity::Valid) {
                            ImGui::Text("%.3f", p.GPUTimeMilliseconds);
                        } else {
                            ImGui::TextDisabled("N/A");
                        }
                        ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(ValidityToLabel(p.GPUValidity));
                        ImGui::TableSetColumnIndex(5); ImGui::Text("%u", p.DrawCalls);
                        ImGui::TableSetColumnIndex(6); ImGui::Text("%u", p.IndirectDrawCalls);
                        ImGui::TableSetColumnIndex(7); ImGui::Text("%u", p.Dispatches);
                        ImGui::TableSetColumnIndex(8); ImGui::Text("%llu", static_cast<unsigned long long>(p.TrianglesSubmitted));
                        ImGui::TableSetColumnIndex(9); ImGui::TextUnformatted(StatusToLabel(p.Status));
                    };

                    if (!m_GroupGPUPasses) {
                        for (const auto& p : renderDiag.Passes) {
                            emitPassRow(p, false);
                        }
                    } else {
                        struct GroupBucket {
                            std::string Name;
                            double CPUMs = 0.0;
                            double GPUMs = 0.0;
                            bool AnyValidGPU = false;
                            uint32_t Draws = 0;
                            uint32_t Indirect = 0;
                            uint32_t Dispatches = 0;
                            uint64_t Tris = 0;
                            std::vector<const RenderPassDiagnostic*> Items;
                        };
                        std::vector<GroupBucket> groups;
                        std::unordered_map<std::string, size_t> groupIdx;
                        for (const auto& p : renderDiag.Passes) {
                            const std::string gname = p.Group.empty() ? std::string("Other") : p.Group;
                            auto [it, inserted] = groupIdx.emplace(gname, groups.size());
                            if (inserted) {
                                groups.push_back({gname});
                            }
                            auto& g = groups[it->second];
                            g.CPUMs += p.CPUTimeMilliseconds;
                            if (p.GPUValidity == DiagnosticValidity::Valid) {
                                g.GPUMs += p.GPUTimeMilliseconds;
                                g.AnyValidGPU = true;
                            }
                            g.Draws += p.DrawCalls;
                            g.Indirect += p.IndirectDrawCalls;
                            g.Dispatches += p.Dispatches;
                            g.Tris += p.TrianglesSubmitted;
                            g.Items.push_back(&p);
                        }
                        for (const auto& g : groups) {
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            const bool open = ImGui::TreeNodeEx(g.Name.c_str(), ImGuiTreeNodeFlags_SpanFullWidth,
                                                                "%s (%zu)", g.Name.c_str(), g.Items.size());
                            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted("Group");
                            ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f", g.CPUMs);
                            ImGui::TableSetColumnIndex(3);
                            if (g.AnyValidGPU) ImGui::Text("%.3f", g.GPUMs);
                            else ImGui::TextDisabled("N/A");
                            ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(g.AnyValidGPU ? "Valid" : "N/A");
                            ImGui::TableSetColumnIndex(5); ImGui::Text("%u", g.Draws);
                            ImGui::TableSetColumnIndex(6); ImGui::Text("%u", g.Indirect);
                            ImGui::TableSetColumnIndex(7); ImGui::Text("%u", g.Dispatches);
                            ImGui::TableSetColumnIndex(8); ImGui::Text("%llu", static_cast<unsigned long long>(g.Tris));
                            ImGui::TableSetColumnIndex(9); ImGui::TextDisabled("-");
                            if (open) {
                                for (const auto* p : g.Items) {
                                    emitPassRow(*p, true);
                                }
                                ImGui::TreePop();
                            }
                        }
                    }
                    ImGui::EndTable();
                }

                if (ImGui::CollapsingHeader("Effective Route Report")) {
                    const auto& er = renderDiag.EffectiveRoute;
                    ImGui::Text("Geometry Route:   %s (%s)", er.EffectiveGeometryRoute.c_str(), er.GeometryReason.c_str());
                    ImGui::Text("Indirect Mode:    %s (%s)", er.EffectiveIndirectCountMode.c_str(), er.IndirectCountReason.c_str());
                    ImGui::Text("Lighting Route:   %s (%s)", er.EffectiveLightingRoute.c_str(), er.LightingReason.c_str());
                    ImGui::Text("Material Route:   %s (%s)", er.EffectiveMaterialRoute.c_str(), er.MaterialReason.c_str());
                    ImGui::Text("Skinning Route:   %s (%s)", er.EffectiveSkinningRoute.c_str(), er.SkinningReason.c_str());
                    ImGui::Text("Ray Tracing:      %s (%s)", er.EffectiveRayTracingMode.c_str(), er.RayTracingReason.c_str());
                    ImGui::Text("Probe Storage:    %s (%s)", er.EffectiveProbeStorageMode.c_str(), er.ProbeStorageReason.c_str());
                    ImGui::Text("Decal Route:      %s (%s)", er.EffectiveDecalRoute.c_str(), er.DecalRouteReason.c_str());
                    ImGui::Text("Shadow Route:     %s (%s)", er.EffectiveShadowRoute.c_str(), er.ShadowRouteReason.c_str());
                }

                {
                    const auto& nt = renderDiag.NaniteTelemetry;
                    const ImGuiTreeNodeFlags naniteHeaderFlags = nt.Active ? ImGuiTreeNodeFlags_DefaultOpen : 0;
                    if (ImGui::CollapsingHeader("Nanite Virtual Geometry Telemetry", naniteHeaderFlags)) {
                        ImGui::Text("Status: %s | Route: %s | Two-Stage Resolve: %s | Visualize: %s",
                                    nt.Active ? "Active" : "Inactive / Fallback",
                                    nt.MeshShaderRouteActive ? "MeshShader" : "IndexedIndirect",
                                    nt.TwoStageResolveActive ? "ON" : "OFF",
                                    nt.VisualizeMode.c_str());
                        ImGui::Text("SW Compute Raster64: %s | Draws: Vis=%u FwdFallback=%u Skinned=%u GraphBindless=%u",
                                    nt.SWRasterActive ? (nt.SWUsesBufferFallback ? "Buffer64" : "R64_UINT") : "OFF",
                                    nt.EligibleVisDrawCount,
                                    nt.FallbackForwardDrawCount,
                                    nt.SkeletalForwardDrawCount,
                                    nt.MaterialGraphBindlessDrawCount);
                        ImGui::Text("DAG Candidates: %u | CullBucketMask: 0x%02X | WPO Passes: %u",
                                    nt.DAGCandidateInstances,
                                    nt.ActiveCullBucketMask,
                                    nt.ActiveWPOPassCount);
                        ImGui::Text("Memory: VisBuffer=%.2f MB | PagePool=%.2f / %.2f MB (Resident=%u, Evicted=%u, WaitingDep=%u, AsyncCopy=%llu)",
                                    BytesToMB(nt.VisBufferBytes),
                                    BytesToMB(nt.PagePoolUsedBytes),
                                    BytesToMB(nt.PagePoolBudgetBytes),
                                    nt.ResidentPages,
                                    nt.TotalPagesEvicted,
                                    nt.WaitingDependencyPages,
                                    static_cast<unsigned long long>(nt.StreamingAsyncCopiesCompleted));
                        ImGui::Text("VirtualSplat: Pages=%u / %u (%.2f MB, Evictions=%llu) | Tessellation: %s (Inst=%u, DiceQueue=%.2f MB)",
                                    nt.VirtualSplatResidentPages,
                                    nt.VirtualSplatCapacityPages,
                                    BytesToMB(nt.VirtualSplatBytes),
                                    static_cast<unsigned long long>(nt.VirtualSplatEvictions),
                                    nt.TessellationActive ? "Active" : "Idle",
                                    nt.TessellatedInstanceCount,
                                    BytesToMB(nt.TessellationDiceQueueBytes));
                    }
                }

                {
                    const auto& dtb = renderDiag.DeferredTileBinningTelemetry;
                    const ImGuiTreeNodeFlags dtbFlags = dtb.Active ? ImGuiTreeNodeFlags_DefaultOpen : 0;
                    if (ImGui::CollapsingHeader("Deferred Lighting Tile Binning (M37B)", dtbFlags)) {
                        const double denom = dtb.TotalTiles > 0u ? static_cast<double>(dtb.TotalTiles) : 1.0;
                        ImGui::Text("Status: %s | Telemetry: %s | FallbackFullExtended: %s",
                                    dtb.Active ? "Active" : "Bypassed",
                                    dtb.TelemetryValid ? "Valid" : "Pending",
                                    dtb.FallbackToFullExtended ? "YES" : "NO");
                        ImGui::Text("Tiles: Total=%u | Simple=%u (%.1f%%) | Extended=%u (%.1f%%) | Skipped=%u (%.1f%%)",
                                    dtb.TotalTiles,
                                    dtb.SimpleTiles, (static_cast<double>(dtb.SimpleTiles) * 100.0) / denom,
                                    dtb.ExtendedTiles, (static_cast<double>(dtb.ExtendedTiles) * 100.0) / denom,
                                    dtb.SkippedTiles, (static_cast<double>(dtb.SkippedTiles) * 100.0) / denom);
                        ImGui::Text("Overflow=%u | Capacity=%u | Flags=0x%08X",
                                    dtb.OverflowTiles,
                                    dtb.MaxTileCapacity,
                                    dtb.Flags);
                    }
                }

                {
                    const auto& vt = renderDiag.VSMTelemetry;
                    const ImGuiTreeNodeFlags vsmFlags = vt.Active ? ImGuiTreeNodeFlags_DefaultOpen : 0;
                    if (ImGui::CollapsingHeader("Virtual Shadow Maps (M29)", vsmFlags)) {
                        ImGui::Text("Route: %s | VSM: %s | DirClipmaps: %u | LocalViews: %u",
                                    vt.EffectiveShadowRoute.c_str(),
                                    vt.Active ? "Active" : "Off",
                                    vt.ActiveDirectionalClipmaps,
                                    vt.ActiveLocalVSMViews);
                        ImGui::Text("Pages: Req=%u | Reused=%u | Dirty=%u | Alloc=%u/%u | Overflow=%u | HitRate=%.1f%%",
                                    vt.RequestedPages,
                                    vt.CachedPagesReused,
                                    vt.DirtyPagesInvalidated,
                                    vt.PhysicalPagesAllocated,
                                    vt.PhysicalPoolCapacityPages,
                                    vt.OverflowDowngradedPages,
                                    vt.CacheHitRate * 100.0f);
                        ImGui::Text("Physical Pool: %.2f / %.2f MB",
                                    BytesToMB(vt.PhysicalPoolBytes),
                                    BytesToMB(vt.PhysicalPoolBudgetBytes));
                    }
                }

                if (ImGui::CollapsingHeader("Ray Tracing 2.0 (M47)", ImGuiTreeNodeFlags_DefaultOpen)) {
                    const auto& rt = renderDiag.RayTracingTelemetry;
                    ImGui::Text("Status: %s (%s) | HW Tier %u [RQ=%s Pipeline=%s OMM=%s]",
                                rt.Active ? "Active" : "Standby",
                                rt.EffectiveMode.c_str(),
                                rt.HardwareTier,
                                rt.RayQuerySupported ? "Yes" : "No",
                                rt.PipelineSupported ? "Yes" : "No",
                                rt.OpacityMicromapSupported ? "Yes" : "No");
                    ImGui::Text("Features: Shadows=%s | Reflections=%s | RT-DDGI=%s | Fallback=%s",
                                rt.ShadowPassActive ? "Active" : "Off",
                                rt.ReflectionPassActive ? "Active" : "Off",
                                rt.DDGIActive ? "Active" : "Off",
                                rt.FallbackActive ? "Yes" : "No");
                    ImGui::Text("AS: StaticBLAS=%u | DynRefits=%u | TLAS=%u (Culled=%u) | PendingCompact=%u | MatLUT=%u",
                                rt.CachedStaticBLASCount,
                                rt.ActiveDynamicBLASRefits,
                                rt.TLASInstanceCount,
                                rt.CulledInstanceCount,
                                rt.PendingCompactionCount,
                                rt.MaterialLUTEntryCount);
                    ImGui::Text("AS Memory: BLAS=%.2f MB | TLAS=%.2f MB | Scratch=%.2f MB",
                                BytesToMB(rt.BLASMemoryBytes),
                                BytesToMB(rt.TLASMemoryBytes),
                                BytesToMB(rt.ScratchMemoryBytes));
                    if (!rt.Diagnostic.empty()) {
                        ImGui::TextDisabled("RT Diagnostic: %s", rt.Diagnostic.c_str());
                    }
                }

                {
                    const auto& dt = renderDiag.DDGITelemetry;
                    const ImGuiTreeNodeFlags ddgiFlags = dt.Active ? ImGuiTreeNodeFlags_DefaultOpen : 0;
                    if (ImGui::CollapsingHeader("DDGI 2.0 (Toroidal Clipmaps)", ddgiFlags)) {
                        ImGui::Text("Status: %s | Backend: %s%s | Cascades: %u (%u/cascade)",
                                    dt.Active ? "Active" : "Off",
                                    dt.EffectiveBackend.c_str(),
                                    dt.RTRequestedFallbackActive ? " (RT->Raster fallback)" : "",
                                    dt.CascadeCount,
                                    dt.ProbesPerCascade);
                        ImGui::Text("Probes: Total=%u | Updated=%u | Dirty=%u | CoarseLOD=%s",
                                    dt.TotalProbeCount,
                                    dt.UpdatedProbeCount,
                                    dt.PendingDirtyCount,
                                    dt.CoarseLODCaptureEnabled ? "On" : "Off");
                        ImGui::Text("Classification: Active=%u | Relocated=%u | Inactive=%u | DDGICascadeAtlas=%.2f MB",
                                    dt.ActiveProbeCount,
                                    dt.RelocatedProbeCount,
                                    dt.InactiveProbeCount,
                                    BytesToMB(dt.AtlasBytes));
                    }
                }

                {
                    const auto& st = renderDiag.SkeletalNaniteTelemetry;
                    const ImGuiTreeNodeFlags skelFlags = st.Active ? ImGuiTreeNodeFlags_DefaultOpen : 0;
                    if (ImGui::CollapsingHeader("Compute Skeletal Nanite (M29)", skelFlags)) {
                        ImGui::Text("Status: %s | ActiveSkins: %u | Space6 Fallback: %u",
                                    st.Active ? "Active" : "Standby",
                                    st.ActiveSkinCount,
                                    st.FallbackToSpace6Count);
                        ImGui::Text("Deformed Vertices: %u | Deformed Clusters: %u",
                                    st.DeformedVertexCount,
                                    st.DeformedClusterCount);
                        ImGui::Text("TransientDeformedArena: Used %.2f MB / SlotCap %.2f MB (Budget %.2f MB)",
                                    BytesToMB(st.DeformedArenaUsedBytes),
                                    BytesToMB(st.DeformedArenaCapacityBytes),
                                    BytesToMB(st.DeformedArenaBudgetBytes));
                    }
                }

                if (ImGui::CollapsingHeader("Terrain Clipmap & Deform (M49)")) {
                    const MemoryTelemetrySnapshot m49Mem = MemoryTelemetryRegistry::Get().GetSnapshot();
                    const MemoryDomainStats* clipStats = nullptr;
                    const MemoryDomainStats* defStats = nullptr;
                    const MemoryDomainStats* stgRingStats = nullptr;
                    const MemoryDomainStats* stgFrameStats = nullptr;
                    for (const auto& dom : m49Mem.Domains) {
                        if (dom.DomainId == static_cast<uint32_t>(MemoryDomain::TerrainClipmap)) clipStats = &dom;
                        else if (dom.DomainId == static_cast<uint32_t>(MemoryDomain::TerrainDeformGrid)) defStats = &dom;
                        else if (dom.Name == "TerrainStagingRing") stgRingStats = &dom;
                        else if (dom.Name == "TerrainStagingFrameUpload") stgFrameStats = &dom;
                    }
                    ImGui::Text("Clipmap VRAM: %.2f MB (Peak %.2f MB) | DeformGrid: %.2f MB (Peak %.2f MB)",
                                clipStats ? BytesToMB(clipStats->CurrentBytes) : 0.0,
                                clipStats ? BytesToMB(clipStats->PeakBytes) : 0.0,
                                defStats ? BytesToMB(defStats->CurrentBytes) : 0.0,
                                defStats ? BytesToMB(defStats->PeakBytes) : 0.0);
                    const uint64_t activeStg = stgRingStats ? stgRingStats->CurrentBytes : 0ull;
                    const uint64_t peakStg = stgRingStats ? stgRingStats->PeakBytes : 0ull;
                    const uint64_t frameUpload = stgFrameStats ? stgFrameStats->CurrentBytes : 0ull;
                    const uint64_t slicesAcquired = stgRingStats ? stgRingStats->AllocationCount : 0ull;
                    const uint64_t slicesFreed = stgRingStats ? stgRingStats->FreeCount : 0ull;
                    ImGui::Text("StagingRing: Active %.2f MB | Peak %.2f MB | FrameUpload %.2f MB | Slices +%llu / -%llu",
                                BytesToMB(activeStg), BytesToMB(peakStg), BytesToMB(frameUpload),
                                static_cast<unsigned long long>(slicesAcquired),
                                static_cast<unsigned long long>(slicesFreed));
                    const float stgUtil = static_cast<float>(std::clamp(
                        static_cast<double>(std::max(activeStg, frameUpload)) / (4.0 * 1024.0 * 1024.0), 0.0, 1.0));
                    char stgOverlay[96]{};
                    std::snprintf(stgOverlay, sizeof(stgOverlay), "StagingRing Utilization: %.1f%% (%.2f / 4.00 MB window)",
                                  stgUtil * 100.0f, BytesToMB(std::max(activeStg, frameUpload)));
                    ImGui::ProgressBar(stgUtil, ImVec2(-1.0f, 0.0f), stgOverlay);
                }

                {
                    const auto& mq = renderDiag.MultiQueueTelemetry;
                    const ImGuiTreeNodeFlags mqFlags = (mq.AsyncComputeUsed || mq.AsyncCopySubmissionCount > 0u || mq.RenderScale < 0.9999f)
                        ? ImGuiTreeNodeFlags_DefaultOpen : 0;
                    if (ImGui::CollapsingHeader("Multi-Queue, Async PSO & DRS (M29B)", mqFlags)) {
                        ImGui::Text("AsyncCompute: %s (%s) | Batches=%u | CrossQueueWaits=%u | AsyncCopy: %s (%u subs)",
                                    mq.AsyncComputeSupported ? "HW" : "GraphicsFallback",
                                    mq.AsyncComputeUsed ? "Active" : "Idle",
                                    mq.AsyncComputeBatchCount,
                                    mq.CrossQueueFenceWaits,
                                    mq.AsyncCopySupported ? "HW" : "GraphicsFallback",
                                    mq.AsyncCopySubmissionCount);
                        if (ImGui::BeginTable("M29BQueueTimelineTable", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
                            ImGui::TableSetupColumn("Queue");
                            ImGui::TableSetupColumn("Hardware Mode");
                            ImGui::TableSetupColumn("Frame Activity");
                            ImGui::TableHeadersRow();

                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted("Graphics");
                            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted("Primary");
                            ImGui::TableSetColumnIndex(2); ImGui::Text("%zu passes | %u cross-waits",
                                                                        renderDiag.Passes.size(), mq.CrossQueueFenceWaits);

                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted("AsyncCompute");
                            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(mq.AsyncComputeSupported ? "Hardware COMPUTE" : "Graphics Fallback");
                            ImGui::TableSetColumnIndex(2); ImGui::Text("%s (%u batches)",
                                                                        mq.AsyncComputeUsed ? "Overlapped" : "Idle", mq.AsyncComputeBatchCount);

                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted("AsyncCopy");
                            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(mq.AsyncCopySupported ? "Hardware COPY (DMA)" : "Graphics Fallback");
                            ImGui::TableSetColumnIndex(2); ImGui::Text("%u DMA submissions", mq.AsyncCopySubmissionCount);

                            ImGui::EndTable();
                        }
                        ImGui::Text("Async PSO: Submitted=%llu | Completed=%llu | Pending=%llu",
                                    static_cast<unsigned long long>(mq.AsyncPSOSubmitted),
                                    static_cast<unsigned long long>(mq.AsyncPSOCompleted),
                                    static_cast<unsigned long long>(mq.AsyncPSOPending));
                        ImGui::Text("DRS Extent: %.0f%% (%ux%u -> %ux%u)",
                                    mq.RenderScale * 100.0f,
                                    mq.InternalRenderWidth, mq.InternalRenderHeight,
                                    mq.OutputDisplayWidth, mq.OutputDisplayHeight);
                        if (!mq.LastBreadcrumbSummary.empty()) {
                            ImGui::TextWrapped("GPU Breadcrumbs: %s", mq.LastBreadcrumbSummary.c_str());
                        } else {
                            ImGui::TextDisabled("GPU Breadcrumbs: N/A");
                        }
                    }
                }

                ImGui::EndTabItem();
            }

            // -----------------------------------------------------------------
            // TAB 2: MEMORY & VRAM TELEMETRY
            // -----------------------------------------------------------------
            if (ImGui::BeginTabItem(KITE_ICON_DATABASE " Memory & VRAM", nullptr, tabFlagsFor(ProfilerPanelTab::MemoryVRAM))) {
                const MemoryTelemetrySnapshot memSnap = MemoryTelemetryRegistry::Get().GetSnapshot();

                if (memSnap.VRAMQueryValid && memSnap.VRAMBudgetBytes > 0ull) {
                    const float frac = static_cast<float>(
                        std::clamp(static_cast<double>(memSnap.VRAMUsageBytes) / static_cast<double>(memSnap.VRAMBudgetBytes),
                                   0.0, 1.0));
                    char vramOverlay[96]{};
                    std::snprintf(vramOverlay, sizeof(vramOverlay), "%.1f MB / %.1f MB VRAM",
                                  BytesToMB(memSnap.VRAMUsageBytes), BytesToMB(memSnap.VRAMBudgetBytes));
                    ImGui::ProgressBar(frac, ImVec2(-1.0f, 0.0f), vramOverlay);
                } else {
                    ImGui::TextDisabled("VRAM Budget Query: N/A on current adapter");
                }

                const double unaliasedMB = BytesToMB(renderDiag.TransientUnaliasedBytes);
                const double aliasedMB = BytesToMB(renderDiag.TransientAliasedBytes);
                const double savedMB = std::max(0.0, unaliasedMB - aliasedMB);
                const double savedPct = (unaliasedMB > 1e-6)
                    ? std::max(0.0, (savedMB / unaliasedMB) * 100.0)
                    : 0.0;
                const bool aliasingActive = (unaliasedMB > 1e-6) && (aliasedMB + 1e-6 < unaliasedMB);
                ImGui::Text("Total Tracked Physical: %.2f MB (Peak: %.2f MB)",
                            BytesToMB(memSnap.TotalPhysicalBytes),
                            BytesToMB(memSnap.TotalPhysicalPeakBytes));
                ImGui::Text("Transient Aliasing [%s]: Unaliased %.2f MB -> Aliased %.2f MB (Ratio %.2fx | %.2f MB / %.1f%% saved)",
                            aliasingActive ? "ACTIVE" : "Standby",
                            unaliasedMB, aliasedMB, renderDiag.TransientAliasingRatio, savedMB, savedPct);
                if (unaliasedMB > 1e-6) {
                    const float aliasFrac = static_cast<float>(std::clamp(aliasedMB / unaliasedMB, 0.0, 1.0));
                    char aliasOverlay[96]{};
                    std::snprintf(aliasOverlay, sizeof(aliasOverlay), "Aliased %.2f / %.2f MB (%.1f%% saved)",
                                  aliasedMB, unaliasedMB, savedPct);
                    ImGui::ProgressBar(aliasFrac, ImVec2(-1.0f, 0.0f), aliasOverlay);
                }

                ImGui::Spacing();
                ImGui::TextColored(EditorTheme::CompileCyan, "Physical Backing Domains (Sum = Total Physical)");
                if (ImGui::BeginTable("PhysicalDomainsTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
                    ImGui::TableSetupColumn("Domain");
                    ImGui::TableSetupColumn("Current (MB)");
                    ImGui::TableSetupColumn("Peak (MB)");
                    ImGui::TableSetupColumn("Allocs");
                    ImGui::TableSetupColumn("Frees");
                    ImGui::TableHeadersRow();
                    for (const auto& d : memSnap.Domains) {
                        if (d.Kind != MemoryDomainKind::PhysicalBacking) continue;
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(d.Name.c_str());
                        ImGui::TableSetColumnIndex(1); ImGui::Text("%.3f", BytesToMB(d.CurrentBytes));
                        ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f", BytesToMB(d.PeakBytes));
                        ImGui::TableSetColumnIndex(3); ImGui::Text("%llu", static_cast<unsigned long long>(d.AllocationCount));
                        ImGui::TableSetColumnIndex(4); ImGui::Text("%llu", static_cast<unsigned long long>(d.FreeCount));
                    }
                    ImGui::EndTable();
                }

                ImGui::Spacing();
                ImGui::TextColored(EditorTheme::TextSecondary, "Logical Sub-Allocation Breakdowns (Excluded from Total Physical)");
                if (ImGui::BeginTable("LogicalDomainsTable", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
                    ImGui::TableSetupColumn("Logical Domain");
                    ImGui::TableSetupColumn("Current (MB)");
                    ImGui::TableSetupColumn("Peak (MB)");
                    ImGui::TableHeadersRow();
                    for (const auto& d : memSnap.Domains) {
                        if (d.Kind != MemoryDomainKind::LogicalBreakdown) continue;
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(d.Name.c_str());
                        ImGui::TableSetColumnIndex(1); ImGui::Text("%.3f", BytesToMB(d.CurrentBytes));
                        ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f", BytesToMB(d.PeakBytes));
                    }
                    ImGui::EndTable();
                }

                ImGui::EndTabItem();
            }

            // -----------------------------------------------------------------
            // TAB 3: PHYSICS & DIAGNOSTICS (ALL 17 M27 FIELDS + TRACKED TEMP ALLOC)
            // -----------------------------------------------------------------
            if (ImGui::BeginTabItem(KITE_ICON_CUBOID " Physics & Diagnostics", nullptr, tabFlagsFor(ProfilerPanelTab::PhysicsDiagnostics))) {
                if (!telemetry.HasPhysics) {
                    ImGui::TextDisabled("No active PhysicsScene attached in current session.");
                } else {
                    ImGui::Text("Bodies: %u Total (%u Active)", telemetry.TotalBodies, telemetry.ActiveBodies);
                    ImGui::Text("Step Time: %.3f ms (Total Steps: %llu)",
                                telemetry.PhysicsStepTimeMs,
                                static_cast<unsigned long long>(telemetry.PhysicsTotalSteps));
                    ImGui::Text("Build: %s | %s | DebugTools: %s",
                                telemetry.PhysicsDeterministic ? "Deterministic" : "Fast",
                                telemetry.PhysicsDoublePrecision ? "Float64" : "Float32",
                                telemetry.PhysicsDebugToolsEnabled ? "ON" : "OFF");
                    ImGui::Text("ShapeCache: %u entries (%llu hits / %llu misses, %llu cooked restores)",
                                telemetry.PhysicsShapeCacheEntries,
                                static_cast<unsigned long long>(telemetry.PhysicsShapeCacheHits),
                                static_cast<unsigned long long>(telemetry.PhysicsShapeCacheMisses),
                                static_cast<unsigned long long>(telemetry.PhysicsCookedShapeRestores));
                    ImGui::Text("EnkiTS Job HWM: %llu | Active Query Draws: %u | Active BroadPhase Queries: %u",
                                static_cast<unsigned long long>(telemetry.PhysicsJobHighWaterMark),
                                telemetry.PhysicsActiveDebugDraws,
                                telemetry.PhysicsActiveBroadPhaseQueries);

                    ImGui::Spacing();
                    ImGui::Text("TempAllocator: Current %.1f KB | Peak %.1f KB | Capacity %.1f KB | Fallbacks: %llu",
                                BytesToKB(telemetry.PhysicsTempAllocatorCurrentBytes),
                                BytesToKB(telemetry.PhysicsTempAllocatorPeakBytes),
                                BytesToKB(telemetry.PhysicsTempAllocatorCapacityBytes),
                                static_cast<unsigned long long>(telemetry.PhysicsTempAllocatorMallocFallbackCount));
                    if (telemetry.PhysicsTempAllocatorMallocFallbackCount > 0) {
                        ImGui::SameLine();
                        ImGui::TextColored(EditorTheme::WarningAmber, "(Overflow -> Malloc)");
                    }

                    const u64 poolWarnings = telemetry.PhysicsManifoldCacheFullCount +
                                             telemetry.PhysicsBodyPairCacheFullCount +
                                             telemetry.PhysicsContactConstraintsFullCount;
                    if (poolWarnings > 0) {
                        ImGui::TextColored(EditorTheme::ErrorRed,
                                           "Pool Full Alerts: Manifold=%llu Pair=%llu Contact=%llu",
                                           static_cast<unsigned long long>(telemetry.PhysicsManifoldCacheFullCount),
                                           static_cast<unsigned long long>(telemetry.PhysicsBodyPairCacheFullCount),
                                           static_cast<unsigned long long>(telemetry.PhysicsContactConstraintsFullCount));
                    } else {
                        ImGui::TextDisabled("Pool Health: OK (Manifold=0, Pair=0, Contact=0)");
                    }

                    ImGui::Separator();
                    ImGui::Checkbox("Show Physics Wireframe [F1]", &telemetry.ShowPhysicsWireframe);
                    if (telemetry.ShowPhysicsWireframe) {
                        ImGui::Indent(12.0f);
                        ImGui::Checkbox("Draw Bounding Boxes", &telemetry.DrawBoundingBoxes);
                        ImGui::Checkbox("Draw Center of Mass", &telemetry.DrawCenterOfMass);
                        ImGui::Checkbox("Draw World Transforms", &telemetry.DrawWorldTransforms);
                        ImGui::Checkbox("Draw Velocity Vectors", &telemetry.DrawVelocity);
                        ImGui::Checkbox("Draw Constraints / Joints", &telemetry.DrawConstraints);
                        ImGui::Checkbox("Draw Constraint Limits", &telemetry.DrawConstraintLimits);
                        ImGui::Checkbox("Draw Sleep State Colors", &telemetry.DrawSleepState);
                        if (ImGui::Checkbox("Draw Material Colors", &telemetry.DrawMaterialColors) && telemetry.DrawMaterialColors) {
                            telemetry.DrawSleepState = false;
                        }
                        if (telemetry.DrawSleepState) {
                            telemetry.DrawMaterialColors = false;
                        }
                        ImGui::Checkbox("Draw Contacts & Normals", &telemetry.DrawContacts);
                        ImGui::Checkbox("Draw Query Debug Lines", &telemetry.DrawQueryDebug);
                        ImGui::Checkbox("Selected Collider Only (Edit)", &telemetry.DrawCollidersSelectedOnly);
                        ImGui::Text("Submitted Debug Lines: %u", telemetry.DebugLineCount);
                        ImGui::Unindent(12.0f);
                    }
                }

                ImGui::Spacing();
                if (ImGui::CollapsingHeader("Renderer Skinning, Decals, Fallbacks & Errors")) {
                    const auto& sk = renderDiag.SkinningRT;
                    ImGui::Text("Skinning: Visible=%u (VS=%u, PreDeformed=%u, RT Omitted=%u) | Palette Joints=%u/%u",
                                sk.TotalVisibleSkins, sk.VertexShaderSkinnedCount, sk.ComputePreDeformedCount,
                                sk.DeferredRTOmittedCount, sk.PaletteUsedJoints, sk.PaletteCapacityJoints);
                    const auto& dc = renderDiag.DecalTelemetry;
                    ImGui::Text("Decals: Active=%u | Omitted=%u | TileOverflow=%u | MaxOccupancy=%u | Route=%s",
                                dc.ActiveDecalCount, dc.OmittedViewDecalCount, dc.TileOverflowCount,
                                dc.MaxTileOccupancy, dc.EffectiveDecalRoute.c_str());
                    const auto& nt = renderDiag.NaniteTelemetry;
                    ImGui::Text("Nanite: %s | Route=%s | SWRaster=%s | VisDraws=%u FwdFallback=%u | VisMode=%s | PagePool=%.2f MB",
                                nt.Active ? "Active" : "Off",
                                nt.MeshShaderRouteActive ? "MeshShader" : "IndexedIndirect",
                                nt.SWRasterActive ? (nt.SWUsesBufferFallback ? "Buffer64" : "R64_UINT") : "OFF",
                                nt.EligibleVisDrawCount,
                                nt.FallbackForwardDrawCount,
                                nt.VisualizeMode.c_str(),
                                BytesToMB(nt.PagePoolUsedBytes));
                    const auto& vt = renderDiag.VSMTelemetry;
                    const auto& rt = renderDiag.RayTracingTelemetry;
                    const auto& st = renderDiag.SkeletalNaniteTelemetry;
                    ImGui::Text("RayTracing (M47): %s (%s) | BLAS=%u (%.2f MB) | TLAS=%u (%.2f MB) | Scratch=%.2f MB",
                                rt.Active ? "Active" : "Off",
                                rt.EffectiveMode.c_str(),
                                rt.CachedStaticBLASCount,
                                BytesToMB(rt.BLASMemoryBytes),
                                rt.TLASInstanceCount,
                                BytesToMB(rt.TLASMemoryBytes),
                                BytesToMB(rt.ScratchMemoryBytes));
                    ImGui::Text("VSM: %s (%s) | Hit=%.1f%% | Pages=%u/%u | Pool=%.2f MB | SkelNanite: Skins=%u Clusters=%u",
                                vt.Active ? "Active" : "Off",
                                vt.EffectiveShadowRoute.c_str(),
                                vt.CacheHitRate * 100.0f,
                                vt.PhysicalPagesAllocated,
                                vt.PhysicalPoolCapacityPages,
                                BytesToMB(vt.PhysicalPoolBytes),
                                st.ActiveSkinCount,
                                st.DeformedClusterCount);
                    const auto& mq = renderDiag.MultiQueueTelemetry;
                    ImGui::Text("M29B Multi-Queue/DRS/Aliasing: AsyncCompute=%u batches (Waits=%u) | AsyncCopy=%u | DRS=%.0f%% (%ux%u->%ux%u) | AliasRatio=%.2fx",
                                mq.AsyncComputeBatchCount,
                                mq.CrossQueueFenceWaits,
                                mq.AsyncCopySubmissionCount,
                                mq.RenderScale * 100.0f,
                                mq.InternalRenderWidth, mq.InternalRenderHeight,
                                mq.OutputDisplayWidth, mq.OutputDisplayHeight,
                                renderDiag.TransientAliasingRatio);
                    if (!renderDiag.Fallbacks.empty()) {
                        ImGui::TextColored(EditorTheme::PauseAmber, "Fallbacks (%zu):", renderDiag.Fallbacks.size());
                        for (const auto& fb : renderDiag.Fallbacks) {
                            ImGui::BulletText("%s", fb.c_str());
                        }
                    }
                    if (!renderDiag.Errors.empty()) {
                        ImGui::TextColored(EditorTheme::ErrorRed, "Errors (%zu):", renderDiag.Errors.size());
                        for (const auto& err : renderDiag.Errors) {
                            ImGui::BulletText("%s", err.c_str());
                        }
                    }
                }

                if (ImGui::CollapsingHeader("Editor Controls Guide")) {
                    ImGui::BulletText("Play/Stop Simulation: Toolbar [Play] / [Stop]");
                    ImGui::BulletText("View Navigation: Hold RMB + WASD to fly (Shift: Speed up)");
                    ImGui::BulletText("Transform Gizmo: W (Move), E (Rotate), R (Scale)");
                    ImGui::BulletText("Physics Wireframe: F1 toggle");
                }

                ImGui::EndTabItem();
            }

            m_RequestedTab = -1;
            if (ImGui::BeginTabItem("World Partition",nullptr,tabFlagsFor(ProfilerPanelTab::WorldPartition))) {
                const auto& w = telemetry.World;
                if (!w.Id) ImGui::TextUnformatted("Build a preview from View > World Partition.");
                else {
                    ImGui::Text("Preview world %llu",w.Id);
                    ImGui::Text("Resident cells %llu / %llu    Pinned %llu",w.Resident,w.Cells,w.Pinned);
                    ImGui::Text("Authored roots %llu    Live entities %llu",w.Groups,w.Live);
                    ImGui::Text("Reserved %.2f MiB    In flight %.2f MiB    Peak %.2f MiB",
                                w.Bytes/1048576.,w.Reading/1048576.,w.Peak/1048576.);
                    ImGui::Text("Last pump %.3f ms    Last build %.1f ms",w.PumpMs,w.BuildMs);
                    ImGui::Text("Failed cells %llu    Stale results %llu",w.Failures,w.Discarded);
                }
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }

        ImGui::End();
    }

} // namespace Kite
