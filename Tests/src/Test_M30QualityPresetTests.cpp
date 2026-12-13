#include <Kite/RenderQualityPreset.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectRenderSettingsSync.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderCapabilities.hpp>
#include <cmath>
#include <iostream>
#include <string>

namespace {

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    bool ContainsCI(const std::string& hay, const std::string& needle) {
        if (needle.empty()) return true;
        if (hay.size() < needle.size()) return false;
        for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
            bool match = true;
            for (size_t j = 0; j < needle.size(); ++j) {
                const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(hay[i + j])));
                const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(needle[j])));
                if (a != b) {
                    match = false;
                    break;
                }
            }
            if (match) return true;
        }
        return false;
    }

} // namespace

int main() {
    using namespace Kite;
    bool ok = true;

    // 1. Production SceneRenderSettings defaults match RenderQualityPreset::High verbatim
    SceneRenderSettings defaults{};
    ok &= Check(defaults.QualityPreset == RenderQualityPreset::High,
                "Default SceneRenderSettings.QualityPreset must be High");
    ok &= Check(DetectRenderQualityPreset(defaults) == RenderQualityPreset::High,
                "Default SceneRenderSettings{} must round-trip as RenderQualityPreset::High");
    ok &= Check(defaults.EnableToneMapping && defaults.ToneMappingMode == 0,
                "Default SceneRenderSettings must enable ACES Filmic tone mapping (ToneMappingMode=0)");
    ok &= Check(defaults.EnableTAA && !defaults.EnableFXAA,
                "High default must enable TAA and disable FXAA");
    ok &= Check(defaults.EnableGTAO && defaults.GTAOSliceCount == 8u && defaults.GTAOStepCount == 7u,
                "High default must configure GTAO 8x7");
    ok &= Check(defaults.EnableContactShadows && defaults.ContactShadowSteps == 16u &&
                defaults.EnableSSR && defaults.SSRMaxSteps == 64u &&
                defaults.EnablePlanarReflections && std::abs(defaults.PlanarReflectionResolutionScale - 0.50f) < 1e-4f,
                "High default must enable ContactShadows, SSR, and PlanarReflections (0.50)");
    ok &= Check(defaults.EnableVolumetricFog && defaults.FogQuality == FroxelFogQuality::High &&
                defaults.EnableBloom && defaults.EnableAutoExposure,
                "High default must enable High Fog, Bloom, and AutoExposure");
    ok &= Check(defaults.EnableClusteredLighting && defaults.EnableBindlessMaterials && defaults.EnableDecals,
                "High default must enable ClusteredLighting, BindlessMaterials, and Decals");
    ok &= Check(defaults.EnableVirtualShadowMaps && defaults.VSMPhysicalPoolBudgetMB == 64u &&
                defaults.VSMDirectionalClipmapCount == 4u && defaults.VSMFilter == VSMFilterMode::SoftPCF,
                "High default must enable VSM (4 clipmaps, 64 MB, SoftPCF)");
    ok &= Check(std::abs(defaults.RenderScale - 1.0f) < 1e-4f && !defaults.EnableDDGI && !defaults.EnableRayTracing,
                "High default must use RenderScale=1.0, DDGI=false, RayTracing=false");

    // 2. All 4 presets round-trip cleanly + single-field mutation flips to Custom
    for (RenderQualityPreset preset : {
             RenderQualityPreset::Low,
             RenderQualityPreset::Medium,
             RenderQualityPreset::High,
             RenderQualityPreset::Ultra }) {
        SceneRenderSettings s{};
        ApplyRenderQualityPreset(s, preset, false);
        ok &= Check(DetectRenderQualityPreset(s) == preset,
                    "ApplyRenderQualityPreset must round-trip through DetectRenderQualityPreset");
    }

    SceneRenderSettings sLow{};
    ApplyRenderQualityPreset(sLow, RenderQualityPreset::Low, true);
    ok &= Check(!sLow.EnableVirtualShadowMaps && !sLow.EnableDecals &&
                !sLow.EnableBloom && !sLow.EnableAutoExposure &&
                sLow.EnableFXAA && !sLow.EnableTAA &&
                std::abs(sLow.RenderScale - 0.75f) < 1e-4f &&
                !sLow.EnableDDGI &&
                !sLow.EnableNaniteTessellation,
                "Low preset must match M30 Architecture §4.5 calibration, disable tessellation, and ignore DDGI opt-in");

    SceneRenderSettings sMedium{};
    ApplyRenderQualityPreset(sMedium, RenderQualityPreset::Medium);
    ok &= Check(!sMedium.EnableVirtualShadowMaps && sMedium.EnableDecals &&
                sMedium.EnableBloom && sMedium.EnableAutoExposure &&
                sMedium.EnableFXAA && !sMedium.EnableTAA &&
                std::abs(sMedium.RenderScale - 0.85f) < 1e-4f &&
                sMedium.EnableNaniteTessellation &&
                std::abs(sMedium.NaniteTessellationTargetEdgePx - 4.0f) < 1e-4f &&
                sMedium.NaniteTessellationMaxSubdiv == 3u &&
                std::abs(sMedium.NaniteTessellationFadeEnd - 16.0f) < 1e-4f,
                "Medium preset must match M30 Architecture §4.5 calibration and medium tessellation budget");

    SceneRenderSettings sHigh{};
    ApplyRenderQualityPreset(sHigh, RenderQualityPreset::High);
    ok &= Check(sHigh.EnableNaniteTessellation &&
                std::abs(sHigh.NaniteTessellationTargetEdgePx - 2.0f) < 1e-4f &&
                sHigh.NaniteTessellationMaxSubdiv == 4u &&
                std::abs(sHigh.NaniteTessellationFadeEnd - 24.0f) < 1e-4f,
                "High preset must apply high tessellation budget");

    SceneRenderSettings sUltra{};
    ApplyRenderQualityPreset(sUltra, RenderQualityPreset::Ultra, true);
    ok &= Check(sUltra.EnableVirtualShadowMaps && sUltra.VSMPhysicalPoolBudgetMB == 96u &&
                sUltra.VSMDirectionalClipmapCount == 6u && sUltra.VSMFilter == VSMFilterMode::PCSS &&
                sUltra.EnableDDGI && DetectRenderQualityPreset(sUltra) == RenderQualityPreset::Ultra &&
                sUltra.EnableNaniteTessellation &&
                std::abs(sUltra.NaniteTessellationTargetEdgePx - 1.5f) < 1e-4f &&
                sUltra.NaniteTessellationMaxSubdiv == 5u &&
                std::abs(sUltra.NaniteTessellationFadeEnd - 36.0f) < 1e-4f,
                "Ultra preset must allow optional DDGI opt-in, ultra tessellation budget, and preserve Ultra detection");

    // Mutate single new M30 fields away from High -> must detect Custom
    {
        SceneRenderSettings m = defaults;
        m.EnableDecals = false;
        ok &= Check(DetectRenderQualityPreset(m) == RenderQualityPreset::Custom,
                    "Disabling Decals must switch detected preset to Custom");
    }
    {
        SceneRenderSettings m = defaults;
        m.EnableVirtualShadowMaps = false;
        ok &= Check(DetectRenderQualityPreset(m) == RenderQualityPreset::Custom,
                    "Disabling VSM on High must switch detected preset to Custom");
    }
    {
        SceneRenderSettings m = defaults;
        m.RenderScale = 0.75f;
        ok &= Check(DetectRenderQualityPreset(m) == RenderQualityPreset::Custom,
                    "Changing RenderScale on High must switch detected preset to Custom");
    }
    {
        SceneRenderSettings m = defaults;
        m.ToneMappingMode = 1;
        ok &= Check(DetectRenderQualityPreset(m) == RenderQualityPreset::Custom,
                    "Changing ToneMappingMode on High must switch detected preset to Custom");
    }

    // 3. ProjectRenderSettings defaults round-trip into High SceneRenderSettings
    ProjectRenderSettings projDefaults{};
    SceneRenderSettings synced{};
    RenderSettingsSync::ApplyToSceneSettings(projDefaults, synced, std::nullopt, true, std::nullopt, false, std::nullopt);
    ok &= Check(DetectRenderQualityPreset(synced) == RenderQualityPreset::High,
                "Default ProjectRenderSettings with authored fog must map to High SceneRenderSettings");

    ProjectRenderSettings projRoundTrip{};
    RenderSettingsSync::SyncFromSceneSettings(sLow, projRoundTrip);
    SceneRenderSettings lowRoundTrip{};
    RenderSettingsSync::ApplyToSceneSettings(projRoundTrip, lowRoundTrip, std::nullopt, true, std::nullopt, false, std::nullopt);
    ok &= Check(DetectRenderQualityPreset(lowRoundTrip) == RenderQualityPreset::Low,
                "ProjectRenderSettingsSync must round-trip Low preset including VSM/Decals/RenderScale");

    // 4. Budget reports & capabilities have zero stale OpenGL/M15 copy and accurate VSM pool bytes
    const auto d3dPolicy = RenderBackendPolicy::FromBackend(RendererBackendType::ModernRHI_D3D12);
    const auto nonePolicy = RenderBackendPolicy::FromBackend(RendererBackendType::None);

    const auto reportLow = ComputeRenderQualityBudgetReport(1920u, 1080u, sLow, &d3dPolicy);
    const auto reportMed = ComputeRenderQualityBudgetReport(1920u, 1080u, sMedium, &d3dPolicy);
    const auto reportHigh = ComputeRenderQualityBudgetReport(1920u, 1080u, defaults, &d3dPolicy);
    const auto reportUltra = ComputeRenderQualityBudgetReport(1920u, 1080u, sUltra, &d3dPolicy);
    const auto reportNone = ComputeRenderQualityBudgetReport(1920u, 1080u, defaults, &nonePolicy);

    ok &= Check(reportLow.VSMPoolMemoryBytes == 0ull && reportMed.VSMPoolMemoryBytes == 0ull,
                "Low/Medium VSM pool bytes must be 0 when VSM is disabled");
    ok &= Check(reportHigh.VSMPoolMemoryBytes == 64ull * 1024ull * 1024ull,
                "High VSM pool bytes must be 64 MiB");
    ok &= Check(reportUltra.VSMPoolMemoryBytes == ComputeVSMPhysicalPoolConfig(sUltra.VSMPhysicalPoolBudgetMB).PoolBytes &&
                reportUltra.VSMPoolMemoryBytes == 64ull * 1024ull * 1024ull,
                "Ultra VSM pool bytes under 96 MB budget ceiling must resolve to 4096x4096 (64 MiB)");
    ok &= Check(reportHigh.RayTracingPolicy == "Deferred (M16 Ray Tracing fallback)",
                "RayTracingPolicy must state Deferred (M16 Ray Tracing fallback)");
    ok &= Check(!ContainsCI(reportNone.DDGIPolicy, "OpenGL") &&
                !ContainsCI(reportNone.Summary, "OpenGL") &&
                !ContainsCI(reportHigh.RayTracingPolicy, "M15") &&
                !ContainsCI(reportHigh.Summary, "OpenGL"),
                "ComputeRenderQualityBudgetReport must contain zero stale OpenGL or M15 copy");

    const auto capsD3D = QueryRendererCapabilities(RendererBackendType::ModernRHI_D3D12);
    ok &= Check(!ContainsCI(capsD3D.AdvancedFeatureDiagnostic, "later rendering package") &&
                ContainsCI(capsD3D.AdvancedFeatureDiagnostic, "M30"),
                "QueryRendererCapabilities diagnostic must reflect M30 Tier-A status");

    if (!ok) {
        return 1;
    }
    std::cout << "[PASS] KiteM30QualityPresetTests (all preset, sync, budget, and copy checks passed)\n";
    return 0;
}
