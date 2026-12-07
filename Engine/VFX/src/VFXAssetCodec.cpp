#include <Kite/VFXAssetCodec.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/UUID.hpp>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <unordered_set>

namespace Kite {

    namespace {
        constexpr uint64_t kReservedBuiltinMin = 0xBA5E0001ULL;
        constexpr uint64_t kReservedBuiltinMax = 0xBA5E0005ULL;

        bool IsReservedBuiltinIdentity(uint64_t id) {
            return id >= kReservedBuiltinMin && id <= kReservedBuiltinMax;
        }

        std::string AuthoringModeToString(VFXAuthoringMode mode) {
            return mode == VFXAuthoringMode::VisualGraph ? "VisualGraph" : "ModuleStack";
        }
        VFXAuthoringMode StringToAuthoringMode(std::string_view s) {
            return s == "VisualGraph" ? VFXAuthoringMode::VisualGraph : VFXAuthoringMode::ModuleStack;
        }

        std::string BoundsPolicyToString(VFXBoundsPolicy p) {
            return p == VFXBoundsPolicy::AutoFitInStudio ? "AutoFitInStudio" : "AuthoredConservative";
        }
        VFXBoundsPolicy StringToBoundsPolicy(std::string_view s) {
            return s == "AutoFitInStudio" ? VFXBoundsPolicy::AutoFitInStudio : VFXBoundsPolicy::AuthoredConservative;
        }

        std::string SignificancePolicyToString(VFXSignificancePolicy p) {
            return p == VFXSignificancePolicy::AuthoritativeGameplay ? "AuthoritativeGameplay" : "Cosmetic";
        }
        VFXSignificancePolicy StringToSignificancePolicy(std::string_view s) {
            return s == "AuthoritativeGameplay" ? VFXSignificancePolicy::AuthoritativeGameplay : VFXSignificancePolicy::Cosmetic;
        }

        std::string OffscreenPolicyToString(VFXOffscreenPolicy p) {
            return p == VFXOffscreenPolicy::SleepAfterDrain ? "SleepAfterDrain" : "PauseAndHold";
        }
        VFXOffscreenPolicy StringToOffscreenPolicy(std::string_view s) {
            return s == "SleepAfterDrain" ? VFXOffscreenPolicy::SleepAfterDrain : VFXOffscreenPolicy::PauseAndHold;
        }

        std::string ValueTypeToString(VFXValueType t) {
            switch (t) {
                case VFXValueType::Bool:  return "Bool";
                case VFXValueType::Int:   return "Int";
                case VFXValueType::Float: return "Float";
                case VFXValueType::Vec2:  return "Vec2";
                case VFXValueType::Vec3:  return "Vec3";
                case VFXValueType::Vec4:     return "Vec4";
                case VFXValueType::Color:    return "Color";
                case VFXValueType::Curve:    return "Curve";
                case VFXValueType::Gradient: return "Gradient";
                default:                     return "Float";
            }
        }
        VFXValueType StringToValueType(std::string_view s) {
            if (s == "Bool")     return VFXValueType::Bool;
            if (s == "Int")      return VFXValueType::Int;
            if (s == "Float")    return VFXValueType::Float;
            if (s == "Vec2")     return VFXValueType::Vec2;
            if (s == "Vec3")     return VFXValueType::Vec3;
            if (s == "Vec4")     return VFXValueType::Vec4;
            if (s == "Color")    return VFXValueType::Color;
            if (s == "Curve")    return VFXValueType::Curve;
            if (s == "Gradient") return VFXValueType::Gradient;
            return VFXValueType::Float;
        }

        std::string TriggerToString(SubEmitterTrigger t) {
            switch (t) {
                case SubEmitterTrigger::Birth:     return "Birth";
                case SubEmitterTrigger::Collision: return "Collision";
                case SubEmitterTrigger::Death:     return "Death";
                default:                           return "Collision";
            }
        }
        SubEmitterTrigger StringToTrigger(std::string_view s) {
            if (s == "Birth") return SubEmitterTrigger::Birth;
            if (s == "Death") return SubEmitterTrigger::Death;
            return SubEmitterTrigger::Collision;
        }

        std::string BindableTargetToString(VFXBindableTarget t) {
            switch (t) {
                case VFXBindableTarget::EmissionRate:         return "EmissionRate";
                case VFXBindableTarget::GravityModifier:      return "GravityModifier";
                case VFXBindableTarget::Drag:                 return "Drag";
                case VFXBindableTarget::Buoyancy:             return "Buoyancy";
                case VFXBindableTarget::StartColor:           return "StartColor";
                case VFXBindableTarget::ConstantAcceleration: return "ConstantAcceleration";
                case VFXBindableTarget::Wind:                 return "Wind";
                case VFXBindableTarget::WindInfluence:        return "WindInfluence";
                case VFXBindableTarget::StartSizeScale:       return "StartSizeScale";
                case VFXBindableTarget::InitialSpeedScale:    return "InitialSpeedScale";
                case VFXBindableTarget::LifetimeScale:        return "LifetimeScale";
                case VFXBindableTarget::LightingEnabled:      return "LightingEnabled";
                case VFXBindableTarget::BurstCount:           return "BurstCount";
                case VFXBindableTarget::CurlNoiseStrength:    return "CurlNoiseStrength";
                default:                                      return "EmissionRate";
            }
        }

        VFXBindableTarget StringToBindableTarget(std::string_view s) {
            if (s == "EmissionRate")         return VFXBindableTarget::EmissionRate;
            if (s == "GravityModifier")      return VFXBindableTarget::GravityModifier;
            if (s == "Drag")                 return VFXBindableTarget::Drag;
            if (s == "Buoyancy")             return VFXBindableTarget::Buoyancy;
            if (s == "StartColor")           return VFXBindableTarget::StartColor;
            if (s == "ConstantAcceleration") return VFXBindableTarget::ConstantAcceleration;
            if (s == "Wind")                 return VFXBindableTarget::Wind;
            if (s == "WindInfluence")        return VFXBindableTarget::WindInfluence;
            if (s == "StartSizeScale")       return VFXBindableTarget::StartSizeScale;
            if (s == "InitialSpeedScale")    return VFXBindableTarget::InitialSpeedScale;
            if (s == "LifetimeScale")        return VFXBindableTarget::LifetimeScale;
            if (s == "LightingEnabled")      return VFXBindableTarget::LightingEnabled;
            if (s == "BurstCount")           return VFXBindableTarget::BurstCount;
            if (s == "CurlNoiseStrength")    return VFXBindableTarget::CurlNoiseStrength;
            return VFXBindableTarget::EmissionRate;
        }

        std::string ToLowerAscii(std::string_view in) {
            std::string out(in);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        void CollectMaterialTexturesFromBlock(const AssetBlock& block,
                                              const std::string& emitterId,
                                              std::vector<VFXAssetDependency>& outDeps,
                                              std::unordered_set<std::string>& seenKeys) {
            static constexpr const char* kTextureKeys[] = {
                "albedopath", "normalpath", "metallicpath", "roughnesspath", "aopath", "emissivepath",
                "albedomap", "normalmap", "roughnessmap", "metallicmap", "aomap", "emissivemap",
                "texturepath", "textureref"
            };
            const bool isTextureNode = (block.Type == "Texture2D" || block.Type == "TextureSample" ||
                                        block.Type == "SampleTexture2D" ||
                                        block.GetString("kind") == "Texture2D" || block.GetString("type") == "Texture2D" ||
                                        block.GetString("type") == "SampleTexture2D");
            for (const auto& prop : block.Properties) {
                const std::string keyLower = ToLowerAscii(prop.Key);
                bool isTexProp = false;
                for (const char* k : kTextureKeys) {
                    if (keyLower == k) {
                        isTexProp = true;
                        break;
                    }
                }
                if (!isTexProp && isTextureNode &&
                    (keyLower == "path" || keyLower == "texture" || keyLower == "asset")) {
                    isTexProp = true;
                }
                if (!isTexProp) continue;

                const std::string val = prop.AsString();
                if (val.empty()) continue;
                const std::string dedupKey = "0:" + emitterId + ":" + val;
                if (seenKeys.insert(dedupKey).second) {
                    outDeps.push_back(VFXAssetDependency{
                        VFXDependencyKind::Texture,
                        VFXDependencyRole::RequiredForRuntime,
                        val,
                        0,
                        emitterId
                    });
                }
            }
            for (const auto& child : block.Children) {
                if (child) {
                    CollectMaterialTexturesFromBlock(*child, emitterId, outDeps, seenKeys);
                }
            }
        }
    } // namespace

    std::string VFXAssetCodec::Serialize(const ParticleEffectDefinition& effect) {
        AssetDocument doc;
        doc.Kind = AssetKind::ParticleEmitter;
        doc.Root = std::make_shared<AssetBlock>();
        auto& root = *doc.Root;
        root.Type = "ParticleEmitter";

        root.SetUInt("schemaVersion", effect.SchemaVersion == 0 ? CURRENT_SCHEMA_VERSION : effect.SchemaVersion);
        root.SetString("name", effect.Name.empty() ? "ParticleEffect" : effect.Name);
        root.SetUInt("seed", effect.Seed);
        root.SetString("authoringMode", AuthoringModeToString(effect.AuthoringMode));
        root.SetString("boundsPolicy", BoundsPolicyToString(effect.BoundsPolicy));
        root.SetVec3("boundsMin", effect.BoundsMin);
        root.SetVec3("boundsMax", effect.BoundsMax);
        root.SetFloat("warmStartSeconds", effect.WarmStartSeconds);
        root.SetBool("looping", effect.Looping);
        root.SetFloat("duration", effect.Duration);
        root.SetString("significancePolicy", SignificancePolicyToString(effect.SignificancePolicy));
        if (effect.OffscreenPolicy != VFXOffscreenPolicy::PauseAndHold) {
            root.SetString("offscreenPolicy", OffscreenPolicyToString(effect.OffscreenPolicy));
        }

        auto qualityBlock = std::make_shared<AssetBlock>();
        qualityBlock->Type = "QualityScaling";
        qualityBlock->SetFloat("lowMultiplier", effect.QualityScaling.LowMultiplier);
        qualityBlock->SetFloat("mediumMultiplier", effect.QualityScaling.MediumMultiplier);
        qualityBlock->SetFloat("highMultiplier", effect.QualityScaling.HighMultiplier);
        qualityBlock->SetFloat("ultraMultiplier", effect.QualityScaling.UltraMultiplier);
        root.Children.push_back(std::move(qualityBlock));

        for (const auto& param : effect.ExposedParameters) {
            auto pBlock = std::make_shared<AssetBlock>();
            pBlock->Type = "ExposedParameter";
            pBlock->SetString("paramId", param.ParamId);
            pBlock->SetString("displayName", param.DisplayName);
            pBlock->SetString("type", ValueTypeToString(param.Type));
            switch (param.Type) {
                case VFXValueType::Bool:  pBlock->SetBool("defaultBool", param.DefaultValue.BoolVal); break;
                case VFXValueType::Int:   pBlock->SetInt("defaultInt", param.DefaultValue.IntVal); break;
                case VFXValueType::Float: pBlock->SetFloat("defaultFloat", param.DefaultValue.VecVal.x); break;
                case VFXValueType::Vec2:  pBlock->SetVec2("defaultVec2", glm::vec2(param.DefaultValue.VecVal)); break;
                case VFXValueType::Vec3:  pBlock->SetVec3("defaultVec3", glm::vec3(param.DefaultValue.VecVal)); break;
                case VFXValueType::Vec4:  pBlock->SetVec4("defaultVec4", param.DefaultValue.VecVal); break;
                case VFXValueType::Color: pBlock->SetVec4("defaultColor", param.DefaultValue.VecVal); break;
                case VFXValueType::Curve: {
                    for (const auto& k : param.CurveValue.Keys) {
                        auto kBlock = std::make_shared<AssetBlock>();
                        kBlock->Type = "CurveKey";
                        kBlock->SetFloat("time", k.Time);
                        kBlock->SetFloat("value", k.Value);
                        kBlock->SetFloat("inTangent", k.InTangent);
                        kBlock->SetFloat("outTangent", k.OutTangent);
                        kBlock->SetInt("interp", static_cast<int32_t>(k.Mode));
                        pBlock->Children.push_back(std::move(kBlock));
                    }
                    break;
                }
                case VFXValueType::Gradient: {
                    for (const auto& cs : param.GradientValue.ColorStops) {
                        auto cBlock = std::make_shared<AssetBlock>();
                        cBlock->Type = "ColorStop";
                        cBlock->SetFloat("time", cs.Time);
                        cBlock->SetVec3("linearRGB", cs.LinearRGB);
                        pBlock->Children.push_back(std::move(cBlock));
                    }
                    for (const auto& as : param.GradientValue.AlphaStops) {
                        auto aBlock = std::make_shared<AssetBlock>();
                        aBlock->Type = "AlphaStop";
                        aBlock->SetFloat("time", as.Time);
                        aBlock->SetFloat("alpha", as.Alpha);
                        pBlock->Children.push_back(std::move(aBlock));
                    }
                    break;
                }
            }
            pBlock->SetBool("hasRange", param.HasRange);
            if (param.HasRange) {
                pBlock->SetFloat("minRange", param.MinRange);
                pBlock->SetFloat("maxRange", param.MaxRange);
            }
            if (!param.Tooltip.empty()) {
                pBlock->SetString("tooltip", param.Tooltip);
            }
            root.Children.push_back(std::move(pBlock));
        }

        for (const auto& binding : effect.ParameterBindings) {
            auto bBlock = std::make_shared<AssetBlock>();
            bBlock->Type = "ParameterBinding";
            bBlock->SetString("paramId", binding.ParamId);
            if (!binding.EmitterId.empty()) {
                bBlock->SetString("emitterId", binding.EmitterId);
            }
            bBlock->SetString("target", BindableTargetToString(binding.Target));
            root.Children.push_back(std::move(bBlock));
        }

        for (const auto& emitter : effect.Emitters) {
            ParticleEffectSerializer::WriteEmitterBlock(root, emitter);
        }

        for (const auto& link : effect.EventLinks) {
            auto lBlock = std::make_shared<AssetBlock>();
            lBlock->Type = "EventLink";
            lBlock->SetString("channelId", link.ChannelId);
            lBlock->SetString("sourceEmitterId", link.SourceEmitterId);
            lBlock->SetString("trigger", TriggerToString(link.Trigger));
            lBlock->SetString("targetEmitterId", link.TargetEmitterId);
            lBlock->SetUInt("spawnCount", link.SpawnCount);
            lBlock->SetBool("inheritPosition", link.InheritPosition);
            lBlock->SetBool("inheritVelocity", link.InheritVelocity);
            lBlock->SetBool("inheritColor", link.InheritColor);
            lBlock->SetFloat("probability", link.Probability);
            root.Children.push_back(std::move(lBlock));
        }

        if (!effect.EditorLayout.Nodes.empty() ||
            !effect.EditorLayout.CommentFrames.empty() ||
            !effect.EditorLayout.EditorOnlyRefs.empty()) {
            auto layoutBlock = std::make_shared<AssetBlock>();
            layoutBlock->Type = "EditorLayout";
            if (!effect.EditorLayout.CommentFrames.empty()) {
                layoutBlock->SetStringArray("commentFrames", effect.EditorLayout.CommentFrames);
            }
            if (!effect.EditorLayout.EditorOnlyRefs.empty()) {
                layoutBlock->SetStringArray("editorOnlyRefs", effect.EditorLayout.EditorOnlyRefs);
            }
            for (const auto& node : effect.EditorLayout.Nodes) {
                auto nBlock = std::make_shared<AssetBlock>();
                nBlock->Type = "Node";
                nBlock->SetString("nodeId", node.NodeId);
                nBlock->SetVec2("graphPosition", node.GraphPosition);
                nBlock->SetBool("collapsed", node.Collapsed);
                layoutBlock->Children.push_back(std::move(nBlock));
            }
            root.Children.push_back(std::move(layoutBlock));
        }

        return AssetDSL::SerializeDocument(doc);
    }

    bool VFXAssetCodec::Deserialize(std::string_view dslText,
                                    ParticleEffectDefinition& outEffect,
                                    std::vector<VFXDiagnostic>* outDiagnostics) {
        AssetDocument doc;
        std::string err;
        if (!AssetDSL::ParseSource(dslText, doc, &err) || !doc.IsValid()) {
            if (outDiagnostics) {
                outDiagnostics->push_back({VFXDiagnosticSeverity::Error, "PARSE_FAILED", "",
                                           err.empty() ? "Invalid AssetDSL document" : err});
            }
            return false;
        }

        if (doc.Kind != AssetKind::ParticleEmitter && doc.Root->Type != "ParticleEmitter") {
            if (outDiagnostics) {
                outDiagnostics->push_back({VFXDiagnosticSeverity::Error, "INVALID_ROOT", "",
                                           "Root block must be ParticleEmitter"});
            }
            return false;
        }

        const auto& root = *doc.Root;
        const uint32_t version = root.HasProperty("schemaVersion") ? root.GetUInt("schemaVersion", 0) : 0;
        if (version != CURRENT_SCHEMA_VERSION) {
            if (outDiagnostics) {
                outDiagnostics->push_back({VFXDiagnosticSeverity::Error, "UNSUPPORTED_VERSION", "schemaVersion",
                                           "Unsupported VFX schema version " + std::to_string(version) + " (expected 3)"});
            }
            return false;
        }

        ParticleEffectDefinition candidate;
        candidate.SchemaVersion = version;
        candidate.Name = root.GetString("name", "UnnamedEffect");
        candidate.Seed = root.GetUInt("seed", 1);
        candidate.AuthoringMode = StringToAuthoringMode(root.GetString("authoringMode", "ModuleStack"));
        candidate.BoundsPolicy = StringToBoundsPolicy(root.GetString("boundsPolicy", "AuthoredConservative"));
        candidate.BoundsMin = root.GetVec3("boundsMin", glm::vec3(-2.0f));
        candidate.BoundsMax = root.GetVec3("boundsMax", glm::vec3(2.0f));
        candidate.WarmStartSeconds = root.GetFloat("warmStartSeconds", 0.0f);
        candidate.Looping = root.GetBool("looping", true);
        candidate.Duration = root.GetFloat("duration", 5.0f);
        candidate.SignificancePolicy = StringToSignificancePolicy(root.GetString("significancePolicy", "Cosmetic"));
        candidate.OffscreenPolicy = StringToOffscreenPolicy(root.GetString("offscreenPolicy", "PauseAndHold"));

        for (const auto& child : root.Children) {
            if (!child) continue;
            if (child->Type == "QualityScaling") {
                candidate.QualityScaling.LowMultiplier = child->GetFloat("lowMultiplier", 0.35f);
                candidate.QualityScaling.MediumMultiplier = child->GetFloat("mediumMultiplier", 0.65f);
                candidate.QualityScaling.HighMultiplier = child->GetFloat("highMultiplier", 1.0f);
                candidate.QualityScaling.UltraMultiplier = child->GetFloat("ultraMultiplier", 1.25f);
            } else if (child->Type == "ExposedParameter") {
                VFXExposedParameter param;
                param.ParamId = child->GetString("paramId");
                param.DisplayName = child->GetString("displayName", param.ParamId);
                param.Type = StringToValueType(child->GetString("type", "Float"));
                switch (param.Type) {
                    case VFXValueType::Bool:  param.DefaultValue = VFXTypedValue::FromBool(child->GetBool("defaultBool", false)); break;
                    case VFXValueType::Int:   param.DefaultValue = VFXTypedValue::FromInt(child->GetInt("defaultInt", 0)); break;
                    case VFXValueType::Float: param.DefaultValue = VFXTypedValue::FromFloat(child->GetFloat("defaultFloat", 0.0f)); break;
                    case VFXValueType::Vec2:  param.DefaultValue = VFXTypedValue::FromVec2(child->GetVec2("defaultVec2")); break;
                    case VFXValueType::Vec3:  param.DefaultValue = VFXTypedValue::FromVec3(child->GetVec3("defaultVec3")); break;
                    case VFXValueType::Vec4:  param.DefaultValue = VFXTypedValue::FromVec4(child->GetVec4("defaultVec4")); break;
                    case VFXValueType::Color: param.DefaultValue = VFXTypedValue::FromColor(child->GetVec4("defaultColor", glm::vec4(1.0f))); break;
                    case VFXValueType::Curve: {
                        param.DefaultValue = VFXTypedValue::FromCurve();
                        param.CurveValue.Keys.clear();
                        for (const auto& cChild : child->Children) {
                            if (!cChild || cChild->Type != "CurveKey") continue;
                            VFXCurveKey k;
                            k.Time = cChild->GetFloat("time", 0.0f);
                            k.Value = cChild->GetFloat("value", 1.0f);
                            k.InTangent = cChild->GetFloat("inTangent", 0.0f);
                            k.OutTangent = cChild->GetFloat("outTangent", 0.0f);
                            k.Mode = static_cast<VFXCurveInterpolation>(std::clamp(cChild->GetInt("interp", 1), 0, 2));
                            param.CurveValue.Keys.push_back(k);
                        }
                        if (param.CurveValue.Keys.empty()) {
                            param.CurveValue = VFXScalarCurve::FromLinear(1.0f, 0.0f);
                        }
                        break;
                    }
                    case VFXValueType::Gradient: {
                        param.DefaultValue = VFXTypedValue::FromGradient();
                        param.GradientValue.ColorStops.clear();
                        param.GradientValue.AlphaStops.clear();
                        for (const auto& gChild : child->Children) {
                            if (!gChild) continue;
                            if (gChild->Type == "ColorStop") {
                                param.GradientValue.ColorStops.push_back({gChild->GetFloat("time", 0.0f), gChild->GetVec3("linearRGB", glm::vec3(1.0f))});
                            } else if (gChild->Type == "AlphaStop") {
                                param.GradientValue.AlphaStops.push_back({gChild->GetFloat("time", 0.0f), gChild->GetFloat("alpha", 1.0f)});
                            }
                        }
                        break;
                    }
                }
                param.HasRange = child->GetBool("hasRange", false);
                param.MinRange = child->GetFloat("minRange", 0.0f);
                param.MaxRange = child->GetFloat("maxRange", 1.0f);
                param.Tooltip = child->GetString("tooltip");
                candidate.ExposedParameters.push_back(std::move(param));
            } else if (child->Type == "ParameterBinding") {
                VFXParameterBinding binding;
                binding.ParamId = child->GetString("paramId");
                binding.EmitterId = child->GetString("emitterId");
                binding.Target = StringToBindableTarget(child->GetString("target", "EmissionRate"));
                candidate.ParameterBindings.push_back(std::move(binding));
            } else if (child->Type == "Emitter") {
                EmitterDefinition emitter;
                if (!ParticleEffectSerializer::ReadEmitterBlock(*child, emitter, outDiagnostics)) {
                    return false;
                }
                candidate.Emitters.push_back(std::move(emitter));
            } else if (child->Type == "EventLink") {
                VFXEventLink link;
                link.ChannelId = child->GetString("channelId");
                link.SourceEmitterId = child->GetString("sourceEmitterId");
                link.Trigger = StringToTrigger(child->GetString("trigger", "Collision"));
                link.TargetEmitterId = child->GetString("targetEmitterId");
                link.SpawnCount = child->GetUInt("spawnCount", 1);
                link.InheritPosition = child->GetBool("inheritPosition", true);
                link.InheritVelocity = child->GetBool("inheritVelocity", false);
                link.InheritColor = child->GetBool("inheritColor", true);
                link.Probability = child->GetFloat("probability", 1.0f);
                candidate.EventLinks.push_back(std::move(link));
            } else if (child->Type == "EditorLayout") {
                if (const auto* prop = child->GetProperty("commentFrames")) {
                    candidate.EditorLayout.CommentFrames = prop->AsStringArray();
                }
                if (const auto* prop = child->GetProperty("editorOnlyRefs")) {
                    candidate.EditorLayout.EditorOnlyRefs = prop->AsStringArray();
                }
                for (const auto& nodeBlock : child->Children) {
                    if (!nodeBlock || nodeBlock->Type != "Node") continue;
                    VFXEditorNodeLayout node;
                    node.NodeId = nodeBlock->GetString("nodeId");
                    node.GraphPosition = nodeBlock->GetVec2("graphPosition");
                    node.Collapsed = nodeBlock->GetBool("collapsed", false);
                    candidate.EditorLayout.Nodes.push_back(std::move(node));
                }
            }
        }

        std::vector<std::string> valErrors;
        if (!ValidateParticleEffectDefinition(candidate, valErrors)) {
            if (outDiagnostics) {
                for (const auto& vErr : valErrors) {
                    outDiagnostics->push_back({VFXDiagnosticSeverity::Error, "VALIDATION_ERROR", "", vErr});
                }
            }
            return false;
        }

        outEffect = std::move(candidate);
        return true;
    }

    bool VFXAssetCodec::SaveToFile(const std::string& filePath,
                                   const ParticleEffectDefinition& effect,
                                   uint64_t* outIdentityUUID,
                                   std::vector<VFXDiagnostic>* outDiagnostics,
                                   bool forceNewUUID) {
        std::vector<std::string> valErrors;
        if (!ValidateParticleEffectDefinition(effect, valErrors)) {
            if (outDiagnostics) {
                for (const auto& vErr : valErrors) {
                    outDiagnostics->push_back({VFXDiagnosticSeverity::Error, "VALIDATION_FAILED", "", vErr});
                }
            }
            return false;
        }

        const auto targetPath = PathFromUtf8(filePath);
        uint64_t requestedID = 0;
        if (forceNewUUID) {
            do {
                requestedID = static_cast<uint64_t>(UUID());
            } while (requestedID == 0 || IsReservedBuiltinIdentity(requestedID));
        } else {
            std::error_code ec;
            if (std::filesystem::exists(targetPath, ec)) {
                uint64_t existingID = 0;
                if (FileSystem::ReadFileIdentity(targetPath, existingID) &&
                    existingID != 0 && !IsReservedBuiltinIdentity(existingID)) {
                    requestedID = existingID;
                }
            }
        }

        std::string writeError;
        if (!FileSystem::WriteIdentifiedTextFile(targetPath, Serialize(effect), &writeError, requestedID)) {
            if (outDiagnostics) {
                outDiagnostics->push_back({VFXDiagnosticSeverity::Error, "IO_WRITE_FAILED", "", writeError});
            }
            return false;
        }

        if (outIdentityUUID) {
            uint64_t writtenID = 0;
            FileSystem::ReadFileIdentity(targetPath, writtenID);
            *outIdentityUUID = writtenID;
        }
        return true;
    }

    bool VFXAssetCodec::LoadFromFile(const std::string& filePath,
                                     ParticleEffectDefinition& outEffect,
                                     uint64_t* outIdentityUUID,
                                     std::vector<VFXDiagnostic>* outDiagnostics,
                                     bool requireIdentity) {
        const auto targetPath = PathFromUtf8(filePath);
        const std::string content = FileSystem::ReadTextFile(targetPath);
        if (content.empty() && !FileSystem::Exists(targetPath)) {
            if (outDiagnostics) {
                outDiagnostics->push_back({VFXDiagnosticSeverity::Error, "FILE_NOT_FOUND", "",
                                           "Cannot open file: " + filePath});
            }
            return false;
        }

        uint64_t parsedID = 0;
        const size_t start = content.find_first_not_of(" \t\r\n");
        const bool hasIdentityHeader = (start != std::string::npos &&
                                        content.compare(start, 19, "# KiteFileIdentity:") == 0);
        if (hasIdentityHeader) {
            std::string idError;
            if (!FileSystem::ParseFileIdentity(content, parsedID, &idError) ||
                parsedID == 0 || IsReservedBuiltinIdentity(parsedID)) {
                if (outDiagnostics) {
                    outDiagnostics->push_back({VFXDiagnosticSeverity::Error, "INVALID_IDENTITY", "",
                                               idError.empty() ? "Malformed or reserved AF-01 identity" : idError});
                }
                return false;
            }
        } else if (requireIdentity) {
            if (outDiagnostics) {
                outDiagnostics->push_back({VFXDiagnosticSeverity::Error, "MISSING_IDENTITY", "",
                                           "Missing required AF-01 identity header"});
            }
            return false;
        }

        if (!Deserialize(content, outEffect, outDiagnostics)) {
            return false;
        }

        if (outIdentityUUID) {
            *outIdentityUUID = parsedID;
        }
        return true;
    }

    std::vector<VFXAssetDependency> VFXAssetCodec::EnumerateVFXDependencies(const ParticleEffectDefinition& effect) {
        std::vector<VFXAssetDependency> deps;
        std::unordered_set<std::string> seenKeys;

        auto pushDep = [&](VFXDependencyKind kind, VFXDependencyRole role,
                           const std::string& path, uint64_t uuid, const std::string& emitterId) {
            if (path.empty()) return;
            const std::string key = std::to_string(static_cast<int>(kind)) + ":" +
                                    std::to_string(static_cast<int>(role)) + ":" +
                                    emitterId + ":" + path;
            if (seenKeys.insert(key).second) {
                deps.push_back(VFXAssetDependency{kind, role, path, uuid, emitterId});
            }
        };

        for (const auto& emitter : effect.Emitters) {
            if (emitter.Resources.UseTexture && !emitter.Resources.TexturePath.empty()) {
                pushDep(VFXDependencyKind::Texture, VFXDependencyRole::RequiredForRuntime,
                        emitter.Resources.TexturePath, 0, emitter.Id);
            }
            if (emitter.Resources.UseNormalMap && !emitter.Resources.NormalMapPath.empty()) {
                pushDep(VFXDependencyKind::NormalMap, VFXDependencyRole::RequiredForRuntime,
                        emitter.Resources.NormalMapPath, 0, emitter.Id);
            }
            if (emitter.Resources.UseFlowMap && !emitter.Resources.FlowMapPath.empty()) {
                pushDep(VFXDependencyKind::FlowMap, VFXDependencyRole::RequiredForRuntime,
                        emitter.Resources.FlowMapPath, 0, emitter.Id);
            }
            if (emitter.Config.VectorField.Enabled && !emitter.Config.VectorField.VectorFieldPath.empty()) {
                pushDep(VFXDependencyKind::VectorField, VFXDependencyRole::RequiredForRuntime,
                        emitter.Config.VectorField.VectorFieldPath, 0, emitter.Id);
            }

            const std::string& matPath = !emitter.Resources.MaterialPath.empty()
                ? emitter.Resources.MaterialPath
                : emitter.Config.MaterialPath;
            auto registerMaterialAndTextures = [&](const std::string& path, uint64_t uuid) {
                if (path.empty()) return;
                pushDep(VFXDependencyKind::Material, VFXDependencyRole::RequiredForRuntime,
                        path, uuid, emitter.Id);

                const std::string matText = FileSystem::ReadTextFile(PathFromUtf8(path));
                if (!matText.empty()) {
                    AssetDocument matDoc;
                    if (AssetDSL::ParseSource(matText, matDoc) && matDoc.Root) {
                        CollectMaterialTexturesFromBlock(*matDoc.Root, emitter.Id, deps, seenKeys);
                    }
                }
            };
            registerMaterialAndTextures(matPath, emitter.MaterialAssetUUID);
            if (emitter.OutputKind == VFXOutputKind::Decal && !emitter.Config.Decal.MaterialPath.empty()) {
                registerMaterialAndTextures(emitter.Config.Decal.MaterialPath, 0);
            }

            const std::string& shapePath = !emitter.ShapeMeshRef.empty()
                ? emitter.ShapeMeshRef
                : emitter.Config.Shape.MeshPath;
            if (!shapePath.empty()) {
                pushDep(VFXDependencyKind::MeshSurfaceGeometry, VFXDependencyRole::RequiredForRuntime,
                        shapePath, 0, emitter.Id);
            }

            if (!emitter.MeshRef.empty()) {
                pushDep(VFXDependencyKind::RenderedMesh, VFXDependencyRole::RequiredForRuntime,
                        emitter.MeshRef, 0, emitter.Id);
            }

            if (!emitter.ChildEffectRef.empty()) {
                pushDep(VFXDependencyKind::ChildEffect, VFXDependencyRole::RequiredForRuntime,
                        emitter.ChildEffectRef, 0, emitter.Id);
            }
        }

        for (const auto& editorRef : effect.EditorLayout.EditorOnlyRefs) {
            pushDep(VFXDependencyKind::EditorReference, VFXDependencyRole::EditorOnly, editorRef, 0, "");
        }

        return deps;
    }

} // namespace Kite
