#pragma once
#include <Kite/Export.hpp>
#include <cstdint>
#include <string>
#include <string_view>

namespace Kite::RHI {
    struct RHIShaderResourceBinding;
    struct RHIShaderConstantBuffer;
    struct RHIShaderReflection;
    struct RHIAutoPipelineLayout;
}

namespace Kite {
    // Embeds the same PBR BRDF source used by ForwardPBR. No disk includes are
    // required at runtime; graph declarations/evaluation contain only surface logic.
    KITE_API std::string AssembleMaterialSurfaceShader(std::string_view declarations, std::string_view surfaceFunction);
    KITE_API std::string AssembleVisMaterialGraphEvaluateShader(std::string_view declarations, std::string_view surfaceFunction);
    KITE_API std::string AssembleVisBufferWPORasterShader(std::string_view declarations, std::string_view wpoFunction);
    KITE_API std::string AssembleVisBufferWPOMeshShader(std::string_view declarations, std::string_view wpoFunction);
    KITE_API std::string AssembleVisBufferStage1ExtractWPOShader(std::string_view declarations, std::string_view wpoFunction);
    // Reserved lighting/visibility inputs are supplied by the renderer, never
    // exposed as editable material properties. Keep physical reflection intact.
    bool IsMaterialSurfaceEngineResource(const RHI::RHIShaderResourceBinding& resource);
    bool IsMaterialSurfaceEngineBuffer(const RHI::RHIShaderConstantBuffer& buffer);
    bool ValidateMaterialSurfaceEngineBuffers(const RHI::RHIShaderReflection& reflection, std::string& diagnostic);
    void StripMaterialSurfaceEngineBindings(RHI::RHIShaderReflection& editableReflection);
    uint32_t ComputeAutoPipelineLayoutRootDwords(const RHI::RHIAutoPipelineLayout& layout);
}
