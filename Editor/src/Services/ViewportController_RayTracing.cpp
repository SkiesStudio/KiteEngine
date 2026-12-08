#include "EditorLayer.hpp"
#include <Kite/EditorTheme.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <imgui.h>
#include <algorithm>

void EditorLayer::RenderRayTracingFXSection(bool& fxChanged,
                                            bool& rtPresetSelected,
                                            void (*fxTooltip)(const char*)) {
    ImGui::Separator();
    ImGui::TextColored(Kite::EditorTheme::AccentPrimaryHover, "Hardware Ray Tracing 2.0 (M47)");

    const auto& rhiCaps = Kite::RHI::RHIDevice::Get().GetCapabilities();
    if (!rhiCaps.IsRayTracingSupported || !rhiCaps.SupportsRayQuery || !rhiCaps.SupportsShaderModel66) {
        ImGui::TextDisabled("Hardware RayQuery SM6.6 unavailable on active GPU; raster fallback enforced.");
    } else {
        ImGui::TextDisabled("GPU Tier %u | RayQuery SM6.6 Ready", rhiCaps.RayTracingTier);
    }

    static constexpr const char* kRTPresetLabels[] = { "Off", "Medium", "High", "Ultra", "Custom" };
    int rtPresetIdx = std::clamp(m_RTQualityPreset, 0, 4);
    if (ImGui::Combo("RT Quality Preset##FXRTPreset", &rtPresetIdx, kRTPresetLabels, 5) && rtPresetIdx != 4) {
        RenderFXOverride fx;
        fx.RTQualityPreset = rtPresetIdx;
        ApplyRenderFXOverride(fx);
        fxChanged = true;
        rtPresetSelected = true;
    }
    fxTooltip("One-click Hardware Ray Tracing 2.0 tiers: Off (raster), Medium (RT Shadows 1 spp), High (RT Shadows 2 spp + RT Reflections), Ultra (RT Shadows 4 spp + RT Reflections + 400m).");

    if (ImGui::Checkbox("Enable Hardware Ray Tracing", &m_EnableRayTracing)) {
        fxChanged = true;
    }
    fxTooltip("Master gate for BLAS/TLAS acceleration structure build and RayQuery effects.");

    ImGui::BeginDisabled(!m_EnableRayTracing);
    if (ImGui::Checkbox("RT Shadows (Sun + Local)", &m_EnableRTShadows)) {
        fxChanged = true;
    }
    fxTooltip("Hardware RayQuery shadows with physical SolarAngularRadius penumbra and SVGF denoising.");

    if (ImGui::SliderInt("RT Shadow SPP", &m_RTShadowSamples, 1, 8)) {
        m_RTShadowSamples = std::clamp(m_RTShadowSamples, 1, 8);
        fxChanged = true;
    }
    fxTooltip("Shadow rays per pixel traced per frame before temporal SVGF accumulation.");

    bool rtReflEnabled = m_EnableRTReflections && (m_SSRBackend == static_cast<int>(Kite::SSRBackendMode::RTReflection));
    if (ImGui::Checkbox("RT Reflections (Off-Screen Bounce)", &rtReflEnabled)) {
        m_EnableRTReflections = rtReflEnabled;
        m_SSRBackend = rtReflEnabled ? static_cast<int>(Kite::SSRBackendMode::RTReflection)
                                     : static_cast<int>(Kite::SSRBackendMode::StochasticHiZ);
        if (rtReflEnabled) m_EnableSSR = true;
        fxChanged = true;
    }
    fxTooltip("Routes indirect glossy reflections from Screen-Space Hi-Z to Hardware RayQuery RT Reflections.");

    if (ImGui::SliderFloat("RT Max Ray Distance (m)", &m_RayTracingMaxDistance, 16.0f, 1000.0f, "%.0f m")) {
        m_RayTracingMaxDistance = std::clamp(m_RayTracingMaxDistance, 16.0f, 4000.0f);
        fxChanged = true;
    }
    fxTooltip("Maximum TLAS cull and ray traversal distance around the active view.");
    ImGui::EndDisabled();

    if (ImGui::Checkbox("Force RT Raster Fallback", &m_ForceRayTracingRasterFallback)) {
        fxChanged = true;
    }
    fxTooltip("Diagnostic gate forcing non-RT raster fallbacks (VSM/CSM, Stochastic Hi-Z SSR, Raster DDGI) on RT hardware.");

    {
        static constexpr const char* kRTDebugLabels[] = {
            "None",
            "AS Bounds & Triangles",
            "Ray Hit Distance",
            "RT Shadow Mask",
            "RT Reflections",
            "RT-DDGI Irradiance"
        };
        static_assert(std::size(kRTDebugLabels) == Kite::kRTDebugViewModeCount,
                      "kRTDebugLabels must match kRTDebugViewModeCount");
        int rtDbgIdx = static_cast<int>(m_RTDebugView);
        if (ImGui::Combo("Ray Tracing Debug View", &rtDbgIdx, kRTDebugLabels,
                         static_cast<int>(Kite::kRTDebugViewModeCount))) {
            m_RTDebugView = static_cast<Kite::RTDebugViewMode>(
                std::clamp(rtDbgIdx, 0, static_cast<int>(Kite::kRTDebugViewModeCount) - 1));
        }
        fxTooltip("Inspect TLAS bounds/wireframes, primary ray hit distance, RT shadow mask, RT reflections, or RT-DDGI volume irradiance in the viewport.");
    }
}

void EditorLayer::ApplyRayTracingFXOverride(const RenderFXOverride& state) {
    if (state.RTQualityPreset.has_value()) {
        const auto rtPreset = static_cast<Kite::RayTracingQualityPreset>(std::clamp(*state.RTQualityPreset, 0, 4));
        if (rtPreset != Kite::RayTracingQualityPreset::Custom) {
            Kite::SceneRenderSettings s = m_LastRenderSettings;
            Kite::ApplyRayTracingPreset(s, rtPreset);
            m_RTQualityPreset = static_cast<int>(rtPreset);
            m_EnableRayTracing = s.EnableRayTracing;
            m_ForceRayTracingRasterFallback = s.ForceRayTracingRasterFallback;
            m_EnableRTShadows = s.EnableRTShadows;
            m_EnableRTReflections = s.EnableRTReflections;
            m_EnableSSR = s.EnableSSR;
            m_SSRBackend = static_cast<int>(s.SSRBackend);
            m_RTShadowSamples = static_cast<int>(s.RTShadowSamplesPerPixel);
            m_RayTracingMaxDistance = s.RayTracingMaxDistance;
        } else {
            m_RTQualityPreset = 4;
        }
    }
    if (state.RayTracing.has_value()) m_EnableRayTracing = *state.RayTracing;
    if (state.RTShadows.has_value()) m_EnableRTShadows = *state.RTShadows;
    if (state.RTReflections.has_value()) {
        m_EnableRTReflections = *state.RTReflections;
        m_SSRBackend = *state.RTReflections ? static_cast<int>(Kite::SSRBackendMode::RTReflection)
                                            : static_cast<int>(Kite::SSRBackendMode::StochasticHiZ);
        if (*state.RTReflections) m_EnableSSR = true;
    }
    if (state.SSRBackend.has_value()) m_SSRBackend = std::clamp(*state.SSRBackend, 0, 1);
    if (state.RTForceFallback.has_value()) m_ForceRayTracingRasterFallback = *state.RTForceFallback;
    if (state.RTShadowSamples.has_value()) m_RTShadowSamples = std::clamp(*state.RTShadowSamples, 1, 8);
    if (state.RayTracingMaxDistance.has_value()) {
        m_RayTracingMaxDistance = std::clamp(*state.RayTracingMaxDistance, 16.0f, 4000.0f);
    }
    if (state.RTDebugView.has_value()) {
        m_RTDebugView = static_cast<Kite::RTDebugViewMode>(
            std::clamp(*state.RTDebugView, 0, static_cast<int>(Kite::kRTDebugViewModeCount) - 1));
    }
}
