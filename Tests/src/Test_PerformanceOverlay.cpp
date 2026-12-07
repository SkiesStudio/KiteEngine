#include <Kite/PerformanceOverlayWidget.hpp>
#include <Kite/EditorTheme.hpp>
#include <imgui.h>

#include <cmath>
#include <iostream>
#include <vector>

namespace {

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    bool Near(float a, float b, float eps = 0.05f) {
        return std::abs(a - b) <= eps;
    }

    bool TestCpuComputation() {
        bool ok = true;
        float pct = -1.0f;

        ok &= Check(Kite::PerformanceOverlayWidget::ComputeSystemCpuPercent(100, 100, 0, 200, 200, 0, pct),
                    "0% idle delta should succeed");
        ok &= Check(Near(pct, 0.0f), "0% busy CPU expected");

        ok &= Check(Kite::PerformanceOverlayWidget::ComputeSystemCpuPercent(1000, 2000, 500, 1050, 2075, 525, pct),
                    "50% busy delta should succeed");
        ok &= Check(Near(pct, 50.0f), "50% busy CPU expected");

        ok &= Check(Kite::PerformanceOverlayWidget::ComputeSystemCpuPercent(500, 500, 100, 500, 560, 140, pct),
                    "100% busy delta should succeed");
        ok &= Check(Near(pct, 100.0f), "100% busy CPU expected");

        ok &= Check(!Kite::PerformanceOverlayWidget::ComputeSystemCpuPercent(100, 100, 100, 100, 100, 100, pct),
                    "Zero total CPU delta must return false");
        ok &= Check(!Kite::PerformanceOverlayWidget::ComputeSystemCpuPercent(200, 200, 100, 100, 300, 100, pct),
                    "Regressing idle ticks must return false");
        return ok;
    }

    bool TestGpuPdhAggregation() {
        bool ok = true;
        const std::vector<Kite::GpuEngineCounterSample> samples = {
            // Different adapter (Intel iGPU) should be ignored when RTX LUID is targeted.
            { "pid_1000_luid_0x00000000_0x0000e89f_phys_0_eng_0_engtype_3d", 85.0 },
            // Two processes sharing RTX LUID 0xfa15 3D engine 0 sum cleanly (24 + 38 = 62%).
            { "pid_11736_luid_0x00000000_0x0000fa15_phys_0_eng_0_engtype_3d", 24.0 },
            { "pid_22400_luid_0x00000000_0x0000fa15_phys_0_eng_0_engtype_3d", 38.0 },
            // Compute engine on same RTX LUID is lower (14%), so max across engines stays 62%.
            { "pid_11736_luid_0x00000000_0x0000fa15_phys_0_eng_1_engtype_Compute", 14.0 },
            // Non-3D/compute video decode engine should be ignored.
            { "pid_11736_luid_0x00000000_0x0000fa15_phys_0_eng_5_engtype_VideoDecode", 95.0 },
        };

        float gpuPct = -1.0f;
        ok &= Check(Kite::PerformanceOverlayWidget::ComputeGpuPercentFromPdhSamples(
                        samples, true, 0x00000000u, 0x0000fa15u, 11736u, gpuPct),
                    "PDH aggregation by target LUID should succeed");
        ok &= Check(Near(gpuPct, 62.0f), "Expected summed 3D engine utilization 62% on target LUID");

        // Fallback to PID when target LUID matches nothing.
        ok &= Check(Kite::PerformanceOverlayWidget::ComputeGpuPercentFromPdhSamples(
                        samples, true, 0x00000000u, 0x12345678u, 11736u, gpuPct),
                    "PDH aggregation should fall back to target PID if LUID missing");
        ok &= Check(Near(gpuPct, 24.0f), "Expected PID fallback utilization 24%");

        return ok;
    }

    bool TestFallbackAndHistory() {
        bool ok = true;
        float occ = 0.0f;
        ok &= Check(Kite::PerformanceOverlayWidget::ComputeFallbackGpuOccupancyPercent(
                        0.010f, 4.0, Kite::DiagnosticValidity::Valid, occ),
                    "Valid GPU frame timing occupancy should succeed");
        ok &= Check(Near(occ, 40.0f), "Expected 40% fallback GPU occupancy");
        ok &= Check(!Kite::PerformanceOverlayWidget::ComputeFallbackGpuOccupancyPercent(
                        0.010f, 4.0, Kite::DiagnosticValidity::Unavailable, occ),
                    "Unavailable GPU timing must reject fallback occupancy");

        Kite::PerformanceOverlayWidget widget;
        Kite::RenderFrameDiagnostics diag{};
        diag.GPUValidity = Kite::DiagnosticValidity::Valid;
        diag.GPUTimeMilliseconds = 5.0;
        diag.TotalCPUTimeMilliseconds = 2.0;

        for (int i = 0; i < 60; ++i) {
            widget.RecordFrame(1.0f / 60.0f, diag);
        }
        for (int i = 0; i < 30; ++i) {
            widget.RecordFrame(1.0f / 30.0f, diag);
        }
        for (int i = 0; i < 60; ++i) {
            widget.RecordFrame(1.0f / 120.0f, diag);
        }

        ok &= Check(widget.GetHistoryCount() == Kite::PerformanceOverlayWidget::kHistoryCapacity,
                    "Circular FPS history must cap at 120 samples");
        std::vector<float> ordered;
        widget.CopyOrderedHistory(ordered);
        ok &= Check(ordered.size() == Kite::PerformanceOverlayWidget::kHistoryCapacity,
                    "Ordered history size must equal 120");
        ok &= Check(Near(ordered.front(), 60.0f, 0.2f), "Oldest retained sample should be from initial 60 FPS window");
        ok &= Check(Near(ordered.back(), 120.0f, 0.2f), "Newest sample should be 120 FPS");

        const auto stats = widget.GetStatsSnapshot();
        ok &= Check(Near(stats.MinFps, 30.0f, 0.2f), "MinFps should reflect 30 FPS dip");
        ok &= Check(Near(stats.MaxFps, 120.0f, 0.2f), "MaxFps should reflect 120 FPS peak");
        ok &= Check(stats.ScaleMaxFps >= 120.0f, "Chart Y scale must cover max FPS");
        ok &= Check(stats.HasGpuPercent && stats.GpuUsesFrameFallback, "Fallback GPU % expected when polling disabled");

        return ok;
    }

    bool TestHeadlessImGuiOverlayDraw() {
        IMGUI_CHECKVERSION();
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280.0f, 720.0f);
        io.DeltaTime = 1.0f / 60.0f;
        unsigned char* pixels = nullptr;
        int w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
        Kite::EditorTheme::ApplyObsidianTheme(ImGui::GetStyle(), 1.0f);

        Kite::PerformanceOverlayWidget widget;
        Kite::RenderFrameDiagnostics diag{};
        diag.GPUValidity = Kite::DiagnosticValidity::Valid;
        diag.GPUTimeMilliseconds = 4.2;
        for (int i = 0; i < 30; ++i) {
            widget.RecordFrame(1.0f / 144.0f, diag);
        }

        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(1280.0f, 720.0f));
        ImGui::Begin("Scene");
        bool open = true;
        const ImVec4 rect = widget.DrawViewportOverlay(ImVec2(0.0f, 0.0f), ImVec2(1280.0f, 720.0f), &open);
        widget.SetHardwarePollingEnabled(false);
        widget.Shutdown();
        ImGui::End();
        ImGui::Render();
        ImGui::DestroyContext(ctx);

        bool ok = true;
        ok &= Check(open, "Overlay open flag should remain true");
        ok &= Check(rect.z > rect.x && rect.w > rect.y, "Overlay must report valid positive screen bounds");
        const float cardW = rect.z - rect.x;
        const float cardH = rect.w - rect.y;
        ok &= Check(cardW >= 200.0f && cardW <= 220.0f, "Overlay width must remain compact (~212px)");
        ok &= Check(cardH >= 75.0f && cardH <= 130.0f, "Overlay height must remain compact");
        ok &= Check(rect.z <= 1280.0f && rect.x >= 1000.0f && rect.y >= 0.0f && rect.w <= 160.0f,
                    "Overlay must stay tucked cleanly into viewport top-right corner");
        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= TestCpuComputation();
    ok &= TestGpuPdhAggregation();
    ok &= TestFallbackAndHistory();
    ok &= TestHeadlessImGuiOverlayDraw();
    if (!ok) {
        std::cerr << "KitePerformanceOverlayTests FAILED\n";
        return 1;
    }
    std::cout << "[PASS] All KitePerformanceOverlayTests checks passed.\n";
    return 0;
}
