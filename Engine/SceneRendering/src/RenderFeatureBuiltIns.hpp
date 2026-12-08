#pragma once

#include <Kite/RenderFeature.hpp>
#include <memory>

namespace Kite::Detail {

    std::unique_ptr<IRenderFeature> CreateVirtualShadowFeature();
    std::unique_ptr<IRenderFeature> CreateVisibilityGeometryFeature();
    std::unique_ptr<IRenderFeature> CreateRayTracingFeature();
    std::unique_ptr<IRenderFeature> CreateForwardOpaqueFeature();
    std::unique_ptr<IRenderFeature> CreateLightingReflectionsFeature();
    std::unique_ptr<IRenderFeature> CreateAtmospherePostFeature();
    std::unique_ptr<IRenderFeature> CreateVFXFeature();

} // namespace Kite::Detail
