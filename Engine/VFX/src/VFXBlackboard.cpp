#include <Axle/VFXBlackboard.hpp>
#include <algorithm>
#include <cmath>

namespace Axle {

    namespace {
        bool IsFiniteTypedValue(const VFXTypedValue& val) {
            switch (val.Type) {
                case VFXValueType::Bool:
                case VFXValueType::Int:
                    return true;
                case VFXValueType::Float:
                    return std::isfinite(val.VecVal.x);
                case VFXValueType::Vec2:
                    return std::isfinite(val.VecVal.x) && std::isfinite(val.VecVal.y);
                case VFXValueType::Vec3:
                    return std::isfinite(val.VecVal.x) && std::isfinite(val.VecVal.y) && std::isfinite(val.VecVal.z);
                case VFXValueType::Vec4:
                case VFXValueType::Color:
                    return std::isfinite(val.VecVal.x) && std::isfinite(val.VecVal.y) &&
                           std::isfinite(val.VecVal.z) && std::isfinite(val.VecVal.w);
            }
            return true;
        }

        VFXTypedValue ClampParameterValue(const VFXExposedParameter& param, VFXTypedValue value) {
            if (param.HasRange) {
                if (param.Type == VFXValueType::Float) {
                    value.VecVal.x = std::clamp(value.VecVal.x, param.MinRange, param.MaxRange);
                } else if (param.Type == VFXValueType::Int) {
                    const int32_t lo = static_cast<int32_t>(std::ceil(param.MinRange));
                    const int32_t hi = static_cast<int32_t>(std::floor(param.MaxRange));
                    if (lo <= hi) {
                        value.IntVal = std::clamp(value.IntVal, lo, hi);
                    }
                }
            }
            return value;
        }

        void ApplyTargetValue(EmitterDefinition& emitter, VFXBindableTarget target, const VFXTypedValue& val) {
            auto& cfg = emitter.Config;
            switch (target) {
                case VFXBindableTarget::EmissionRate:
                    if (val.Type == VFXValueType::Float && val.VecVal.x >= 0.0f) {
                        cfg.EmissionRate = val.VecVal.x;
                    }
                    break;
                case VFXBindableTarget::GravityModifier:
                    if (val.Type == VFXValueType::Float) {
                        cfg.GravityModifier = val.VecVal.x;
                    }
                    break;
                case VFXBindableTarget::Drag:
                    if (val.Type == VFXValueType::Float && val.VecVal.x >= 0.0f) {
                        cfg.Drag = val.VecVal.x;
                    }
                    break;
                case VFXBindableTarget::Buoyancy:
                    if (val.Type == VFXValueType::Float) {
                        cfg.Buoyancy = val.VecVal.x;
                    }
                    break;
                case VFXBindableTarget::StartColor:
                    if (val.Type == VFXValueType::Color || val.Type == VFXValueType::Vec4) {
                        cfg.StartColor = val.VecVal;
                        cfg.ColorOverLifetime.StartColor = val.VecVal;
                    }
                    break;
                case VFXBindableTarget::ConstantAcceleration:
                    if (val.Type == VFXValueType::Vec3) {
                        cfg.ConstantAcceleration = glm::vec3(val.VecVal);
                    }
                    break;
                case VFXBindableTarget::Wind:
                    if (val.Type == VFXValueType::Vec3) {
                        cfg.Wind = glm::vec3(val.VecVal);
                    }
                    break;
                case VFXBindableTarget::WindInfluence:
                    if (val.Type == VFXValueType::Float) {
                        cfg.WindInfluence = std::clamp(val.VecVal.x, 0.0f, 1.0f);
                    }
                    break;
                case VFXBindableTarget::StartSizeScale:
                    if (val.Type == VFXValueType::Float && val.VecVal.x >= 0.0f) {
                        cfg.StartSize.Min *= val.VecVal.x;
                        cfg.StartSize.Max *= val.VecVal.x;
                        cfg.EndSize.Min *= val.VecVal.x;
                        cfg.EndSize.Max *= val.VecVal.x;
                    }
                    break;
                case VFXBindableTarget::InitialSpeedScale:
                    if (val.Type == VFXValueType::Float && val.VecVal.x >= 0.0f) {
                        cfg.InitialSpeed.Min *= val.VecVal.x;
                        cfg.InitialSpeed.Max *= val.VecVal.x;
                    }
                    break;
                case VFXBindableTarget::LifetimeScale:
                    if (val.Type == VFXValueType::Float && val.VecVal.x > 0.0f) {
                        cfg.Lifetime.Min *= val.VecVal.x;
                        cfg.Lifetime.Max *= val.VecVal.x;
                    }
                    break;
                case VFXBindableTarget::LightingEnabled:
                    if (val.Type == VFXValueType::Bool) {
                        cfg.LightingEnabled = val.BoolVal;
                    }
                    break;
                case VFXBindableTarget::BurstCount:
                    if (val.Type == VFXValueType::Int && val.IntVal >= 0) {
                        cfg.BurstCount = static_cast<uint32_t>(val.IntVal);
                    }
                    break;
                case VFXBindableTarget::CurlNoiseStrength:
                    if (val.Type == VFXValueType::Float && val.VecVal.x >= 0.0f) {
                        cfg.CurlNoise.Strength = val.VecVal.x;
                    }
                    break;
            }
        }
    } // namespace

    const VFXResolvedParameter* VFXResolvedBlackboard::Find(std::string_view paramId) const {
        for (const auto& entry : Entries) {
            if (entry.ParamId == paramId) {
                return &entry;
            }
        }
        return nullptr;
    }

    bool VFXResolvedBlackboard::GetValue(std::string_view paramId, VFXTypedValue& outValue) const {
        if (const auto* entry = Find(paramId)) {
            outValue = entry->Value;
            return true;
        }
        return false;
    }

    VFXValueType VFXBlackboard::ExpectedValueType(VFXBindableTarget target) {
        switch (target) {
            case VFXBindableTarget::LightingEnabled:      return VFXValueType::Bool;
            case VFXBindableTarget::BurstCount:           return VFXValueType::Int;
            case VFXBindableTarget::StartColor:           return VFXValueType::Color;
            case VFXBindableTarget::ConstantAcceleration:
            case VFXBindableTarget::Wind:                 return VFXValueType::Vec3;
            default:                                      return VFXValueType::Float;
        }
    }

    void VFXBlackboard::Resolve(const ParticleEffectDefinition& authoredDef,
                                const VFXParameterOverrides& overrides,
                                VFXResolvedBlackboard& outResolved,
                                std::vector<VFXDiagnostic>* outDiagnostics) {
        outResolved.Entries.clear();
        outResolved.Entries.reserve(authoredDef.ExposedParameters.size());

        for (const auto& param : authoredDef.ExposedParameters) {
            VFXResolvedParameter entry;
            entry.ParamId = param.ParamId;
            entry.Type = param.Type;
            entry.Value = ClampParameterValue(param, param.DefaultValue);
            entry.IsOverridden = false;
            outResolved.Entries.push_back(std::move(entry));
        }

        for (const auto& ov : overrides) {
            size_t matchIdx = authoredDef.ExposedParameters.size();
            for (size_t i = 0; i < authoredDef.ExposedParameters.size(); ++i) {
                if (authoredDef.ExposedParameters[i].ParamId == ov.ParamId) {
                    matchIdx = i;
                    break;
                }
            }
            if (matchIdx >= authoredDef.ExposedParameters.size()) {
                if (outDiagnostics) {
                    outDiagnostics->push_back({VFXDiagnosticSeverity::Warning, "OVERRIDE_PARAM_REMOVED", ov.ParamId,
                                               "Parameter override '" + ov.ParamId + "' does not exist on effect revision and was ignored"});
                }
                continue;
            }

            const auto& param = authoredDef.ExposedParameters[matchIdx];
            if (ov.Value.Type != param.Type) {
                if (outDiagnostics) {
                    outDiagnostics->push_back({VFXDiagnosticSeverity::Warning, "OVERRIDE_TYPE_MISMATCH", ov.ParamId,
                                               "Parameter override '" + ov.ParamId + "' type mismatch; falling back to authored default"});
                }
                continue;
            }
            if (!IsFiniteTypedValue(ov.Value)) {
                if (outDiagnostics) {
                    outDiagnostics->push_back({VFXDiagnosticSeverity::Warning, "OVERRIDE_NON_FINITE", ov.ParamId,
                                               "Parameter override '" + ov.ParamId + "' contains non-finite value; falling back to authored default"});
                }
                continue;
            }

            outResolved.Entries[matchIdx].Value = ClampParameterValue(param, ov.Value);
            outResolved.Entries[matchIdx].IsOverridden = true;
        }
    }

    void VFXBlackboard::ApplyToDefinition(const ParticleEffectDefinition& authoredDef,
                                          const VFXResolvedBlackboard& resolved,
                                          ParticleEffectDefinition& outEffectiveDef) {
        outEffectiveDef = authoredDef;
        if (authoredDef.ParameterBindings.empty() || resolved.Entries.empty()) {
            return;
        }

        for (const auto& binding : authoredDef.ParameterBindings) {
            VFXTypedValue val;
            if (!resolved.GetValue(binding.ParamId, val)) {
                continue;
            }
            for (auto& emitter : outEffectiveDef.Emitters) {
                if (binding.EmitterId.empty() || emitter.Id == binding.EmitterId) {
                    ApplyTargetValue(emitter, binding.Target, val);
                }
            }
        }
    }

} // namespace Axle
