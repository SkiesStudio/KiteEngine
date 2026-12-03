#pragma once
#include <Kite/Export.hpp>

#include <Kite/VFXProgramIR.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace Kite {

    struct VFXShaderPrewarmDescriptor {
        std::string PrewarmKey;
        uint64_t StructuralHash = 0;
        std::string EmitterId;
        bool RequiresCustomShader = false;
        std::vector<std::string> EntryPoints;
        std::string HlslSource;
    };

    struct VFXHlslGenerateResult {
        bool Success = false;
        std::string PrewarmKey;
        uint64_t StructuralHash = 0;
        std::string HlslSource;
        std::string Error;
    };

    class VFXHlslGenerator {
    public:
        KITE_API static VFXHlslGenerateResult GenerateComputeShader(const VFXCompiledEmitterIR& ir);

        KITE_API static std::vector<VFXShaderPrewarmDescriptor> ExportPrewarmDescriptors(
            const ParticleEffectDefinition& effect,
            std::vector<VFXGraphDiagnostic>* outDiagnostics = nullptr);
    };

} // namespace Kite
