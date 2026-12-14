#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/AssetDSL.hpp>
#include "MaterialGraphInternal.hpp"
#include <cctype>
#include <cstdio>
#include <iomanip>
#include <limits>
#include <locale>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace Kite {
namespace {
    [[noreturn]] void Fail(std::string code, std::string message, uint64_t node = 0, std::string field = {}) {
        throw MaterialGraphDiagnostic{std::move(code), std::move(message), {}, node, std::move(field)};
    }

    std::string TypeName(MaterialValueType type) {
        const auto result = MaterialGraphInternal::HLSLTypeName(type);
        if (result.empty()) Fail("MG_HLSL_TYPE", "Unsupported numeric type");
        return result;
    }

    std::string Literal(const MaterialValue& value) {
        const auto result = MaterialGraphInternal::FormatHLSLLiteral(value);
        if (result.empty()) Fail("MG_HLSL_TYPE", "Unsupported numeric type");
        return result;
    }

    std::string StringProperty(const MaterialIRNode& node, const std::string& name) {
        const auto property = std::find_if(node.Properties.begin(), node.Properties.end(), [&](const auto& p){return p.first == name;});
        if (property == node.Properties.end() || !std::holds_alternative<std::string>(property->second))
            Fail("MG_HLSL_RESOURCE", "Lowering requires a declared string resource property", node.ID, name);
        return std::get<std::string>(property->second);
    }

    bool IsParticleOnlyGraphNode(std::string_view type) {
        return type == "ParticleColor" || type == "ParticleAge" || type == "ParticleVelocity" ||
               type == "ParticleRandom" || type == "ParticleCustomData" || type == "FlipbookUV" ||
               type == "SoftParticleFade" || type == "CameraDistanceFade";
    }

    bool IsPixelOnlyGraphNode(std::string_view type) {
        return type == "ScreenPosition" || type == "SceneDepth" || type == "PixelDepth" ||
               type == "IsFrontFace" || type == "DitherTemporalAA" || type == "ParallaxOcclusionMapping";
    }

    std::string BuildDitherHelperHLSL() {
        return
            "#ifndef KITE_M36_DITHER_HELPER\n"
            "#define KITE_M36_DITHER_HELPER 1\n"
            "float KiteEvaluateDitherTemporalAA(float alpha, float offset, float2 pixelPos, float timeSec) {\n"
            "    float phase = frac(timeSec * 23.13) * 0.61803398875;\n"
            "    float ign = frac(52.9829189 * frac(dot(pixelPos + phase * 17.0, float2(0.06711056, 0.00583715))));\n"
            "    float threshold = frac(ign + offset);\n"
            "    return alpha - threshold;\n"
            "}\n"
            "#endif\n";
    }

    std::string BuildMaterialAttributesHelperHLSL() {
        return
            "#ifndef KITE_MATERIAL_ATTRIBUTES_DEFINED\n"
            "#define KITE_MATERIAL_ATTRIBUTES_DEFINED 1\n"
            "struct KiteMaterialAttributes {\n"
            "    float3 BaseColor;\n"
            "    float  Metallic;\n"
            "    float  Roughness;\n"
            "    float3 Normal;\n"
            "    float3 Emission;\n"
            "    float  AO;\n"
            "    float  Specular;\n"
            "    float  Opacity;\n"
            "    float  Clearcoat;\n"
            "    float  ClearcoatRoughness;\n"
            "    float3 SubsurfaceColor;\n"
            "    float  SubsurfaceRadius;\n"
            "    float  Anisotropy;\n"
            "    float  AnisotropyRotation;\n"
            "    float3 SheenColor;\n"
            "    float  SheenRoughness;\n"
            "    float3 AbsorptionColor;\n"
            "    float  IOR;\n"
            "    float  Dispersion;\n"
            "    float  RefractionStrength;\n"
            "    float  Thickness;\n"
            "    float3 RefractionTint;\n"
            "    float  MicroShadowStrength;\n"
            "    float3 WorldPositionOffset;\n"
            "    float  Displacement;\n"
            "    float  DisplacementMagnitude;\n"
            "    float  DisplacementCenter;\n"
            "    float  PixelDepthOffset;\n"
            "};\n"
            "KiteMaterialAttributes KiteDefaultMaterialAttributes() {\n"
            "    KiteMaterialAttributes a;\n"
            "    a.BaseColor = float3(1.0, 1.0, 1.0);\n"
            "    a.Metallic = 0.0;\n"
            "    a.Roughness = 0.5;\n"
            "    a.Normal = float3(0.0, 0.0, 1.0);\n"
            "    a.Emission = float3(0.0, 0.0, 0.0);\n"
            "    a.AO = 1.0;\n"
            "    a.Specular = 0.5;\n"
            "    a.Opacity = 1.0;\n"
            "    a.Clearcoat = 0.0;\n"
            "    a.ClearcoatRoughness = 0.04;\n"
            "    a.SubsurfaceColor = float3(0.0, 0.0, 0.0);\n"
            "    a.SubsurfaceRadius = 0.0;\n"
            "    a.Anisotropy = 0.0;\n"
            "    a.AnisotropyRotation = 0.0;\n"
            "    a.SheenColor = float3(0.0, 0.0, 0.0);\n"
            "    a.SheenRoughness = -1.0;\n"
            "    a.AbsorptionColor = float3(0.0, 0.0, 0.0);\n"
            "    a.IOR = 1.5;\n"
            "    a.Dispersion = 0.0;\n"
            "    a.RefractionStrength = 0.0;\n"
            "    a.Thickness = 0.1;\n"
            "    a.RefractionTint = float3(1.0, 1.0, 1.0);\n"
            "    a.MicroShadowStrength = 0.0;\n"
            "    a.WorldPositionOffset = float3(0.0, 0.0, 0.0);\n"
            "    a.Displacement = 0.0;\n"
            "    a.DisplacementMagnitude = 0.0;\n"
            "    a.DisplacementCenter = 0.5;\n"
            "    a.PixelDepthOffset = 0.0;\n"
            "    return a;\n"
            "}\n"
            "#endif\n";
    }

    std::string BuildNoiseHelpersHLSL() {
        return
            "#ifndef KITE_M36_NOISE_HELPERS\n"
            "#define KITE_M36_NOISE_HELPERS 1\n"
            "float2 KiteHash22(float2 p) {\n"
            "    float3 p3 = frac(float3(p.xyx) * float3(0.1031, 0.1030, 0.0973));\n"
            "    p3 += dot(p3, p3.yzx + 33.33);\n"
            "    return frac((p3.xx + p3.yz) * p3.zy);\n"
            "}\n"
            "float3 KiteHash33(float3 p3) {\n"
            "    p3 = frac(p3 * float3(0.1031, 0.1030, 0.0973));\n"
            "    p3 += dot(p3, p3.yxz + 33.33);\n"
            "    return frac((p3.xxy + p3.yxx) * p3.zyx);\n"
            "}\n"
            "float KiteSimplexNoise2D(float2 v) {\n"
            "    const float K1 = 0.366025404; // (sqrt(3)-1)/2\n"
            "    const float K2 = 0.211324865; // (3-sqrt(3))/6\n"
            "    float2 i = floor(v + (v.x + v.y) * K1);\n"
            "    float2 a = v - i + (i.x + i.y) * K2;\n"
            "    float m = step(a.y, a.x);\n"
            "    float2 o = float2(m, 1.0 - m);\n"
            "    float2 b = a - o + K2;\n"
            "    float2 c = a - 1.0 + 2.0 * K2;\n"
            "    float3 h = max(0.5 - float3(dot(a, a), dot(b, b), dot(c, c)), 0.0);\n"
            "    float2 g0 = KiteHash22(i) * 2.0 - 1.0;\n"
            "    float2 g1 = KiteHash22(i + o) * 2.0 - 1.0;\n"
            "    float2 g2 = KiteHash22(i + 1.0) * 2.0 - 1.0;\n"
            "    float3 n = h * h * h * h * float3(dot(a, g0), dot(b, g1), dot(c, g2));\n"
            "    return saturate(0.5 + 35.0 * dot(n, float3(1.0, 1.0, 1.0)));\n"
            "}\n"
            "float KiteSimplexNoise3D(float3 p) {\n"
            "    float3 i = floor(p + dot(p, float3(1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0)));\n"
            "    float3 x0 = p - i + dot(i, float3(1.0 / 6.0, 1.0 / 6.0, 1.0 / 6.0));\n"
            "    float3 g = step(x0.yzx, x0.xyz);\n"
            "    float3 l = 1.0 - g;\n"
            "    float3 i1 = min(g.xyz, l.zxy);\n"
            "    float3 i2 = max(g.xyz, l.zxy);\n"
            "    float3 x1 = x0 - i1 + 1.0 / 6.0;\n"
            "    float3 x2 = x0 - i2 + 1.0 / 3.0;\n"
            "    float3 x3 = x0 - 0.5;\n"
            "    float4 m = max(0.6 - float4(dot(x0, x0), dot(x1, x1), dot(x2, x2), dot(x3, x3)), 0.0);\n"
            "    m = m * m;\n"
            "    float4 m4 = m * m;\n"
            "    float3 grad0 = KiteHash33(i) * 2.0 - 1.0;\n"
            "    float3 grad1 = KiteHash33(i + i1) * 2.0 - 1.0;\n"
            "    float3 grad2 = KiteHash33(i + i2) * 2.0 - 1.0;\n"
            "    float3 grad3 = KiteHash33(i + 1.0) * 2.0 - 1.0;\n"
            "    float4 proj = float4(dot(x0, grad0), dot(x1, grad1), dot(x2, grad2), dot(x3, grad3));\n"
            "    return saturate(0.5 + 21.0 * dot(m4, proj));\n"
            "}\n"
            "float2 KiteVoronoi2D(float2 x, float jitter) {\n"
            "    float2 n = floor(x);\n"
            "    float2 f = frac(x);\n"
            "    float minD = 8.0;\n"
            "    float cellId = 0.0;\n"
            "    for (int j = -1; j <= 1; ++j) {\n"
            "        for (int i = -1; i <= 1; ++i) {\n"
            "            float2 g = float2(float(i), float(j));\n"
            "            float2 o = KiteHash22(n + g);\n"
            "            float2 r = g + (0.5 + (o - 0.5) * jitter) - f;\n"
            "            float d = dot(r, r);\n"
            "            if (d < minD) { minD = d; cellId = o.x; }\n"
            "        }\n"
            "    }\n"
            "    return float2(sqrt(minD), cellId);\n"
            "}\n"
            "float2 KiteVoronoi3D(float3 x, float jitter) {\n"
            "    float3 n = floor(x);\n"
            "    float3 f = frac(x);\n"
            "    float minD = 8.0;\n"
            "    float cellId = 0.0;\n"
            "    for (int k = -1; k <= 1; ++k) {\n"
            "        for (int j = -1; j <= 1; ++j) {\n"
            "            for (int i = -1; i <= 1; ++i) {\n"
            "                float3 g = float3(float(i), float(j), float(k));\n"
            "                float3 o = KiteHash33(n + g);\n"
            "                float3 r = g + (0.5 + (o - 0.5) * jitter) - f;\n"
            "                float d = dot(r, r);\n"
            "                if (d < minD) { minD = d; cellId = o.x; }\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "    return float2(sqrt(minD), cellId);\n"
            "}\n"
            "float KiteFBM2D(float2 p, float lacunarity, float gain, uint octaves) {\n"
            "    float sum = 0.0; float amp = 0.5; float norm = 0.0;\n"
            "    for (uint i = 0u; i < octaves; ++i) {\n"
            "        sum += amp * KiteSimplexNoise2D(p);\n"
            "        norm += amp;\n"
            "        p *= max(lacunarity, 1.0);\n"
            "        amp *= clamp(gain, 0.0, 1.0);\n"
            "    }\n"
            "    return sum / max(norm, 1e-5);\n"
            "}\n"
            "float KiteFBM3D(float3 p, float lacunarity, float gain, uint octaves) {\n"
            "    float sum = 0.0; float amp = 0.5; float norm = 0.0;\n"
            "    for (uint i = 0u; i < octaves; ++i) {\n"
            "        sum += amp * KiteSimplexNoise3D(p);\n"
            "        norm += amp;\n"
            "        p *= max(lacunarity, 1.0);\n"
            "        amp *= clamp(gain, 0.0, 1.0);\n"
            "    }\n"
            "    return sum / max(norm, 1e-5);\n"
            "}\n"
            "#endif\n";
    }

    bool CollectWPONodeIds(const MaterialGraphIR& ir, std::unordered_set<uint64_t>& outNodeIds, MaterialGraphDiagnostic* outError = nullptr) {
        outNodeIds.clear();
        std::unordered_map<uint64_t, const MaterialIRNode*> nodeMap;
        const MaterialIRNode* outNode = nullptr;
        for (const auto& n : ir.Nodes) {
            nodeMap.emplace(n.ID, &n);
            if (n.ID == ir.OutputNode) outNode = &n;
        }
        if (!outNode) return false;
        const MaterialIRInput* wpoPin = nullptr;
        const MaterialIRInput* attrPin = nullptr;
        for (const auto& pin : outNode->Inputs) {
            if (pin.Name == "WorldPositionOffset") {
                wpoPin = &pin;
            } else if (pin.Name == "MaterialAttributes") {
                attrPin = &pin;
            }
        }
        auto getStrProp = [](const MaterialIRNode& n, std::string_view key, std::string defVal = {}) {
            for (const auto& [pn, pv] : n.Properties) {
                if (pn == key) {
                    if (const auto* s = std::get_if<std::string>(&pv)) return *s;
                }
            }
            return defVal;
        };
        auto pinHasNonZero = [](const MaterialIRInput* pin) {
            if (!pin) return false;
            if (pin->Connection.has_value()) return true;
            if (pin->Default) {
                for (float v : pin->Default->Components) {
                    if (std::abs(v) > 1e-6f) return true;
                }
            }
            return false;
        };

        bool usesWPO = false;
        if (wpoPin) {
            usesWPO = pinHasNonZero(wpoPin);
            if (!usesWPO) return false;
            if (wpoPin->Connection) {
                std::vector<uint64_t> stack{ wpoPin->Connection->NodeID };
                while (!stack.empty()) {
                    const uint64_t id = stack.back();
                    stack.pop_back();
                    if (!outNodeIds.insert(id).second) continue;
                    auto it = nodeMap.find(id);
                    if (it == nodeMap.end()) continue;
                    for (const auto& pin : it->second->Inputs) {
                        if (pin.Connection) stack.push_back(pin.Connection->NodeID);
                    }
                }
            }
        } else if (attrPin && attrPin->Connection) {
            std::vector<uint64_t> stack{ attrPin->Connection->NodeID };
            while (!stack.empty()) {
                const uint64_t id = stack.back();
                stack.pop_back();
                if (!outNodeIds.insert(id).second) continue;
                auto it = nodeMap.find(id);
                if (it == nodeMap.end()) continue;
                const MaterialIRNode& n = *it->second;
                if (n.Type == "MakeMaterialAttributes") {
                    for (const auto& pin : n.Inputs) {
                        if (pin.Name == "WorldPositionOffset") {
                            if (pinHasNonZero(&pin)) usesWPO = true;
                            if (pin.Connection) stack.push_back(pin.Connection->NodeID);
                        }
                    }
                } else if (n.Type == "SetMaterialAttributes") {
                    const bool setsWPO = (getStrProp(n, "attribute", "BaseColor") == "WorldPositionOffset");
                    for (const auto& pin : n.Inputs) {
                        if (pin.Name == "attributes") {
                            if (pin.Connection) stack.push_back(pin.Connection->NodeID);
                        } else if (pin.Name == "value" && setsWPO) {
                            if (pinHasNonZero(&pin)) usesWPO = true;
                            if (pin.Connection) stack.push_back(pin.Connection->NodeID);
                        }
                    }
                } else {
                    for (const auto& pin : n.Inputs) {
                        if (pin.Connection) stack.push_back(pin.Connection->NodeID);
                    }
                }
            }
            if (!usesWPO) {
                outNodeIds.clear();
                return false;
            }
        } else {
            return false;
        }
        for (const auto& n : ir.Nodes) {
            if (!outNodeIds.contains(n.ID)) continue;
            if (n.Type == "SampleTexture2D" || n.Type == "TextureParameter2D" || n.Type == "TriplanarSample") {
                if (outError) {
                    *outError = {"MG_WPO_IMPLICIT_SAMPLE",
                        "WorldPositionOffset cannot use implicit-derivative texture node '" + n.Type + "'; use SampleTexture2DLOD instead",
                        {}, n.ID, "WorldPositionOffset", "Validation"};
                } else {
                    Fail("MG_WPO_IMPLICIT_SAMPLE",
                        "WorldPositionOffset cannot use implicit-derivative texture node '" + n.Type + "'; use SampleTexture2DLOD instead",
                        n.ID, "WorldPositionOffset");
                }
                return false;
            }
            if (IsPixelOnlyGraphNode(n.Type)) {
                if (outError) {
                    *outError = {"MG_WPO_PIXEL_ONLY_NODE",
                        "Pixel-stage node '" + n.Type + "' cannot drive WorldPositionOffset (vertex stage)",
                        {}, n.ID, "WorldPositionOffset", "Validation"};
                } else {
                    Fail("MG_WPO_PIXEL_ONLY_NODE",
                        "Pixel-stage node '" + n.Type + "' cannot drive WorldPositionOffset (vertex stage)",
                        n.ID, "WorldPositionOffset");
                }
                return false;
            }
            if (n.Type == "Fresnel" || n.Type == "TerrainSplatBlend" || n.Type == "TerrainVirtualSplatBlend" ||
                n.Type == "WaterRibbonSurface" || IsParticleOnlyGraphNode(n.Type)) {
                if (outError) {
                    *outError = {"MG_WPO_UNSUPPORTED_NODE",
                        "Node '" + n.Type + "' is unsupported in WorldPositionOffset subgraph",
                        {}, n.ID, "WorldPositionOffset", "Validation"};
                } else {
                    Fail("MG_WPO_UNSUPPORTED_NODE",
                        "Node '" + n.Type + "' is unsupported in WorldPositionOffset subgraph",
                        n.ID, "WorldPositionOffset");
                }
                return false;
            }
        }
        return true;
    }

    std::pair<bool,float> TryStaticScalar(const MaterialGraphIR& ir,
        const std::unordered_map<uint64_t, const MaterialIRNode*>& nodeMap,
        const MaterialIRInput* pin, float fallback, bool* outIsParam) {
        if (outIsParam) *outIsParam = false;
        auto evalNodePin = [&](auto& self, const MaterialIRInput* p, int depth) -> std::pair<bool, float> {
            if (!p || depth > 16) return { false, fallback };
            if (!p->Connection) {
                const float v = (p->Default && !p->Default->Components.empty()) ? p->Default->Components[0] : fallback;
                return { true, v };
            }
            auto it = nodeMap.find(p->Connection->NodeID);
            if (it == nodeMap.end()) return { false, fallback };
            const MaterialIRNode& n = *it->second;
            if (n.Type == "Constant") {
                for (const auto& prop : n.Properties) {
                    if (prop.first == "value" && std::holds_alternative<MaterialValue>(prop.second)) {
                        const auto& mv = std::get<MaterialValue>(prop.second);
                        if (!mv.Components.empty()) {
                            return { true, mv.Components[0] };
                        }
                    }
                }
            } else if (n.Type == "ParameterRef") {
                for (const auto& attr : n.Attributes) {
                    if (attr.first == "parameter" && std::holds_alternative<std::string>(attr.second)) {
                        const auto& paramName = std::get<std::string>(attr.second);
                        for (const auto& param : ir.Parameters) {
                            if (param.Name == paramName && !param.Default.Components.empty()) {
                                if (outIsParam) *outIsParam = true;
                                return { true, param.Default.Components[0] };
                            }
                        }
                    }
                }
            } else if (n.Type == "StaticSwitch") {
                bool takeTrue = false;
                for (const auto& [pn, pv] : n.Properties) {
                    if (pn == "defaultValue") {
                        if (const auto* b = std::get_if<bool>(&pv)) takeTrue = *b;
                        break;
                    }
                }
                const std::string_view activeName = takeTrue ? "true" : "false";
                for (const auto& sp : n.Inputs) {
                    if (sp.Name == activeName) return self(self, &sp, depth + 1);
                }
            }
            return { false, fallback };
        };
        return evalNodePin(evalNodePin, pin, 0);
    }

    bool CollectDisplacementNodeIds(
        const MaterialGraphIR& ir,
        std::unordered_set<uint64_t>& outNodeIds,
        float* outMagHint = nullptr,
        float* outCenterHint = nullptr,
        MaterialGraphDiagnostic* outError = nullptr) {
        outNodeIds.clear();
        if (outMagHint) *outMagHint = 0.0f;
        if (outCenterHint) *outCenterHint = 0.5f;

        std::unordered_map<uint64_t, const MaterialIRNode*> nodeMap;
        const MaterialIRNode* outNode = nullptr;
        for (const auto& n : ir.Nodes) {
            nodeMap.emplace(n.ID, &n);
            if (n.ID == ir.OutputNode) outNode = &n;
        }
        if (!outNode) return false;

        const MaterialIRInput* dispPin = nullptr;
        const MaterialIRInput* magPin = nullptr;
        const MaterialIRInput* centerPin = nullptr;
        const MaterialIRInput* attrPin = nullptr;
        for (const auto& pin : outNode->Inputs) {
            if (pin.Name == "Displacement") dispPin = &pin;
            else if (pin.Name == "DisplacementMagnitude") magPin = &pin;
            else if (pin.Name == "DisplacementCenter") centerPin = &pin;
            else if (pin.Name == "MaterialAttributes") attrPin = &pin;
        }
        if (!dispPin && !magPin && !attrPin) return false;

        auto hasNonZeroDefault = [](const MaterialIRInput* pin) {
            if (!pin || !pin->Default) return false;
            for (float v : pin->Default->Components) {
                if (std::abs(v) > 1e-6f) return true;
            }
            return false;
        };
        auto getStrProp = [](const MaterialIRNode& n, std::string_view key, std::string defVal = {}) {
            for (const auto& [pn, pv] : n.Properties) {
                if (pn == key) {
                    if (const auto* s = std::get_if<std::string>(&pv)) return *s;
                }
            }
            return defVal;
        };

        auto tryConstScalar = [&](const MaterialIRInput* pin, float fallback, bool* isParam = nullptr) {
            return TryStaticScalar(ir, nodeMap, pin, fallback, isParam);
        };

        if (attrPin && !dispPin && !magPin) {
            if (!attrPin->Connection) return false;
            bool attrDispActive = false;
            float magHint = 0.0f;
            float centerHint = 0.5f;
            std::vector<uint64_t> stack{ attrPin->Connection->NodeID };
            while (!stack.empty()) {
                const uint64_t id = stack.back();
                stack.pop_back();
                if (!outNodeIds.insert(id).second) continue;
                auto it = nodeMap.find(id);
                if (it == nodeMap.end()) continue;
                const MaterialIRNode& n = *it->second;
                if (n.Type == "MakeMaterialAttributes") {
                    const MaterialIRInput* mDisp = nullptr;
                    const MaterialIRInput* mMag = nullptr;
                    const MaterialIRInput* mCen = nullptr;
                    for (const auto& pin : n.Inputs) {
                        if (pin.Name == "Displacement") mDisp = &pin;
                        else if (pin.Name == "DisplacementMagnitude") mMag = &pin;
                        else if (pin.Name == "DisplacementCenter") mCen = &pin;
                    }
                    if ((mDisp && (mDisp->Connection.has_value() || hasNonZeroDefault(mDisp))) ||
                        (mMag && (mMag->Connection.has_value() || hasNonZeroDefault(mMag)))) {
                        attrDispActive = true;
                        const auto [sM, vM] = tryConstScalar(mMag, 0.0f);
                        const auto [sC, vC] = tryConstScalar(mCen, 0.5f);
                        magHint = std::max(magHint, sM ? std::abs(vM) : 0.25f);
                        if (sC) centerHint = vC;
                        if (mDisp && mDisp->Connection) stack.push_back(mDisp->Connection->NodeID);
                        if (mMag && mMag->Connection) stack.push_back(mMag->Connection->NodeID);
                        if (mCen && mCen->Connection) stack.push_back(mCen->Connection->NodeID);
                    }
                } else if (n.Type == "SetMaterialAttributes") {
                    const std::string attrName = getStrProp(n, "attribute", "BaseColor");
                    const bool isDispField = (attrName == "Displacement" || attrName == "DisplacementMagnitude" || attrName == "DisplacementCenter");
                    for (const auto& pin : n.Inputs) {
                        if (pin.Name == "attributes") {
                            if (pin.Connection) stack.push_back(pin.Connection->NodeID);
                        } else if (pin.Name == "value" && isDispField) {
                            attrDispActive = true;
                            if (attrName == "DisplacementMagnitude") {
                                const auto [sM, vM] = tryConstScalar(&pin, 0.25f);
                                magHint = std::max(magHint, sM ? std::abs(vM) : 0.25f);
                            }
                            if (pin.Connection) stack.push_back(pin.Connection->NodeID);
                        }
                    }
                } else {
                    for (const auto& pin : n.Inputs) {
                        if (pin.Connection) stack.push_back(pin.Connection->NodeID);
                    }
                }
            }
            if (!attrDispActive) {
                outNodeIds.clear();
                return false;
            }
            if (outMagHint) *outMagHint = (magHint > 1e-6f) ? magHint : 0.25f;
            if (outCenterHint) *outCenterHint = centerHint;
        } else {
            const bool usesDisplacement =
                (dispPin && (dispPin->Connection.has_value() || hasNonZeroDefault(dispPin))) ||
                (magPin && (magPin->Connection.has_value() || hasNonZeroDefault(magPin)));
            if (!usesDisplacement) return false;

            bool dispIsParam = false;
            const auto [staticDisp, dispVal] = tryConstScalar(dispPin, 0.0f, &dispIsParam);
            bool isParamZero = false;
            const auto [staticMag, magVal] = tryConstScalar(magPin, 0.0f, &isParamZero);
            isParamZero = isParamZero && (std::abs(magVal) <= 1e-6f);
            if (staticDisp && !dispIsParam && std::abs(dispVal) <= 1e-6f &&
                staticMag && !isParamZero && std::abs(magVal) <= 1e-6f) {
                return false;
            }

            if (outMagHint) {
                if (staticMag) {
                    *outMagHint = (std::abs(magVal) > 1e-6f) ? std::abs(magVal) : (isParamZero ? 0.0f : 0.25f);
                } else {
                    *outMagHint = std::max(0.25f, std::abs(magVal));
                }
            }
            const auto [staticCenter, centerVal] = tryConstScalar(centerPin, 0.5f);
            if (outCenterHint) {
                *outCenterHint = staticCenter ? centerVal : 0.5f;
            }

            std::vector<uint64_t> stack;
            if (dispPin && dispPin->Connection) stack.push_back(dispPin->Connection->NodeID);
            if (magPin && magPin->Connection) stack.push_back(magPin->Connection->NodeID);
            if (centerPin && centerPin->Connection) stack.push_back(centerPin->Connection->NodeID);
            while (!stack.empty()) {
                const uint64_t id = stack.back();
                stack.pop_back();
                if (!outNodeIds.insert(id).second) continue;
                auto it = nodeMap.find(id);
                if (it == nodeMap.end()) continue;
                for (const auto& pin : it->second->Inputs) {
                    if (pin.Connection) stack.push_back(pin.Connection->NodeID);
                }
            }
        }

        for (const auto& n : ir.Nodes) {
            if (!outNodeIds.contains(n.ID)) continue;
            if (n.Type == "SampleTexture2D" || n.Type == "TextureParameter2D" || n.Type == "TriplanarSample") {
                if (outError) {
                    *outError = {"MG_DISP_TEX_LOD",
                        "Displacement cannot use implicit-derivative texture node '" + n.Type + "'; use SampleTexture2DLOD instead",
                        {}, n.ID, "Displacement", "Validation"};
                } else {
                    Fail("MG_DISP_TEX_LOD",
                        "Displacement cannot use implicit-derivative texture node '" + n.Type + "'; use SampleTexture2DLOD instead",
                        n.ID, "Displacement");
                }
                return false;
            }
            if (IsPixelOnlyGraphNode(n.Type)) {
                if (outError) {
                    *outError = {"MG_DISP_PIXEL_ONLY",
                        "Pixel-stage node '" + n.Type + "' cannot drive Displacement (tessellation evaluation stage)",
                        {}, n.ID, "Displacement", "Validation"};
                } else {
                    Fail("MG_DISP_PIXEL_ONLY",
                        "Pixel-stage node '" + n.Type + "' cannot drive Displacement (tessellation evaluation stage)",
                        n.ID, "Displacement");
                }
                return false;
            }
            if (IsParticleOnlyGraphNode(n.Type)) {
                if (outError) {
                    *outError = {"MG_DISP_PARTICLE_ONLY",
                        "Particle-stage node '" + n.Type + "' cannot drive Displacement subgraph",
                        {}, n.ID, "Displacement", "Validation"};
                } else {
                    Fail("MG_DISP_PARTICLE_ONLY",
                        "Particle-stage node '" + n.Type + "' cannot drive Displacement subgraph",
                        n.ID, "Displacement");
                }
                return false;
            }
            if (n.Type == "Fresnel" || n.Type == "WaterRibbonSurface") {
                if (outError) {
                    *outError = {"MG_DISP_UNSUPPORTED_NODE",
                        "Node '" + n.Type + "' is unsupported in Displacement subgraph",
                        {}, n.ID, "Displacement", "Validation"};
                } else {
                    Fail("MG_DISP_UNSUPPORTED_NODE",
                        "Node '" + n.Type + "' is unsupported in Displacement subgraph",
                        n.ID, "Displacement");
                }
                return false;
            }
        }
        return true;
    }

    MaterialGraphBindlessEligibility EvaluateBindlessEligibilityFromIR(const MaterialGraphIR& ir, const MaterialHLSLRegistry& lowerings) {
        MaterialGraphBindlessEligibility elig{};
        if (ir.SurfaceType != "Opaque" && ir.SurfaceType != "Cutout" &&
            ir.SurfaceType != "AlphaCutout" && ir.SurfaceType != "Transparent") {
            elig.Reason = "MG_BINDLESS_SURFACE_TYPE: surface type '" + ir.SurfaceType + "' uses fixed-slot path";
            return elig;
        }
        std::unordered_set<uint64_t> wpoNodeIds;
        MaterialGraphDiagnostic wpoErr;
        (void)CollectWPONodeIds(ir, wpoNodeIds, &wpoErr);
        if (!wpoErr.Code.empty()) {
            elig.Reason = wpoErr.Code + ": " + wpoErr.Message;
            return elig;
        }
        std::unordered_set<uint64_t> dispNodeIds;
        MaterialGraphDiagnostic dispErr;
        (void)CollectDisplacementNodeIds(ir, dispNodeIds, nullptr, nullptr, &dispErr);
        if (!dispErr.Code.empty()) {
            elig.Reason = dispErr.Code + ": " + dispErr.Message;
            return elig;
        }
        uint32_t texCount = 0u;
        for (const auto& node : ir.Nodes) {
            if (IsParticleOnlyGraphNode(node.Type)) {
                elig.Reason = "MG_BINDLESS_PARTICLE_NODE: particle node '" + node.Type + "' requires vertex-pulling particle path";
                return elig;
            }
            const auto* lowering = lowerings.Find(node.Type);
            if (!lowering || lowering->DefinitionRevision != node.DefinitionRevision) {
                elig.Reason = "MG_BINDLESS_UNSUPPORTED_NODE: node '" + node.Type + "' lacks matching HLSL lowering";
                return elig;
            }
            if (!lowering->TextureSlots.empty()) {
                texCount += static_cast<uint32_t>(lowering->TextureSlots.size());
            } else if (lowering->TexturePathProperty) {
                ++texCount;
            }
        }
        elig.TextureCount = texCount;
        if (texCount > kMaxMaterialGraphBindlessTexturesTier2) {
            elig.Reason = "MG_BINDLESS_TEXTURE_LIMIT: graph samples " + std::to_string(texCount) +
                          " textures (max " + std::to_string(kMaxMaterialGraphBindlessTexturesTier2) + " for space9 bindless)";
            return elig;
        }
        elig.MinRequiredTier = (texCount > kMaxMaterialGraphBindlessTexturesTier1) ? 2u : 1u;
        elig.Eligible = true;
        elig.Reason = "space9_bindless_eligible";
        return elig;
    }

    MaterialGraphBindlessEligibility EvaluateBindlessComputeEligibilityFromIR(const MaterialGraphIR& ir, const MaterialHLSLRegistry& lowerings) {
        MaterialGraphBindlessEligibility elig = EvaluateBindlessEligibilityFromIR(ir, lowerings);
        if (!elig.Eligible) {
            return elig;
        }
        for (const auto& node : ir.Nodes) {
            const auto* lowering = lowerings.Find(node.Type);
            if (!lowering) continue;
            bool usesTexArray = lowering->UsesTexture2DArray || node.Type == "TerrainSplatBlend";
            for (const auto& slot : lowering->TextureSlots) {
                if (slot.IsTextureArray) usesTexArray = true;
            }
            if (usesTexArray) {
                elig.Eligible = false;
                elig.Reason = "MG_BINDLESS_TEXTURE2DARRAY: Texture2DArray material graphs opt out of compute VisBuffer path";
                return elig;
            }
        }
        if (ir.SurfaceType != "Opaque" && ir.SurfaceType != "Cutout") {
            elig.Eligible = false;
            elig.Reason = "MG_VIS_SURFACE_TYPE: compute VisBuffer resolve only handles Opaque or Cutout graphs (got '" + ir.SurfaceType + "')";
            return elig;
        }
        for (const auto& node : ir.Nodes) {
            if (node.ID != ir.OutputNode) continue;
            auto isNonDefault = [&](std::string_view pinName, float expectedScalar) {
                for (const auto& pin : node.Inputs) {
                    if (pin.Name != pinName) continue;
                    if (pin.Connection.has_value()) return true;
                    if (pin.Default) {
                        for (float v : pin.Default->Components) {
                            if (std::abs(v - expectedScalar) > 1e-6f) return true;
                        }
                    }
                }
                return false;
            };
            if (isNonDefault("SubsurfaceRadius", 0.0f) && isNonDefault("SubsurfaceColor", 0.0f)) {
                elig.Eligible = false;
                elig.Reason = "MG_VIS_SUBSURFACE: Subsurface MaterialGraph routes cleanly to ForwardOpaquePass sharing SceneDepth";
                return elig;
            }
            const bool hasCoatOrAniso = isNonDefault("Clearcoat", 0.0f) || isNonDefault("Anisotropy", 0.0f);
            bool hasSheen = isNonDefault("SheenColor", 0.0f);
            for (const auto& pin : node.Inputs) {
                if (pin.Name == "SheenRoughness") {
                    if (pin.Connection.has_value()) {
                        hasSheen = true;
                    } else if (pin.Default && !pin.Default->Components.empty() && pin.Default->Components[0] >= 0.0f) {
                        hasSheen = true;
                    }
                }
            }
            if (hasCoatOrAniso && hasSheen) {
                elig.Eligible = false;
                elig.Reason = "MG_VIS_DUAL_LOBE: Dual-lobe (Clearcoat/Anisotropy + Sheen) MaterialGraph routes cleanly to ForwardOpaquePass";
                return elig;
            }
        }
        elig.Reason = "space9_vis_compute_eligible";
        return elig;
    }

    MaterialHLSLSource LowerValidated(const MaterialGraphIR& ir, const MaterialNodeRegistry& definitions, const MaterialHLSLRegistry& lowerings, bool emitBindlessSpace9 = false, bool emitBindlessCompute = false) {
        MaterialHLSLSource source;
        source.UsesBindlessSpace9 = emitBindlessSpace9 || emitBindlessCompute;
        source.UsesBindlessCompute = emitBindlessCompute;
        std::map<std::string, std::string> parameterSymbols;
        std::ostringstream declarations;
        std::ostringstream computeParamLoads;
        if (!ir.Parameters.empty()) {
            if (emitBindlessCompute || emitBindlessSpace9) {
                uint32_t relOffset = 0u;
                for (const auto& parameter : ir.Parameters) {
                    const auto symbol = "mg_p" + std::to_string(source.Parameters.size());
                    const uint32_t comps = static_cast<uint32_t>(MaterialGraphInternal::Width(parameter.Default.Type));
                    const uint32_t byteSize = comps * 4u;
                    if ((relOffset % 16u) + byteSize > 16u) {
                        relOffset = (relOffset + 15u) & ~15u;
                    }
                    const uint32_t heapByteOffset = 64u + relOffset;
                    relOffset += byteSize;

                    parameterSymbols.emplace(parameter.Name, symbol);
                    source.Parameters.push_back({parameter.Name, symbol, parameter.Default});
                    source.ComputeParamLayout.push_back({parameter.Name, symbol, parameter.Default.Type, heapByteOffset, byteSize});

                    const char* loadFn = (comps == 1u) ? "Load" : (comps == 2u) ? "Load2" : (comps == 3u) ? "Load3" : "Load4";
                    computeParamLoads << "    const " << TypeName(parameter.Default.Type) << ' ' << symbol
                                      << " = asfloat(g_MaterialGraphParamHeap." << loadFn
                                      << "(mg_paramBase + " << heapByteOffset << "u));\n";
                }
                const uint32_t alignedParams = (relOffset + 15u) & ~15u;
                source.ComputeParamPayloadBytes = 64u + alignedParams;
            } else {
                declarations << "cbuffer MaterialParameters : register(b2, space0) {\n";
                for (const auto& parameter : ir.Parameters) {
                    const auto symbol = "mg_p" + std::to_string(source.Parameters.size());
                    parameterSymbols.emplace(parameter.Name, symbol);
                    source.Parameters.push_back({parameter.Name, symbol, parameter.Default});
                    declarations << "    " << TypeName(parameter.Default.Type) << ' ' << symbol << ";\n";
                }
                declarations << "};\n";
            }
        }
        bool hasAnyTextureNode = false;
        bool hasAnyTex2DNode = false;
        bool hasAnyTex2DArrayNode = false;
        bool usesNoiseHelpers = false;
        bool usesDitherHelper = false;
        bool usesSceneDepth = false;
        bool usesGrassBendMap = false;
        bool usesMaterialAttributes = false;
        for (const auto& node : ir.Nodes) {
            for (const auto& pin : node.Inputs) {
                if (pin.Type == MaterialValueType::MaterialAttributes) usesMaterialAttributes = true;
            }
            for (const auto& pin : node.Outputs) {
                if (pin.second == MaterialValueType::MaterialAttributes) usesMaterialAttributes = true;
            }
            const auto* l = lowerings.Find(node.Type);
            if (l && (l->TexturePathProperty || !l->TextureSlots.empty())) {
                hasAnyTextureNode = true;
                if (!l->TextureSlots.empty()) {
                    for (const auto& slot : l->TextureSlots) {
                        if (slot.IsTextureArray) hasAnyTex2DArrayNode = true;
                        else hasAnyTex2DNode = true;
                    }
                } else if (l->TexturePathProperty) {
                    if (l->UsesTexture2DArray) hasAnyTex2DArrayNode = true;
                    else hasAnyTex2DNode = true;
                }
            }
            if (node.Type == "SimplexNoise" || node.Type == "VoronoiNoise" || node.Type == "FBM") {
                usesNoiseHelpers = true;
            }
            if (node.Type == "DitherTemporalAA") {
                usesDitherHelper = true;
            }
            if (node.Type == "SceneDepth") {
                usesSceneDepth = true;
            }
            if (node.Type == "FoliageWindBend") {
                usesGrassBendMap = true;
            }
        }
        source.UsesSceneDepth = usesSceneDepth;
        // Follow only the active static branch. A runtime parameter remains
        // depth-capable even when its authored default is zero.
        if (ir.SurfaceType == "Opaque" || ir.SurfaceType == "Cutout") {
            for (const auto& node : ir.Nodes) {
                if (node.ID != ir.OutputNode) continue;
                for (const auto& pin : node.Inputs) {
                    if (pin.Name != "PixelDepthOffset") continue;
                    std::unordered_map<uint64_t, const MaterialIRNode*> nodes;
                    for (const auto& n : ir.Nodes) nodes.emplace(n.ID, &n);
                    bool dynamic = false;
                    const auto [known, value] = TryStaticScalar(ir, nodes, &pin, 0.f, &dynamic);
                    source.WritesPixelDepthOffset = dynamic || !known || value > 0.f;
                }
            }
        }
        if (source.WritesPixelDepthOffset) declarations << "#define KITE_GRAPH_WRITES_PDO 1\n";
        declarations << "#ifndef KITE_SAFE_NORMAL_DEFINED\n"
                     << "#define KITE_SAFE_NORMAL_DEFINED 1\n"
                     << "float3 KiteSafeNormal(float3 value, float3 fallback) {\n"
                     << "    return dot(value, value) > 1e-12 ? normalize(value) : fallback;\n"
                     << "}\n"
                     << "#endif\n";
        if (usesMaterialAttributes) {
            declarations << BuildMaterialAttributesHelperHLSL();
        }
        if (usesSceneDepth) {
            declarations << "#ifndef KITE_GRAPH_USES_SCENE_DEPTH\n#define KITE_GRAPH_USES_SCENE_DEPTH 1\n#endif\n";
        }
        if (usesNoiseHelpers) {
            declarations << BuildNoiseHelpersHLSL();
        }
        if (usesDitherHelper) {
            declarations << BuildDitherHelperHLSL();
        }
        if (emitBindlessCompute) {
            declarations << "#ifndef KITE_MATERIAL_GRAPH_BINDLESS_SPACE9\n#define KITE_MATERIAL_GRAPH_BINDLESS_SPACE9 1\n#endif\n";
            declarations << "#ifndef KITE_MATERIAL_GRAPH_BINDLESS_COMPUTE\n#define KITE_MATERIAL_GRAPH_BINDLESS_COMPUTE 1\n#endif\n";
        } else if (emitBindlessSpace9) {
            declarations << "#ifndef KITE_MATERIAL_GRAPH_BINDLESS_SPACE9\n#define KITE_MATERIAL_GRAPH_BINDLESS_SPACE9 1\n#endif\n";
            if (hasAnyTextureNode || !ir.Parameters.empty()) {
                declarations << "#ifndef KITE_MATERIAL_SURFACE_PARAM_BASE\n"
                             << "ByteAddressBuffer g_MaterialGraphParamHeap : register(t1, space9);\n"
                             << "static uint g_KiteBindlessParamBase = 0u;\n"
                             << "#endif\n";
            }
            if (hasAnyTextureNode || usesGrassBendMap) {
                if (hasAnyTex2DNode || usesGrassBendMap) {
                    declarations << "Texture2D g_BindlessTextures2D[] : register(t2048, space9);\n";
                }
                if (hasAnyTex2DArrayNode) {
                    declarations << "Texture2DArray g_BindlessTextures2DArray[] : register(t512, space9);\n";
                }
                declarations << "SamplerState g_BindlessSamplers[] : register(s2600, space9);\n";
            }
        }
        std::ostringstream function;
        function << "#ifndef KITE_MATERIAL_GRAPH_SURFACE\n#define KITE_MATERIAL_GRAPH_SURFACE 1\n#endif\n";
        if (emitBindlessCompute) {
            function << "MaterialSurface KiteEvaluateMaterialCompute(float2 graphUV, float2 graphUVdx, float2 graphUVdy, uint mg_paramBase) {\n";
            if (hasAnyTextureNode) {
                function << "    uint4 mg_BindlessTex0 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 0u);\n"
                         << "    uint4 mg_BindlessTex1 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 16u);\n"
                         << "    uint4 mg_BindlessSmp0 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 32u);\n"
                         << "    uint4 mg_BindlessSmp1 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 48u);\n";
            }
            function << computeParamLoads.str();
        } else {
            function << "MaterialSurface KiteEvaluateMaterial(float2 graphUV) {\n";
            if (emitBindlessSpace9 && (hasAnyTextureNode || !ir.Parameters.empty())) {
                function << "    const uint mg_paramBase = g_KiteBindlessParamBase;\n";
                if (hasAnyTextureNode) {
                    function << "    uint4 mg_BindlessTex0 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 0u);\n"
                             << "    uint4 mg_BindlessTex1 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 16u);\n"
                             << "    uint4 mg_BindlessSmp0 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 32u);\n"
                             << "    uint4 mg_BindlessSmp1 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 48u);\n";
                }
                function << computeParamLoads.str();
            }
        }
        std::map<std::pair<uint64_t, std::string>, std::string> outputs;
        std::map<std::pair<uint64_t, std::string>, std::pair<std::string, std::string>> outputUVGrads;
        std::unordered_map<uint64_t, MaterialHLSLTexture> nodeTextures;
        std::unordered_map<uint64_t, std::map<std::string, std::pair<std::string, std::string>>> nodeNamedSlots;
        std::unordered_set<uint64_t> wpoNodeIds;
        const bool usesWPO = CollectWPONodeIds(ir, wpoNodeIds, nullptr);
        source.UsesWPO = usesWPO;
        std::unordered_set<uint64_t> dispNodeIds;
        float dispMagHint = 0.0f;
        float dispCenterHint = 0.5f;
        const bool usesDisplacement = CollectDisplacementNodeIds(ir, dispNodeIds, &dispMagHint, &dispCenterHint, nullptr);
        source.UsesDisplacement = usesDisplacement;
        source.DisplacementMagnitudeHint = dispMagHint;
        source.DisplacementCenterHint = dispCenterHint;
        std::ostringstream revisionKey;
        bool surfaceEmitted = false;
        std::string normalVariance;
        for (const auto& node : ir.Nodes) {
            const auto* definition = definitions.Find(node.Type);
            const auto* lowering = lowerings.Find(node.Type);
            if (!lowering) Fail("MG_HLSL_NODE", "Node has no registered HLSL lowering: " + node.Type, node.ID);
            if (lowering->DefinitionRevision != node.DefinitionRevision)
                Fail("MG_HLSL_REVISION", "Node definition revision does not match HLSL lowering", node.ID);
            revisionKey << node.ID << ':' << lowering->DefinitionRevision << ':' << lowering->LoweringRevision << ';';
            std::map<std::string, std::string> inputs;
            std::map<std::string, std::pair<std::string, std::string>> inputUVGrads;
            for (const auto& input : node.Inputs) {
                std::string expression;
                if (input.Connection) {
                    const auto found = outputs.find({input.Connection->NodeID, input.Connection->Pin});
                    if (found == outputs.end()) Fail("MG_HLSL_INPUT", "Input is unavailable in topological lowering order", node.ID, input.Name);
                    expression = found->second;
                    if (emitBindlessCompute) {
                        if (auto gIt = outputUVGrads.find({input.Connection->NodeID, input.Connection->Pin}); gIt != outputUVGrads.end()) {
                            inputUVGrads.emplace(input.Name, gIt->second);
                        }
                    }
                    if (input.Conversion == MaterialInputConversion::ScalarSplat) {
                        std::string components;
                        for (size_t i=0;i<MaterialGraphInternal::Width(input.Type);++i) {
                            if (i) components += ", ";
                            components += expression;
                        }
                        expression = TypeName(input.Type) + '(' + components + ')';
                    }
                } else expression = Literal(*input.Default);
                inputs.emplace(input.Name, std::move(expression));
            }
            std::optional<MaterialHLSLTexture> texture;
            std::map<std::string, std::pair<std::string, std::string>> namedSlots;
            if (!lowering->TextureSlots.empty()) {
                for (const auto& slotSpec : lowering->TextureSlots) {
                    const auto binding = static_cast<uint32_t>(source.Textures.size());
                    MaterialHLSLTexture slotTex{
                        node.ID,
                        "",
                        slotSpec.ColorSpace,
                        slotSpec.Sampler,
                        "mg_t" + std::to_string(binding),
                        "mg_s" + std::to_string(binding),
                        binding,
                        slotSpec.Fallback,
                        slotSpec.IsTextureArray,
                        slotSpec.SlotName
                    };
                    if (emitBindlessSpace9 || emitBindlessCompute) {
                        if (emitBindlessCompute && slotSpec.IsTextureArray) {
                            Fail("MG_BINDLESS_TEXTURE2DARRAY", "Multi-slot Texture2DArray node is ineligible for VisBuffer compute path", node.ID);
                        }
                        if (binding >= kMaxMaterialGraphBindlessTexturesTier2) {
                            Fail("MG_BINDLESS_TEXTURE_LIMIT", "Bindless graph exceeded max 8 texture slots", node.ID);
                        }
                        declarations << "// [BindlessSlot(" << binding << ")] [TextureColorSpace(" << slotTex.ColorSpace << ")] [TextureSampler(" << slotTex.SamplerSymbol << ", " << slotTex.Sampler << ")]\n";
                        const char vecIdx = (binding < 4u) ? '0' : '1';
                        static constexpr const char* kComponents[4] = { "x", "y", "z", "w" };
                        const char* texTable = slotSpec.IsTextureArray ? "g_BindlessTextures2DArray" : "g_BindlessTextures2D";
                        const std::string texExpr = std::string(texTable) + "[NonUniformResourceIndex(mg_BindlessTex" +
                            vecIdx + "." + kComponents[binding % 4u] + ")]";
                        const std::string smpExpr = std::string("g_BindlessSamplers[NonUniformResourceIndex(mg_BindlessSmp") +
                            vecIdx + "." + kComponents[binding % 4u] + ")]";
                        namedSlots.emplace(slotSpec.SlotName, std::pair<std::string, std::string>{texExpr, smpExpr});
                    } else {
                        declarations << "// [TextureColorSpace(" << slotTex.ColorSpace << ")] [TextureSampler(" << slotTex.SamplerSymbol << ", " << slotTex.Sampler << ")]\n";
                        declarations << (slotTex.IsTextureArray ? "Texture2DArray " : "Texture2D ") << slotTex.TextureSymbol << " : register(t" << binding << ", space1);\n";
                        declarations << "SamplerState " << slotTex.SamplerSymbol << " : register(s" << binding << ", space1);\n";
                        namedSlots.emplace(slotSpec.SlotName, std::pair<std::string, std::string>{slotTex.TextureSymbol, slotTex.SamplerSymbol});
                    }
                    source.Textures.push_back(std::move(slotTex));
                }
            }
            if (lowering->TexturePathProperty) {
                const auto binding = static_cast<uint32_t>(source.Textures.size());
                std::string paramName;
                if (lowering->ParameterNameProperty) {
                    paramName = StringProperty(node, *lowering->ParameterNameProperty);
                }
                texture = MaterialHLSLTexture{node.ID, StringProperty(node, *lowering->TexturePathProperty),
                    StringProperty(node, lowering->ColorSpaceProperty), StringProperty(node, lowering->SamplerProperty),
                    "mg_t" + std::to_string(binding), "mg_s" + std::to_string(binding), binding, "Error",
                    lowering->UsesTexture2DArray, {}, std::move(paramName)};
                if ((!texture->IsTextureArray || !texture->Path.empty()) && !MaterialGraphInternal::CanonicalAssetPath(texture->Path)) Fail("MG_HLSL_RESOURCE", "Texture lowering requires a canonical root-relative path", node.ID, *lowering->TexturePathProperty);
                if (texture->Sampler != "LinearRepeat" && texture->Sampler != "LinearClamp" && texture->Sampler != "PointRepeat" && texture->Sampler != "PointClamp")
                    Fail("MG_HLSL_SAMPLER", "Unsupported texture sampler", node.ID, lowering->SamplerProperty);
                if (texture->ColorSpace != "sRGB" && texture->ColorSpace != "Linear") Fail("MG_HLSL_RESOURCE", "Unsupported sample color space", node.ID);
                if (lowering->FallbackProperty) texture->Fallback = StringProperty(node,*lowering->FallbackProperty);
                if (texture->Fallback!="Error" && texture->Fallback!="White" && texture->Fallback!="FlatNormal" && texture->Fallback!="Magenta")
                    Fail("MG_HLSL_RESOURCE","Unsupported texture fallback",node.ID);
                if (texture->Fallback=="FlatNormal" && texture->ColorSpace!="Linear")
                    Fail("MG_HLSL_RESOURCE","FlatNormal fallback requires Linear color space",node.ID);
                if (emitBindlessSpace9 || emitBindlessCompute) {
                    if (binding >= kMaxMaterialGraphBindlessTexturesTier2) {
                        Fail("MG_BINDLESS_TEXTURE_LIMIT", "Bindless graph exceeded max 8 texture slots", node.ID);
                    }
                    declarations << "// [BindlessSlot(" << binding << ")] [TextureColorSpace(" << texture->ColorSpace << ")] [TextureSampler(" << texture->SamplerSymbol << ", " << texture->Sampler << ")]\n";
                } else {
                    declarations << "// [TextureColorSpace(" << texture->ColorSpace << ")] [TextureSampler(" << texture->SamplerSymbol << ", " << texture->Sampler << ")]\n";
                    declarations << (texture->IsTextureArray ? "Texture2DArray " : "Texture2D ") << texture->TextureSymbol << " : register(t" << binding << ", space1);\n";
                    declarations << "SamplerState " << texture->SamplerSymbol << " : register(s" << binding << ", space1);\n";
                }
                source.Textures.push_back(*texture);
                nodeTextures.emplace(node.ID, *texture);
            }
            const std::string nodeTemp = "mg_n" + std::to_string(node.ID) + "_temp";
            MaterialHLSLNodeContext context{node, *definition, inputs, parameterSymbols,
                texture ? &texture->TextureSymbol : nullptr, texture ? &texture->SamplerSymbol : nullptr,
                nodeTemp,
                (emitBindlessSpace9 || emitBindlessCompute), texture ? texture->Binding : 0u,
                emitBindlessCompute, emitBindlessCompute ? &inputUVGrads : nullptr,
                namedSlots.empty() ? nullptr : &namedSlots};
            if (!namedSlots.empty()) {
                nodeNamedSlots.emplace(node.ID, namedSlots);
            }
            MaterialHLSLNodeEmission emission; MaterialGraphDiagnostic error;
            bool emitted=false;
            try { emitted=lowering->Emit(context, emission, error); }
            catch (MaterialGraphDiagnostic diagnostic) { if (!diagnostic.NodeID) diagnostic.NodeID=node.ID; throw diagnostic; }
            catch (const std::exception& failure) { Fail("MG_HLSL_EMIT",failure.what(),node.ID); }
            catch (...) { Fail("MG_HLSL_EMIT","Registered node lowering threw an unknown exception",node.ID); }
            if (!emitted) {
                if (error.Code.empty()) error.Code = "MG_HLSL_EMIT";
                if (error.Message.empty()) error.Message = "Registered node lowering failed";
                if (!error.NodeID) error.NodeID = node.ID;
                throw error;
            }
            const auto virtualSource = "mg_node_" + std::to_string(node.ID);
            source.NodeSources.emplace_back(node.ID, virtualSource);
            function << "#line 1 \"" << virtualSource << "\"\n" << emission.Statements;
            if (!emission.Statements.empty() && emission.Statements.back() != '\n') function << '\n';
            // Resolve high-frequency normal variance at the graph's actual UV scale.
            // Compute has no implicit derivatives. Reuse the propagated SampleGrad footprint.
            if (emitBindlessCompute && texture && texture->ParameterName == "NormalMap" &&
                node.Type == "TextureParameter2D" && inputUVGrads.contains("uv") &&
                parameterSymbols.contains("SpecularAAStrength") && parameterSymbols.contains("NormalStrength")) {
                const auto& [dx, dy] = inputUVGrads.at("uv");
                const auto slot = texture->Binding;
                const auto suffix = std::to_string(slot / 4) + "." + "xyzw"[slot % 4];
                const std::string sample = "g_BindlessTextures2D[NonUniformResourceIndex(mg_BindlessTex" +
                    suffix + ")].SampleGrad(g_BindlessSamplers[NonUniformResourceIndex(mg_BindlessSmp" + suffix + ")], ";
                const std::string strength = parameterSymbols.at("NormalStrength");
                normalVariance = nodeTemp + "_variance";
                function << "    float " << normalVariance << " = 0.0;\n"
                         << "    if (" << parameterSymbols.at("SpecularAAStrength") << " > 1e-4) {\n"
                         << "        float3 baseN = KiteDecodeTangentNormal(" << nodeTemp << ".rg, " << strength << ", false);\n";
                for (const auto& step : {dx, dy}) {
                    function << "        { float3 dn = KiteDecodeTangentNormal(" << sample << "(" << inputs.at("uv")
                             << ") + (" << step << "), " << dx << ", " << dy << ").rg, " << strength
                             << ", false) - baseN; " << normalVariance << " += dot(dn, dn); }\n";
                }
                function << "    }\n";
            }
            if (emission.Outputs.size() != node.Outputs.size()) Fail("MG_HLSL_OUTPUT", "Lowering output count differs from node signature", node.ID);
            for (const auto& [name, type] : node.Outputs) {
                const auto expression = emission.Outputs.find(name);
                if (expression == emission.Outputs.end() || expression->second.empty()) Fail("MG_HLSL_OUTPUT", "Missing lowering output expression", node.ID, name);
                const auto symbol = "mg_n" + std::to_string(node.ID) + "_o" + std::to_string(outputs.size());
                function << "    " << TypeName(type) << ' ' << symbol << " = " << expression->second << ";\n";
                outputs.emplace(std::pair{node.ID, name}, symbol);
                if (emitBindlessCompute && type == MaterialValueType::Float2) {
                    if ((node.Type == "InputUV" || node.Type == "UV1") && name == "uv") {
                        outputUVGrads.emplace(std::pair{node.ID, name}, std::pair<std::string, std::string>{"graphUVdx", "graphUVdy"});
                    } else if ((node.Type == "Panner" || node.Type == "ParallaxOcclusionMapping") && name == "uv") {
                        auto uvGradIt = inputUVGrads.find("uv");
                        if (uvGradIt != inputUVGrads.end()) {
                            outputUVGrads.emplace(std::pair{node.ID, name}, uvGradIt->second);
                        }
                    } else if (node.Type == "RotateUV" && name == "uv") {
                        auto uvGradIt = inputUVGrads.find("uv");
                        if (uvGradIt != inputUVGrads.end()) {
                            const std::string sSym = nodeTemp + "_gs";
                            const std::string cSym = nodeTemp + "_gc";
                            const std::string dxSym = nodeTemp + "_dx";
                            const std::string dySym = nodeTemp + "_dy";
                            function << "    float " << sSym << ", " << cSym << ";\n";
                            function << "    sincos(" << inputs.at("angle") << ", " << sSym << ", " << cSym << ");\n";
                            function << "    float2 " << dxSym << " = float2((" << uvGradIt->second.first << ").x * " << cSym
                                     << " - (" << uvGradIt->second.first << ").y * " << sSym << ", (" << uvGradIt->second.first << ").x * " << sSym
                                     << " + (" << uvGradIt->second.first << ").y * " << cSym << ");\n";
                            function << "    float2 " << dySym << " = float2((" << uvGradIt->second.second << ").x * " << cSym
                                     << " - (" << uvGradIt->second.second << ").y * " << sSym << ", (" << uvGradIt->second.second << ").x * " << sSym
                                     << " + (" << uvGradIt->second.second << ").y * " << cSym << ");\n";
                            outputUVGrads.emplace(std::pair{node.ID, name}, std::pair<std::string, std::string>{dxSym, dySym});
                        }
                    } else if (node.Type == "TilingAndOffset" && name == "uv") {
                        auto uvGradIt = inputUVGrads.find("uv");
                        if (uvGradIt != inputUVGrads.end()) {
                            const std::string dxSym = nodeTemp + "_dx";
                            const std::string dySym = nodeTemp + "_dy";
                            function << "    float2 " << dxSym << " = (" << uvGradIt->second.first << ") * (" << inputs.at("tiling") << ");\n";
                            function << "    float2 " << dySym << " = (" << uvGradIt->second.second << ") * (" << inputs.at("tiling") << ");\n";
                            outputUVGrads.emplace(std::pair{node.ID, name}, std::pair<std::string, std::string>{dxSym, dySym});
                        }
                    } else if ((node.Type == "Add" || node.Type == "Subtract") && name == "result") {
                        auto gA = inputUVGrads.find("a");
                        auto gB = inputUVGrads.find("b");
                        if (gA != inputUVGrads.end() || gB != inputUVGrads.end()) {
                            const char* op = (node.Type == "Add") ? " + " : " - ";
                            const std::string ax = (gA != inputUVGrads.end()) ? gA->second.first : "float2(0.0, 0.0)";
                            const std::string ay = (gA != inputUVGrads.end()) ? gA->second.second : "float2(0.0, 0.0)";
                            const std::string bx = (gB != inputUVGrads.end()) ? gB->second.first : "float2(0.0, 0.0)";
                            const std::string by = (gB != inputUVGrads.end()) ? gB->second.second : "float2(0.0, 0.0)";
                            const std::string dxSym = nodeTemp + "_dx";
                            const std::string dySym = nodeTemp + "_dy";
                            function << "    float2 " << dxSym << " = (" << ax << ")" << op << "(" << bx << ");\n";
                            function << "    float2 " << dySym << " = (" << ay << ")" << op << "(" << by << ");\n";
                            outputUVGrads.emplace(std::pair{node.ID, name}, std::pair<std::string, std::string>{dxSym, dySym});
                        }
                    } else if (node.Type == "Multiply" && name == "result") {
                        auto gA = inputUVGrads.find("a");
                        auto gB = inputUVGrads.find("b");
                        if ((gA != inputUVGrads.end()) != (gB != inputUVGrads.end())) {
                            const auto& g = (gA != inputUVGrads.end()) ? gA->second : gB->second;
                            const std::string& s = (gA != inputUVGrads.end()) ? inputs.at("b") : inputs.at("a");
                            const std::string dxSym = nodeTemp + "_dx";
                            const std::string dySym = nodeTemp + "_dy";
                            function << "    float2 " << dxSym << " = (" << g.first << ") * (" << s << ");\n";
                            function << "    float2 " << dySym << " = (" << g.second << ") * (" << s << ");\n";
                            outputUVGrads.emplace(std::pair{node.ID, name}, std::pair<std::string, std::string>{dxSym, dySym});
                        }
                    } else if (node.Type == "StaticSwitch" && name == "result") {
                        bool takeTrue = false;
                        for (const auto& [pn, pv] : node.Properties) {
                            if (pn == "defaultValue") takeTrue = std::get<bool>(pv);
                        }
                        if (auto gIt = inputUVGrads.find(takeTrue ? "true" : "false"); gIt != inputUVGrads.end()) {
                            outputUVGrads.emplace(std::pair{node.ID, name}, gIt->second);
                        }
                    } else if (node.Type == "Branch" && name == "result") {
                        auto gT = inputUVGrads.find("true");
                        auto gF = inputUVGrads.find("false");
                        if (gT != inputUVGrads.end() || gF != inputUVGrads.end()) {
                            const std::string tx = (gT != inputUVGrads.end()) ? gT->second.first : "float2(0.0, 0.0)";
                            const std::string ty = (gT != inputUVGrads.end()) ? gT->second.second : "float2(0.0, 0.0)";
                            const std::string fx = (gF != inputUVGrads.end()) ? gF->second.first : "float2(0.0, 0.0)";
                            const std::string fy = (gF != inputUVGrads.end()) ? gF->second.second : "float2(0.0, 0.0)";
                            const std::string dxSym = nodeTemp + "_dx";
                            const std::string dySym = nodeTemp + "_dy";
                            function << "    float2 " << dxSym << " = ((" << inputs.at("condition") << ") > 0.5 ? (" << tx << ") : (" << fx << "));\n";
                            function << "    float2 " << dySym << " = ((" << inputs.at("condition") << ") > 0.5 ? (" << ty << ") : (" << fy << "));\n";
                            outputUVGrads.emplace(std::pair{node.ID, name}, std::pair<std::string, std::string>{dxSym, dySym});
                        }
                    } else if (node.Type == "Swizzle" && name == "out") {
                        auto gIt = inputUVGrads.find("in");
                        if (gIt != inputUVGrads.end()) {
                            outputUVGrads.emplace(std::pair{node.ID, name}, gIt->second);
                        }
                    }
                }
            }
            if (node.ID == ir.OutputNode) {
                const std::vector<std::string> requiredFields{"BaseColor", "Metallic", "Roughness", "Normal", "Emission", "AO"};
                const std::vector<std::string> optionalFields{
                    "Specular", "MicroShadowStrength",
                    "Clearcoat", "ClearcoatRoughness", "Anisotropy", "AnisotropyRotation",
                    "SheenColor", "SheenRoughness", "SubsurfaceColor", "SubsurfaceRadius",
                    "AbsorptionColor", "IOR", "Dispersion",
                    "Opacity", "RefractionStrength", "Thickness", "RefractionTint",
                    "PixelDepthOffset"
                };
                const bool singleAttrPin = (emission.Surface.size() == 1u && emission.Surface.contains("MaterialAttributes"));
                if (singleAttrPin) {
                    const bool isTransparent = (ir.SurfaceType == "Transparent");
                    uint32_t surfaceTypeId = 0u;
                    if (ir.SurfaceType == "Cutout" || ir.SurfaceType == "AlphaCutout") surfaceTypeId = 1u;
                    else if (isTransparent) surfaceTypeId = 2u;
                    else if (ir.SurfaceType == "Additive") surfaceTypeId = 3u;

                    const std::string attrSym = "mg_surface_attr";
                    function << "    KiteMaterialAttributes " << attrSym << " = " << emission.Surface.at("MaterialAttributes") << ";\n";
                    function << "    MaterialSurface surface;\n";
                    function << "    surface.SurfaceType = " << surfaceTypeId << "u;\n";
                    function << "    surface.FeatureFlags = 768u; surface.SpecularAAStrength = 0.0;\n";
                    for (const auto& field : requiredFields) {
                        function << "    surface." << field << " = " << attrSym << "." << field << ";\n";
                    }
                    for (const auto& field : optionalFields) {
                        function << "    surface." << field << " = " << attrSym << "." << field << ";\n";
                    }
                    function << "    if (surface.SheenRoughness >= 0.0 && any(surface.SheenColor > 0.0)) surface.FeatureFlags |= 1u;\n"
                             << "    if (surface.SubsurfaceRadius > 0.0 && any(surface.SubsurfaceColor > 0.0)) surface.FeatureFlags |= 2u;\n"
                             << "    if (any(surface.AbsorptionColor > 0.0) || surface.Dispersion > 0.0) surface.FeatureFlags |= 4u;\n"
                             << "    if (surface.Clearcoat > 0.0) surface.FeatureFlags |= 8u;\n"
                             << "    if (abs(surface.Anisotropy) > 0.0) surface.FeatureFlags |= 16u;\n";
                    if (isTransparent) {
                        function << "    if (surface.RefractionStrength > 0.0 || any(surface.AbsorptionColor > 0.0) || surface.Dispersion > 0.0) surface.FeatureFlags |= 32u;\n";
                    }
                    auto attrNodeUsesChannel = [&](std::string_view ch, float expected = 0.0f) {
                        for (const auto& an : ir.Nodes) {
                            if (an.Type == "MakeMaterialAttributes") {
                                for (const auto& ap : an.Inputs) {
                                    if (ap.Name != ch) continue;
                                    if (ap.Connection.has_value()) return true;
                                    if (ap.Default) {
                                        for (float v : ap.Default->Components) {
                                            if (std::abs(v - expected) > 1e-6f) return true;
                                        }
                                    }
                                }
                            } else if (an.Type == "SetMaterialAttributes") {
                                for (const auto& [pn, pv] : an.Properties) {
                                    if (pn == "attribute" && std::holds_alternative<std::string>(pv) &&
                                        std::get<std::string>(pv) == ch) {
                                        return true;
                                    }
                                }
                            }
                        }
                        return false;
                    };
                    source.SurfaceType = ir.SurfaceType;
                    source.UsesAbsorptionOrDispersion = isTransparent && (attrNodeUsesChannel("AbsorptionColor", 0.0f) || attrNodeUsesChannel("Dispersion", 0.0f));
                    source.UsesRefraction = isTransparent && (attrNodeUsesChannel("RefractionStrength", 0.0f) || source.UsesAbsorptionOrDispersion);
                    source.UsesSubsurface = !isTransparent && ir.SurfaceType != "Additive" && attrNodeUsesChannel("SubsurfaceRadius", 0.0f);
                    const bool hasCoat = attrNodeUsesChannel("Clearcoat", 0.0f) || attrNodeUsesChannel("Anisotropy", 0.0f);
                    const bool hasSheen = attrNodeUsesChannel("SheenColor", 0.0f);
                    source.UsesDualCoatAndSheen = hasCoat && hasSheen;
                    surfaceEmitted = true;
                    continue;
                }
                auto isKnownSurfaceField = [&](const std::string& name) {
                    return name == "TwoSidedFoliage" || name == "SpecularAAStrength" ||
                           std::find(requiredFields.begin(), requiredFields.end(), name) != requiredFields.end() ||
                           std::find(optionalFields.begin(), optionalFields.end(), name) != optionalFields.end() ||
                           name == "WorldPositionOffset" ||
                           name == "Displacement" ||
                           name == "DisplacementMagnitude" ||
                           name == "DisplacementCenter";
                };
                if (emission.Surface.size() < requiredFields.size()) Fail("MG_HLSL_SURFACE", "Surface lowering requires all six core surface fields", node.ID);
                for (const auto& [name, expr] : emission.Surface) {
                    if (!isKnownSurfaceField(name) || expr.empty()) Fail("MG_HLSL_SURFACE", "Unsupported or empty surface field: " + name, node.ID, name);
                }
                const bool isTransparent = (ir.SurfaceType == "Transparent");
                uint32_t surfaceTypeId = 0u;
                if (ir.SurfaceType == "Cutout" || ir.SurfaceType == "AlphaCutout") surfaceTypeId = 1u;
                else if (isTransparent) surfaceTypeId = 2u;
                else if (ir.SurfaceType == "Additive") surfaceTypeId = 3u;

                function << "    MaterialSurface surface;\n";
                function << "    surface.Opacity = 1.0; surface.RefractionStrength = 0.0; surface.Thickness = 0.1;\n";
                function << "    surface.RefractionTint = float3(1.0, 1.0, 1.0); surface.SurfaceType = " << surfaceTypeId << "u;\n";
                function << "    surface.Clearcoat = 0.0; surface.ClearcoatRoughness = 0.04;\n";
                function << "    surface.Anisotropy = 0.0; surface.AnisotropyRotation = 0.0;\n";
                function << "    surface.SheenColor = float3(0.0, 0.0, 0.0); surface.SheenRoughness = -1.0;\n";
                function << "    surface.SubsurfaceColor = float3(0.0, 0.0, 0.0); surface.SubsurfaceRadius = 0.0;\n";
                function << "    surface.AbsorptionColor = float3(0.0, 0.0, 0.0); surface.IOR = 1.5; surface.Dispersion = 0.0; surface.FeatureFlags = 0u;\n";
                function << "    surface.Specular = 0.5; surface.MicroShadowStrength = 0.0;\n";
                function << "    surface.PixelDepthOffset = 0.0;\n";
                for (const auto& field : requiredFields) {
                    const auto expression = emission.Surface.find(field);
                    if (expression == emission.Surface.end() || expression->second.empty()) Fail("MG_HLSL_SURFACE", "Missing surface field", node.ID, field);
                    function << "    surface." << field << " = " << expression->second << ";\n";
                }
                for (const auto& field : optionalFields) {
                    const auto expression = emission.Surface.find(field);
                    if (expression != emission.Surface.end()) {
                        function << "    surface." << field << " = " << expression->second << ";\n";
                    }
                }
                if (emission.Surface.contains("Specular")) function << "    surface.FeatureFlags |= 256u;\n";
                if (emission.Surface.contains("MicroShadowStrength")) function << "    surface.FeatureFlags |= 512u;\n";
                if (auto it = emission.Surface.find("TwoSidedFoliage"); it != emission.Surface.end())
                    function << "    if (" << it->second << " > 0.5) surface.FeatureFlags |= 1024u;\n";
                auto aa = emission.Surface.find("SpecularAAStrength");
                function << "    surface.SpecularAAStrength = " << (aa == emission.Surface.end() ? "0.0" : aa->second) << ";\n";
                if (emission.Surface.contains("SheenColor") || emission.Surface.contains("SheenRoughness")) {
                    function << "    if (surface.SheenRoughness >= 0.0 && any(surface.SheenColor > 0.0)) surface.FeatureFlags |= 1u;\n";
                }
                if (emission.Surface.contains("SubsurfaceColor") || emission.Surface.contains("SubsurfaceRadius")) {
                    function << "    if (surface.SubsurfaceRadius > 0.0 && any(surface.SubsurfaceColor > 0.0)) surface.FeatureFlags |= 2u;\n";
                }
                if (emission.Surface.contains("AbsorptionColor") || emission.Surface.contains("Dispersion")) {
                    function << "    if (any(surface.AbsorptionColor > 0.0) || surface.Dispersion > 0.0) surface.FeatureFlags |= 4u;\n";
                }
                if (emission.Surface.contains("Clearcoat") || emission.Surface.contains("ClearcoatRoughness")) {
                    function << "    if (surface.Clearcoat > 0.0) surface.FeatureFlags |= 8u;\n";
                }
                if (emission.Surface.contains("Anisotropy") || emission.Surface.contains("AnisotropyRotation")) {
                    function << "    if (abs(surface.Anisotropy) > 0.0) surface.FeatureFlags |= 16u;\n";
                }
                if (isTransparent && (emission.Surface.contains("RefractionStrength") ||
                    emission.Surface.contains("AbsorptionColor") || emission.Surface.contains("Dispersion") ||
                    emission.Surface.contains("IOR"))) {
                    function << "    if (surface.RefractionStrength > 0.0 || any(surface.AbsorptionColor > 0.0) || surface.Dispersion > 0.0) surface.FeatureFlags |= 32u;\n";
                }
                // Explicit opaque/non-transparent diagnostics when optical transmission/refraction/dispersion pins are authored.
                auto isNonDefaultPin = [&](std::string_view pinName, float expectedScalar = 0.0f) {
                    for (const auto& pin : node.Inputs) {
                        if (pin.Name != pinName) continue;
                        if (pin.Connection.has_value()) return true;
                        if (pin.Default) {
                            for (float v : pin.Default->Components) {
                                if (std::abs(v - expectedScalar) > 1e-6f) return true;
                            }
                        }
                    }
                    return false;
                };
                if (!isTransparent) {
                    if (isNonDefaultPin("AbsorptionColor", 0.0f) || isNonDefaultPin("IOR", 1.5f)) {
                        source.Warnings.push_back({"MG_UNSUPPORTED_OPAQUE_ABSORPTION",
                            "Absorption/IOR requires SurfaceType = Transparent; opaque/non-transparent MaterialSurface does not evaluate Beer-Lambert transmission",
                            {}, node.ID, "AbsorptionColor", "Lowering"});
                    }
                    if (isNonDefaultPin("Dispersion", 0.0f)) {
                        source.Warnings.push_back({"MG_UNSUPPORTED_OPAQUE_DISPERSION",
                            "Cauchy Dispersion requires SurfaceType = Transparent; opaque/non-transparent MaterialSurface does not evaluate chromatic refraction dispersion",
                            {}, node.ID, "Dispersion", "Lowering"});
                    }
                    if (isNonDefaultPin("RefractionStrength", 0.0f)) {
                        source.Warnings.push_back({"MG_UNSUPPORTED_OPAQUE_REFRACTION",
                            "RefractionStrength requires SurfaceType = Transparent; screen refraction is skipped on non-transparent surfaces",
                            {}, node.ID, "RefractionStrength", "Lowering"});
                    }
                }
                source.SurfaceType = ir.SurfaceType;
                source.UsesAbsorptionOrDispersion = isTransparent && (isNonDefaultPin("AbsorptionColor", 0.0f) || isNonDefaultPin("Dispersion", 0.0f));
                source.UsesRefraction = isTransparent && (isNonDefaultPin("RefractionStrength", 0.0f) || source.UsesAbsorptionOrDispersion);
                source.UsesSubsurface = !isTransparent && ir.SurfaceType != "Additive" && isNonDefaultPin("SubsurfaceRadius", 0.0f);
                const bool hasCoatOrAniso = isNonDefaultPin("Clearcoat", 0.0f) || isNonDefaultPin("Anisotropy", 0.0f);
                bool hasSheenPin = isNonDefaultPin("SheenColor", 0.0f);
                for (const auto& pin : node.Inputs) {
                    if (pin.Name == "SheenRoughness") {
                        if (pin.Connection.has_value()) {
                            hasSheenPin = true;
                        } else if (pin.Default && !pin.Default->Components.empty() && pin.Default->Components[0] >= 0.0f) {
                            hasSheenPin = true;
                        }
                    }
                }
                source.UsesDualCoatAndSheen = hasCoatOrAniso && hasSheenPin;
                surfaceEmitted = true;
            } else if (!emission.Surface.empty()) Fail("MG_HLSL_SURFACE", "Only the surface output can emit surface fields", node.ID);
        }
        if (!surfaceEmitted) Fail("MG_HLSL_SURFACE", "No surface was lowered");
        if (!normalVariance.empty()) {
            function << "    surface.Roughness = KiteApplySpecularVariance(" << normalVariance
                     << ", surface.Roughness, surface.SpecularAAStrength);\n";
        }
        function << "    return surface;\n}\n";

        // Emit shared KiteEvaluateWPO subgraph
        std::ostringstream wpoStream;
        wpoStream << "#ifndef KITE_WPO_INPUT_DEFINED\n#define KITE_WPO_INPUT_DEFINED 1\n"
                  << "struct KiteWPOInput {\n"
                  << "    float3 LocalPos;\n"
                  << "    float3 WorldPos;\n"
                  << "    float3 WorldNormal;\n"
                  << "    float2 TexCoord;\n"
                  << "    float4 VertexColor;\n"
                  << "    float2 UV1;\n"
                  << "    float3 ObjectPos;\n"
                  << "    float4 ObjectBounds;\n"
                  << "    float  InstanceRandom;\n"
                  << "    float3 CameraPos;\n"
                  << "};\n#endif\n";
        if (usesWPO) {
            wpoStream << "#ifndef KITE_MATERIAL_GRAPH_HAS_WPO\n#define KITE_MATERIAL_GRAPH_HAS_WPO 1\n#endif\n";
        }
        if (emitBindlessCompute) {
            wpoStream << "float3 KiteEvaluateWPO(KiteWPOInput wpoIn, float time, uint mg_paramBase) {\n";
        } else {
            wpoStream << "float3 KiteEvaluateWPO(KiteWPOInput wpoIn, float time) {\n";
        }
        if (!usesWPO) {
            wpoStream << "    return float3(0.0, 0.0, 0.0);\n}\n";
        } else {
            bool wpoHasTex = false;
            const MaterialIRNode* outNodePtr = nullptr;
            for (const auto& node : ir.Nodes) {
                if (wpoNodeIds.contains(node.ID) && (nodeTextures.contains(node.ID) || nodeNamedSlots.contains(node.ID))) {
                    wpoHasTex = true;
                }
                if (node.ID == ir.OutputNode) {
                    outNodePtr = &node;
                }
            }
            if (emitBindlessSpace9 && !emitBindlessCompute && (wpoHasTex || !ir.Parameters.empty())) {
                wpoStream << "    const uint mg_paramBase = g_KiteBindlessParamBase;\n";
            }
            if ((emitBindlessCompute || emitBindlessSpace9) && wpoHasTex) {
                wpoStream << "    uint4 mg_BindlessTex0 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 0u);\n"
                          << "    uint4 mg_BindlessTex1 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 16u);\n"
                          << "    uint4 mg_BindlessSmp0 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 32u);\n"
                          << "    uint4 mg_BindlessSmp1 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 48u);\n";
            }
            if (emitBindlessCompute || emitBindlessSpace9) {
                wpoStream << computeParamLoads.str();
            }
            wpoStream << "    float2 graphUV = wpoIn.TexCoord;\n"
                      << "    float  g_KiteGraphTime = time;\n"
                      << "    float3 g_KiteGraphWorldPos = wpoIn.WorldPos;\n"
                      << "    float3 g_KiteGraphWorldNormal = wpoIn.WorldNormal;\n"
                      << "    float4 g_KiteGraphWorldTangent = float4(1.0, 0.0, 0.0, 1.0);\n"
                      << "    float3 g_KiteGraphViewDir = normalize(wpoIn.CameraPos - wpoIn.WorldPos + float3(0.0, 0.0, 1e-5));\n"
                      << "    float4 g_KiteGraphVertexColor = wpoIn.VertexColor;\n"
                      << "    float2 g_KiteGraphUV1 = wpoIn.UV1;\n"
                      << "    float3 g_KiteGraphCameraPos = wpoIn.CameraPos;\n"
                      << "    float3 g_KiteGraphObjectPos = wpoIn.ObjectPos;\n"
                      << "    float4 g_KiteGraphObjectBounds = wpoIn.ObjectBounds;\n"
                      << "    float  g_KiteGraphInstanceRandom = wpoIn.InstanceRandom;\n";

            std::map<std::pair<uint64_t, std::string>, std::string> wpoOutputs;
            for (const auto& node : ir.Nodes) {
                if (!wpoNodeIds.contains(node.ID) || node.ID == ir.OutputNode) continue;
                const auto* definition = definitions.Find(node.Type);
                const auto* lowering = lowerings.Find(node.Type);
                std::map<std::string, std::string> wpoInputs;
                for (const auto& input : node.Inputs) {
                    std::string expr;
                    if (input.Connection) {
                        const auto found = wpoOutputs.find({input.Connection->NodeID, input.Connection->Pin});
                        if (found == wpoOutputs.end()) {
                            if (node.Type == "MakeMaterialAttributes" || node.Type == "SetMaterialAttributes") {
                                expr = input.Default
                                    ? Literal(*input.Default)
                                    : MaterialGraphInternal::FormatHLSLScalarBroadcast(input.Type, 0.0f);
                            } else {
                                Fail("MG_WPO_INPUT", "WPO input is unavailable in topological order", node.ID, input.Name);
                            }
                        } else {
                            expr = found->second;
                            if (input.Conversion == MaterialInputConversion::ScalarSplat) {
                                std::string comps;
                                for (size_t i = 0; i < MaterialGraphInternal::Width(input.Type); ++i) {
                                    if (i) comps += ", ";
                                    comps += expr;
                                }
                                expr = TypeName(input.Type) + '(' + comps + ')';
                            }
                        }
                    } else {
                        expr = Literal(*input.Default);
                    }
                    wpoInputs.emplace(input.Name, std::move(expr));
                }
                std::optional<MaterialHLSLTexture> texOpt;
                if (auto texIt = nodeTextures.find(node.ID); texIt != nodeTextures.end()) {
                    texOpt = texIt->second;
                }
                const std::string wpoTemp = "mg_wpo_n" + std::to_string(node.ID) + "_temp";
                MaterialHLSLNodeContext wpoCtx{node, *definition, wpoInputs, parameterSymbols,
                    texOpt ? &texOpt->TextureSymbol : nullptr, texOpt ? &texOpt->SamplerSymbol : nullptr,
                    wpoTemp,
                    (emitBindlessSpace9 || emitBindlessCompute), texOpt ? texOpt->Binding : 0u,
                    emitBindlessCompute, nullptr};
                MaterialHLSLNodeEmission wpoEmission;
                MaterialGraphDiagnostic wpoDiag;
                if (!lowering->Emit(wpoCtx, wpoEmission, wpoDiag)) {
                    if (wpoDiag.Code.empty()) wpoDiag.Code = "MG_WPO_EMIT";
                    if (wpoDiag.Message.empty()) wpoDiag.Message = "Registered node lowering failed in WPO";
                    if (!wpoDiag.NodeID) wpoDiag.NodeID = node.ID;
                    throw wpoDiag;
                }
                wpoStream << wpoEmission.Statements;
                if (!wpoEmission.Statements.empty() && wpoEmission.Statements.back() != '\n') wpoStream << '\n';
                for (const auto& [name, type] : node.Outputs) {
                    const auto exprIt = wpoEmission.Outputs.find(name);
                    if (exprIt == wpoEmission.Outputs.end() || exprIt->second.empty()) {
                        Fail("MG_WPO_OUTPUT", "Missing WPO lowering output expression", node.ID, name);
                    }
                    const auto sym = "mg_wpo_n" + std::to_string(node.ID) + "_o" + std::to_string(wpoOutputs.size());
                    wpoStream << "    " << TypeName(type) << ' ' << sym << " = " << exprIt->second << ";\n";
                    wpoOutputs.emplace(std::pair{node.ID, name}, sym);
                }
            }
            std::string wpoReturnExpr = "float3(0.0, 0.0, 0.0)";
            if (outNodePtr) {
                for (const auto& pin : outNodePtr->Inputs) {
                    if (pin.Name == "MaterialAttributes" && pin.Connection) {
                        wpoReturnExpr = "(" + wpoOutputs.at({pin.Connection->NodeID, pin.Connection->Pin}) + ").WorldPositionOffset";
                        break;
                    }
                    if (pin.Name != "WorldPositionOffset") continue;
                    if (pin.Connection) {
                        wpoReturnExpr = wpoOutputs.at({pin.Connection->NodeID, pin.Connection->Pin});
                        if (pin.Conversion == MaterialInputConversion::ScalarSplat) {
                            wpoReturnExpr = "float3(" + wpoReturnExpr + ", " + wpoReturnExpr + ", " + wpoReturnExpr + ")";
                        }
                    } else if (pin.Default) {
                        wpoReturnExpr = Literal(*pin.Default);
                    }
                    break;
                }
            }
            wpoStream << "    return " << wpoReturnExpr << ";\n}\n";
        }
        source.WPOFunction = wpoStream.str();
        function << source.WPOFunction;

        // Emit shared KiteEvaluateDisplacement subgraph
        std::ostringstream dispStream;
        if (usesDisplacement) {
            dispStream << "#ifndef KITE_MATERIAL_GRAPH_HAS_DISPLACEMENT\n#define KITE_MATERIAL_GRAPH_HAS_DISPLACEMENT 1\n#endif\n";
        }
        if (emitBindlessCompute) {
            dispStream << "float KiteEvaluateDisplacement(float3 worldPos, float3 localPos, float3 worldNormal, float2 uv, float4 vertexColor, float timeSec, uint mg_paramBase) {\n";
        } else {
            dispStream << "float KiteEvaluateDisplacement(float3 worldPos, float3 localPos, float3 worldNormal, float2 uv, float4 vertexColor, float timeSec) {\n";
        }
        if (!usesDisplacement) {
            dispStream << "    return 0.0;\n}\n";
        } else {
            bool dispHasTex = false;
            const MaterialIRNode* outNodePtr = nullptr;
            for (const auto& node : ir.Nodes) {
                if (dispNodeIds.contains(node.ID) && (nodeTextures.contains(node.ID) || nodeNamedSlots.contains(node.ID))) {
                    dispHasTex = true;
                }
                if (node.ID == ir.OutputNode) {
                    outNodePtr = &node;
                }
            }
            if (emitBindlessSpace9 && !emitBindlessCompute && (dispHasTex || !ir.Parameters.empty())) {
                dispStream << "    const uint mg_paramBase = g_KiteBindlessParamBase;\n";
            }
            if ((emitBindlessCompute || emitBindlessSpace9) && dispHasTex) {
                dispStream << "    uint4 mg_BindlessTex0 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 0u);\n"
                           << "    uint4 mg_BindlessTex1 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 16u);\n"
                           << "    uint4 mg_BindlessSmp0 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 32u);\n"
                           << "    uint4 mg_BindlessSmp1 = g_MaterialGraphParamHeap.Load4(mg_paramBase + 48u);\n";
            }
            if (emitBindlessCompute || emitBindlessSpace9) {
                dispStream << computeParamLoads.str();
            }
            dispStream << "    float2 graphUV = uv;\n"
                       << "    float  g_KiteGraphTime = timeSec;\n"
                       << "    float3 g_KiteGraphWorldPos = worldPos;\n"
                       << "    float3 g_KiteGraphWorldNormal = worldNormal;\n"
                       << "    float4 g_KiteGraphWorldTangent = float4(1.0, 0.0, 0.0, 1.0);\n"
                       << "    float3 g_KiteGraphViewDir = float3(0.0, 0.0, 1.0);\n"
                       << "    float4 g_KiteGraphVertexColor = vertexColor;\n"
                       << "    float2 g_KiteGraphUV1 = uv;\n"
                       << "    float3 g_KiteGraphCameraPos = worldPos;\n"
                       << "    float3 g_KiteGraphObjectPos = worldPos - localPos;\n"
                       << "    float4 g_KiteGraphObjectBounds = float4(1.0, 1.0, 1.0, 1.0);\n"
                       << "    float  g_KiteGraphInstanceRandom = 0.0;\n";

            std::map<std::pair<uint64_t, std::string>, std::string> dispOutputs;
            for (const auto& node : ir.Nodes) {
                if (!dispNodeIds.contains(node.ID) || node.ID == ir.OutputNode) continue;
                const auto* definition = definitions.Find(node.Type);
                const auto* lowering = lowerings.Find(node.Type);
                std::map<std::string, std::string> dispInputs;
                for (const auto& input : node.Inputs) {
                    std::string expr;
                    if (input.Connection) {
                        const auto found = dispOutputs.find({input.Connection->NodeID, input.Connection->Pin});
                        if (found == dispOutputs.end()) {
                            if (node.Type == "MakeMaterialAttributes" || node.Type == "SetMaterialAttributes") {
                                expr = input.Default
                                    ? Literal(*input.Default)
                                    : MaterialGraphInternal::FormatHLSLScalarBroadcast(input.Type, 0.0f);
                            } else {
                                Fail("MG_DISP_INPUT", "Displacement input is unavailable in topological order", node.ID, input.Name);
                            }
                        } else {
                            expr = found->second;
                            if (input.Conversion == MaterialInputConversion::ScalarSplat) {
                                std::string comps;
                                for (size_t i = 0; i < MaterialGraphInternal::Width(input.Type); ++i) {
                                    if (i) comps += ", ";
                                    comps += expr;
                                }
                                expr = TypeName(input.Type) + '(' + comps + ')';
                            }
                        }
                    } else {
                        expr = Literal(*input.Default);
                    }
                    dispInputs.emplace(input.Name, std::move(expr));
                }
                std::optional<MaterialHLSLTexture> texOpt;
                if (auto texIt = nodeTextures.find(node.ID); texIt != nodeTextures.end()) {
                    texOpt = texIt->second;
                }
                const std::map<std::string, std::pair<std::string, std::string>>* dispNamedSlots = nullptr;
                if (auto nsIt = nodeNamedSlots.find(node.ID); nsIt != nodeNamedSlots.end()) {
                    dispNamedSlots = &nsIt->second;
                }
                const std::string dispTemp = "mg_disp_n" + std::to_string(node.ID) + "_temp";
                MaterialHLSLNodeContext dispCtx{node, *definition, dispInputs, parameterSymbols,
                    texOpt ? &texOpt->TextureSymbol : nullptr, texOpt ? &texOpt->SamplerSymbol : nullptr,
                    dispTemp,
                    (emitBindlessSpace9 || emitBindlessCompute), texOpt ? texOpt->Binding : 0u,
                    emitBindlessCompute, nullptr, dispNamedSlots, true};
                MaterialHLSLNodeEmission dispEmission;
                MaterialGraphDiagnostic dispDiag;
                if (!lowering->Emit(dispCtx, dispEmission, dispDiag)) {
                    if (dispDiag.Code.empty()) dispDiag.Code = "MG_DISP_EMIT";
                    if (dispDiag.Message.empty()) dispDiag.Message = "Registered node lowering failed in Displacement";
                    if (!dispDiag.NodeID) dispDiag.NodeID = node.ID;
                    throw dispDiag;
                }
                dispStream << dispEmission.Statements;
                if (!dispEmission.Statements.empty() && dispEmission.Statements.back() != '\n') dispStream << '\n';
                for (const auto& [name, type] : node.Outputs) {
                    const auto exprIt = dispEmission.Outputs.find(name);
                    if (exprIt == dispEmission.Outputs.end() || exprIt->second.empty()) {
                        Fail("MG_DISP_OUTPUT", "Missing Displacement lowering output expression", node.ID, name);
                    }
                    const auto sym = "mg_disp_n" + std::to_string(node.ID) + "_o" + std::to_string(dispOutputs.size());
                    dispStream << "    " << TypeName(type) << ' ' << sym << " = " << exprIt->second << ";\n";
                    dispOutputs.emplace(std::pair{node.ID, name}, sym);
                }
            }
            auto resolveDispPin = [&](std::string_view pinName, std::string fallbackExpr) -> std::string {
                if (!outNodePtr) return fallbackExpr;
                for (const auto& pin : outNodePtr->Inputs) {
                    if (pin.Name != pinName) continue;
                    if (pin.Connection) {
                        return dispOutputs.at({pin.Connection->NodeID, pin.Connection->Pin});
                    }
                    if (pin.Default) {
                        return Literal(*pin.Default);
                    }
                    break;
                }
                return fallbackExpr;
            };
            std::string attrDispSym;
            if (outNodePtr) {
                for (const auto& pin : outNodePtr->Inputs) {
                    if (pin.Name == "MaterialAttributes" && pin.Connection) {
                        attrDispSym = dispOutputs.at({pin.Connection->NodeID, pin.Connection->Pin});
                        break;
                    }
                }
            }
            if (!attrDispSym.empty()) {
                dispStream << "    return (" << attrDispSym << ".Displacement - " << attrDispSym
                           << ".DisplacementCenter) * " << attrDispSym << ".DisplacementMagnitude;\n}\n";
            } else {
                const std::string dispHeightExpr = resolveDispPin("Displacement", "0.0");
                const std::string dispMagExpr = resolveDispPin("DisplacementMagnitude", "0.0");
                const std::string dispCenterExpr = resolveDispPin("DisplacementCenter", "0.5");
                dispStream << "    return (" << dispHeightExpr << " - " << dispCenterExpr << ") * " << dispMagExpr << ";\n}\n";
            }
        }
        source.DisplacementFunction = dispStream.str();
        function << source.DisplacementFunction;

        if (source.UsesRefraction) {
            function << "#ifndef KITE_GRAPH_ALLOW_REFRACTION\n#define KITE_GRAPH_ALLOW_REFRACTION 1\n#endif\n";
        }
        function << "#line 1 \"mg_surface_template\"\n";
        source.Declarations = declarations.str(); source.SurfaceFunction = function.str();
        source.SemanticKey = (emitBindlessCompute ? std::string("MaterialHLSLBindlessCompute:1\n")
                              : (emitBindlessSpace9 ? std::string("MaterialHLSLBindlessSpace9:1\n") : std::string("MaterialHLSL:1\n")))
                             + ir.SemanticKey + revisionKey.str();
        source.CompilerKey = revisionKey.str();
        if (emitBindlessCompute) {
            uint64_t h = 14695981039346656037ull;
            auto mix = [&](std::string_view sv) {
                for (unsigned char c : sv) {
                    h ^= c;
                    h *= 1099511628211ull;
                }
            };
            mix(source.SemanticKey);
            mix(source.SurfaceFunction);
            if (h == 0ull) h = 1ull;
            source.ComputeLayoutHash = h;
            std::ostringstream hex;
            hex << std::hex << std::setfill('0') << std::setw(16) << h;
            source.ComputeLayoutHashHex = hex.str();
        }
        return source;
    }
}

    bool MaterialHLSLRegistry::Register(MaterialHLSLNodeLowering lowering, MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        if (lowering.Type.empty() || !lowering.DefinitionRevision || !lowering.LoweringRevision || !lowering.Emit ||
            (lowering.TexturePathProperty && (lowering.TexturePathProperty->empty() || lowering.ColorSpaceProperty.empty() || lowering.SamplerProperty.empty())) ||
            (lowering.FallbackProperty && (lowering.FallbackProperty->empty() || !lowering.TexturePathProperty)) ||
            (!lowering.TexturePathProperty && (!lowering.ColorSpaceProperty.empty() || !lowering.SamplerProperty.empty())) || m_Lowerings.contains(lowering.Type)) {
            if (error) *error = {"MG_HLSL_DEFINITION", "Invalid or duplicate HLSL lowering registration", {}, 0, lowering.Type};
            return false;
        }
        const auto key = lowering.Type; m_Lowerings.emplace(key, std::move(lowering)); return true;
    }

    const MaterialHLSLNodeLowering* MaterialHLSLRegistry::Find(std::string_view type) const {
        const auto found = m_Lowerings.find(type); return found == m_Lowerings.end() ? nullptr : &found->second;
    }

    bool MaterialGraphHLSL::Lower(const MaterialGraphDocument& document, MaterialHLSLSource& outSource, MaterialGraphDiagnostic* error,
                                  const MaterialNodeRegistry& definitions, const MaterialHLSLRegistry& lowerings) {
        MaterialGraphIR ir;
        if (!MaterialGraph::Validate(document, ir, error, definitions)) return false;
        try {
            auto candidate = LowerValidated(ir, definitions, lowerings); outSource = std::move(candidate); return true;
        } catch (const MaterialGraphDiagnostic& diagnostic) {
            if (error) {
                *error = diagnostic;
                if (error->Stage.empty()) error->Stage = "Lowering";
                const auto node = std::find_if(document.Nodes.begin(), document.Nodes.end(), [&](const auto& n){return n.ID == error->NodeID;});
                if (node != document.Nodes.end()) error->Source = node->Source;
            }
            return false;
        } catch (const std::exception& failure) {
            if (error) *error = {"MG_HLSL_EMIT", failure.what(), {}, 0, {}, "Lowering"};
            return false;
        }
    }

    bool MaterialGraphHLSL::EvaluateBindlessEligibility(const MaterialGraphDocument& document,
                                                        MaterialGraphBindlessEligibility& outEligibility,
                                                        MaterialGraphDiagnostic* error,
                                                        const MaterialNodeRegistry& definitions,
                                                        const MaterialHLSLRegistry& lowerings) {
        if (error) *error = {};
        outEligibility = {};
        MaterialGraphIR ir;
        if (!MaterialGraph::Validate(document, ir, error, definitions)) {
            outEligibility.Reason = error ? error->Message : "Invalid material graph document";
            return false;
        }
        outEligibility = EvaluateBindlessEligibilityFromIR(ir, lowerings);
        return outEligibility.Eligible;
    }

    bool MaterialGraphHLSL::LowerBindless(const MaterialGraphDocument& document, MaterialHLSLSource& outSource,
                                          MaterialGraphBindlessEligibility* outEligibility,
                                          MaterialGraphDiagnostic* error,
                                          const MaterialNodeRegistry& definitions, const MaterialHLSLRegistry& lowerings) {
        if (error) *error = {};
        MaterialGraphIR ir;
        if (!MaterialGraph::Validate(document, ir, error, definitions)) {
            if (outEligibility) {
                *outEligibility = {};
                outEligibility->Reason = error ? error->Message : "Invalid material graph document";
            }
            return false;
        }
        const auto elig = EvaluateBindlessEligibilityFromIR(ir, lowerings);
        if (outEligibility) *outEligibility = elig;
        if (!elig.Eligible) {
            if (error) *error = {"MG_BINDLESS_INELIGIBLE", elig.Reason, {}, 0, {}, "Lowering"};
            return false;
        }
        try {
            auto candidate = LowerValidated(ir, definitions, lowerings, true);
            outSource = std::move(candidate);
            return true;
        } catch (const MaterialGraphDiagnostic& diagnostic) {
            if (error) {
                *error = diagnostic;
                if (error->Stage.empty()) error->Stage = "Lowering";
                const auto node = std::find_if(document.Nodes.begin(), document.Nodes.end(), [&](const auto& n){return n.ID == error->NodeID;});
                if (node != document.Nodes.end()) error->Source = node->Source;
            }
            return false;
        } catch (const std::exception& failure) {
            if (error) *error = {"MG_HLSL_EMIT", failure.what(), {}, 0, {}, "Lowering"};
            return false;
        }
    }

    bool MaterialGraphHLSL::EvaluateBindlessComputeEligibility(const MaterialGraphDocument& document,
                                                               MaterialGraphBindlessEligibility& outEligibility,
                                                               MaterialGraphDiagnostic* error,
                                                               const MaterialNodeRegistry& definitions,
                                                               const MaterialHLSLRegistry& lowerings) {
        if (error) *error = {};
        outEligibility = {};
        MaterialGraphIR ir;
        if (!MaterialGraph::Validate(document, ir, error, definitions)) {
            outEligibility.Reason = error ? error->Message : "Invalid material graph document";
            return false;
        }
        outEligibility = EvaluateBindlessComputeEligibilityFromIR(ir, lowerings);
        return outEligibility.Eligible;
    }

    bool MaterialGraphHLSL::LowerBindlessCompute(const MaterialGraphDocument& document, MaterialHLSLSource& outSource,
                                                 MaterialGraphBindlessEligibility* outEligibility,
                                                 MaterialGraphDiagnostic* error,
                                                 const MaterialNodeRegistry& definitions, const MaterialHLSLRegistry& lowerings) {
        if (error) *error = {};
        MaterialGraphIR ir;
        if (!MaterialGraph::Validate(document, ir, error, definitions)) {
            if (outEligibility) {
                *outEligibility = {};
                outEligibility->Reason = error ? error->Message : "Invalid material graph document";
            }
            return false;
        }
        const auto elig = EvaluateBindlessComputeEligibilityFromIR(ir, lowerings);
        if (outEligibility) *outEligibility = elig;
        if (!elig.Eligible) {
            if (error) *error = {"MG_BINDLESS_INELIGIBLE", elig.Reason, {}, 0, {}, "Lowering"};
            return false;
        }
        try {
            auto candidate = LowerValidated(ir, definitions, lowerings, true, true);
            outSource = std::move(candidate);
            return true;
        } catch (const MaterialGraphDiagnostic& diagnostic) {
            if (error) {
                *error = diagnostic;
                if (error->Stage.empty()) error->Stage = "Lowering";
                const auto node = std::find_if(document.Nodes.begin(), document.Nodes.end(), [&](const auto& n){return n.ID == error->NodeID;});
                if (node != document.Nodes.end()) error->Source = node->Source;
            }
            return false;
        } catch (const std::exception& failure) {
            if (error) *error = {"MG_HLSL_EMIT", failure.what(), {}, 0, {}, "Lowering"};
            return false;
        }
    }

    namespace {
        std::string ToLowerAsciiStr(std::string_view sv) {
            std::string out(sv);
            for (char& ch : out) {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            return out;
        }

        std::string TrimAsciiStr(std::string_view sv) {
            while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
            while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
            return std::string(sv);
        }

        std::string StripOptionalQuotes(std::string s) {
            if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
                return s.substr(1, s.size() - 2);
            }
            return s;
        }

        bool IsAllowedDecalSurfaceType(std::string_view raw, std::string& outNormalized) {
            const std::string lower = ToLowerAsciiStr(TrimAsciiStr(raw));
            if (lower.empty() || lower == "opaque") { outNormalized = "Opaque"; return true; }
            if (lower == "cutout" || lower == "alphacutout") { outNormalized = (lower == "alphacutout") ? "AlphaCutout" : "Cutout"; return true; }
            if (lower == "transparent") { outNormalized = "Transparent"; return true; }
            outNormalized = std::string(raw);
            return false;
        }

        bool TryParseHexColor(std::string_view raw, glm::vec4& outColor, bool defaultAlphaOne) {
            if (raw.empty() || raw.front() != '#') return false;
            std::string_view hex = raw.substr(1);
            if (hex.size() != 6 && hex.size() != 8) return false;
            auto hexNibble = [](char c, uint32_t& v) -> bool {
                if (c >= '0' && c <= '9') { v = static_cast<uint32_t>(c - '0'); return true; }
                if (c >= 'a' && c <= 'f') { v = 10u + static_cast<uint32_t>(c - 'a'); return true; }
                if (c >= 'A' && c <= 'F') { v = 10u + static_cast<uint32_t>(c - 'A'); return true; }
                return false;
            };
            auto parseByte = [&](size_t idx, float& outF) -> bool {
                uint32_t hi = 0, lo = 0;
                if (!hexNibble(hex[idx], hi) || !hexNibble(hex[idx + 1], lo)) return false;
                outF = static_cast<float>((hi << 4u) | lo) / 255.0f;
                return true;
            };
            glm::vec4 c(0.0f, 0.0f, 0.0f, defaultAlphaOne ? 1.0f : 0.0f);
            if (!parseByte(0, c.r) || !parseByte(2, c.g) || !parseByte(4, c.b)) return false;
            if (hex.size() == 8 && !parseByte(6, c.a)) return false;
            outColor = c;
            return true;
        }

        bool TryParseVecFloats(std::string_view raw, std::vector<float>& out) {
            out.clear();
            std::string s = TrimAsciiStr(raw);
            if (s.size() >= 2 && s.front() == '[' && s.back() == ']') {
                s = s.substr(1, s.size() - 2);
            }
            for (char& ch : s) {
                if (ch == ',') ch = ' ';
            }
            std::istringstream iss(s);
            iss.imbue(std::locale::classic());
            float v = 0.0f;
            while (iss >> v) {
                if (!std::isfinite(v)) return false;
                out.push_back(v);
            }
            return !out.empty() && iss.eof();
        }

        bool FailDecalEligibility(DecalMaterialEligibility& outElig,
                                  MaterialGraphDiagnostic* error,
                                  std::string code,
                                  std::string reason,
                                  uint64_t nodeID = 0,
                                  std::string field = "DecalMaterial") {
            outElig.Eligible = false;
            outElig.DiagnosticCode = std::move(code);
            outElig.Reason = std::move(reason);
            outElig.Extracted = {};
            if (error) {
                error->Code = outElig.DiagnosticCode;
                error->Message = outElig.Reason;
                error->NodeID = nodeID;
                error->Field = std::move(field);
                error->Stage = "DecalEligibility";
            }
            return false;
        }

        bool IsBuiltinProceduralOrNonDecalNode(std::string_view type) {
            return type == "Add" || type == "Subtract" || type == "OneMinus" ||
                   type == "Clamp" || type == "Power" || type == "Lerp" ||
                   type == "Split" || type == "Combine" ||
                   type == "BlendNormal" || type == "Fresnel";
        }

        bool IsDecalUVNode(std::string_view type) {
            return type == "InputUV" || type == "TilingAndOffset";
        }

        bool IsDecalParticleNode(std::string_view type) {
            return IsParticleOnlyGraphNode(type) ||
                   type == "FlipbookUV" || type == "SoftParticleFade" || type == "CameraDistanceFade";
        }

        glm::vec4 MaterialValueToVec4(const MaterialValue& v, float defaultW = 1.0f) {
            if (v.Components.empty()) return glm::vec4(0.0f, 0.0f, 0.0f, defaultW);
            if (v.Type == MaterialValueType::Float && v.Components.size() >= 1) {
                return glm::vec4(v.Components[0], v.Components[0], v.Components[0], v.Components[0]);
            }
            const float x = v.Components.size() > 0 ? v.Components[0] : 0.0f;
            const float y = v.Components.size() > 1 ? v.Components[1] : x;
            const float z = v.Components.size() > 2 ? v.Components[2] : 0.0f;
            const float w = v.Components.size() > 3 ? v.Components[3] : defaultW;
            return glm::vec4(x, y, z, w);
        }

        const std::string* FindNodeStringProp(const MaterialIRNode& node, std::string_view name, bool attr = false) {
            const auto& list = attr ? node.Attributes : node.Properties;
            for (const auto& [k, v] : list) {
                if (k == name) {
                    return std::get_if<std::string>(&v);
                }
            }
            return nullptr;
        }

        const MaterialValue* FindNodeNumberProp(const MaterialIRNode& node, std::string_view name) {
            for (const auto& [k, v] : node.Properties) {
                if (k == name) {
                    return std::get_if<MaterialValue>(&v);
                }
            }
            return nullptr;
        }

        struct DecalPinEval {
            bool HasTexture = false;
            std::string TexturePath;
            std::string TexturePin; // "rgb", "rgba", "a"
            bool TextureUnpackedNormal = false;
            bool HasValue = false;
            glm::vec4 Value{ 1.0f, 1.0f, 1.0f, 1.0f };
        };

        bool ValidateFlatMaterialForDecal(const std::vector<std::pair<std::string, std::string>>& props,
                                          DecalMaterialEligibility& outEligibility,
                                          MaterialGraphDiagnostic* error) {
            DecalMaterialExtractedDesc desc{};
            desc.IsGraph = false;
            std::optional<bool> useAlbedoMap, useNormalMap, useRoughnessMap, useMetallicMap, useAOMap, useEmissiveMap, useORMMap;
            std::string ormPath;
            std::string textureMode = "Separate";
            std::string surfaceType = "Opaque";
            bool useCustomShader = false;
            std::string customShaderPath;
            std::optional<bool> refractionEnabled;
            float refractionStrength = 0.0f;
            bool subsurfaceEnabled = false;
            bool absorptionEnabled = false;
            float dispersion = 0.0f;

            auto parseBoolStr = [](std::string_view v) {
                const std::string l = ToLowerAsciiStr(TrimAsciiStr(v));
                return l == "true" || l == "1";
            };
            auto parseColorOrVec4 = [](std::string_view v, glm::vec4& dst, bool defaultAlphaOne) {
                const std::string s = StripOptionalQuotes(TrimAsciiStr(v));
                if (TryParseHexColor(s, dst, defaultAlphaOne)) return true;
                std::vector<float> nums;
                if (!TryParseVecFloats(s, nums) || nums.size() < 3) return false;
                dst = glm::vec4(nums[0], nums[1], nums[2], nums.size() >= 4 ? nums[3] : (defaultAlphaOne ? 1.0f : 0.0f));
                return true;
            };
            auto parseVec2Val = [](std::string_view v, glm::vec2& dst) {
                std::vector<float> nums;
                if (!TryParseVecFloats(v, nums) || nums.size() < 2) return false;
                dst = glm::vec2(nums[0], nums[1]);
                return true;
            };
            auto parseFloatVal = [](std::string_view v, float& dst) {
                std::vector<float> nums;
                if (!TryParseVecFloats(v, nums) || nums.size() != 1) return false;
                dst = nums[0];
                return true;
            };

            for (const auto& [rawKey, rawVal] : props) {
                const std::string k = ToLowerAsciiStr(TrimAsciiStr(rawKey));
                const std::string val = StripOptionalQuotes(TrimAsciiStr(rawVal));
                if (k == "usecustomshader") useCustomShader = parseBoolStr(val);
                else if (k == "customshader" || k == "customshaderpath" || k == "shaderpath") customShaderPath = val;
                else if (k == "surfacetype") surfaceType = val;
                else if (k == "cullmode") desc.TwoSided = (ToLowerAsciiStr(val) == "none");
                else if (k == "refractionenabled") refractionEnabled = parseBoolStr(val);
                else if (k == "refractionstrength") parseFloatVal(val, refractionStrength);
                else if (k == "subsurfaceenabled") subsurfaceEnabled = parseBoolStr(val);
                else if (k == "absorptionenabled") absorptionEnabled = parseBoolStr(val);
                else if (k == "dispersion") parseFloatVal(val, dispersion);
                else if (k == "texturemode") textureMode = val;
                else if (k == "albedocolor") parseColorOrVec4(val, desc.BaseColor, true);
                else if (k == "emissioncolor") {
                    glm::vec4 tmp(0.0f);
                    if (parseColorOrVec4(val, tmp, false)) desc.EmissionColor = glm::vec3(tmp);
                } else if (k == "emissionintensity") parseFloatVal(val, desc.EmissionIntensity);
                else if (k == "roughness") parseFloatVal(val, desc.Roughness);
                else if (k == "metallic") parseFloatVal(val, desc.Metallic);
                else if (k == "ao" || k == "occlusionstrength") parseFloatVal(val, desc.AO);
                else if (k == "normalstrength") parseFloatVal(val, desc.NormalStrength);
                else if (k == "uvscale" || k == "uvtiling") parseVec2Val(val, desc.UVScale);
                else if (k == "uvoffset") parseVec2Val(val, desc.UVOffset);
                else if (k == "albedomap" || k == "albedopath") desc.AlbedoTexturePath = val;
                else if (k == "normalmap" || k == "normalpath") desc.NormalTexturePath = val;
                else if (k == "roughnessmap" || k == "roughnesspath") desc.RoughnessTexturePath = val;
                else if (k == "metallicmap" || k == "metallicpath") desc.MetallicTexturePath = val;
                else if (k == "aomap" || k == "aopath" || k == "occlusionmap") desc.AOTexturePath = val;
                else if (k == "emissivemap" || k == "emissivepath") desc.EmissiveTexturePath = val;
                else if (k == "ormmap" || k == "ormpath") ormPath = val;
                else if (k == "usealbedomap") useAlbedoMap = parseBoolStr(val);
                else if (k == "usenormalmap") useNormalMap = parseBoolStr(val);
                else if (k == "useroughnessmap") useRoughnessMap = parseBoolStr(val);
                else if (k == "usemetallicmap") useMetallicMap = parseBoolStr(val);
                else if (k == "useaomap") useAOMap = parseBoolStr(val);
                else if (k == "useemissivemap") useEmissiveMap = parseBoolStr(val);
                else if (k == "useormmap") useORMMap = parseBoolStr(val);
            }

            if (useCustomShader || !customShaderPath.empty()) {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_CUSTOM_SHADER",
                    "Custom shader materials are not supported on decals (cannot lower custom shader to GPUBindlessMaterialRecord)");
            }
            const bool refractionActive = refractionEnabled.has_value()
                ? *refractionEnabled
                : (refractionStrength > 1e-4f);
            if (refractionActive || subsurfaceEnabled || absorptionEnabled || dispersion > 1e-4f) {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_REFRACTION_UNSUPPORTED",
                    "Refractive, subsurface, absorption, and dispersive optical materials are not supported on decals");
            }
            if (!IsAllowedDecalSurfaceType(surfaceType, desc.SurfaceType)) {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_SURFACE_TYPE",
                    "Unsupported decal SurfaceType '" + surfaceType + "' (expected Opaque, Cutout, AlphaCutout, or Transparent)");
            }

            if (useAlbedoMap.has_value() && !*useAlbedoMap) desc.AlbedoTexturePath.clear();
            if (useNormalMap.has_value() && !*useNormalMap) desc.NormalTexturePath.clear();
            if (useRoughnessMap.has_value() && !*useRoughnessMap) desc.RoughnessTexturePath.clear();
            if (useMetallicMap.has_value() && !*useMetallicMap) desc.MetallicTexturePath.clear();
            if (useAOMap.has_value() && !*useAOMap) desc.AOTexturePath.clear();
            if (useEmissiveMap.has_value() && !*useEmissiveMap) desc.EmissiveTexturePath.clear();

            const bool ormMode = (ToLowerAsciiStr(textureMode) == "orm") ||
                                 (useORMMap.value_or(!ormPath.empty()) && !ormPath.empty());
            if (ormMode && !ormPath.empty() && useORMMap.value_or(true)) {
                desc.PackedORM = true;
                desc.RoughnessTexturePath = ormPath;
            }

            outEligibility = {};
            outEligibility.Eligible = true;
            outEligibility.Extracted = std::move(desc);
            return true;
        }
    }

    bool MaterialGraphHLSL::ValidateDecalMaterialEligibility(const MaterialGraphDocument& document,
                                                             DecalMaterialEligibility& outEligibility,
                                                             MaterialGraphDiagnostic* error,
                                                             const MaterialNodeRegistry& definitions,
                                                             const MaterialHLSLRegistry& lowerings,
                                                             const std::unordered_map<std::string, MaterialValue>* parameterOverrides) {
        if (error) *error = {};
        outEligibility = {};

        MaterialGraphIR ir;
        MaterialGraphDiagnostic validateErr;
        if (!MaterialGraph::Validate(document, ir, &validateErr, definitions)) {
            return FailDecalEligibility(outEligibility, error, "DECAL_MAT_INVALID",
                validateErr.Message.empty() ? "Invalid material graph document" : validateErr.Message,
                validateErr.NodeID, validateErr.Field.empty() ? "Graph" : validateErr.Field);
        }

        DecalMaterialExtractedDesc desc{};
        desc.IsGraph = true;
        desc.TwoSided = (ToLowerAsciiStr(TrimAsciiStr(document.CullMode)) == "none");
        if (!IsAllowedDecalSurfaceType(document.SurfaceType, desc.SurfaceType)) {
            return FailDecalEligibility(outEligibility, error, "DECAL_MAT_SURFACE_TYPE",
                "Unsupported decal SurfaceType '" + document.SurfaceType + "' (expected Opaque, Cutout, AlphaCutout, or Transparent)");
        }
        const std::string shadingLower = ToLowerAsciiStr(TrimAsciiStr(document.ShadingModel));
        if (!shadingLower.empty() && shadingLower != "defaultlit") {
            return FailDecalEligibility(outEligibility, error, "DECAL_MAT_SHADING_MODEL",
                "Decal MaterialGraph requires DefaultLit ShadingModel (got '" + document.ShadingModel + "')");
        }

        std::unordered_map<uint64_t, const MaterialIRNode*> nodeById;
        nodeById.reserve(ir.Nodes.size());
        const MaterialIRNode* outputNode = nullptr;
        for (const auto& node : ir.Nodes) {
            nodeById.emplace(node.ID, &node);
            if (node.ID == ir.OutputNode) {
                outputNode = &node;
            }
        }
        if (!outputNode) {
            return FailDecalEligibility(outEligibility, error, "DECAL_MAT_INVALID", "MaterialGraph has no PBRMasterOutput node");
        }

        // Reject unsupported node classes upfront with exact domain-specific diagnostic codes.
        for (const auto& node : ir.Nodes) {
            if (IsDecalParticleNode(node.Type)) {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PARTICLE_NODE",
                    "Particle node '" + node.Type + "' is not supported on decals", node.ID, node.Type);
            }
            const auto* def = definitions.Find(node.Type);
            const auto* lowering = lowerings.Find(node.Type);
            if (!def || !lowering || lowering->DefinitionRevision != node.DefinitionRevision) {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_CUSTOM_SHADER",
                    "Custom or unregistered MaterialGraph node '" + node.Type + "' cannot lower to GPUBindlessMaterialRecord",
                    node.ID, node.Type);
            }
            if (node.Type == "TilingAndOffset") {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_UV_MATH_UNSUPPORTED",
                    "UV-math node 'TilingAndOffset' is not supported on decals; only direct InputUV / default UV is supported",
                    node.ID, node.Type);
            }
            if (IsBuiltinProceduralOrNonDecalNode(node.Type)) {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                    "Procedural or multi-op node '" + node.Type + "' cannot lower to GPUBindlessMaterialRecord for decals",
                    node.ID, node.Type);
            }
            if (node.Type != "PBRMasterOutput" && node.Type != "InputUV" &&
                node.Type != "Constant" && node.Type != "ParameterRef" &&
                node.Type != "SampleTexture2D" && node.Type != "UnpackNormal" &&
                node.Type != "Multiply") {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_CUSTOM_SHADER",
                    "Unsupported MaterialGraph node '" + node.Type + "' for decals", node.ID, node.Type);
            }
        }

        std::unordered_map<std::string, MaterialValue> paramValues;
        for (const auto& p : document.Parameters) {
            paramValues.emplace(p.Name, p.Default);
        }
        if (parameterOverrides) {
            for (const auto& [name, val] : *parameterOverrides) {
                if (auto it = paramValues.find(name); it != paramValues.end() && it->second.Type == val.Type) {
                    it->second = val;
                }
            }
        }

        auto findIRInput = [](const MaterialIRNode& n, std::string_view pinName) -> const MaterialIRInput* {
            for (const auto& in : n.Inputs) {
                if (in.Name == pinName) return &in;
            }
            return nullptr;
        };

        auto validateDirectSampleUV = [&](const MaterialIRNode& texNode) -> bool {
            const MaterialIRInput* uvIn = findIRInput(texNode, "uv");
            if (!uvIn || !uvIn->Connection.has_value()) {
                return true;
            }
            const auto it = nodeById.find(uvIn->Connection->NodeID);
            if (it == nodeById.end() || it->second->Type != "InputUV") {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_UV_MATH_UNSUPPORTED",
                    "SampleTexture2D UV input must be unconnected or directly wired to InputUV on decals",
                    texNode.ID, "uv");
            }
            return true;
        };

        std::unordered_set<uint64_t> visiting;
        auto evalEndpoint = [&](auto& self, const MaterialGraphEndpoint& ep, DecalPinEval& outEval) -> bool {
            const auto nodeIt = nodeById.find(ep.NodeID);
            if (nodeIt == nodeById.end()) {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_INVALID", "Dangling node reference", ep.NodeID);
            }
            const MaterialIRNode& node = *nodeIt->second;
            if (!visiting.insert(node.ID).second) {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_INVALID", "Cycle detected in graph", node.ID);
            }
            struct Guard {
                std::unordered_set<uint64_t>& Set;
                uint64_t ID;
                ~Guard() { Set.erase(ID); }
            } guard{ visiting, node.ID };

            if (IsDecalUVNode(node.Type)) {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_UV_MATH_UNSUPPORTED",
                    "UV node '" + node.Type + "' cannot be wired into surface channels on decals",
                    node.ID, node.Type);
            }
            if (node.Type == "Constant") {
                const MaterialValue* num = FindNodeNumberProp(node, "value");
                if (!num || !MaterialGraphInternal::ValidValue(*num)) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_INVALID", "Invalid Constant value", node.ID);
                }
                outEval = {};
                outEval.HasValue = true;
                outEval.Value = MaterialValueToVec4(*num, 1.0f);
                return true;
            }
            if (node.Type == "ParameterRef") {
                const std::string* pname = FindNodeStringProp(node, "parameter", true);
                const auto pit = pname ? paramValues.find(*pname) : paramValues.end();
                if (pit == paramValues.end()) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_INVALID", "Unknown ParameterRef", node.ID);
                }
                outEval = {};
                outEval.HasValue = true;
                outEval.Value = MaterialValueToVec4(pit->second, 1.0f);
                return true;
            }
            if (node.Type == "SampleTexture2D") {
                if (!validateDirectSampleUV(node)) return false;
                const std::string* texPath = FindNodeStringProp(node, "texturePath", false);
                if (!texPath || texPath->empty()) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_INVALID",
                        "SampleTexture2D missing texturePath", node.ID, "texturePath");
                }
                outEval = {};
                outEval.HasTexture = true;
                outEval.TexturePath = *texPath;
                outEval.TexturePin = ep.Pin;
                outEval.HasValue = false;
                outEval.Value = glm::vec4(1.0f);
                return true;
            }
            if (node.Type == "UnpackNormal") {
                const MaterialIRInput* rgbIn = findIRInput(node, "rgb");
                if (!rgbIn || !rgbIn->Connection.has_value()) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                        "UnpackNormal on decals must take a direct SampleTexture2D input", node.ID, "rgb");
                }
                DecalPinEval sub;
                if (!self(self, *rgbIn->Connection, sub)) return false;
                if (!sub.HasTexture || sub.HasValue) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                        "UnpackNormal on decals requires a direct SampleTexture2D without procedural math", node.ID, "rgb");
                }
                outEval = sub;
                outEval.TextureUnpackedNormal = true;
                return true;
            }
            if (node.Type == "Multiply") {
                auto evalInputPin = [&](const MaterialIRInput* in, DecalPinEval& dst) -> bool {
                    if (!in) return false;
                    if (in->Connection.has_value()) {
                        return self(self, *in->Connection, dst);
                    }
                    if (!in->Default.has_value()) return false;
                    dst = {};
                    dst.HasValue = true;
                    dst.Value = MaterialValueToVec4(*in->Default, 1.0f);
                    return true;
                };
                DecalPinEval lhs, rhs;
                if (!evalInputPin(findIRInput(node, "a"), lhs) || !evalInputPin(findIRInput(node, "b"), rhs)) {
                    if (outEligibility.DiagnosticCode.empty()) {
                        FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                            "Invalid Multiply inputs on decal material", node.ID, "Multiply");
                    }
                    return false;
                }
                if (lhs.HasTexture && rhs.HasTexture) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                        "Decals do not support multiplying two SampleTexture2D nodes; only Texture * Tint/Scalar is lowerable to GPUBindlessMaterialRecord",
                        node.ID, "Multiply");
                }
                if (lhs.TextureUnpackedNormal || rhs.TextureUnpackedNormal) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                        "Unpacked normals cannot be scaled via Multiply on decals", node.ID, "Multiply");
                }
                outEval = {};
                if (lhs.HasTexture || rhs.HasTexture) {
                    const DecalPinEval& texSide = lhs.HasTexture ? lhs : rhs;
                    const DecalPinEval& valSide = lhs.HasTexture ? rhs : lhs;
                    outEval = texSide;
                    outEval.HasValue = true;
                    outEval.Value = texSide.Value * valSide.Value;
                } else {
                    outEval.HasValue = true;
                    outEval.Value = lhs.Value * rhs.Value;
                }
                return true;
            }
            return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                "Unsupported node '" + node.Type + "' in decal evaluation", node.ID, node.Type);
        };

        auto evalSurfacePin = [&](const MaterialIRInput& in, DecalPinEval& outEval) -> bool {
            if (!in.Connection.has_value()) {
                outEval = {};
                outEval.HasValue = true;
                outEval.Value = in.Default.has_value() ? MaterialValueToVec4(*in.Default, 1.0f) : glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
                return true;
            }
            return evalEndpoint(evalEndpoint, *in.Connection, outEval);
        };

        // Validate optical / refraction / SSS / advanced BSDF master pins first.
        for (const auto& in : outputNode->Inputs) {
            if (in.Name == "RefractionStrength" || in.Name == "Thickness" || in.Name == "RefractionTint" ||
                in.Name == "IOR" || in.Name == "Dispersion" || in.Name == "AbsorptionColor" ||
                in.Name == "SubsurfaceColor" || in.Name == "SubsurfaceRadius") {
                bool active = in.Connection.has_value();
                if (!active && in.Default.has_value()) {
                    const auto v = MaterialValueToVec4(*in.Default, 0.0f);
                    if (in.Name == "RefractionStrength" || in.Name == "Dispersion" || in.Name == "SubsurfaceRadius") {
                        active = (v.x > 1e-4f);
                    } else if (in.Name == "AbsorptionColor" || in.Name == "SubsurfaceColor") {
                        active = (glm::length(glm::vec3(v)) > 1e-4f);
                    }
                }
                if (active) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_REFRACTION_UNSUPPORTED",
                        "Refractive / subsurface / absorption / dispersive pin '" + in.Name + "' is not supported on decals",
                        outputNode->ID, in.Name);
                }
            } else if (in.Name == "Clearcoat" || in.Name == "ClearcoatRoughness" ||
                       in.Name == "Anisotropy" || in.Name == "AnisotropyRotation" ||
                       in.Name == "SheenColor" || in.Name == "SheenRoughness") {
                bool active = in.Connection.has_value();
                if (!active && in.Default.has_value()) {
                    const auto v = MaterialValueToVec4(*in.Default, 0.0f);
                    if (in.Name == "Clearcoat") active = (v.x > 1e-4f);
                    else if (in.Name == "Anisotropy") active = (std::abs(v.x) > 1e-4f);
                    else if (in.Name == "SheenColor") active = (glm::length(glm::vec3(v)) > 1e-4f);
                    else if (in.Name == "SheenRoughness") active = (v.x >= 0.0f);
                }
                if (active) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                        "Extended BSDF pin '" + in.Name + "' is not supported on decals",
                        outputNode->ID, in.Name);
                }
            }
        }

        float opacityScalar = 1.0f;
        std::string opacityTexPath;
        for (const auto& in : outputNode->Inputs) {
            if (in.Name == "BaseColor") {
                DecalPinEval eval;
                if (!evalSurfacePin(in, eval)) return false;
                if (eval.TextureUnpackedNormal) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                        "UnpackNormal cannot feed BaseColor on decals", outputNode->ID, "BaseColor");
                }
                desc.BaseColor = glm::vec4(glm::vec3(eval.Value), 1.0f);
                desc.AlbedoTexturePath = eval.TexturePath;
            } else if (in.Name == "Opacity") {
                DecalPinEval eval;
                if (!evalSurfacePin(in, eval)) return false;
                if (eval.TextureUnpackedNormal) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                        "UnpackNormal cannot feed Opacity on decals", outputNode->ID, "Opacity");
                }
                opacityScalar = std::clamp(eval.Value.x, 0.0f, 1.0f);
                opacityTexPath = eval.TexturePath;
            } else if (in.Name == "Metallic") {
                DecalPinEval eval;
                if (!evalSurfacePin(in, eval)) return false;
                if (eval.TextureUnpackedNormal) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                        "UnpackNormal cannot feed Metallic on decals", outputNode->ID, "Metallic");
                }
                desc.Metallic = std::clamp(eval.Value.x, 0.0f, 1.0f);
                desc.MetallicTexturePath = eval.TexturePath;
            } else if (in.Name == "Roughness") {
                DecalPinEval eval;
                if (!evalSurfacePin(in, eval)) return false;
                if (eval.TextureUnpackedNormal) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                        "UnpackNormal cannot feed Roughness on decals", outputNode->ID, "Roughness");
                }
                desc.Roughness = std::clamp(eval.Value.x, 0.04f, 1.0f);
                desc.RoughnessTexturePath = eval.TexturePath;
            } else if (in.Name == "AO") {
                DecalPinEval eval;
                if (!evalSurfacePin(in, eval)) return false;
                if (eval.TextureUnpackedNormal) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                        "UnpackNormal cannot feed AO on decals", outputNode->ID, "AO");
                }
                desc.AO = std::clamp(eval.Value.x, 0.0f, 1.0f);
                desc.AOTexturePath = eval.TexturePath;
            } else if (in.Name == "Emission") {
                DecalPinEval eval;
                if (!evalSurfacePin(in, eval)) return false;
                if (eval.TextureUnpackedNormal) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                        "UnpackNormal cannot feed Emission on decals", outputNode->ID, "Emission");
                }
                const glm::vec3 em = glm::max(glm::vec3(eval.Value), glm::vec3(0.0f));
                desc.EmissiveTexturePath = eval.TexturePath;
                if (!desc.EmissiveTexturePath.empty()) {
                    const float maxC = std::max({ em.r, em.g, em.b, 1.0f });
                    desc.EmissionColor = (maxC > 1.0f) ? (em / maxC) : em;
                    desc.EmissionIntensity = maxC;
                } else if (glm::length(em) > 1e-5f) {
                    const float maxC = std::max({ em.r, em.g, em.b });
                    desc.EmissionColor = (maxC > 1.0f) ? (em / maxC) : em;
                    desc.EmissionIntensity = (maxC > 1.0f) ? maxC : 1.0f;
                } else {
                    desc.EmissionColor = glm::vec3(0.0f);
                    desc.EmissionIntensity = 0.0f;
                }
            } else if (in.Name == "Normal") {
                if (!in.Connection.has_value()) {
                    desc.NormalTexturePath.clear();
                    desc.NormalStrength = 1.0f;
                } else {
                    DecalPinEval eval;
                    if (!evalEndpoint(evalEndpoint, *in.Connection, eval)) return false;
                    if (!eval.HasTexture || eval.HasValue) {
                        return FailDecalEligibility(outEligibility, error, "DECAL_MAT_PROCEDURAL_NODE",
                            "Normal pin on decals must be UnpackNormal(SampleTexture2D) or SampleTexture2D",
                            outputNode->ID, "Normal");
                    }
                    desc.NormalTexturePath = eval.TexturePath;
                    desc.NormalStrength = 1.0f;
                }
            }
        }

        if (!opacityTexPath.empty()) {
            if (desc.AlbedoTexturePath.empty()) {
                desc.AlbedoTexturePath = opacityTexPath;
            } else if (desc.AlbedoTexturePath != opacityTexPath) {
                return FailDecalEligibility(outEligibility, error, "DECAL_MAT_UNSUPPORTED_OPACITY_SOURCE",
                    "Decal Opacity texture '" + opacityTexPath + "' must match BaseColor Albedo texture '" +
                    desc.AlbedoTexturePath + "' (GPUBindlessMaterialRecord binds one Albedo RGBA texture)",
                    outputNode->ID, "Opacity");
            }
        }
        desc.BaseColor.a = opacityScalar;

        outEligibility = {};
        outEligibility.Eligible = true;
        outEligibility.Extracted = std::move(desc);
        return true;
    }

    bool MaterialGraphHLSL::ValidateDecalMaterialEligibility(std::string_view materialAssetSource,
                                                             DecalMaterialEligibility& outEligibility,
                                                             MaterialGraphDiagnostic* error,
                                                             const MaterialNodeRegistry& definitions,
                                                             const MaterialHLSLRegistry& lowerings,
                                                             const std::unordered_map<std::string, MaterialValue>* parameterOverrides) {
        if (error) *error = {};
        outEligibility = {};
        if (materialAssetSource.empty()) {
            return FailDecalEligibility(outEligibility, error, "DECAL_MAT_INVALID", "Material source is empty");
        }

        AssetDocument doc;
        std::string parseErr;
        if (AssetDSL::ParseSource(materialAssetSource, doc, &parseErr) && doc.Root && doc.Kind == AssetKind::Material) {
            const std::string matType = ToLowerAsciiStr(TrimAsciiStr(doc.Root->GetString("type", "")));
            if (matType == "graph") {
                MaterialGraphDocument graphDoc;
                MaterialGraphDiagnostic mgErr;
                if (!MaterialGraph::Parse(materialAssetSource, graphDoc, &mgErr, definitions)) {
                    return FailDecalEligibility(outEligibility, error, "DECAL_MAT_INVALID",
                        mgErr.Message.empty() ? "Failed to parse MaterialGraph" : mgErr.Message, mgErr.NodeID, mgErr.Field);
                }
                return ValidateDecalMaterialEligibility(graphDoc, outEligibility, error, definitions, lowerings, parameterOverrides);
            }

            std::vector<std::pair<std::string, std::string>> props;
            auto collectProps = [&](auto& self, const AssetBlock& blk) -> void {
                for (const auto& p : blk.Properties) {
                    props.emplace_back(p.Key, p.RawValue);
                }
                for (const auto& child : blk.Children) {
                    if (child) self(self, *child);
                }
            };
            collectProps(collectProps, *doc.Root);
            return ValidateFlatMaterialForDecal(props, outEligibility, error);
        }

        // Legacy MaterialAsset: / MaterialComponent: YAML flat material
        std::istringstream iss{ std::string(materialAssetSource) };
        std::string line;
        bool sawHeader = false;
        std::vector<std::pair<std::string, std::string>> props;
        while (std::getline(iss, line)) {
            const std::string trimmed = TrimAsciiStr(line);
            if (trimmed.empty() || trimmed.front() == '#') continue;
            if (trimmed == "MaterialAsset:" || trimmed == "MaterialComponent:" || trimmed == "RHIMaterial:") {
                sawHeader = true;
                continue;
            }
            if (!sawHeader) continue;
            const size_t colon = trimmed.find(':');
            if (colon == std::string::npos) continue;
            props.emplace_back(TrimAsciiStr(trimmed.substr(0, colon)), TrimAsciiStr(trimmed.substr(colon + 1)));
        }
        if (!sawHeader) {
            return FailDecalEligibility(outEligibility, error, "DECAL_MAT_INVALID",
                "Unrecognized or invalid flat Material asset format");
        }
        return ValidateFlatMaterialForDecal(props, outEligibility, error);
    }
}
