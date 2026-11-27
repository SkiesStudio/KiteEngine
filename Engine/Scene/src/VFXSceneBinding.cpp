#include <Axle/VFXSceneBinding.hpp>
#include <Axle/VFXComponents.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Path.hpp>
#include <Axle/VFXAssetCodec.hpp>
#include <iostream>
#include <sstream>

namespace Axle {

    namespace {
        std::string TrimView(std::string_view s) {
            const size_t first = s.find_first_not_of(" \t\r\n");
            if (first == std::string_view::npos) return {};
            const size_t last = s.find_last_not_of(" \t\r\n");
            return std::string(s.substr(first, last - first + 1));
        }

        std::string Unquote(std::string_view s) {
            if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
                return std::string(s.substr(1, s.size() - 2));
            }
            return std::string(s);
        }

        const char* ValueTypeName(VFXValueType t) {
            switch (t) {
                case VFXValueType::Bool:  return "Bool";
                case VFXValueType::Int:   return "Int";
                case VFXValueType::Float: return "Float";
                case VFXValueType::Vec2:  return "Vec2";
                case VFXValueType::Vec3:  return "Vec3";
                case VFXValueType::Vec4:  return "Vec4";
                case VFXValueType::Color: return "Color";
                default:                  return "Float";
            }
        }

        VFXValueType ParseValueTypeName(std::string_view s) {
            if (s == "Bool")  return VFXValueType::Bool;
            if (s == "Int")   return VFXValueType::Int;
            if (s == "Float") return VFXValueType::Float;
            if (s == "Vec2")  return VFXValueType::Vec2;
            if (s == "Vec3")  return VFXValueType::Vec3;
            if (s == "Vec4")  return VFXValueType::Vec4;
            if (s == "Color") return VFXValueType::Color;
            return VFXValueType::Float;
        }
    } // namespace

    void WriteVFXComponentLines(std::ostream& out, const VFXComponent& comp) {
        out << "    VFXComponent:\n";
        out << "      BindingMode: "
            << (comp.BindingMode == VFXBindingMode::Reference ? "Reference" : "Inline") << "\n";

        if (comp.BindingMode == VFXBindingMode::Reference) {
            uint64_t uuidVal = static_cast<uint64_t>(comp.EffectAsset);
            if (uuidVal == 0 && !comp.AssetPath.empty()) {
                uuidVal = static_cast<uint64_t>(
                    AssetManager::GetAssetUUID(FileSystem::ResolveAssetPath(PathFromUtf8(comp.AssetPath))));
            }
            out << "      EffectAsset: " << uuidVal << "\n";
            if (!comp.AssetPath.empty()) {
                out << "      EffectRef: " << comp.AssetPath << "\n";
            }
        }

        out << "      Active: " << (comp.Active ? "true" : "false") << "\n";
        out << "      AutoPlay: " << (comp.AutoPlay ? "true" : "false") << "\n";
        out << "      Visible: " << (comp.Visible ? "true" : "false") << "\n";
        out << "      SeedOverride: " << comp.SeedOverride << "\n";
        out << "      MaxRenderDistance: " << comp.MaxRenderDistance << "\n";

        for (const auto& ov : comp.ParameterOverrides) {
            out << "      ParamOverride: " << ov.ParamId << " " << ValueTypeName(ov.Value.Type);
            switch (ov.Value.Type) {
                case VFXValueType::Bool:  out << " " << (ov.Value.BoolVal ? 1 : 0); break;
                case VFXValueType::Int:   out << " " << ov.Value.IntVal; break;
                case VFXValueType::Float: out << " " << ov.Value.VecVal.x; break;
                case VFXValueType::Vec2:  out << " " << ov.Value.VecVal.x << " " << ov.Value.VecVal.y; break;
                case VFXValueType::Vec3:  out << " " << ov.Value.VecVal.x << " " << ov.Value.VecVal.y << " " << ov.Value.VecVal.z; break;
                case VFXValueType::Vec4:
                case VFXValueType::Color:
                    out << " " << ov.Value.VecVal.x << " " << ov.Value.VecVal.y << " " << ov.Value.VecVal.z << " " << ov.Value.VecVal.w;
                    break;
            }
            out << "\n";
        }

        for (const auto& mat : comp.MaterialOverrides) {
            if (!mat.MaterialPath.empty()) {
                out << "      MaterialOverride: " << mat.EmitterId << " " << mat.MaterialPath << "\n";
            }
            if (mat.MaterialAssetUUID != 0) {
                out << "      MaterialOverrideUUID: " << mat.EmitterId << " " << mat.MaterialAssetUUID << "\n";
            }
        }

        if (comp.BindingMode == VFXBindingMode::Inline) {
            out << "      InlineEffectBegin:\n";
            std::istringstream dslStream(VFXAssetCodec::Serialize(comp.InlineDefinition));
            std::string dslLine;
            while (std::getline(dslStream, dslLine)) {
                if (!dslLine.empty() && dslLine.back() == '\r') dslLine.pop_back();
                out << "        " << dslLine << "\n";
            }
            out << "      InlineEffectEnd:\n";
        }
    }

    bool ReadVFXComponentLine(const std::string& rawLine,
                              const std::string& trimmed,
                              VFXComponent& comp,
                              VFXComponentParseState& state) {
        if (state.InInlineBlock) {
            if (trimmed == "InlineEffectEnd:") {
                state.InInlineBlock = false;
                ParticleEffectDefinition def;
                if (!VFXAssetCodec::Deserialize(state.InlineBuffer, def)) {
                    state.HadError = true;
                    return false;
                }
                if (comp.BindingMode == VFXBindingMode::Inline) {
                    comp.InlineDefinition = std::move(def);
                }
                state.InlineBuffer.clear();
                return true;
            }
            std::string stripped = rawLine;
            if (!stripped.empty() && stripped.back() == '\r') stripped.pop_back();
            size_t removeCount = 0;
            while (removeCount < 8 && removeCount < stripped.size() && stripped[removeCount] == ' ') {
                ++removeCount;
            }
            state.InlineBuffer.append(stripped, removeCount);
            state.InlineBuffer.push_back('\n');
            return true;
        }

        if (trimmed == "InlineEffectBegin:") {
            state.InInlineBlock = true;
            state.InlineBuffer.clear();
            return true;
        }

        if (trimmed.rfind("BindingMode:", 0) == 0) {
            const std::string mode = TrimView(trimmed.substr(12));
            if (mode == "Reference") {
                comp.BindingMode = VFXBindingMode::Reference;
                comp.InlineDefinition = ParticleEffectDefinition{};
            } else {
                comp.BindingMode = VFXBindingMode::Inline;
            }
            return true;
        }
        if (trimmed.rfind("EffectAsset:", 0) == 0) {
            try {
                comp.EffectAsset = UUID(std::stoull(TrimView(trimmed.substr(12))));
            } catch (...) {
                comp.EffectAsset = 0;
            }
            return true;
        }
        if (trimmed.rfind("EffectRef:", 0) == 0) {
            comp.AssetPath = Unquote(TrimView(trimmed.substr(10)));
            return true;
        }
        if (trimmed.rfind("Active:", 0) == 0) {
            comp.Active = (TrimView(trimmed.substr(7)) == "true");
            return true;
        }
        if (trimmed.rfind("AutoPlay:", 0) == 0) {
            comp.AutoPlay = (TrimView(trimmed.substr(9)) == "true");
            return true;
        }
        if (trimmed.rfind("Visible:", 0) == 0) {
            comp.Visible = (TrimView(trimmed.substr(8)) == "true");
            return true;
        }
        if (trimmed.rfind("SeedOverride:", 0) == 0) {
            try {
                comp.SeedOverride = static_cast<uint32_t>(std::stoul(TrimView(trimmed.substr(13))));
            } catch (...) {}
            return true;
        }
        if (trimmed.rfind("MaxRenderDistance:", 0) == 0) {
            try {
                comp.MaxRenderDistance = std::stof(TrimView(trimmed.substr(18)));
            } catch (...) {}
            return true;
        }
        if (trimmed.rfind("ParamOverride:", 0) == 0) {
            std::istringstream iss(trimmed.substr(14));
            std::string paramId, typeStr;
            if (iss >> paramId >> typeStr) {
                const VFXValueType vt = ParseValueTypeName(typeStr);
                VFXTypedValue val;
                val.Type = vt;
                switch (vt) {
                    case VFXValueType::Bool: {
                        std::string b;
                        iss >> b;
                        val.BoolVal = (b == "1" || b == "true");
                        break;
                    }
                    case VFXValueType::Int: {
                        iss >> val.IntVal;
                        break;
                    }
                    case VFXValueType::Float: {
                        iss >> val.VecVal.x;
                        break;
                    }
                    case VFXValueType::Vec2: {
                        iss >> val.VecVal.x >> val.VecVal.y;
                        break;
                    }
                    case VFXValueType::Vec3: {
                        iss >> val.VecVal.x >> val.VecVal.y >> val.VecVal.z;
                        break;
                    }
                    case VFXValueType::Vec4:
                    case VFXValueType::Color: {
                        iss >> val.VecVal.x >> val.VecVal.y >> val.VecVal.z >> val.VecVal.w;
                        break;
                    }
                }
                comp.SetParameterOverride(paramId, val);
            }
            return true;
        }
        if (trimmed.rfind("MaterialOverride:", 0) == 0) {
            std::istringstream iss(trimmed.substr(17));
            std::string emitterId, path;
            if (iss >> emitterId >> path) {
                comp.SetMaterialOverride(emitterId, Unquote(path), 0);
            }
            return true;
        }
        if (trimmed.rfind("MaterialOverrideUUID:", 0) == 0) {
            std::istringstream iss(trimmed.substr(21));
            std::string emitterId;
            uint64_t uuidVal = 0;
            if (iss >> emitterId >> uuidVal) {
                std::string existingPath;
                for (const auto& m : comp.MaterialOverrides) {
                    if (m.EmitterId == emitterId) {
                        existingPath = m.MaterialPath;
                        break;
                    }
                }
                comp.SetMaterialOverride(emitterId, existingPath, uuidVal);
            }
            return true;
        }
        return true;
    }

    bool FinalizeVFXComponentParse(VFXComponent& comp, VFXComponentParseState& state) {
        if (state.HadError || state.InInlineBlock) {
            state.InInlineBlock = false;
            state.InlineBuffer.clear();
            return false;
        }
        if (comp.BindingMode == VFXBindingMode::Reference) {
            comp.InlineDefinition = ParticleEffectDefinition{};
        }
        return true;
    }

    void WriteCharacterVFXComponentLines(std::ostream& out, const CharacterVFXComponent& cvfx) {
        out << "    CharacterVFXComponent:\n";
        out << "      Enabled: " << (cvfx.Enabled ? "true" : "false") << "\n";
        out << "      FootstepMinSpeed: " << cvfx.Config.FootstepMinSpeed << "\n";
        out << "      StrideLength: " << cvfx.Config.StrideLength << "\n";
        out << "      FootSpread: " << cvfx.Config.FootSpread << "\n";
        out << "      WalkPuffCount: " << cvfx.Config.WalkPuffCount << "\n";
        out << "      RunPuffCount: " << cvfx.Config.RunPuffCount << "\n";
        out << "      LandingImpactThreshold: " << cvfx.Config.LandingImpactThreshold << "\n";
        out << "      HeavyLandingThreshold: " << cvfx.Config.HeavyLandingThreshold << "\n";
        out << "      NormalLandingCount: " << cvfx.Config.NormalLandingCount << "\n";
        out << "      HeavyLandingCount: " << cvfx.Config.HeavyLandingCount << "\n";
        out << "      ShockwaveRadius: " << cvfx.Config.ShockwaveRadius << "\n";
        if (static_cast<uint64_t>(cvfx.Config.FootstepEffectAsset) != 0) {
            out << "      FootstepEffectAsset: " << static_cast<uint64_t>(cvfx.Config.FootstepEffectAsset) << "\n";
        }
        if (!cvfx.Config.FootstepEffectPath.empty()) {
            out << "      FootstepEffectRef: " << cvfx.Config.FootstepEffectPath << "\n";
        }
        if (static_cast<uint64_t>(cvfx.Config.LandingEffectAsset) != 0) {
            out << "      LandingEffectAsset: " << static_cast<uint64_t>(cvfx.Config.LandingEffectAsset) << "\n";
        }
        if (!cvfx.Config.LandingEffectPath.empty()) {
            out << "      LandingEffectRef: " << cvfx.Config.LandingEffectPath << "\n";
        }
    }

    bool ReadCharacterVFXComponentLine(const std::string& trimmed, CharacterVFXComponent& cvfx) {
        if (trimmed.rfind("Enabled:", 0) == 0) {
            cvfx.Enabled = (TrimView(trimmed.substr(8)) == "true");
        } else if (trimmed.rfind("FootstepMinSpeed:", 0) == 0) {
            try { cvfx.Config.FootstepMinSpeed = std::stof(TrimView(trimmed.substr(17))); } catch (...) {}
        } else if (trimmed.rfind("StrideLength:", 0) == 0) {
            try { cvfx.Config.StrideLength = std::stof(TrimView(trimmed.substr(13))); } catch (...) {}
        } else if (trimmed.rfind("FootSpread:", 0) == 0) {
            try { cvfx.Config.FootSpread = std::stof(TrimView(trimmed.substr(11))); } catch (...) {}
        } else if (trimmed.rfind("WalkPuffCount:", 0) == 0) {
            try { cvfx.Config.WalkPuffCount = static_cast<uint32_t>(std::stoul(TrimView(trimmed.substr(14)))); } catch (...) {}
        } else if (trimmed.rfind("RunPuffCount:", 0) == 0) {
            try { cvfx.Config.RunPuffCount = static_cast<uint32_t>(std::stoul(TrimView(trimmed.substr(13)))); } catch (...) {}
        } else if (trimmed.rfind("LandingImpactThreshold:", 0) == 0) {
            try { cvfx.Config.LandingImpactThreshold = std::stof(TrimView(trimmed.substr(23))); } catch (...) {}
        } else if (trimmed.rfind("HeavyLandingThreshold:", 0) == 0) {
            try { cvfx.Config.HeavyLandingThreshold = std::stof(TrimView(trimmed.substr(22))); } catch (...) {}
        } else if (trimmed.rfind("NormalLandingCount:", 0) == 0) {
            try { cvfx.Config.NormalLandingCount = static_cast<uint32_t>(std::stoul(TrimView(trimmed.substr(19)))); } catch (...) {}
        } else if (trimmed.rfind("HeavyLandingCount:", 0) == 0) {
            try { cvfx.Config.HeavyLandingCount = static_cast<uint32_t>(std::stoul(TrimView(trimmed.substr(18)))); } catch (...) {}
        } else if (trimmed.rfind("ShockwaveRadius:", 0) == 0) {
            try { cvfx.Config.ShockwaveRadius = std::stof(TrimView(trimmed.substr(16))); } catch (...) {}
        } else if (trimmed.rfind("FootstepEffectAsset:", 0) == 0) {
            try { cvfx.Config.FootstepEffectAsset = UUID(std::stoull(TrimView(trimmed.substr(20)))); } catch (...) {}
        } else if (trimmed.rfind("FootstepEffectRef:", 0) == 0) {
            cvfx.Config.FootstepEffectPath = Unquote(TrimView(trimmed.substr(18)));
        } else if (trimmed.rfind("LandingEffectAsset:", 0) == 0) {
            try { cvfx.Config.LandingEffectAsset = UUID(std::stoull(TrimView(trimmed.substr(19)))); } catch (...) {}
        } else if (trimmed.rfind("LandingEffectRef:", 0) == 0) {
            cvfx.Config.LandingEffectPath = Unquote(TrimView(trimmed.substr(17)));
        }
        return true;
    }

} // namespace Axle
