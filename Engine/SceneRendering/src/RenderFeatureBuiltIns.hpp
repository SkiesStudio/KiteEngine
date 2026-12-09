#pragma once

#include <Kite/RenderFeature.hpp>
#include <memory>

namespace Kite::Detail {

    std::unique_ptr<IRenderFeature> CreateVirtualShadowFeature();
    std::unique_ptr<IRenderFeature> CreateTerrainClipmapFeature();
    std::unique_ptr<IRenderFeature> CreateVisibilityGeometryFeature();
    std::unique_ptr<IRenderFeature> CreateRayTracingFeature();
    std::unique_ptr<IRenderFeature> CreateForwardOpaqueFeature();
    std::unique_ptr<IRenderFeature> CreateLightingReflectionsFeature();
    std::unique_ptr<IRenderFeature> CreateVFXFeature();
    std::unique_ptr<IRenderFeature> CreateWaterFeature();
    std::unique_ptr<IRenderFeature> CreateAtmospherePostFeature();

} // namespace Kite::Detail
