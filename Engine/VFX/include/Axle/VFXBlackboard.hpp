#pragma once

#include <Axle/ParticleEffectDefinition.hpp>
#include <Axle/ParticleEffectSerializer.hpp>
#include <Axle/VFXSchemaTypes.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace Axle {

    struct VFXResolvedParameter {
        std::string ParamId;
        VFXValueType Type = VFXValueType::Float;
        VFXTypedValue Value;
        bool IsOverridden = false;

        bool operator==(const VFXResolvedParameter&) const = default;
    };

    struct VFXResolvedBlackboard {
        std::vector<VFXResolvedParameter> Entries;

        const VFXResolvedParameter* Find(std::string_view paramId) const;
        bool GetValue(std::string_view paramId, VFXTypedValue& outValue) const;
        bool operator==(const VFXResolvedBlackboard&) const = default;
    };

    class VFXBlackboard {
    public:
        static VFXValueType ExpectedValueType(VFXBindableTarget target);

        static void Resolve(const ParticleEffectDefinition& authoredDef,
                            const VFXParameterOverrides& overrides,
                            VFXResolvedBlackboard& outResolved,
                            std::vector<VFXDiagnostic>* outDiagnostics = nullptr);

        static void ApplyToDefinition(const ParticleEffectDefinition& authoredDef,
                                      const VFXResolvedBlackboard& resolved,
                                      ParticleEffectDefinition& outEffectiveDef);
    };

} // namespace Axle
