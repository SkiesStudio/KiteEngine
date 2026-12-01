#pragma once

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
        static VFXHlslGenerateResult GenerateComputeShader(const VFXCompiledEmitterIR& ir);

        static std::vector<VFXShaderPrewarmDescriptor> ExportPrewarmDescriptors(
            const ParticleEffectDefinition& effect,
            std::vector<VFXGraphDiagnostic>* outDiagnostics = nullptr);
    };

} // namespace Kite
