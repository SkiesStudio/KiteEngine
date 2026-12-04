#pragma once
#include <Kite/ResolvedSurface.hpp>
#include <Kite/MaterialBindingPlan.hpp>

namespace Kite {
    struct ResolvedShaderSurface {
        ResolvedSurface Surface;
        PackedMaterialResultData Constants;
        std::vector<TextureRequest> Textures;
    };
    using ShaderSurfaceResult = std::variant<ResolvedShaderSurface, MaterialBindingError>;

    // Transactional, CPU-only binding resolution. Material-owned engine uniforms
    // always come from base; view-owned matrices/light data come from view.
    // Shader generation identifies immutable code/layout, excluding camera state.
    ShaderSurfaceResult ResolveShaderSurface(const ResolvedSurface& base,
        SurfaceEvaluation evaluation, uint64_t shaderGeneration,
        const MaterialBindingPlan& plan, const EngineMaterialValues& view,
        std::span<const ShaderPropertyInstance> savedValues);
    // Fold actual path-cache/fallback generations into identity only after
    // resource preparation succeeds. This detects same-path texture reloads.
    bool FinalizeSurfaceTextureBindings(ResolvedSurface& surface,
        std::span<const std::shared_ptr<const RHI::RHITexture>> textures, uint32_t effectiveTextureFlags);
    bool FinalizeSurfaceTextureBindings(ResolvedSurface& surface,
        std::span<const std::shared_ptr<const RHI::RHITexture>> textures,
        std::span<const TextureRequest> requests,
        uint32_t effectiveTextureFlags);
}
