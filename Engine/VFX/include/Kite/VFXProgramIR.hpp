#pragma once
#include <Kite/Export.hpp>

#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/VFXGraph.hpp>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

    struct VFXGraphDiagnostic {
        VFXDiagnosticSeverity Severity = VFXDiagnosticSeverity::Error;
        uint64_t SemanticRevision = 0;
        std::string EmitterId;
        std::string NodeId;
        std::string PinId;
        std::string Code;
        std::string Message;

        bool operator==(const VFXGraphDiagnostic&) const = default;
    };

    struct VFXIrInstruction {
        uint32_t Reg = 0;
        VFXGraphNodeKind Op = VFXGraphNodeKind::Constant;
        VFXGraphPinType OutType = VFXGraphPinType::Float;
        VFXGraphPinType InTypeA = VFXGraphPinType::Float;
        VFXGraphPinType InTypeB = VFXGraphPinType::Float;
        int32_t SrcA = -1;
        int32_t SrcB = -1;
        int32_t SrcC = -1;
        int32_t SrcD = -1;
        uint32_t SubIndex = 0;
        glm::vec4 ConstVec{0.0f};
        bool ConstBool = false;
        int32_t ConstInt = 0;
    };

    struct VFXIrStageProgram {
        std::vector<VFXIrInstruction> Instructions;

        // Initialize sinks
        int32_t RegPositionOffset = -1;
        int32_t RegVelocityOffset = -1;
        int32_t RegSizeOverride = -1;
        int32_t RegColorOverride = -1;

        // Update sinks
        int32_t RegAccelOffset = -1;
        int32_t RegSizeScale = -1;
        int32_t RegColorMultiply = -1;
        int32_t RegKillCondition = -1;
        int32_t RegCustomData = -1;

        bool HasAnySink() const {
            return RegPositionOffset >= 0 || RegVelocityOffset >= 0 || RegSizeOverride >= 0 ||
                   RegColorOverride >= 0 || RegAccelOffset >= 0 || RegSizeScale >= 0 ||
                   RegColorMultiply >= 0 || RegKillCondition >= 0 || RegCustomData >= 0;
        }
    };

    inline constexpr uint32_t kVFXMaxExposedParamSlots = 16u;

    struct VFXExposedParamBinding {
        std::string ParamId;
        VFXValueType Type = VFXValueType::Float;
        uint32_t SlotIndex = 0u;
        glm::vec4 DefaultPacked{0.0f};
    };

    struct VFXCompiledEmitterIR {
        std::string EmitterId;
        uint64_t SemanticRevision = 0;
        uint64_t StructuralHash = 0;
        std::string PrewarmKey;
        bool UsesCustomShader = false;
        bool Valid = false;
        VFXIrStageProgram InitStage;
        VFXIrStageProgram UpdateStage;
        std::vector<VFXExposedParamBinding> ExposedParamBindings;
        VFXLutAtlas BakedGraphLut{128u};
    };

    struct VFXIrEvalContext {
        glm::vec3 Position{0.0f};
        glm::vec3 Velocity{0.0f};
        float Size = 1.0f;
        glm::vec4 Color{1.0f};
        float Age = 0.0f;
        float Lifetime = 1.0f;
        float SimTime = 0.0f;
        float DeltaTime = 1.0f / 60.0f;
        uint32_t InstanceSeed = 1u;
        uint32_t EmitterSalt = 1u;
        uint32_t ParticleUID = 0u;
    };

    struct VFXIrInitOutputs {
        bool HasPositionOffset = false;
        bool HasVelocityOffset = false;
        bool HasSizeOverride = false;
        bool HasColorOverride = false;
        glm::vec3 PositionOffset{0.0f};
        glm::vec3 VelocityOffset{0.0f};
        float SizeOverride = 1.0f;
        glm::vec4 ColorOverride{1.0f};
    };

    struct VFXIrUpdateOutputs {
        bool HasAccelOffset = false;
        bool HasSizeScale = false;
        bool HasColorMultiply = false;
        bool HasKill = false;
        bool HasCustomData = false;
        glm::vec3 AccelOffset{0.0f};
        float SizeScale = 1.0f;
        glm::vec4 ColorMultiply{1.0f};
        bool Kill = false;
        glm::vec4 CustomData{0.0f};
    };

    class VFXEffectCompiler {
    public:
        KITE_API static glm::vec4 PackExposedParamValue(const VFXTypedValue& val);
        KITE_API static std::vector<VFXExposedParamBinding> BuildExposedParamBindings(const ParticleEffectDefinition& effect);

        KITE_API static bool CollectGraphLutAtlas(const ParticleEffectDefinition& effect,
                                                  const EmitterDefinition& emitter,
                                                  VFXLutAtlas& outAtlas,
                                                  std::unordered_map<std::string, uint32_t>* outNodeRowMap = nullptr);

        KITE_API static bool AppendGraphLutAtlas(const ParticleEffectDefinition& effect,
                                                 const VFXEmitterGraph& graph,
                                                 VFXLutAtlas& inOutAtlas,
                                                 uint32_t* outBaseRow = nullptr,
                                                 std::unordered_map<std::string, uint32_t>* outNodeRowMap = nullptr);

        KITE_API static bool CompileEmitter(const ParticleEffectDefinition& effect,
                                   const EmitterDefinition& emitter,
                                   uint64_t semanticRevision,
                                   VFXCompiledEmitterIR& outIR,
                                   std::vector<VFXGraphDiagnostic>& outDiagnostics);

        KITE_API static uint64_t ComputeStructuralHash(const ParticleEffectDefinition& effect,
                                              const EmitterDefinition& emitter);

        KITE_API static VFXIrInitOutputs EvaluateInitializeCpu(const VFXCompiledEmitterIR& ir,
                                                      const VFXIrEvalContext& ctx);
        KITE_API static VFXIrUpdateOutputs EvaluateUpdateCpu(const VFXCompiledEmitterIR& ir,
                                                    const VFXIrEvalContext& ctx);
    };

} // namespace Kite
