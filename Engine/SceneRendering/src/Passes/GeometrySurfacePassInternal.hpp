#pragma once

#include "GeometrySurfacePass.hpp"
#include "ForwardOpaquePass.hpp"
#include "SceneDrawListBuilder.hpp"
#include "SceneFrameState.hpp"
#include "VFXTranslucentPass.hpp"
#include <Kite/RenderContracts.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <algorithm>
#include <glm/gtc/matrix_inverse.hpp>


namespace Kite::Passes::Detail {
    using namespace RHI;
    inline constexpr uint32_t kGeometryForwardTextureCount = static_cast<uint32_t>(RHITextureSlot::Count) + 7;
} // namespace Kite::Passes::Detail
