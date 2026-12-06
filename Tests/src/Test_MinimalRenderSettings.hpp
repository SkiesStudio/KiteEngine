#pragma once

#include <Kite/SceneRenderSettings.hpp>

namespace Kite::TestSupport {

    // Legacy minimal offscreen test baseline (pre-M30 all-off optional post/GI/VSM toggles).
    // Tests that manually build an explicit minimal RHIViewTargetDesc (e.g. without GTAO, Bloom,
    // AutoExposure, PlanarReflections, VolumetricFog, TAA, or VSM) start from this baseline and opt
    // into only the specific features validated by that test.
    inline SceneRenderSettings MakeMinimalRenderSettings() {
        SceneRenderSettings s{};
        s.EnableToneMapping = false;
        s.EnableFXAA = false;
        s.EnableGTAO = false;
        s.EnableContactShadows = false;
        s.EnableSSR = false;
        s.EnablePlanarReflections = false;
        s.EnableVolumetricFog = false;
        s.EnableDDGI = false;
        s.EnableBloom = false;
        s.EnableAutoExposure = false;
        s.EnableTAA = false;
        s.EnableClusteredLighting = false;
        s.EnableBindlessMaterials = false;
        s.EnableVirtualShadowMaps = false;
        s.ReflectionCaptureMaxProbesPerFrame = 1u;
        s.ReflectionCaptureMaxFacesPerFrame = 6u;
        s.QualityPreset = RenderQualityPreset::Custom;
        return s;
    }

} // namespace Kite::TestSupport
