#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialParameterCollection.hpp>
#include "MaterialGraphInternal.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace Kite {
namespace {
    std::string GetStringProp(const MaterialIRNode& node, std::string_view key, std::string_view fallback = "") {
        for (const auto& [name, val] : node.Properties) {
            if (name == key) {
                if (const auto* s = std::get_if<std::string>(&val)) return *s;
            }
        }
        return std::string(fallback);
    }

    bool GetBoolProp(const MaterialIRNode& node, std::string_view key, bool fallback = false) {
        for (const auto& [name, val] : node.Properties) {
            if (name == key) {
                if (const auto* b = std::get_if<bool>(&val)) return *b;
            }
        }
        return fallback;
    }

    float GetFloatProp(const MaterialIRNode& node, std::string_view key, float fallback = 0.0f) {
        for (const auto& [name, val] : node.Properties) {
            if (name == key) {
                if (const auto* mv = std::get_if<MaterialValue>(&val)) {
                    if (!mv->Components.empty()) return mv->Components[0];
                }
            }
        }
        return fallback;
    }

    std::pair<std::string, std::string> ResolveTextureAndSamplerExpr(const MaterialHLSLNodeContext& context) {
        if (context.UseBindlessSpace9) {
            const uint32_t slot = context.BindlessTextureSlot;
            const char vecIdx = (slot < 4u) ? '0' : '1';
            static constexpr const char* kComponents[4] = { "x", "y", "z", "w" };
            const std::string texIdxExpr = std::string("mg_BindlessTex") + vecIdx + "." + kComponents[slot % 4u];
            const std::string smpIdxExpr = std::string("mg_BindlessSmp") + vecIdx + "." + kComponents[slot % 4u];
            return {
                "g_BindlessTextures2D[NonUniformResourceIndex(" + texIdxExpr + ")]",
                "g_BindlessSamplers[NonUniformResourceIndex(" + smpIdxExpr + ")]"
            };
        }
        return {
            context.TextureSymbol ? *context.TextureSymbol : std::string(),
            context.SamplerSymbol ? *context.SamplerSymbol : std::string()
        };
    }

    bool UV(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["uv"] = "graphUV"; return true;
    }
    bool InputTime(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["time"] = "g_KiteGraphTime"; return true;
    }
    bool InputWorldPosition(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["position"] = "g_KiteGraphWorldPos"; return true;
    }
    bool VertexColorNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs = {
            {"rgba", "g_KiteGraphVertexColor"},
            {"rgb", "g_KiteGraphVertexColor.rgb"},
            {"r", "g_KiteGraphVertexColor.r"},
            {"g", "g_KiteGraphVertexColor.g"},
            {"b", "g_KiteGraphVertexColor.b"},
            {"a", "g_KiteGraphVertexColor.a"}
        };
        return true;
    }
    bool UV1Node(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["uv"] = "g_KiteGraphUV1"; return true;
    }
    bool WorldNormalNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["normal"] = "g_KiteGraphWorldNormal"; return true;
    }
    bool WorldTangentNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs = {
            {"tangent", "g_KiteGraphWorldTangent.xyz"},
            {"sign", "g_KiteGraphWorldTangent.w"}
        };
        return true;
    }
    bool ViewDirectionNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["direction"] = "g_KiteGraphViewDir"; return true;
    }
    bool CameraPositionNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["position"] = "g_KiteGraphCameraPos"; return true;
    }
    bool ObjectPositionNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["position"] = "g_KiteGraphObjectPos"; return true;
    }
    bool ObjectBoundsNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs = {
            {"center", "g_KiteGraphObjectPos"},
            {"extent", "g_KiteGraphObjectBounds.xyz"},
            {"radius", "g_KiteGraphObjectBounds.w"}
        };
        return true;
    }
    bool InstanceRandomNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["value"] = "g_KiteGraphInstanceRandom"; return true;
    }
    bool ScreenPositionNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs = {
            {"uv", "g_KiteGraphScreenPos.xy"},
            {"pixel", "g_KiteGraphScreenPos.zw"},
            {"xyzw", "g_KiteGraphScreenPos"}
        };
        return true;
    }
    bool SceneDepthNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["depth"] = "g_KiteGraphSceneDepth"; return true;
    }
    bool PixelDepthNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["depth"] = "g_KiteGraphPixelDepth"; return true;
    }
    bool IsFrontFaceNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["isFrontFace"] = "g_KiteGraphIsFrontFace"; return true;
    }
    bool SceneWind(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const std::string vecVar = context.Temporary + "_vec";
        const std::string spdVar = context.Temporary + "_spd";
        const std::string dirVar = context.Temporary + "_dir";
        output.Statements =
            "    float3 " + vecVar + " = KiteSampleEngineWind(g_KiteGraphWorldPos, g_KiteGraphTime);\n"
            "    float " + spdVar + " = length(" + vecVar + ");\n"
            "    float3 " + dirVar + " = (" + spdVar + " > 1e-5) ? (" + vecVar + " / " + spdVar + ") : float3(1.0, 0.0, 0.0);\n";
        output.Outputs["windVector"] = vecVar;
        output.Outputs["windSpeed"] = spdVar;
        output.Outputs["windDirection"] = dirVar;
        return true;
    }
    bool ShorelineWetnessNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const std::string wetVar = context.Temporary + "_wet";
        const std::string pVar = context.Temporary + "_pk";
        const std::string hVar = context.Temporary + "_waterH";
        const std::string dVar = context.Temporary + "_depth";
        output.Statements =
            "    float " + wetVar + " = KiteEvaluateShorelineWetness(g_KiteGraphWorldPos);\n"
            "    uint " + pVar + " = asuint(g_WindPad0);\n"
            "    float " + hVar + " = (" + pVar + " != 0u) ? ((float(" + pVar + " & 0xFFFFu) - 32768.0) * (1.0 / 16.0)) : 0.0;\n"
            "    float " + dVar + " = (" + pVar + " != 0u) ? max(0.0, " + hVar + " - g_KiteGraphWorldPos.y) : 0.0;\n";
        output.Outputs["wetness"] = wetVar;
        output.Outputs["waterHeight"] = hVar;
        output.Outputs["depthBelowWater"] = dVar;
        return true;
    }
    bool Parameter(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        if (!context.Definition.ParameterAttribute) return false;
        for (const auto& [name, value] : context.Node.Attributes) if (name == *context.Definition.ParameterAttribute) {
            output.Outputs["value"] = context.Parameters.at(std::get<std::string>(value)); return true;
        }
        return false;
    }
    bool Constant(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic& error) {
        if (context.Node.Outputs.size() != 1) return false;
        for (const auto& [name, value] : context.Node.Properties) {
            if (name != "value") continue;
            const auto* numeric = std::get_if<MaterialValue>(&value);
            if (!numeric || numeric->Type != context.Node.Outputs[0].second || !MaterialGraphInternal::ValidValue(*numeric)) {
                error = {"MG_HLSL_PROPERTY", "Constant value does not match declared finite output type", {}, context.Node.ID, "value"};
                return false;
            }
            output.Outputs["value"] = MaterialGraphInternal::FormatHLSLLiteral(*numeric);
            return !output.Outputs["value"].empty();
        }
        error = {"MG_HLSL_PROPERTY", "Constant requires a value property", {}, context.Node.ID, "value"};
        return false;
    }
    bool Multiply(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = '(' + context.Inputs.at("a") + " * " + context.Inputs.at("b") + ')'; return true;
    }
    bool Add(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = '(' + context.Inputs.at("a") + " + " + context.Inputs.at("b") + ')'; return true;
    }
    bool Subtract(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = '(' + context.Inputs.at("a") + " - " + context.Inputs.at("b") + ')'; return true;
    }
    bool Divide(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto type = context.Node.Outputs[0].second;
        const auto typeName = MaterialGraphInternal::HLSLTypeName(type);
        const auto eps = MaterialGraphInternal::FormatHLSLScalarBroadcast(type, 1e-6f);
        const std::string bVar = context.Temporary + "_b";
        const std::string safeBVar = context.Temporary + "_safeB";
        output.Statements =
            "    " + typeName + " " + bVar + " = " + context.Inputs.at("b") + ";\n"
            "    " + typeName + " " + safeBVar + " = select(abs(" + bVar + ") >= " + eps + ", " + bVar + ", select(" + bVar + " < 0.0, -" + eps + ", " + eps + "));\n";
        output.Outputs["result"] = "((" + context.Inputs.at("a") + ") / " + safeBVar + ")";
        return true;
    }
    bool Modulo(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto type = context.Node.Outputs[0].second;
        const auto typeName = MaterialGraphInternal::HLSLTypeName(type);
        const auto eps = MaterialGraphInternal::FormatHLSLScalarBroadcast(type, 1e-6f);
        const std::string bVar = context.Temporary + "_b";
        output.Statements =
            "    " + typeName + " " + bVar + " = " + context.Inputs.at("b") + ";\n"
            "    " + typeName + " " + context.Temporary + " = fmod(" + context.Inputs.at("a") + ", select(abs(" + bVar + ") >= " + eps + ", " + bVar + ", " + eps + "));\n";
        output.Outputs["result"] = context.Temporary;
        return true;
    }
    bool MinNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "min(" + context.Inputs.at("a") + ", " + context.Inputs.at("b") + ")"; return true;
    }
    bool MaxNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "max(" + context.Inputs.at("a") + ", " + context.Inputs.at("b") + ")"; return true;
    }
    bool AbsNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "abs(" + context.Inputs.at("x") + ")"; return true;
    }
    bool SignNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "float" + (MaterialGraphInternal::Width(context.Node.Outputs[0].second) > 1 ? std::to_string(MaterialGraphInternal::Width(context.Node.Outputs[0].second)) : std::string()) + "(sign(" + context.Inputs.at("x") + "))";
        return true;
    }
    bool FloorNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "floor(" + context.Inputs.at("x") + ")"; return true;
    }
    bool CeilNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "ceil(" + context.Inputs.at("x") + ")"; return true;
    }
    bool RoundNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "round(" + context.Inputs.at("x") + ")"; return true;
    }
    bool FracNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "frac(" + context.Inputs.at("x") + ")"; return true;
    }
    bool SaturateNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "saturate(" + context.Inputs.at("x") + ")"; return true;
    }
    bool SqrtNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto zero = MaterialGraphInternal::FormatHLSLScalarBroadcast(context.Node.Outputs[0].second, 0.0f);
        output.Outputs["result"] = "sqrt(max(" + context.Inputs.at("x") + ", " + zero + "))";
        return true;
    }
    bool ExpNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "exp(" + context.Inputs.at("x") + ")"; return true;
    }
    bool LogNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto eps = MaterialGraphInternal::FormatHLSLScalarBroadcast(context.Node.Outputs[0].second, 1e-6f);
        output.Outputs["result"] = "log(max(" + context.Inputs.at("x") + ", " + eps + "))";
        return true;
    }
    bool Atan2Node(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto type = context.Node.Outputs[0].second;
        const auto typeName = MaterialGraphInternal::HLSLTypeName(type);
        const auto eps = MaterialGraphInternal::FormatHLSLScalarBroadcast(type, 1e-6f);
        const std::string yVar = context.Temporary + "_y";
        const std::string xVar = context.Temporary + "_x";
        output.Statements =
            "    " + typeName + " " + yVar + " = " + context.Inputs.at("y") + ";\n"
            "    " + typeName + " " + xVar + " = " + context.Inputs.at("x") + ";\n"
            "    " + typeName + " " + context.Temporary + " = atan2(" + yVar + ", select(abs(" + xVar + ") + abs(" + yVar + ") >= " + eps + ", " + xVar + ", " + eps + "));\n";
        output.Outputs["result"] = context.Temporary;
        return true;
    }
    bool StepNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "step(" + context.Inputs.at("edge") + ", " + context.Inputs.at("x") + ")"; return true;
    }
    bool SmoothstepNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto type = context.Node.Outputs[0].second;
        const auto typeName = MaterialGraphInternal::HLSLTypeName(type);
        const auto minVar = context.Temporary + "_mn";
        const auto maxVar = context.Temporary + "_mx";
        const auto eps = MaterialGraphInternal::FormatHLSLScalarBroadcast(type, 1e-5f);
        output.Statements =
            "    " + typeName + " " + minVar + " = " + context.Inputs.at("min") + ";\n"
            "    " + typeName + " " + maxVar + " = max(" + context.Inputs.at("max") + ", " + minVar + " + " + eps + ");\n"
            "    " + typeName + " " + context.Temporary + " = smoothstep(" + minVar + ", " + maxVar + ", " + context.Inputs.at("x") + ");\n";
        output.Outputs["result"] = context.Temporary;
        return true;
    }
    bool RemapNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto type = context.Node.Outputs[0].second;
        const auto typeName = MaterialGraphInternal::HLSLTypeName(type);
        const auto eps = MaterialGraphInternal::FormatHLSLScalarBroadcast(type, 1e-6f);
        const auto inMinV = context.Temporary + "_i0";
        const auto inMaxV = context.Temporary + "_i1";
        const auto denV = context.Temporary + "_den";
        const auto tV = context.Temporary + "_t";
        output.Statements =
            "    " + typeName + " " + inMinV + " = " + context.Inputs.at("inMin") + ";\n"
            "    " + typeName + " " + inMaxV + " = " + context.Inputs.at("inMax") + ";\n"
            "    " + typeName + " " + denV + " = " + inMaxV + " - " + inMinV + ";\n"
            "    " + typeName + " " + tV + " = ((" + context.Inputs.at("x") + ") - " + inMinV + ") / select(abs(" + denV + ") >= " + eps + ", " + denV + ", " + eps + ");\n"
            "    " + typeName + " " + context.Temporary + " = lerp(" + context.Inputs.at("outMin") + ", " + context.Inputs.at("outMax") + ", " + tV + ");\n";
        output.Outputs["result"] = context.Temporary;
        return true;
    }
    bool DotNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "dot(" + context.Inputs.at("a") + ", " + context.Inputs.at("b") + ")"; return true;
    }
    bool CrossNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "cross(" + context.Inputs.at("a") + ", " + context.Inputs.at("b") + ")"; return true;
    }
    bool NormalizeNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto type = context.Node.Outputs[0].second;
        const auto typeName = MaterialGraphInternal::HLSLTypeName(type);
        const std::string vVar = context.Temporary + "_v";
        const std::string lVar = context.Temporary + "_l";
        std::string fallback = MaterialGraphInternal::FormatHLSLScalarBroadcast(type, 0.0f);
        if (type == MaterialValueType::Float3) fallback = "float3(0.0, 0.0, 1.0)";
        else if (type == MaterialValueType::Float2) fallback = "float2(1.0, 0.0)";
        else if (type == MaterialValueType::Float4) fallback = "float4(0.0, 0.0, 1.0, 0.0)";
        output.Statements =
            "    " + typeName + " " + vVar + " = " + context.Inputs.at("x") + ";\n"
            "    float " + lVar + " = dot(" + vVar + ", " + vVar + ");\n"
            "    " + typeName + " " + context.Temporary + " = (" + lVar + " > 1e-12) ? (" + vVar + " * rsqrt(" + lVar + ")) : " + fallback + ";\n";
        output.Outputs["result"] = context.Temporary;
        return true;
    }
    bool LengthNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "length(" + context.Inputs.at("x") + ")"; return true;
    }
    bool DistanceNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "distance(" + context.Inputs.at("a") + ", " + context.Inputs.at("b") + ")"; return true;
    }
    bool ReflectNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "reflect(" + context.Inputs.at("incident") + ", normalize(" + context.Inputs.at("normal") + "))"; return true;
    }
    bool RefractNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "refract(normalize(" + context.Inputs.at("incident") + "), normalize(" + context.Inputs.at("normal") + "), 1.0 / max(" + context.Inputs.at("ior") + ", 1.0))";
        return true;
    }
    bool TransformVectorNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const std::string fromSp = GetStringProp(context.Node, "fromSpace", "Object");
        const std::string toSp = GetStringProp(context.Node, "toSpace", "World");
        const std::string inVar = context.Temporary + "_in";
        std::ostringstream ss;
        ss << "    float3 " << inVar << " = " << context.Inputs.at("vector") << ";\n";
        if (fromSp == toSp) {
            ss << "    float3 " << context.Temporary << " = " << inVar << ";\n";
        } else {
            // Convert source -> World first, then World -> target
            const std::string wsVar = context.Temporary + "_ws";
            if (fromSp == "World") {
                ss << "    float3 " << wsVar << " = " << inVar << ";\n";
            } else if (fromSp == "Object") {
                if (context.UseBindlessCompute) {
                    // Notice compute context handles Tangent/World; Object space approximates via Tangent frame if no u_Model.
                    ss << "    float3 " << wsVar << " = " << inVar << ";\n";
                } else {
                    ss << "    float3 " << wsVar << " = mul((float3x3)u_Model, " << inVar << ");\n";
                }
            } else { // Tangent -> World
                ss << "    float3 " << wsVar << " = KiteEvaluateWorldNormalFromTBN(g_KiteGraphWorldNormal, g_KiteGraphWorldTangent, " << inVar << ");\n";
            }
            if (toSp == "World") {
                ss << "    float3 " << context.Temporary << " = " << wsVar << ";\n";
            } else if (toSp == "Tangent") {
                ss << "    float3 " << context.Temporary << "_n, " << context.Temporary << "_t, " << context.Temporary << "_b;\n"
                   << "    KiteComputeOrthonormalTBN(g_KiteGraphWorldNormal, g_KiteGraphWorldTangent, "
                   << context.Temporary << "_n, " << context.Temporary << "_t, " << context.Temporary << "_b);\n"
                   << "    float3 " << context.Temporary << " = float3(dot(" << wsVar << ", " << context.Temporary << "_t), dot("
                   << wsVar << ", " << context.Temporary << "_b), dot(" << wsVar << ", " << context.Temporary << "_n));\n";
            } else { // World -> Object (normalize axes)
                if (context.UseBindlessCompute) {
                    ss << "    float3 " << context.Temporary << " = " << wsVar << ";\n";
                } else {
                    ss << "    float3 " << context.Temporary << " = mul(" << wsVar << ", (float3x3)u_Model);\n";
                }
            }
        }
        output.Statements = ss.str();
        output.Outputs["result"] = context.Temporary;
        return true;
    }
    bool BranchNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "((" + context.Inputs.at("condition") + ") > 0.5 ? (" +
            context.Inputs.at("true") + ") : (" + context.Inputs.at("false") + "))";
        return true;
    }
    bool StaticSwitchNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const bool takeTrue = GetBoolProp(context.Node, "defaultValue", false);
        output.Outputs["result"] = context.Inputs.at(takeTrue ? "true" : "false");
        return true;
    }
    bool DitherTemporalAANode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "KiteEvaluateDitherTemporalAA(" +
            context.Inputs.at("alpha") + ", " + context.Inputs.at("offset") +
            ", g_KiteGraphScreenPos.zw, g_KiteGraphTime)";
        return true;
    }
    bool FunctionInputNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto type = context.Node.Outputs[0].second;
        for (const auto& [pname, pval] : context.Node.Properties) {
            if (pname == "defaultValue") {
                if (const auto* mv = std::get_if<MaterialValue>(&pval)) {
                    output.Outputs["value"] = MaterialGraphInternal::FormatHLSLLiteral(*mv);
                    return true;
                }
            }
        }
        output.Outputs["value"] = MaterialGraphInternal::FormatHLSLScalarBroadcast(type, 0.0f);
        return true;
    }
    bool FunctionOutputNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission&, MaterialGraphDiagnostic&) {
        return true;
    }
    bool MaterialFunctionCallNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission&, MaterialGraphDiagnostic& diag) {
        diag.Code = "MG_FUNCTION_MISSING";
        diag.Message = "Unexpanded MaterialFunctionCall node reached HLSL lowering";
        return false;
    }
    bool MaterialLayerBlendNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const std::string aVar = context.Temporary + "_alpha";
        const std::string bcVar = context.Temporary + "_bc";
        const std::string nVar = context.Temporary + "_n";
        const std::string rVar = context.Temporary + "_r";
        const std::string mVar = context.Temporary + "_m";
        output.Statements =
            "    float " + aVar + " = saturate(" + context.Inputs.at("alpha") + ");\n"
            "    float3 " + bcVar + " = lerp(" + context.Inputs.at("baseColorA") + ", " + context.Inputs.at("baseColorB") + ", " + aVar + ");\n"
            "    float3 " + nVar + " = normalize(lerp(" + context.Inputs.at("normalA") + ", " + context.Inputs.at("normalB") + ", " + aVar + ") + float3(0.0, 0.0, 1e-5));\n"
            "    float " + rVar + " = lerp(" + context.Inputs.at("roughnessA") + ", " + context.Inputs.at("roughnessB") + ", " + aVar + ");\n"
            "    float " + mVar + " = lerp(" + context.Inputs.at("metallicA") + ", " + context.Inputs.at("metallicB") + ", " + aVar + ");\n";
        output.Outputs["baseColor"] = bcVar;
        output.Outputs["normal"] = nVar;
        output.Outputs["roughness"] = rVar;
        output.Outputs["metallic"] = mVar;
        return true;
    }
    bool OneMinus(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto type = context.Node.Outputs[0].second;
        output.Outputs["result"] = '(' + MaterialGraphInternal::FormatHLSLScalarBroadcast(type, 1.0f) + " - " + context.Inputs.at("x") + ')';
        return true;
    }
    bool Clamp(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto typeName = MaterialGraphInternal::HLSLTypeName(context.Node.Outputs[0].second);
        const auto minVar = context.Temporary + "_min";
        const auto maxVar = context.Temporary + "_max";
        output.Statements =
            "    " + typeName + ' ' + minVar + " = " + context.Inputs.at("min") + ";\n"
            "    " + typeName + ' ' + maxVar + " = " + context.Inputs.at("max") + ";\n"
            "    " + typeName + ' ' + context.Temporary + " = clamp(" + context.Inputs.at("x") + ", min(" + minVar + ", " + maxVar + "), max(" + minVar + ", " + maxVar + "));\n";
        output.Outputs["result"] = context.Temporary;
        return true;
    }
    bool Power(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto type = context.Node.Outputs[0].second;
        const auto eps = MaterialGraphInternal::FormatHLSLScalarBroadcast(type, 1e-6f);
        output.Outputs["result"] = "pow(max(" + context.Inputs.at("base") + ", " + eps + "), " + context.Inputs.at("exponent") + ')';
        return true;
    }
    bool Lerp(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "lerp(" + context.Inputs.at("a") + ", " + context.Inputs.at("b") + ", " + context.Inputs.at("alpha") + ')'; return true;
    }
    bool Sin(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "sin(" + context.Inputs.at("x") + ')'; return true;
    }
    bool Cos(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["result"] = "cos(" + context.Inputs.at("x") + ')'; return true;
    }
    bool Split(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto inType = context.Node.Inputs[0].Type;
        const auto width = MaterialGraphInternal::Width(inType);
        const auto typeName = MaterialGraphInternal::HLSLTypeName(inType);
        output.Statements = "    " + typeName + ' ' + context.Temporary + " = " + context.Inputs.at("in") + ";\n";
        output.Outputs["r"] = context.Temporary + ".x";
        output.Outputs["g"] = context.Temporary + ".y";
        if (width >= 3) output.Outputs["b"] = context.Temporary + ".z";
        if (width >= 4) output.Outputs["a"] = context.Temporary + ".w";
        return true;
    }
    bool Combine(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Statements = "    float4 " + context.Temporary + " = float4(" +
            context.Inputs.at("r") + ", " + context.Inputs.at("g") + ", " +
            context.Inputs.at("b") + ", " + context.Inputs.at("a") + ");\n";
        output.Outputs = {{"rgba", context.Temporary}, {"rgb", context.Temporary + ".xyz"}, {"rg", context.Temporary + ".xy"}};
        return true;
    }
    bool TilingAndOffset(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Statements = "    float2 " + context.Temporary + " = (" + context.Inputs.at("uv") + ") * (" +
            context.Inputs.at("tiling") + ") + (" + context.Inputs.at("offset") + ");\n";
        output.Outputs["uv"] = context.Temporary;
        return true;
    }
    bool Texture(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        if (context.UseBindlessSpace9) {
            const uint32_t slot = context.BindlessTextureSlot;
            const char vecIdx = (slot < 4u) ? '0' : '1';
            static constexpr const char* kComponents[4] = { "x", "y", "z", "w" };
            const std::string texIdxExpr = std::string("mg_BindlessTex") + vecIdx + "." + kComponents[slot % 4u];
            const std::string smpIdxExpr = std::string("mg_BindlessSmp") + vecIdx + "." + kComponents[slot % 4u];
            if (context.UseBindlessCompute) {
                std::string duvdx = "float2(0.0, 0.0)";
                std::string duvdy = "float2(0.0, 0.0)";
                if (context.InputUVGrads) {
                    if (auto it = context.InputUVGrads->find("uv"); it != context.InputUVGrads->end()) {
                        duvdx = it->second.first;
                        duvdy = it->second.second;
                    }
                }
                output.Statements = "    float4 " + context.Temporary +
                    " = g_BindlessTextures2D[NonUniformResourceIndex(" + texIdxExpr + ")].SampleGrad(" +
                    "g_BindlessSamplers[NonUniformResourceIndex(" + smpIdxExpr + ")], " +
                    context.Inputs.at("uv") + ", " + duvdx + ", " + duvdy + ");\n";
            } else {
                output.Statements = "    float4 " + context.Temporary +
                    " = g_BindlessTextures2D[NonUniformResourceIndex(" + texIdxExpr + ")].Sample(" +
                    "g_BindlessSamplers[NonUniformResourceIndex(" + smpIdxExpr + ")], " + context.Inputs.at("uv") + ");\n";
            }
            output.Outputs = {{"rgba", context.Temporary}, {"rgb", context.Temporary + ".rgb"}, {"a", context.Temporary + ".a"}};
            return true;
        }
        if (!context.TextureSymbol || !context.SamplerSymbol) return false;
        output.Statements = "    float4 " + context.Temporary + " = " + *context.TextureSymbol + ".Sample(" + *context.SamplerSymbol + ", " + context.Inputs.at("uv") + ");\n";
        output.Outputs = {{"rgba", context.Temporary}, {"rgb", context.Temporary + ".rgb"}, {"a", context.Temporary + ".a"}};
        return true;
    }
    bool TextureLOD(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        if (context.UseBindlessSpace9) {
            const uint32_t slot = context.BindlessTextureSlot;
            const char vecIdx = (slot < 4u) ? '0' : '1';
            static constexpr const char* kComponents[4] = { "x", "y", "z", "w" };
            const std::string texIdxExpr = std::string("mg_BindlessTex") + vecIdx + "." + kComponents[slot % 4u];
            const std::string smpIdxExpr = std::string("mg_BindlessSmp") + vecIdx + "." + kComponents[slot % 4u];
            output.Statements = "    float4 " + context.Temporary +
                " = g_BindlessTextures2D[NonUniformResourceIndex(" + texIdxExpr + ")].SampleLevel(" +
                "g_BindlessSamplers[NonUniformResourceIndex(" + smpIdxExpr + ")], " +
                context.Inputs.at("uv") + ", " + context.Inputs.at("lod") + ");\n";
            output.Outputs = {{"rgba", context.Temporary}, {"rgb", context.Temporary + ".rgb"}, {"a", context.Temporary + ".a"}};
            return true;
        }
        if (!context.TextureSymbol || !context.SamplerSymbol) return false;
        output.Statements = "    float4 " + context.Temporary + " = " + *context.TextureSymbol + ".SampleLevel(" + *context.SamplerSymbol + ", " + context.Inputs.at("uv") + ", " + context.Inputs.at("lod") + ");\n";
        output.Outputs = {{"rgba", context.Temporary}, {"rgb", context.Temporary + ".rgb"}, {"a", context.Temporary + ".a"}};
        return true;
    }
    bool IsFloat3AttributeField(std::string_view field) {
        return field == "BaseColor" || field == "Normal" || field == "Emission" ||
               field == "SubsurfaceColor" || field == "SheenColor" ||
               field == "AbsorptionColor" || field == "RefractionTint" ||
               field == "WorldPositionOffset";
    }
    bool MakeMaterialAttributesNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const std::string& p = context.Temporary;
        std::ostringstream ss;
        ss << "    KiteMaterialAttributes " << p << " = KiteDefaultMaterialAttributes();\n";
        for (const auto& [name, expr] : context.Inputs) {
            if (name == "Normal") {
                ss << "    " << p << ".Normal = KiteSafeNormal(" << expr << ", float3(0.0, 0.0, 1.0));\n";
            } else {
                ss << "    " << p << "." << name << " = " << expr << ";\n";
            }
        }
        output.Statements = ss.str();
        output.Outputs["attributes"] = p;
        return true;
    }
    bool BreakMaterialAttributesNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const std::string& p = context.Temporary;
        output.Statements = "    KiteMaterialAttributes " + p + " = " + context.Inputs.at("attributes") + ";\n";
        for (const auto& [name, _] : context.Node.Outputs) {
            output.Outputs[name] = p + "." + name;
        }
        return true;
    }
    bool SetMaterialAttributesNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic& error) {
        const std::string attr = GetStringProp(context.Node, "attribute", "BaseColor");
        MaterialValueType valueType = MaterialValueType::Float;
        for (const auto& inPin : context.Node.Inputs) {
            if (inPin.Name == "value") { valueType = inPin.Type; break; }
        }
        const bool expectsVec3 = IsFloat3AttributeField(attr);
        if (expectsVec3 && valueType != MaterialValueType::Float3) {
            error = {"MG_HLSL_TYPE", "SetMaterialAttributes field '" + attr + "' expects Float3 value input", {}, context.Node.ID, "value"};
            return false;
        }
        if (!expectsVec3 && valueType != MaterialValueType::Float) {
            error = {"MG_HLSL_TYPE", "SetMaterialAttributes field '" + attr + "' expects Float value input", {}, context.Node.ID, "value"};
            return false;
        }
        const std::string& p = context.Temporary;
        const std::string& valExpr = context.Inputs.at("value");
        std::ostringstream ss;
        ss << "    KiteMaterialAttributes " << p << " = " << context.Inputs.at("attributes") << ";\n";
        if (attr == "Normal") {
            ss << "    " << p << ".Normal = KiteSafeNormal(" << valExpr << ", float3(0.0, 0.0, 1.0));\n";
        } else {
            ss << "    " << p << "." << attr << " = " << valExpr << ";\n";
        }
        output.Statements = ss.str();
        output.Outputs["attributes"] = p;
        return true;
    }
    bool BlendMaterialAttributesNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const std::string& p = context.Temporary;
        const std::string blendMode = GetStringProp(context.Node, "blendMode", "Linear");
        const bool useRNM = GetBoolProp(context.Node, "blendNormalsRNM", false);
        const std::string aVar = p + "_a";
        const std::string bVar = p + "_b";
        const std::string wVar = p + "_w";
        const std::string& alphaExpr = context.Inputs.at("alpha");
        std::ostringstream ss;
        ss << "    KiteMaterialAttributes " << aVar << " = " << context.Inputs.at("a") << ";\n"
           << "    KiteMaterialAttributes " << bVar << " = " << context.Inputs.at("b") << ";\n";
        if (blendMode == "HeightLerp" || context.Inputs.contains("height")) {
            const std::string contrastExpr = context.Inputs.contains("contrast") ? context.Inputs.at("contrast") : "0.2";
            const std::string cVar = p + "_c";
            ss << "    float " << cVar << " = max(" << contrastExpr << ", 1e-4);\n"
               << "    float " << wVar << " = saturate((saturate(" << context.Inputs.at("height")
               << ") + lerp(-1.0, " << cVar << ", saturate(" << alphaExpr << "))) / " << cVar << ");\n";
        } else {
            ss << "    float " << wVar << " = saturate(" << alphaExpr << ");\n";
        }
        ss << "    KiteMaterialAttributes " << p << " = KiteDefaultMaterialAttributes();\n";
        static constexpr const char* kLerpFields[] = {
            "BaseColor", "Metallic", "Roughness", "Emission", "AO", "Specular", "Opacity",
            "Clearcoat", "ClearcoatRoughness", "SubsurfaceColor", "SubsurfaceRadius",
            "Anisotropy", "AnisotropyRotation", "SheenColor", "SheenRoughness",
            "AbsorptionColor", "IOR", "Dispersion", "RefractionStrength", "Thickness",
            "RefractionTint", "MicroShadowStrength", "WorldPositionOffset",
            "Displacement", "DisplacementMagnitude", "DisplacementCenter", "PixelDepthOffset"
        };
        for (const char* f : kLerpFields) {
            ss << "    " << p << "." << f << " = lerp(" << aVar << "." << f << ", " << bVar << "." << f << ", " << wVar << ");\n";
        }
        if (useRNM) {
            const std::string tVar = p + "_nt", uVar = p + "_nu", rnmVar = p + "_nrnm";
            ss << "    float3 " << tVar << " = " << aVar << ".Normal + float3(0.0, 0.0, 1.0);\n"
               << "    float3 " << uVar << " = " << bVar << ".Normal * float3(-1.0, -1.0, 1.0);\n"
               << "    float3 " << rnmVar << " = KiteSafeNormal(" << tVar << " * dot(" << tVar << ", " << uVar
               << ") / max(" << tVar << ".z, 1e-5) - " << uVar << ", float3(0.0, 0.0, 1.0));\n"
               << "    " << p << ".Normal = KiteSafeNormal(lerp(" << aVar << ".Normal, " << rnmVar << ", " << wVar
               << "), float3(0.0, 0.0, 1.0));\n";
        } else {
            ss << "    " << p << ".Normal = KiteSafeNormal(lerp(" << aVar << ".Normal, " << bVar << ".Normal, " << wVar
               << "), float3(0.0, 0.0, 1.0));\n";
        }
        output.Statements = ss.str();
        output.Outputs["result"] = p;
        return true;
    }
    bool Surface(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Surface = context.Inputs; return true;
    }
    bool UnpackNormal(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const std::string xyVar = context.Temporary + "_xy";
        const std::string zVar = context.Temporary + "_z";
        output.Statements =
            "    float2 " + xyVar + " = (" + context.Inputs.at("rgb") + ").xy * 2.0 - 1.0;\n"
            "    float " + zVar + " = sqrt(saturate(1.0 - dot(" + xyVar + ", " + xyVar + ")));\n"
            "    float3 " + context.Temporary + " = float3(" + xyVar + ", max(" + zVar + ", 1e-4));\n";
        output.Outputs["normal"] = "normalize(" + context.Temporary + ")";
        return true;
    }
    bool BlendNormal(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto baseVar = context.Temporary + "_base";
        const auto detailRawVar = context.Temporary + "_detailRaw";
        const auto detailVar = context.Temporary + "_detail";
        const auto tVar = context.Temporary + "_t";
        const auto uVar = context.Temporary + "_u";
        output.Statements =
            "    float3 " + baseVar + " = KiteSafeNormal(" + context.Inputs.at("base") + ", float3(0.0, 0.0, 1.0));\n"
            "    float3 " + detailRawVar + " = KiteSafeNormal(" + context.Inputs.at("detail") + ", float3(0.0, 0.0, 1.0));\n"
            "    float3 " + detailVar + " = KiteSafeNormal(float3(" + detailRawVar + ".xy * max(0.0, " + context.Inputs.at("strength") + "), max(" + detailRawVar + ".z, 1e-4)), float3(0.0, 0.0, 1.0));\n"
            "    float3 " + tVar + " = " + baseVar + " + float3(0.0, 0.0, 1.0);\n"
            "    float3 " + uVar + " = " + detailVar + " * float3(-1.0, -1.0, 1.0);\n"
            "    float3 " + context.Temporary + " = KiteSafeNormal(" + tVar + " * dot(" + tVar + ", " + uVar + ") / max(" + tVar + ".z, 1e-5) - " + uVar + ", float3(0.0, 0.0, 1.0));\n";
        output.Outputs["normal"] = context.Temporary;
        return true;
    }
    bool SwizzleNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const std::string mask = GetStringProp(context.Node, "mask", "xyz");
        output.Statements = "    " + MaterialGraphInternal::HLSLTypeName(context.Node.Inputs[0].Type) + " " +
            context.Temporary + " = " + context.Inputs.at("in") + ";\n";
        output.Outputs["out"] = context.Temporary + "." + mask;
        return true;
    }
    bool RotateUVNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const std::string cVar = context.Temporary + "_c";
        const std::string dVar = context.Temporary + "_d";
        const std::string sVar = context.Temporary + "_sn";
        const std::string kVar = context.Temporary + "_cs";
        output.Statements =
            "    float2 " + cVar + " = " + context.Inputs.at("center") + ";\n"
            "    float2 " + dVar + " = (" + context.Inputs.at("uv") + ") - " + cVar + ";\n"
            "    float " + sVar + ", " + kVar + ";\n"
            "    sincos(" + context.Inputs.at("angle") + ", " + sVar + ", " + kVar + ");\n"
            "    float2 " + context.Temporary + " = float2(" + dVar + ".x * " + kVar + " - " + dVar + ".y * " + sVar + ", " +
            dVar + ".x * " + sVar + " + " + dVar + ".y * " + kVar + ") + " + cVar + ";\n";
        output.Outputs["uv"] = context.Temporary;
        return true;
    }
    bool PannerNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const bool useEngineTime = GetBoolProp(context.Node, "useEngineTime", true);
        const std::string tExpr = useEngineTime ? "g_KiteGraphTime" : context.Inputs.at("time");
        output.Statements = "    float2 " + context.Temporary + " = (" + context.Inputs.at("uv") + ") + (" +
            context.Inputs.at("speed") + ") * (" + tExpr + ");\n";
        output.Outputs["uv"] = context.Temporary;
        return true;
    }
    bool SimplexNoiseNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const bool is3D = (context.Node.Inputs[0].Type == MaterialValueType::Float3);
        const std::string pExpr = "(" + context.Inputs.at("position") + ") * (" + context.Inputs.at("scale") + ")";
        output.Outputs["value"] = is3D
            ? ("KiteSimplexNoise3D(" + pExpr + ")")
            : ("KiteSimplexNoise2D(" + pExpr + ")");
        return true;
    }
    bool VoronoiNoiseNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const bool is3D = (context.Node.Inputs[0].Type == MaterialValueType::Float3);
        const std::string pExpr = "(" + context.Inputs.at("position") + ") * (" + context.Inputs.at("scale") + ")";
        output.Statements = "    float2 " + context.Temporary + " = " +
            (is3D ? ("KiteVoronoi3D(" + pExpr) : ("KiteVoronoi2D(" + pExpr)) +
            ", saturate(" + context.Inputs.at("jitter") + "));\n";
        output.Outputs = {
            {"distance", context.Temporary + ".x"},
            {"cellId", context.Temporary + ".y"}
        };
        return true;
    }
    bool FBMNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const bool is3D = (context.Node.Inputs[0].Type == MaterialValueType::Float3);
        const int octaves = std::clamp(static_cast<int>(std::lround(GetFloatProp(context.Node, "octaves", 4.0f))), 1, 8);
        const std::string pExpr = "(" + context.Inputs.at("position") + ") * (" + context.Inputs.at("scale") + ")";
        output.Outputs["value"] = (is3D ? std::string("KiteFBM3D(") : std::string("KiteFBM2D(")) +
            pExpr + ", " + context.Inputs.at("lacunarity") + ", " + context.Inputs.at("gain") + ", " +
            std::to_string(octaves) + "u)";
        return true;
    }
    bool TriplanarSampleNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto [texExpr, smpExpr] = ResolveTextureAndSamplerExpr(context);
        if (texExpr.empty() || smpExpr.empty()) return false;
        const bool isNormalMap = GetBoolProp(context.Node, "isNormalMap", false);
        const bool useWorldCtx = GetBoolProp(context.Node, "useWorldContext", true);
        const std::string posExpr = useWorldCtx ? "g_KiteGraphWorldPos" : context.Inputs.at("position");
        const std::string nrmExpr = useWorldCtx ? "g_KiteGraphWorldNormal" : ("KiteSafeNormal(" + context.Inputs.at("normal") + ", g_KiteGraphWorldNormal)");
        const std::string p = context.Temporary;
        std::ostringstream ss;
        ss << "    float3 " << p << "_pos = " << posExpr << ";\n"
           << "    float3 " << p << "_wn = " << nrmExpr << ";\n"
           << "    float  " << p << "_tile = " << context.Inputs.at("tiling") << ";\n"
           << "    float3 " << p << "_w = pow(max(abs(" << p << "_wn), 1e-4), max(" << context.Inputs.at("blendSharpness") << ", 0.5));\n"
           << "    " << p << "_w /= max(" << p << "_w.x + " << p << "_w.y + " << p << "_w.z, 1e-5);\n"
           << "    float2 " << p << "_uvX = " << p << "_pos.zy * " << p << "_tile;\n"
           << "    float2 " << p << "_uvY = " << p << "_pos.xz * " << p << "_tile;\n"
           << "    float2 " << p << "_uvZ = " << p << "_pos.xy * " << p << "_tile;\n";
        if (context.UseBindlessCompute) {
            ss << "    float3 " << p << "_dpdx = g_KiteGraphWorldPosDX * " << p << "_tile;\n"
               << "    float3 " << p << "_dpdy = g_KiteGraphWorldPosDY * " << p << "_tile;\n"
               << "    float4 " << p << "_sx = " << texExpr << ".SampleGrad(" << smpExpr << ", " << p << "_uvX, " << p << "_dpdx.zy, " << p << "_dpdy.zy);\n"
               << "    float4 " << p << "_sy = " << texExpr << ".SampleGrad(" << smpExpr << ", " << p << "_uvY, " << p << "_dpdx.xz, " << p << "_dpdy.xz);\n"
               << "    float4 " << p << "_sz = " << texExpr << ".SampleGrad(" << smpExpr << ", " << p << "_uvZ, " << p << "_dpdx.xy, " << p << "_dpdy.xy);\n";
        } else {
            ss << "    float4 " << p << "_sx = " << texExpr << ".Sample(" << smpExpr << ", " << p << "_uvX);\n"
               << "    float4 " << p << "_sy = " << texExpr << ".Sample(" << smpExpr << ", " << p << "_uvY);\n"
               << "    float4 " << p << "_sz = " << texExpr << ".Sample(" << smpExpr << ", " << p << "_uvZ);\n";
        }
        ss << "    float4 " << p << "_rgba = " << p << "_sx * " << p << "_w.x + " << p << "_sy * " << p << "_w.y + " << p << "_sz * " << p << "_w.z;\n";
        if (isNormalMap) {
            ss << "    float3 " << p << "_nx = float3(" << p << "_sx.xy * 2.0 - 1.0, 0.0);\n"
               << "    " << p << "_nx.z = sqrt(saturate(1.0 - dot(" << p << "_nx.xy, " << p << "_nx.xy)));\n"
               << "    float3 " << p << "_ny = float3(" << p << "_sy.xy * 2.0 - 1.0, 0.0);\n"
               << "    " << p << "_ny.z = sqrt(saturate(1.0 - dot(" << p << "_ny.xy, " << p << "_ny.xy)));\n"
               << "    float3 " << p << "_nz = float3(" << p << "_sz.xy * 2.0 - 1.0, 0.0);\n"
               << "    " << p << "_nz.z = sqrt(saturate(1.0 - dot(" << p << "_nz.xy, " << p << "_nz.xy)));\n"
               << "    float3 " << p << "_tnX = float3(" << p << "_nx.xy + " << p << "_wn.zy, abs(" << p << "_nx.z) * " << p << "_wn.x);\n"
               << "    float3 " << p << "_tnY = float3(" << p << "_ny.xy + " << p << "_wn.xz, abs(" << p << "_ny.z) * " << p << "_wn.y);\n"
               << "    float3 " << p << "_tnZ = float3(" << p << "_nz.xy + " << p << "_wn.xy, abs(" << p << "_nz.z) * " << p << "_wn.z);\n"
               << "    float3 " << p << "_nrmWS = KiteSafeNormal(" << p << "_tnX.zyx * " << p << "_w.x + " << p << "_tnY.xzy * " << p << "_w.y + " << p << "_tnZ.xyz * " << p << "_w.z, " << p << "_wn);\n";
        } else {
            ss << "    float3 " << p << "_nrmWS = " << p << "_wn;\n";
        }
        output.Statements = ss.str();
        output.Outputs = {
            {"rgba", p + "_rgba"},
            {"rgb", p + "_rgba.rgb"},
            {"normalWS", p + "_nrmWS"}
        };
        return true;
    }
    bool ParallaxOcclusionMappingNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto [texExpr, smpExpr] = ResolveTextureAndSamplerExpr(context);
        if (texExpr.empty() || smpExpr.empty()) return false;
        const std::string p = context.Temporary;
        std::string duvdx = "ddx(" + p + "_uv0)";
        std::string duvdy = "ddy(" + p + "_uv0)";
        if (context.UseBindlessCompute) {
            duvdx = "float2(0.0, 0.0)";
            duvdy = "float2(0.0, 0.0)";
            if (context.InputUVGrads) {
                if (auto it = context.InputUVGrads->find("uv"); it != context.InputUVGrads->end()) {
                    duvdx = it->second.first;
                    duvdy = it->second.second;
                }
            }
        }
        const auto itShadow = context.Inputs.find("selfShadowStrength");
        const std::string selfShadowExpr = (itShadow != context.Inputs.end()) ? itShadow->second : "0.65";

        std::ostringstream ss;
        ss << "    float2 " << p << "_uv0 = " << context.Inputs.at("uv") << ";\n"
           << "    float2 " << p << "_dx = " << duvdx << ";\n"
           << "    float2 " << p << "_dy = " << duvdy << ";\n"
           << "    float2 " << p << "_outUV = " << p << "_uv0;\n"
           << "    float  " << p << "_outDepth = 0.0;\n"
           << "    float  " << p << "_outShadow = 1.0;\n"
           << "    uint   " << p << "_minS = uint(clamp(" << context.Inputs.at("minSteps") << ", 2.0, 64.0));\n"
           << "    uint   " << p << "_maxS = uint(clamp(" << context.Inputs.at("maxSteps") << ", 2.0, 64.0));\n";

        if (!context.UseBindlessSpace9) {
            ss << "    KiteEvaluateParallaxOcclusionTex2D(" << texExpr << ", " << smpExpr << ", false, "
               << p << "_minS, " << p << "_maxS, "
               << context.Inputs.at("heightScale") << ", " << context.Inputs.at("referencePlane") << ", "
               << p << "_uv0, " << p << "_dx, " << p << "_dy, "
               << "g_KiteGraphViewDir, g_KiteGraphWorldNormal, g_KiteGraphWorldTangent, "
               << "g_KiteGraphSunDir, " << selfShadowExpr << ", "
               << p << "_outUV, " << p << "_outDepth, " << p << "_outShadow);\n";
        } else if (context.UseBindlessCompute) {
            const uint32_t slot = context.BindlessTextureSlot;
            const char vecIdx = (slot < 4u) ? '0' : '1';
            static constexpr const char* kComponents[4] = { "x", "y", "z", "w" };
            const std::string texIdxExpr = std::string("mg_BindlessTex") + vecIdx + "." + kComponents[slot % 4u];
            const std::string smpIdxExpr = std::string("mg_BindlessSmp") + vecIdx + "." + kComponents[slot % 4u];
            ss << "    KiteEvaluateParallaxOcclusionBindless(" << texIdxExpr << ", " << smpIdxExpr << ", false, false, "
               << p << "_minS, " << p << "_maxS, "
               << context.Inputs.at("heightScale") << ", " << context.Inputs.at("referencePlane") << ", "
               << p << "_uv0, " << p << "_dx, " << p << "_dy, "
               << "g_KiteGraphViewDir, g_KiteGraphWorldNormal, g_KiteGraphWorldTangent, "
               << "g_KiteGraphSunDir, " << selfShadowExpr << ", "
               << p << "_outUV, " << p << "_outDepth, " << p << "_outShadow);\n";
        } else {
            ss << "    float2 " << p << "_baseUV, " << p << "_pDir;\n"
               << "    uint   " << p << "_steps;\n"
               << "    float  " << p << "_fade;\n"
               << "    float3 " << p << "_t, " << p << "_b, " << p << "_gn;\n"
               << "    if (KiteSetupParallaxRay(" << p << "_uv0, " << context.Inputs.at("heightScale") << ", "
               << context.Inputs.at("referencePlane") << ", " << p << "_minS, " << p << "_maxS, "
               << "g_KiteGraphViewDir, g_KiteGraphWorldNormal, g_KiteGraphWorldTangent, "
               << p << "_baseUV, " << p << "_pDir, " << p << "_steps, " << p << "_fade, "
               << p << "_t, " << p << "_b, " << p << "_gn)) {\n"
               << "        float  " << p << "_layerD = 1.0 / float(" << p << "_steps);\n"
               << "        float2 " << p << "_deltaUV = " << p << "_pDir * " << p << "_layerD;\n"
               << "        float2 " << p << "_curUV = " << p << "_baseUV;\n"
               << "        float  " << p << "_curRayD = 0.0;\n"
               << "        float  " << p << "_curMapD = 1.0 - saturate(" << texExpr << ".SampleGrad(" << smpExpr << ", " << p << "_curUV, " << p << "_dx, " << p << "_dy).r);\n"
               << "        float  " << p << "_prevMapD = " << p << "_curMapD;\n"
               << "        [loop] for (uint " << p << "_i = 0u; " << p << "_i < " << p << "_steps; ++" << p << "_i) {\n"
               << "            if (" << p << "_curRayD >= " << p << "_curMapD) break;\n"
               << "            " << p << "_prevMapD = " << p << "_curMapD;\n"
               << "            " << p << "_curUV += " << p << "_deltaUV;\n"
               << "            " << p << "_curRayD += " << p << "_layerD;\n"
               << "            " << p << "_curMapD = 1.0 - saturate(" << texExpr << ".SampleGrad(" << smpExpr << ", " << p << "_curUV, " << p << "_dx, " << p << "_dy).r);\n"
               << "        }\n"
               << "        KiteFinalizeParallaxHit(" << p << "_curUV, " << p << "_deltaUV, " << p << "_curRayD, " << p << "_curMapD, " << p << "_prevMapD, " << p << "_layerD, " << p << "_outUV, " << p << "_outDepth);\n"
               << "        float2 " << p << "_lDeltaUV; float " << p << "_startH; float " << p << "_effS;\n"
               << "        if (KiteSetupParallaxShadowRay(" << p << "_outDepth, " << context.Inputs.at("heightScale") << ", " << selfShadowExpr << ", " << p << "_fade, g_KiteGraphSunDir, " << p << "_t, " << p << "_b, " << p << "_gn, " << p << "_lDeltaUV, " << p << "_startH, " << p << "_effS)) {\n"
               << "            float " << p << "_maxOcc = 0.0;\n"
               << "            [unroll] for (uint " << p << "_sk = 1u; " << p << "_sk <= 4u; ++" << p << "_sk) {\n"
               << "                float " << p << "_f = float(" << p << "_sk) * 0.25;\n"
               << "                float " << p << "_tapH = saturate(" << texExpr << ".SampleGrad(" << smpExpr << ", " << p << "_outUV + " << p << "_lDeltaUV * " << p << "_f, " << p << "_dx, " << p << "_dy).r);\n"
               << "                float " << p << "_rayH = lerp(" << p << "_startH, 1.0, " << p << "_f);\n"
               << "                " << p << "_maxOcc = max(" << p << "_maxOcc, saturate((" << p << "_tapH - " << p << "_rayH) * 3.5) * (1.0 - float(" << p << "_sk - 1u) * 0.15));\n"
               << "            }\n"
               << "            " << p << "_outShadow = lerp(1.0, 1.0 - " << p << "_maxOcc, " << p << "_effS);\n"
               << "        }\n"
               << "    }\n";
        }
        const std::string wpDx = context.UseBindlessCompute ? "g_KiteGraphWorldPosDX" : "ddx(g_KiteGraphWorldPos)";
        const std::string wpDy = context.UseBindlessCompute ? "g_KiteGraphWorldPosDY" : "ddy(g_KiteGraphWorldPos)";
        ss << "    float3 " << p << "_wdx = " << wpDx << ";\n"
           << "    float3 " << p << "_wdy = " << wpDy << ";\n"
           << "    float  " << p << "_wSpan = sqrt(max(dot(" << p << "_wdx, " << p << "_wdx), dot(" << p << "_wdy, " << p << "_wdy)));\n"
           << "    float  " << p << "_uSpan = sqrt(max(dot(" << p << "_dx, " << p << "_dx), dot(" << p << "_dy, " << p << "_dy)));\n"
           << "    float  " << p << "_wpu = (" << p << "_uSpan > 1e-5) ? clamp(" << p << "_wSpan / " << p << "_uSpan, 0.05, 50.0) : 1.0;\n"
           << "    float  " << p << "_outWorldDepthOffset = KiteComputePOMWorldDepthOffset(" << p << "_outDepth, "
           << context.Inputs.at("heightScale") << ", 1.0, dot(g_KiteGraphWorldNormal, g_KiteGraphViewDir), " << p << "_wpu);\n";
        output.Statements = ss.str();
        output.Outputs.clear();
        for (const auto& [outName, _] : context.Node.Outputs) {
            if (outName == "uv") {
                output.Outputs.emplace("uv", p + "_outUV");
            } else if (outName == "parallaxDepth") {
                output.Outputs.emplace("parallaxDepth", p + "_outDepth");
            } else if (outName == "shadowFactor") {
                output.Outputs.emplace("shadowFactor", p + "_outShadow");
            } else if (outName == "worldDepthOffset") {
                output.Outputs.emplace("worldDepthOffset", p + "_outWorldDepthOffset");
            }
        }
        return true;
    }
    bool Fresnel(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const auto worldNVar = context.Temporary + "_wsN";
        output.Statements =
            "    float3 " + worldNVar + " = KiteEvaluateWorldNormalFromTBN(g_KiteGraphWorldNormal, g_KiteGraphWorldTangent, " + context.Inputs.at("normal") + ");\n"
            "    float " + context.Temporary + " = pow(max(1.0 - saturate(dot(" + worldNVar + ", g_KiteGraphViewDir)), 1e-6), max(" + context.Inputs.at("power") + ", 0.0));\n";
        output.Outputs["result"] = context.Temporary;
        return true;
    }
    bool ParticleColor(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["rgba"] = "g_KiteParticleContext.Color";
        output.Outputs["rgb"] = "g_KiteParticleContext.Color.rgb";
        output.Outputs["a"] = "g_KiteParticleContext.Color.a";
        return true;
    }
    bool ParticleAge(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["age"] = "g_KiteParticleContext.Age";
        output.Outputs["normalized"] = "g_KiteParticleContext.Age.x";
        output.Outputs["seconds"] = "g_KiteParticleContext.Age.y";
        return true;
    }
    bool ParticleVelocity(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["velocity"] = "g_KiteParticleContext.Velocity";
        output.Outputs["xyz"] = "g_KiteParticleContext.Velocity.xyz";
        output.Outputs["speed"] = "g_KiteParticleContext.Velocity.w";
        return true;
    }
    bool ParticleRandom(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["random"] = "g_KiteParticleContext.Random";
        return true;
    }
    bool ParticleCustomData(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["data"] = "g_KiteParticleContext.CustomData";
        return true;
    }
    bool CollectionParameterNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        const std::string collectionPath = GetStringProp(context.Node, "collectionPath", "");
        const std::string paramName = GetStringProp(context.Node, "parameterName", "");
        const std::string paramKind = GetStringProp(context.Node, "parameterKind", "Scalar");
        const bool isVector = (paramKind == "Vector");

        uint32_t slotIdx = static_cast<uint32_t>(std::max(0, static_cast<int>(std::lround(GetFloatProp(context.Node, "slotIndex", 0.0f)))));
        uint32_t paramIdx = static_cast<uint32_t>(std::max(0, static_cast<int>(std::lround(GetFloatProp(context.Node, "parameterIndex", 0.0f)))));
        if (!collectionPath.empty() && !paramName.empty()) {
            uint32_t resolvedSlot = 0u;
            uint32_t resolvedParam = 0u;
            if (MaterialParameterCollectionRegistry::Get().ResolveParameter(
                    collectionPath, paramName, isVector, resolvedSlot, resolvedParam)) {
                slotIdx = resolvedSlot;
                paramIdx = resolvedParam;
            }
        }
        slotIdx = std::min<uint32_t>(slotIdx, kMaxMaterialCollectionSlots - 1u);
        paramIdx = std::min<uint32_t>(paramIdx, kMaxMaterialCollectionScalars - 1u);

        const std::string slotStr = std::to_string(slotIdx) + "u";
        const std::string paramStr = std::to_string(paramIdx) + "u";
        const std::string& p = context.Temporary;
        if (isVector) {
            const char* fn = context.UseBindlessCompute
                ? "KiteLoadMaterialCollectionVectorBindless"
                : "KiteSampleMaterialCollectionVector";
            output.Statements = "    float4 " + p + " = " + fn + "(" + slotStr + ", " + paramStr + ");\n";
            output.Outputs = {
                {"value", p + ".x"},
                {"rgb", p + ".rgb"},
                {"rgba", p}
            };
        } else {
            const char* fn = context.UseBindlessCompute
                ? "KiteLoadMaterialCollectionScalarBindless"
                : "KiteSampleMaterialCollectionScalar";
            output.Statements = "    float " + p + " = " + fn + "(" + slotStr + ", " + paramStr + ");\n";
            output.Outputs = {
                {"value", p},
                {"rgb", "float3(" + p + ", " + p + ", " + p + ")"},
                {"rgba", "float4(" + p + ", " + p + ", " + p + ", 1.0)"}
            };
        }
        return true;
    }
    bool FlipbookUV(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["uv0"] = "g_KiteParticleContext.FlipbookUV0";
        output.Outputs["uv1"] = "g_KiteParticleContext.FlipbookUV1";
        output.Outputs["blend"] = "g_KiteParticleContext.SubFrameBlend";
        return true;
    }
    bool SoftParticleFade(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["fade"] = "KiteEvaluateSoftParticleFade(" + context.Inputs.at("depthDistance") + ")";
        return true;
    }
    bool CameraDistanceFade(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["fade"] = "KiteEvaluateCameraDistanceFade(" +
            context.Inputs.at("nearStart") + ", " + context.Inputs.at("nearEnd") + ", " +
            context.Inputs.at("farStart") + ", " + context.Inputs.at("farEnd") + ")";
        return true;
    }
    bool TerrainSplatBlend(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic& error) {
        if (!context.NamedTextureSlots) {
            error = {"MG_HLSL_RESOURCE", "TerrainSplatBlend requires named Texture2DArray slots", {}, context.Node.ID, {}};
            return false;
        }
        auto findSlot = [&](const char* name, std::string& texSym, std::string& smpSym) -> bool {
            const auto it = context.NamedTextureSlots->find(name);
            if (it == context.NamedTextureSlots->end()) return false;
            texSym = it->second.first;
            smpSym = it->second.second;
            return true;
        };
        std::string tAlb, sAlb, tNrm, sNrm, tOrm, sOrm, tSp0, sSp0, tSp1, sSp1;
        if (!findSlot("AlbedoArray", tAlb, sAlb) ||
            !findSlot("NormalArray", tNrm, sNrm) ||
            !findSlot("ORMArray", tOrm, sOrm) ||
            !findSlot("SplatWeightArray0", tSp0, sSp0) ||
            !findSlot("SplatWeightArray1", tSp1, sSp1)) {
            error = {"MG_HLSL_RESOURCE", "TerrainSplatBlend missing required Texture2DArray slot", {}, context.Node.ID, {}};
            return false;
        }

        const std::string p = context.Temporary;
        const std::string& inUV = context.Inputs.at("uv");
        const std::string& inSlice = context.Inputs.at("chunkSlice");
        const std::string& inLayers = context.Inputs.at("layerCount");
        const std::string& inTile = context.Inputs.at("tilingScale");
        const std::string& inFarTile = context.Inputs.at("farTilingScale");
        const std::string& inFarStart = context.Inputs.at("farBlendStart");
        const std::string& inFarEnd = context.Inputs.at("farBlendEnd");
        const std::string& inHContrast = context.Inputs.at("heightContrast");
        const std::string& inTriThresh = context.Inputs.at("triplanarThreshold");

        auto hasDeclOutput = [&](std::string_view pinName) {
            for (const auto& o : context.Node.Outputs) {
                if (o.first == pinName) return true;
            }
            return false;
        };

        if (context.IsDisplacementStage) {
            std::ostringstream ssDisp;
            ssDisp << "    float " << p << "_slice = max(0.0, " << inSlice << ");\n"
                   << "    float " << p << "_lc = clamp(" << inLayers << ", 1.0, 8.0);\n"
                   << "    float4 " << p << "_sw0 = " << tSp0 << ".SampleLevel(" << sSp0 << ", float3(" << inUV << ", " << p << "_slice), 0.0);\n"
                   << "    float4 " << p << "_sw1 = " << tSp1 << ".SampleLevel(" << sSp1 << ", float3(" << inUV << ", " << p << "_slice), 0.0);\n"
                   << "    float " << p << "_w[8];\n"
                   << "    " << p << "_w[0] = " << p << "_sw0.x;\n"
                   << "    " << p << "_w[1] = " << p << "_sw0.y * step(1.5, " << p << "_lc);\n"
                   << "    " << p << "_w[2] = " << p << "_sw0.z * step(2.5, " << p << "_lc);\n"
                   << "    " << p << "_w[3] = " << p << "_sw0.w * step(3.5, " << p << "_lc);\n"
                   << "    " << p << "_w[4] = " << p << "_sw1.x * step(4.5, " << p << "_lc);\n"
                   << "    " << p << "_w[5] = " << p << "_sw1.y * step(5.5, " << p << "_lc);\n"
                   << "    " << p << "_w[6] = " << p << "_sw1.z * step(6.5, " << p << "_lc);\n"
                   << "    " << p << "_w[7] = " << p << "_sw1.w * step(7.5, " << p << "_lc);\n"
                   << "    float " << p << "_tScale = max(1e-4, " << inTile << ");\n"
                   << "    float2 " << p << "_uvNear = g_KiteGraphWorldPos.xz * " << p << "_tScale;\n"
                   << "    float " << p << "_hAccum = 0.0;\n"
                   << "    float " << p << "_wAccum = 0.0;\n"
                   << "    [unroll] for (uint " << p << "_di = 0u; " << p << "_di < 8u; ++" << p << "_di) {\n"
                   << "        float " << p << "_wi = " << p << "_w[" << p << "_di];\n"
                   << "        if (" << p << "_wi > 0.01) {\n"
                   << "            float " << p << "_rawA = " << tOrm << ".SampleLevel(" << sOrm << ", float3(" << p << "_uvNear, float(" << p << "_di)), 0.0).a;\n"
                   << "            float " << p << "_lh = (" << p << "_rawA < KITE_ORM_ALPHA_HEIGHT_SENTINEL) ? KiteDecodeORMAlphaHeight(" << p << "_rawA) : 0.5;\n"
                   << "            " << p << "_hAccum += " << p << "_lh * " << p << "_wi;\n"
                   << "            " << p << "_wAccum += " << p << "_wi;\n"
                   << "        }\n"
                   << "    }\n"
                   << "    float " << p << "_outHeight = (" << p << "_wAccum > 1e-5) ? (" << p << "_hAccum / " << p << "_wAccum) : 0.5;\n";
            output.Statements = ssDisp.str();
            auto pushOut = [&](const char* k, const std::string& expr) {
                if (hasDeclOutput(k)) output.Outputs[k] = expr;
            };
            pushOut("baseColor", "float3(0.5, 0.5, 0.5)");
            pushOut("normal", "float3(0.0, 0.0, 1.0)");
            pushOut("roughness", "0.5");
            pushOut("metallic", "0.0");
            pushOut("ao", "1.0");
            pushOut("height", p + "_outHeight");
            return true;
        }

        std::ostringstream ss;
        ss << "    float " << p << "_slice = max(0.0, " << inSlice << ");\n"
           << "    float " << p << "_lc = clamp(" << inLayers << ", 1.0, 8.0);\n"
           << "    float4 " << p << "_sw0 = " << tSp0 << ".Sample(" << sSp0 << ", float3(" << inUV << ", " << p << "_slice));\n"
           << "    float4 " << p << "_sw1 = (" << p << "_lc > 4.5) ? " << tSp1 << ".Sample(" << sSp1 << ", float3(" << inUV << ", " << p << "_slice)) : float4(0.0, 0.0, 0.0, 0.0);\n"
           << "    float " << p << "_w[8];\n"
           << "    " << p << "_w[0] = " << p << "_sw0.x;\n"
           << "    " << p << "_w[1] = " << p << "_sw0.y * step(1.5, " << p << "_lc);\n"
           << "    " << p << "_w[2] = " << p << "_sw0.z * step(2.5, " << p << "_lc);\n"
           << "    " << p << "_w[3] = " << p << "_sw0.w * step(3.5, " << p << "_lc);\n"
           << "    " << p << "_w[4] = " << p << "_sw1.x * step(4.5, " << p << "_lc);\n"
           << "    " << p << "_w[5] = " << p << "_sw1.y * step(5.5, " << p << "_lc);\n"
           << "    " << p << "_w[6] = " << p << "_sw1.z * step(6.5, " << p << "_lc);\n"
           << "    " << p << "_w[7] = " << p << "_sw1.w * step(7.5, " << p << "_lc);\n"
           << "    float " << p << "_tScale = max(1e-4, " << inTile << ");\n"
           << "    float2 " << p << "_wpXZ = g_KiteGraphWorldPos.xz;\n"
           << "    float2 " << p << "_uvNear = " << p << "_wpXZ * " << p << "_tScale;\n"
           << "    float " << p << "_camDist = length(g_KiteGraphWorldPos - u_CameraPosition.xyz);\n"
           << "    float " << p << "_farBlend = max(saturate((" << p << "_camDist - " << inFarStart << ") / max(1.0, (" << inFarEnd << ") - (" << inFarStart << "))), saturate((" << p << "_camDist - 18.0) / 72.0) * 0.45);\n"
           << "#ifdef KITE_NORMAL_PASS\n"
           << "    uint " << p << "_topIdx0 = 0u; uint " << p << "_topIdx1 = 0u;\n"
           << "    float " << p << "_topW0 = 0.0; float " << p << "_topW1 = 0.0;\n"
           << "    [unroll] for (uint " << p << "_nli = 0u; " << p << "_nli < 8u; ++" << p << "_nli) {\n"
           << "        float " << p << "_nwi = " << p << "_w[" << p << "_nli];\n"
           << "        if (" << p << "_nwi > " << p << "_topW0) {\n"
           << "            " << p << "_topW1 = " << p << "_topW0; " << p << "_topIdx1 = " << p << "_topIdx0;\n"
           << "            " << p << "_topW0 = " << p << "_nwi;   " << p << "_topIdx0 = " << p << "_nli;\n"
           << "        } else if (" << p << "_nwi > " << p << "_topW1) {\n"
           << "            " << p << "_topW1 = " << p << "_nwi;   " << p << "_topIdx1 = " << p << "_nli;\n"
           << "        }\n"
           << "    }\n"
           << "    float " << p << "_nwSum = " << p << "_topW0 + " << p << "_topW1;\n"
           << "    if (" << p << "_nwSum <= 1e-5) { " << p << "_topIdx0 = 0u; " << p << "_topW0 = 1.0; " << p << "_topW1 = 0.0; " << p << "_nwSum = 1.0; }\n"
           << "    float " << p << "_nInvSum = 1.0 / " << p << "_nwSum;\n"
           << "    " << p << "_topW0 *= " << p << "_nInvSum; " << p << "_topW1 *= " << p << "_nInvSum;\n"
           << "    float2 " << p << "_nrmXY = (" << tNrm << ".Sample(" << sNrm << ", float3(" << p << "_uvNear, float(" << p << "_topIdx0))).xy * 2.0 - 1.0) * " << p << "_topW0;\n"
           << "    if (" << p << "_topW1 > 0.05) {\n"
           << "        " << p << "_nrmXY += (" << tNrm << ".Sample(" << sNrm << ", float3(" << p << "_uvNear, float(" << p << "_topIdx1))).xy * 2.0 - 1.0) * " << p << "_topW1;\n"
           << "    }\n"
           << "    " << p << "_nrmXY *= lerp(1.0, 0.35, " << p << "_farBlend);\n"
           << "    float " << p << "_nnz = sqrt(saturate(1.0 - dot(" << p << "_nrmXY, " << p << "_nrmXY)));\n"
           << "    float3 " << p << "_outAlb = float3(0.5, 0.5, 0.5);\n"
           << "    float3 " << p << "_outNrm = normalize(float3(" << p << "_nrmXY, max(" << p << "_nnz, 1e-4)));\n"
           << "    float  " << p << "_outAO  = 1.0;\n"
           << "    float  " << p << "_outRgh = 0.5;\n"
           << "    float  " << p << "_outMet = 0.0;\n"
           << "    float  " << p << "_outHeight = 0.5;\n"
           << "#else\n"
           << "    uint " << p << "_topIdx[4] = { 0u, 0u, 0u, 0u };\n"
           << "    float " << p << "_topW[4] = { 0.0, 0.0, 0.0, 0.0 };\n"
           << "    [unroll] for (uint " << p << "_li = 0u; " << p << "_li < 8u; ++" << p << "_li) {\n"
           << "        float " << p << "_wi = " << p << "_w[" << p << "_li];\n"
           << "        if (" << p << "_wi > " << p << "_topW[0]) {\n"
           << "            " << p << "_topW[3] = " << p << "_topW[2]; " << p << "_topIdx[3] = " << p << "_topIdx[2];\n"
           << "            " << p << "_topW[2] = " << p << "_topW[1]; " << p << "_topIdx[2] = " << p << "_topIdx[1];\n"
           << "            " << p << "_topW[1] = " << p << "_topW[0]; " << p << "_topIdx[1] = " << p << "_topIdx[0];\n"
           << "            " << p << "_topW[0] = " << p << "_wi;     " << p << "_topIdx[0] = " << p << "_li;\n"
           << "        } else if (" << p << "_wi > " << p << "_topW[1]) {\n"
           << "            " << p << "_topW[3] = " << p << "_topW[2]; " << p << "_topIdx[3] = " << p << "_topIdx[2];\n"
           << "            " << p << "_topW[2] = " << p << "_topW[1]; " << p << "_topIdx[2] = " << p << "_topIdx[1];\n"
           << "            " << p << "_topW[1] = " << p << "_wi;     " << p << "_topIdx[1] = " << p << "_li;\n"
           << "        } else if (" << p << "_wi > " << p << "_topW[2]) {\n"
           << "            " << p << "_topW[3] = " << p << "_topW[2]; " << p << "_topIdx[3] = " << p << "_topIdx[2];\n"
           << "            " << p << "_topW[2] = " << p << "_wi;     " << p << "_topIdx[2] = " << p << "_li;\n"
           << "        } else if (" << p << "_wi > " << p << "_topW[3]) {\n"
           << "            " << p << "_topW[3] = " << p << "_wi;     " << p << "_topIdx[3] = " << p << "_li;\n"
           << "        }\n"
           << "    }\n"
           << "    float " << p << "_wSum = " << p << "_topW[0] + " << p << "_topW[1] + " << p << "_topW[2] + " << p << "_topW[3];\n"
           << "    if (" << p << "_wSum <= 1e-5) {\n"
           << "        " << p << "_topIdx[0] = 0u;\n"
           << "        " << p << "_topW[0] = 1.0;\n"
           << "        " << p << "_wSum = 1.0;\n"
           << "    }\n"
           << "    float " << p << "_invSum = 1.0 / " << p << "_wSum;\n"
           << "    " << p << "_topW[0] *= " << p << "_invSum;\n"
           << "    " << p << "_topW[1] *= " << p << "_invSum;\n"
           << "    " << p << "_topW[2] *= " << p << "_invSum;\n"
           << "    " << p << "_topW[3] *= " << p << "_invSum;\n"
           << "    float " << p << "_fScale = max(1e-4, " << inFarTile << ");\n"
           << "    float2 " << p << "_uvTriX = g_KiteGraphWorldPos.zy * " << p << "_tScale;\n"
           << "    float2 " << p << "_uvTriZ = g_KiteGraphWorldPos.xy * " << p << "_tScale;\n"
           << "    float2 " << p << "_uvFar = " << p << "_wpXZ * " << p << "_fScale;\n"
           << "    float2 " << p << "_uvNearDx = ddx(" << p << "_uvNear); float2 " << p << "_uvNearDy = ddy(" << p << "_uvNear);\n"
           << "    float2 " << p << "_uvTriXDx = ddx(" << p << "_uvTriX); float2 " << p << "_uvTriXDy = ddy(" << p << "_uvTriX);\n"
           << "    float2 " << p << "_uvTriZDx = ddx(" << p << "_uvTriZ); float2 " << p << "_uvTriZDy = ddy(" << p << "_uvTriZ);\n"
           << "    float2 " << p << "_uvFarDx = ddx(" << p << "_uvFar); float2 " << p << "_uvFarDy = ddy(" << p << "_uvFar);\n"
           << "    float2 " << p << "_st = " << p << "_uvNear * 0.65;\n"
           << "    float2 " << p << "_skew = float2(" << p << "_st.x * 1.15470054, " << p << "_st.y - " << p << "_st.x * 0.57735027);\n"
           << "    float2 " << p << "_baseCell = floor(" << p << "_skew);\n"
           << "    float2 " << p << "_bar = frac(" << p << "_skew);\n"
           << "    float2 " << p << "_sv[3];\n"
           << "    " << p << "_sv[0] = " << p << "_baseCell;\n"
           << "    " << p << "_sv[1] = " << p << "_baseCell + ((" << p << "_bar.x > " << p << "_bar.y) ? float2(1.0, 0.0) : float2(0.0, 1.0));\n"
           << "    " << p << "_sv[2] = " << p << "_baseCell + float2(1.0, 1.0);\n"
           << "    float " << p << "_sbw[3];\n"
           << "    if (" << p << "_bar.x > " << p << "_bar.y) {\n"
           << "        " << p << "_sbw[0] = 1.0 - " << p << "_bar.x;\n"
           << "        " << p << "_sbw[1] = " << p << "_bar.x - " << p << "_bar.y;\n"
           << "        " << p << "_sbw[2] = " << p << "_bar.y;\n"
           << "    } else {\n"
           << "        " << p << "_sbw[0] = 1.0 - " << p << "_bar.y;\n"
           << "        " << p << "_sbw[1] = " << p << "_bar.y - " << p << "_bar.x;\n"
           << "        " << p << "_sbw[2] = " << p << "_bar.x;\n"
           << "    }\n"
           << "    float " << p << "_sbwTrim[3];\n"
           << "    " << p << "_sbwTrim[0] = max(" << p << "_sbw[0] - 0.20, 0.0);\n"
           << "    " << p << "_sbwTrim[1] = max(" << p << "_sbw[1] - 0.20, 0.0);\n"
           << "    " << p << "_sbwTrim[2] = max(" << p << "_sbw[2] - 0.20, 0.0);\n"
           << "    uint " << p << "_domTap = (" << p << "_sbw[1] > " << p << "_sbw[0])\n"
           << "        ? ((" << p << "_sbw[2] > " << p << "_sbw[1]) ? 2u : 1u)\n"
           << "        : ((" << p << "_sbw[2] > " << p << "_sbw[0]) ? 2u : 0u);\n"
           << "    float " << p << "_hexFade = saturate((" << p << "_farBlend - 0.65) / 0.30);\n"
           << "    float " << p << "_mipMul = lerp(1.0, clamp(" << p << "_tScale / " << p << "_fScale, 1.0, 5.0), " << p << "_farBlend * 0.45);\n"
           << "    float3 " << p << "_geomN = KiteSafeNormal(g_KiteGraphWorldNormal, float3(0.0, 1.0, 0.0));\n"
           << "    float2 " << p << "_pomDeltaUV = float2(0.0, 0.0);\n"
           << "    float  " << p << "_pomFade = 0.0;\n"
           << "    float  " << p << "_grazingNormMul = 1.0;\n"
           << "    KiteComputeTerrainLayerPOMSetup(g_KiteGraphWorldPos, g_KiteGraphCameraPos, " << p << "_geomN, " << p << "_tScale, " << p << "_pomDeltaUV, " << p << "_pomFade, " << p << "_grazingNormMul);\n"
           << "    float " << p << "_pomProjPx = (" << p << "_pomFade > 0.01 && dot(" << p << "_pomDeltaUV, " << p << "_pomDeltaUV) > 1e-8)\n"
           << "        ? KiteComputeProjectedParallaxPixels(" << p << "_pomDeltaUV, " << p << "_uvNearDx, " << p << "_uvNearDy) : 0.0;\n"
           << "    float " << p << "_pomProjFade = smoothstep(0.35, 1.0, " << p << "_pomProjPx);\n"
           << "    " << p << "_pomDeltaUV *= " << p << "_pomProjFade;\n"
           << "    " << p << "_pomFade *= " << p << "_pomProjFade;\n"
           << "    uint " << p << "_pomSteps = clamp(uint(ceil(" << p << "_pomProjPx * 1.25)), 2u, 6u);\n"
           << "    float " << p << "_pomInvSteps = 1.0 / float(" << p << "_pomSteps);\n"
           << "    float2 " << p << "_stUV[3]; float2 " << p << "_stDx[3]; float2 " << p << "_stDy[3];\n"
           << "    float  " << p << "_stCos[3]; float " << p << "_stSin[3];\n"
           << "    [unroll] for (uint " << p << "_ti = 0u; " << p << "_ti < 3u; ++" << p << "_ti) {\n"
           << "        uint " << p << "_hx = asuint(int(" << p << "_sv[" << p << "_ti].x));\n"
           << "        uint " << p << "_hy = asuint(int(" << p << "_sv[" << p << "_ti].y));\n"
           << "        uint " << p << "_hh = (" << p << "_hx * 0x27d4eb2du) ^ (" << p << "_hy * 0x165667b1u);\n"
           << "        " << p << "_hh ^= " << p << "_hh >> 15; " << p << "_hh *= 0x85ebca6bu;\n"
           << "        " << p << "_hh ^= " << p << "_hh >> 13; " << p << "_hh *= 0xc2b2ae35u;\n"
           << "        " << p << "_hh ^= " << p << "_hh >> 16;\n"
           << "        float2 " << p << "_off = float2(float(" << p << "_hh & 0x3FFu), float((" << p << "_hh >> 10) & 0x3FFu)) * (1.0 / 1024.0);\n"
           << "        float " << p << "_ang = (float((" << p << "_hh >> 20) & 0x3FFu) * (1.0 / 1024.0) - 0.5) * 6.2831853;\n"
           << "        float " << p << "_cs = cos(" << p << "_ang); float " << p << "_sn = sin(" << p << "_ang);\n"
           << "        " << p << "_stCos[" << p << "_ti] = " << p << "_cs;\n"
           << "        " << p << "_stSin[" << p << "_ti] = " << p << "_sn;\n"
           << "        " << p << "_stUV[" << p << "_ti] = float2(" << p << "_uvNear.x * " << p << "_cs - " << p << "_uvNear.y * " << p << "_sn, " << p << "_uvNear.x * " << p << "_sn + " << p << "_uvNear.y * " << p << "_cs) + " << p << "_off;\n"
           << "        " << p << "_stDx[" << p << "_ti] = float2(" << p << "_uvNearDx.x * " << p << "_cs - " << p << "_uvNearDx.y * " << p << "_sn, " << p << "_uvNearDx.x * " << p << "_sn + " << p << "_uvNearDx.y * " << p << "_cs) * " << p << "_mipMul;\n"
           << "        " << p << "_stDy[" << p << "_ti] = float2(" << p << "_uvNearDy.x * " << p << "_cs - " << p << "_uvNearDy.y * " << p << "_sn, " << p << "_uvNearDy.x * " << p << "_sn + " << p << "_uvNearDy.y * " << p << "_cs) * " << p << "_mipMul;\n"
           << "    }\n"
           << "    float2 " << p << "_mc = " << p << "_wpXZ * (" << p << "_tScale * 0.08);\n"
           << "    float2 " << p << "_mi = floor(" << p << "_mc); float2 " << p << "_mf = frac(" << p << "_mc);\n"
           << "    float2 " << p << "_mu = " << p << "_mf * " << p << "_mf * (3.0 - 2.0 * " << p << "_mf);\n"
           << "    float " << p << "_mh[4];\n"
           << "    [unroll] for (uint " << p << "_qi = 0u; " << p << "_qi < 4u; ++" << p << "_qi) {\n"
           << "        uint " << p << "_qx = asuint(int(" << p << "_mi.x) + int(" << p << "_qi & 1u));\n"
           << "        uint " << p << "_qy = asuint(int(" << p << "_mi.y) + int(" << p << "_qi >> 1u));\n"
           << "        uint " << p << "_qh = (" << p << "_qx * 0x45d9f3bu) ^ (" << p << "_qy * 0x119de1f3u);\n"
           << "        " << p << "_qh ^= " << p << "_qh >> 16; " << p << "_qh *= 0x45d9f3bu; " << p << "_qh ^= " << p << "_qh >> 16;\n"
           << "        " << p << "_mh[" << p << "_qi] = float(" << p << "_qh & 0xFFFFu) * (1.0 / 65536.0);\n"
           << "    }\n"
           << "    float " << p << "_mn = lerp(lerp(" << p << "_mh[0], " << p << "_mh[1], " << p << "_mu.x), lerp(" << p << "_mh[2], " << p << "_mh[3], " << p << "_mu.x), " << p << "_mu.y);\n"
           << "    float3 " << p << "_macroTint = lerp(float3(0.88, 0.87, 0.84), float3(1.12, 1.11, 1.06), " << p << "_mn);\n"
           << "    float " << p << "_macroRoughMul = lerp(0.93, 1.07, " << p << "_mn);\n"
           << "    float3 " << p << "_absN = abs(" << p << "_geomN);\n"
           << "    bool " << p << "_useTri = ((1.0 - " << p << "_absN.y) > " << inTriThresh << ");\n"
           << "    float3 " << p << "_triW = pow(max(" << p << "_absN, float3(1e-4, 1e-4, 1e-4)), 4.0);\n"
           << "    " << p << "_triW /= max(1e-5, " << p << "_triW.x + " << p << "_triW.y + " << p << "_triW.z);\n"
           << "    float " << p << "_domCos = " << p << "_stCos[" << p << "_domTap];\n"
           << "    float " << p << "_domSin = " << p << "_stSin[" << p << "_domTap];\n"
           << "    float2 " << p << "_domPomStep = float2(" << p << "_pomDeltaUV.x * " << p << "_domCos - " << p << "_pomDeltaUV.y * " << p << "_domSin, " << p << "_pomDeltaUV.x * " << p << "_domSin + " << p << "_pomDeltaUV.y * " << p << "_domCos);\n"
           << "    float2 " << p << "_domPomStart = " << p << "_stUV[" << p << "_domTap] - " << p << "_domPomStep * 0.5;\n"
           << "    float3 " << p << "_outAlb = float3(0.0, 0.0, 0.0);\n"
           << "    float3 " << p << "_outNrm = float3(0.0, 0.0, 0.0);\n"
           << "    float  " << p << "_outAO  = 0.0;\n"
           << "    float  " << p << "_outRgh = 0.0;\n"
           << "    float  " << p << "_outMet = 0.0;\n"
           << "    float  " << p << "_outHeight = 0.0;\n"
           << "    float  " << p << "_bwSum = 0.0;\n"
           << "    float  " << p << "_hc = max(0.01, " << inHContrast << ");\n"
           << "    [loop] for (int " << p << "_k = 0; " << p << "_k < 4; ++" << p << "_k) {\n"
           << "        if (" << p << "_topW[" << p << "_k] <= 0.01) break;\n"
           << "        float " << p << "_layerF = float(" << p << "_topIdx[" << p << "_k]);\n"
           << "        float2 " << p << "_layerPomUV = float2(0.0, 0.0);\n"
           << "        float  " << p << "_layerPomHeight = 1.0;\n"
           << "        if (" << p << "_k < 2 && " << p << "_pomFade > 0.01 && " << p << "_topW[" << p << "_k] > 0.15 && " << p << "_hexFade < 0.999) {\n"
           << "            float " << p << "_pa0 = " << tOrm << ".SampleLevel(" << sOrm << ", float3(" << p << "_domPomStart, " << p << "_layerF), 0.0).a;\n"
           << "            float " << p << "_pa1 = " << tOrm << ".SampleLevel(" << sOrm << ", float3(" << p << "_domPomStart + " << p << "_domPomStep, " << p << "_layerF), 0.0).a;\n"
           << "            if (max(" << p << "_pa0, " << p << "_pa1) < KITE_ORM_ALPHA_HEIGHT_SENTINEL) {\n"
           << "                float " << p << "_prevH = KiteDecodeORMAlphaHeight(" << p << "_pa0);\n"
           << "                float " << p << "_prevT = 0.0;\n"
           << "                float " << p << "_curT = 0.0;\n"
           << "                float " << p << "_curRayH = 1.0;\n"
           << "                float " << p << "_curSurfH = " << p << "_prevH;\n"
           << "                if (" << p << "_prevH < 0.999) {\n"
           << "                    [loop] for (uint " << p << "_step = 1u; " << p << "_step <= " << p << "_pomSteps; ++" << p << "_step) {\n"
           << "                        " << p << "_curT = float(" << p << "_step) * " << p << "_pomInvSteps;\n"
           << "                        " << p << "_curRayH = 1.0 - " << p << "_curT;\n"
           << "                        float " << p << "_osA = " << tOrm << ".SampleLevel(" << sOrm << ", float3(" << p << "_domPomStart + " << p << "_domPomStep * " << p << "_curT, " << p << "_layerF), 0.0).a;\n"
           << "                        " << p << "_curSurfH = KiteDecodeORMAlphaHeight(" << p << "_osA);\n"
           << "                        if (" << p << "_curSurfH >= " << p << "_curRayH) break;\n"
           << "                        " << p << "_prevT = " << p << "_curT;\n"
           << "                        " << p << "_prevH = " << p << "_curSurfH;\n"
           << "                    }\n"
           << "                }\n"
           << "                float " << p << "_prevRayH = 1.0 - " << p << "_prevT;\n"
           << "                float " << p << "_afterDelta = " << p << "_curSurfH - " << p << "_curRayH;\n"
           << "                float " << p << "_beforeDelta = " << p << "_prevH - " << p << "_prevRayH;\n"
           << "                float " << p << "_denom = " << p << "_afterDelta - " << p << "_beforeDelta;\n"
           << "                float " << p << "_frac = (abs(" << p << "_denom) > 1e-5) ? saturate(" << p << "_afterDelta / " << p << "_denom) : 0.5;\n"
           << "                float " << p << "_hitT = lerp(" << p << "_curT, " << p << "_prevT, " << p << "_frac);\n"
           << "                " << p << "_layerPomUV = " << p << "_pomDeltaUV * (" << p << "_hitT - 0.5);\n"
           << "                " << p << "_layerPomHeight = saturate(1.0 - " << p << "_hitT);\n"
           << "            }\n"
           << "        }\n"
           << "        float3 " << p << "_aSample = float3(0.0, 0.0, 0.0);\n"
           << "        float2 " << p << "_nSampleXY = float2(0.0, 0.0);\n"
           << "        float4 " << p << "_oSample = float4(1.0, 0.5, 0.0, 0.5);\n"
           << "        if (" << p << "_hexFade < 0.999) {\n"
           << "            float3 " << p << "_hexA = float3(0.0, 0.0, 0.0);\n"
           << "            float2 " << p << "_hexN = float2(0.0, 0.0);\n"
           << "            float4 " << p << "_hexO = float4(0.0, 0.0, 0.0, 0.0);\n"
           << "            float  " << p << "_hexW = 0.0;\n"
           << "            [unroll] for (uint " << p << "_si = 0u; " << p << "_si < 3u; ++" << p << "_si) {\n"
           << "                if (" << p << "_sbwTrim[" << p << "_si] > 0.0) {\n"
           << "                    float " << p << "_c = " << p << "_stCos[" << p << "_si]; float " << p << "_s = " << p << "_stSin[" << p << "_si];\n"
           << "                    float2 " << p << "_uvSample = " << p << "_stUV[" << p << "_si] + float2(" << p << "_layerPomUV.x * " << p << "_c - " << p << "_layerPomUV.y * " << p << "_s, " << p << "_layerPomUV.x * " << p << "_s + " << p << "_layerPomUV.y * " << p << "_c);\n"
           << "                    float3 " << p << "_aT = " << tAlb << ".SampleGrad(" << sAlb << ", float3(" << p << "_uvSample, " << p << "_layerF), " << p << "_stDx[" << p << "_si], " << p << "_stDy[" << p << "_si]).rgb;\n"
           << "                    float2 " << p << "_nr = " << tNrm << ".SampleGrad(" << sNrm << ", float3(" << p << "_uvSample, " << p << "_layerF), " << p << "_stDx[" << p << "_si], " << p << "_stDy[" << p << "_si]).xy * 2.0 - 1.0;\n"
           << "                    float2 " << p << "_nT = float2(" << p << "_nr.x * " << p << "_c + " << p << "_nr.y * " << p << "_s, -" << p << "_nr.x * " << p << "_s + " << p << "_nr.y * " << p << "_c);\n"
           << "                    float4 " << p << "_oT = " << tOrm << ".SampleGrad(" << sOrm << ", float3(" << p << "_uvSample, " << p << "_layerF), " << p << "_stDx[" << p << "_si], " << p << "_stDy[" << p << "_si]);\n"
           << "                    float  " << p << "_tw = " << p << "_sbwTrim[" << p << "_si] * " << p << "_sbwTrim[" << p << "_si] * max(0.25, 1.0 + (" << p << "_oT.r - 0.5) * 0.35);\n"
           << "                    " << p << "_hexA += " << p << "_aT * " << p << "_tw;\n"
           << "                    " << p << "_hexN += " << p << "_nT * " << p << "_tw;\n"
           << "                    " << p << "_hexO += " << p << "_oT * " << p << "_tw;\n"
           << "                    " << p << "_hexW += " << p << "_tw;\n"
           << "                }\n"
           << "            }\n"
           << "            float " << p << "_hexInv = 1.0 / max(1e-5, " << p << "_hexW);\n"
           << "            " << p << "_aSample = " << p << "_hexA * " << p << "_hexInv;\n"
           << "            " << p << "_nSampleXY = " << p << "_hexN * " << p << "_hexInv;\n"
           << "            " << p << "_oSample = " << p << "_hexO * " << p << "_hexInv;\n"
           << "        }\n"
           << "        if (" << p << "_hexFade > 0.001) {\n"
           << "            float3 " << p << "_farA = " << tAlb << ".SampleGrad(" << sAlb << ", float3(" << p << "_uvFar, " << p << "_layerF), " << p << "_uvFarDx, " << p << "_uvFarDy).rgb;\n"
           << "            float2 " << p << "_farN = " << tNrm << ".SampleGrad(" << sNrm << ", float3(" << p << "_uvFar, " << p << "_layerF), " << p << "_uvFarDx, " << p << "_uvFarDy).xy * 2.0 - 1.0;\n"
           << "            float4 " << p << "_farO = " << tOrm << ".SampleGrad(" << sOrm << ", float3(" << p << "_uvFar, " << p << "_layerF), " << p << "_uvFarDx, " << p << "_uvFarDy);\n"
           << "            if (" << p << "_hexFade >= 0.999) {\n"
           << "                " << p << "_aSample = " << p << "_farA;\n"
           << "                " << p << "_nSampleXY = " << p << "_farN;\n"
           << "                " << p << "_oSample = " << p << "_farO;\n"
           << "            } else {\n"
           << "                " << p << "_aSample = lerp(" << p << "_aSample, " << p << "_farA, " << p << "_hexFade);\n"
           << "                " << p << "_nSampleXY = lerp(" << p << "_nSampleXY, " << p << "_farN, " << p << "_hexFade);\n"
           << "                " << p << "_oSample = lerp(" << p << "_oSample, " << p << "_farO, " << p << "_hexFade);\n"
           << "            }\n"
           << "        }\n"
           << "        " << p << "_nSampleXY *= (" << p << "_grazingNormMul * lerp(1.0, 0.35, " << p << "_farBlend));\n"
           << "        if (" << p << "_useTri) {\n"
           << "            float3 " << p << "_ax = " << tAlb << ".SampleGrad(" << sAlb << ", float3(" << p << "_uvTriX, " << p << "_layerF), " << p << "_uvTriXDx, " << p << "_uvTriXDy).rgb;\n"
           << "            float3 " << p << "_az = " << tAlb << ".SampleGrad(" << sAlb << ", float3(" << p << "_uvTriZ, " << p << "_layerF), " << p << "_uvTriZDx, " << p << "_uvTriZDy).rgb;\n"
           << "            " << p << "_aSample = " << p << "_ax * " << p << "_triW.x + " << p << "_aSample * " << p << "_triW.y + " << p << "_az * " << p << "_triW.z;\n"
           << "        }\n"
           << "        " << p << "_aSample *= " << p << "_macroTint;\n"
           << "        " << p << "_oSample.r = saturate(" << p << "_oSample.r * lerp(1.0, 0.72 + 0.34 * " << p << "_layerPomHeight, " << p << "_pomFade));\n"
           << "        " << p << "_oSample.g = clamp(" << p << "_oSample.g * " << p << "_macroRoughMul, 0.04, 1.0);\n"
           << "        float " << p << "_nz = sqrt(saturate(1.0 - dot(" << p << "_nSampleXY.xy, " << p << "_nSampleXY.xy)));\n"
           << "        float3 " << p << "_nSample = normalize(float3(" << p << "_nSampleXY.xy, max(" << p << "_nz, 1e-4)));\n"
           << "        float " << p << "_rawA = " << p << "_oSample.a;\n"
           << "        float " << p << "_lh = (" << p << "_rawA < KITE_ORM_ALPHA_HEIGHT_SENTINEL) ? KiteDecodeORMAlphaHeight(" << p << "_rawA) : 0.5;\n"
           << "        float " << p << "_bw = " << p << "_topW[" << p << "_k] * exp2(clamp((" << p << "_rawA - 0.5) * " << p << "_hc * 8.0, -8.0, 8.0));\n"
           << "        " << p << "_outAlb += " << p << "_aSample * " << p << "_bw;\n"
           << "        " << p << "_outNrm += " << p << "_nSample * " << p << "_bw;\n"
           << "        " << p << "_outAO  += " << p << "_oSample.r * " << p << "_bw;\n"
           << "        " << p << "_outRgh += " << p << "_oSample.g * " << p << "_bw;\n"
           << "        " << p << "_outMet += " << p << "_oSample.b * " << p << "_bw;\n"
           << "        " << p << "_outHeight += " << p << "_lh * " << p << "_bw;\n"
           << "        " << p << "_bwSum += " << p << "_bw;\n"
           << "    }\n"
           << "    float " << p << "_invBw = (" << p << "_bwSum > 1e-6) ? (1.0 / " << p << "_bwSum) : 1.0;\n"
           << "    " << p << "_outAlb *= " << p << "_invBw;\n"
           << "    " << p << "_outAO  *= " << p << "_invBw;\n"
           << "    " << p << "_outRgh *= " << p << "_invBw;\n"
           << "    " << p << "_outMet *= " << p << "_invBw;\n"
           << "    " << p << "_outHeight *= " << p << "_invBw;\n"
           << "    " << p << "_outNrm = KiteSafeNormal(" << p << "_outNrm, float3(0.0, 0.0, 1.0));\n"
           << "#endif\n";

        output.Statements = ss.str();
        auto pushOut = [&](const char* k, const std::string& expr) {
            if (hasDeclOutput(k)) output.Outputs[k] = expr;
        };
        pushOut("baseColor", p + "_outAlb");
        pushOut("normal", p + "_outNrm");
        pushOut("roughness", p + "_outRgh");
        pushOut("metallic", p + "_outMet");
        pushOut("ao", p + "_outAO");
        pushOut("height", p + "_outHeight");
        return true;
    }

    bool WaterRibbonSurface(const MaterialHLSLNodeContext& context,
                            MaterialHLSLNodeEmission& output,
                            MaterialGraphDiagnostic&) {
        const std::string& p = context.Temporary;
        const std::string& inUV = context.Inputs.at("uv");
        const std::string& inFlowSpd = context.Inputs.at("flowSpeed");
        const std::string& inDepth = context.Inputs.at("depth");
        const std::string& inShallow = context.Inputs.at("shallowColor");
        const std::string& inDeep = context.Inputs.at("deepColor");
        const std::string& inAbsorb = context.Inputs.at("absorption");
        const std::string& inFoamThresh = context.Inputs.at("foamThreshold");
        const std::string& inRipple = context.Inputs.at("rippleStrength");
        std::ostringstream ss;
        ss << "    float3 " << p << "_wind = KiteSampleEngineWind(g_KiteGraphWorldPos, g_KiteGraphTime);\n"
           << "    float  " << p << "_windSpd = length(" << p << "_wind);\n"
           << "    float2 " << p << "_flowUV = (" << inUV << ") + float2(0.0, -(" << inFlowSpd << ") * g_KiteGraphTime);\n"
           << "    float  " << p << "_wAmp = clamp(" << inRipple << " * (1.0 + " << p << "_windSpd * 0.08), 0.0, 1.5);\n"
           << "    float2 " << p << "_pA = " << p << "_flowUV * float2(18.0, 26.0) + " << p << "_wind.xz * g_KiteGraphTime * 0.35;\n"
           << "    float2 " << p << "_pB = " << p << "_flowUV * float2(31.0, -19.0) + float2(0.0, -(" << inFlowSpd << ") * g_KiteGraphTime * 1.4);\n"
           << "    float  " << p << "_dHx = (cos(" << p << "_pA.x + " << p << "_pA.y * 0.6) * 0.6 + cos(" << p << "_pB.x - " << p << "_pB.y * 0.4) * 0.4) * " << p << "_wAmp * 0.28;\n"
           << "    float  " << p << "_dHy = (sin(" << p << "_pA.y * 0.8 - " << p << "_pA.x * 0.3) * 0.6 + sin(" << p << "_pB.y + " << p << "_pB.x * 0.5) * 0.4) * " << p << "_wAmp * 0.28;\n"
           << "    float3 " << p << "_outNrm = KiteSafeNormal(float3(-(" << p << "_dHx), -(" << p << "_dHy), 1.0), float3(0.0, 0.0, 1.0));\n"
           << "    float  " << p << "_bankT = sin(saturate((" << inUV << ").x) * 3.14159265);\n"
           << "    float  " << p << "_effDepth = max(0.02, (" << inDepth << ") * max(0.05, " << p << "_bankT));\n"
           << "    float  " << p << "_trans = exp(-(" << p << "_effDepth) * max(0.05, " << inAbsorb << "));\n"
           << "    float  " << p << "_crest = saturate((abs(" << p << "_dHx) + abs(" << p << "_dHy)) * 1.4 - 0.45);\n"
           << "    float  " << p << "_foam = saturate(max(1.0 - (" << p << "_effDepth) / max(0.05, " << inFoamThresh << "), " << p << "_crest));\n"
           << "    float3 " << p << "_waterCol = lerp(" << inDeep << ", " << inShallow << ", " << p << "_trans);\n"
           << "    float3 " << p << "_outAlb = lerp(" << p << "_waterCol, float3(0.92, 0.96, 0.99), " << p << "_foam);\n"
           << "    float  " << p << "_outRgh = lerp(0.06, 0.55, " << p << "_foam);\n"
           << "    float  " << p << "_outOpa = saturate(max(1.0 - exp(-(" << p << "_effDepth) * max(0.05, " << inAbsorb << ") * 1.6), " << p << "_foam * 0.9));\n";
        output.Statements = ss.str();
        output.Outputs = {
            {"baseColor", p + "_outAlb"},
            {"normal", p + "_outNrm"},
            {"roughness", p + "_outRgh"},
            {"opacity", p + "_outOpa"},
            {"foamMask", p + "_foam"}
        };
        return true;
    }

    bool FoliageWindBend(const MaterialHLSLNodeContext& context,
                         MaterialHLSLNodeEmission& output,
                         MaterialGraphDiagnostic&) {
        const std::string& p = context.Temporary;
        const std::string& inBaseCol = context.Inputs.at("baseColor");
        const std::string& inGroundTint = context.Inputs.at("groundColorTint");
        const std::string& inRootBlend = context.Inputs.at("rootTintBlend");
        const std::string& inWeights = context.Inputs.at("vertexWeights");
        const std::string& inWindStr = context.Inputs.at("windStrength");
        const std::string& inWindFreq = context.Inputs.at("windFrequency");
        const std::string& inGrassMode = context.Inputs.at("grassMode");
        const std::string& inBendDir = context.Inputs.at("grassBendDir");
        const std::string& inSubTint = context.Inputs.at("subsurfaceTint");
        const std::string& inBacklight = context.Inputs.at("backlightStrength");
        std::ostringstream ss;
        ss << "    float3 " << p << "_windVec = KiteSampleEngineWind(g_KiteGraphWorldPos, g_KiteGraphTime);\n"
           << "    float  " << p << "_windSpd = length(" << p << "_windVec);\n"
           << "    float3 " << p << "_windDir = (" << p << "_windSpd > 1e-5) ? (" << p << "_windVec / " << p << "_windSpd) : float3(1.0, 0.0, 0.0);\n"
           << "    float3 " << p << "_perpDir = float3(-" << p << "_windDir.z, 0.0, " << p << "_windDir.x);\n"
           << "    float3 " << p << "_w = saturate(" << inWeights << ");\n"
           << "    float  " << p << "_freq = max(0.1, " << inWindFreq << ");\n"
           << "    float  " << p << "_str = max(0.0, " << inWindStr << ");\n"
           << "    float  " << p << "_phase = dot(g_KiteGraphWorldPos, float3(0.37, 0.19, 0.53));\n"
           << "    float  " << p << "_trunkOsc = sin(g_KiteGraphTime * " << p << "_freq * 0.65 + " << p << "_phase * 0.25);\n"
           << "    float  " << p << "_branchOsc = sin(g_KiteGraphTime * " << p << "_freq * 1.45 + " << p << "_phase * 0.70 + g_KiteGraphWorldPos.y * 0.35);\n"
           << "    float  " << p << "_leafOscA = sin(g_KiteGraphTime * " << p << "_freq * 3.80 + " << p << "_phase * 2.10);\n"
           << "    float  " << p << "_leafOscB = cos(g_KiteGraphTime * " << p << "_freq * 4.70 + " << p << "_phase * 1.70);\n"
           << "    float3 " << p << "_treeWPO = " << p << "_windDir * (" << p << "_trunkOsc * " << p << "_w.x * (0.18 * " << p << "_windSpd + 0.05) * " << p << "_str)\n"
           << "        + " << p << "_windDir * (" << p << "_branchOsc * " << p << "_w.y * (0.12 * " << p << "_windSpd + 0.03) * " << p << "_str)\n"
           << "        + (" << p << "_perpDir * " << p << "_leafOscA + float3(0.0, " << p << "_leafOscB * 0.25, 0.0)) * (" << p << "_w.z * (0.06 * " << p << "_windSpd + 0.02) * " << p << "_str);\n"
           << "    float  " << p << "_grassOsc = sin(g_KiteGraphTime * " << p << "_freq * 2.20 + dot(g_KiteGraphWorldPos.xz, float2(0.85, 0.63)));\n"
           << "    float2 " << p << "_autoBendXZ = float2(0.0, 0.0);\n"
           << "#if defined(KITE_MATERIAL_GRAPH_BINDLESS_SPACE9) || defined(KITE_MATERIAL_GRAPH_BINDLESS_COMPUTE)\n"
           << "    if (g_GrassBendOriginAndInvCov.w > 0.5 && g_GrassBendBindlessMeta.x != 0xFFFFFFFFu) {\n"
           << "        " << p << "_autoBendXZ = KiteSampleGrassBendTexture(\n"
           << "            g_BindlessTextures2D[NonUniformResourceIndex(g_GrassBendBindlessMeta.x)],\n"
           << "            g_BindlessSamplers[NonUniformResourceIndex(g_GrassBendBindlessMeta.y)],\n"
           << "            g_KiteGraphWorldPos);\n"
           << "    }\n"
           << "#endif\n"
           << "    float3 " << p << "_combinedBend = (" << inBendDir << ") + float3(" << p << "_autoBendXZ.x, 0.0, " << p << "_autoBendXZ.y);\n"
           << "    float3 " << p << "_bendVec = " << p << "_combinedBend * " << p << "_w.z;\n"
           << "    float  " << p << "_bendAmt = saturate(length(" << p << "_combinedBend));\n"
           << "    float3 " << p << "_grassWPO = " << p << "_windDir * (" << p << "_grassOsc * " << p << "_w.z * (0.20 * " << p << "_windSpd + 0.04) * " << p << "_str)\n"
           << "        + float3(" << p << "_bendVec.x, -0.25 * saturate(length(" << p << "_bendVec)), " << p << "_bendVec.z);\n"
           << "    float3 " << p << "_outWPO = lerp(" << p << "_treeWPO, " << p << "_grassWPO, saturate(" << inGrassMode << "));\n"
           << "    float  " << p << "_rootMix = saturate((1.0 - " << p << "_w.z) * saturate(" << inRootBlend << "));\n"
           << "    float3 " << p << "_outAlb = lerp(" << inBaseCol << ", " << inGroundTint << ", " << p << "_rootMix);\n"
           << "    float3 " << p << "_outSub = " << inSubTint << " * " << p << "_outAlb * saturate(" << inBacklight << ");\n";
        output.Statements = ss.str();
        output.Outputs = {
            {"worldPositionOffset", p + "_outWPO"},
            {"baseColor", p + "_outAlb"},
            {"subsurfaceColor", p + "_outSub"},
            {"bendMask", p + "_bendAmt"}
        };
        return true;
    }
    bool CommentBoxNode(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission&, MaterialGraphDiagnostic&) {
        return true;
    }
    bool NamedRerouteDeclarationNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["out"] = context.Inputs.at("in");
        return true;
    }
    bool NamedRerouteUsageNode(const MaterialHLSLNodeContext& context, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["out"] = MaterialGraphInternal::FormatHLSLScalarBroadcast(
            context.Node.Outputs.empty() ? MaterialValueType::Float : context.Node.Outputs[0].second, 0.0f);
        return true;
    }
}

    const MaterialHLSLRegistry& MaterialHLSLRegistry::Builtins() {
        static const MaterialHLSLRegistry registry = [] {
            MaterialHLSLRegistry result;
            auto add = [&](MaterialHLSLNodeLowering lowering) {
                MaterialGraphDiagnostic error;
                if (!result.Register(std::move(lowering), &error)) throw std::logic_error(error.Message);
            };
            add({"InputUV", 1, 1, UV, {}, {}, {}});
            add({"InputTime", 1, 1, InputTime, {}, {}, {}});
            add({"InputWorldPosition", 1, 1, InputWorldPosition, {}, {}, {}});
            add({"SceneWind", 1, 1, SceneWind, {}, {}, {}});
            add({"ShorelineWetness", 1, 1, ShorelineWetnessNode, {}, {}, {}});
            add({"VertexColor", 1, 1, VertexColorNode, {}, {}, {}});
            add({"UV1", 1, 1, UV1Node, {}, {}, {}});
            add({"WorldNormal", 1, 1, WorldNormalNode, {}, {}, {}});
            add({"WorldTangent", 1, 1, WorldTangentNode, {}, {}, {}});
            add({"ViewDirection", 1, 1, ViewDirectionNode, {}, {}, {}});
            add({"CameraPosition", 1, 1, CameraPositionNode, {}, {}, {}});
            add({"ObjectPosition", 1, 1, ObjectPositionNode, {}, {}, {}});
            add({"ObjectBounds", 1, 1, ObjectBoundsNode, {}, {}, {}});
            add({"InstanceRandom", 1, 1, InstanceRandomNode, {}, {}, {}});
            add({"ScreenPosition", 1, 1, ScreenPositionNode, {}, {}, {}});
            add({"SceneDepth", 1, 1, SceneDepthNode, {}, {}, {}});
            add({"PixelDepth", 1, 1, PixelDepthNode, {}, {}, {}});
            add({"IsFrontFace", 1, 1, IsFrontFaceNode, {}, {}, {}});
            add({"ParameterRef", 1, 1, Parameter, {}, {}, {}});
            add({"Constant", 1, 1, Constant, {}, {}, {}});
            add({"CollectionParameter", 1, 1, CollectionParameterNode, {}, {}, {}});
            add({"Multiply", 1, 1, Multiply, {}, {}, {}});
            add({"Add", 1, 1, Add, {}, {}, {}});
            add({"Subtract", 1, 1, Subtract, {}, {}, {}});
            add({"Divide", 1, 1, Divide, {}, {}, {}});
            add({"Modulo", 1, 1, Modulo, {}, {}, {}});
            add({"Min", 1, 1, MinNode, {}, {}, {}});
            add({"Max", 1, 1, MaxNode, {}, {}, {}});
            add({"OneMinus", 1, 1, OneMinus, {}, {}, {}});
            add({"Abs", 1, 1, AbsNode, {}, {}, {}});
            add({"Sign", 1, 1, SignNode, {}, {}, {}});
            add({"Floor", 1, 1, FloorNode, {}, {}, {}});
            add({"Ceil", 1, 1, CeilNode, {}, {}, {}});
            add({"Round", 1, 1, RoundNode, {}, {}, {}});
            add({"Frac", 1, 1, FracNode, {}, {}, {}});
            add({"Saturate", 1, 1, SaturateNode, {}, {}, {}});
            add({"Clamp", 1, 1, Clamp, {}, {}, {}});
            add({"Power", 1, 1, Power, {}, {}, {}});
            add({"Lerp", 1, 1, Lerp, {}, {}, {}});
            add({"Step", 1, 1, StepNode, {}, {}, {}});
            add({"Smoothstep", 1, 1, SmoothstepNode, {}, {}, {}});
            add({"Remap", 1, 1, RemapNode, {}, {}, {}});
            add({"Sin", 1, 1, Sin, {}, {}, {}});
            add({"Cos", 1, 1, Cos, {}, {}, {}});
            add({"Sqrt", 1, 1, SqrtNode, {}, {}, {}});
            add({"Exp", 1, 1, ExpNode, {}, {}, {}});
            add({"Log", 1, 1, LogNode, {}, {}, {}});
            add({"Atan2", 1, 1, Atan2Node, {}, {}, {}});
            add({"Dot", 1, 1, DotNode, {}, {}, {}});
            add({"Cross", 1, 1, CrossNode, {}, {}, {}});
            add({"Normalize", 1, 1, NormalizeNode, {}, {}, {}});
            add({"Length", 1, 1, LengthNode, {}, {}, {}});
            add({"Distance", 1, 1, DistanceNode, {}, {}, {}});
            add({"Reflect", 1, 1, ReflectNode, {}, {}, {}});
            add({"Refract", 1, 1, RefractNode, {}, {}, {}});
            add({"TransformVector", 1, 1, TransformVectorNode, {}, {}, {}});
            add({"Branch", 1, 1, BranchNode, {}, {}, {}});
            add({"StaticSwitch", 1, 1, StaticSwitchNode, {}, {}, {}});
            add({"DitherTemporalAA", 1, 1, DitherTemporalAANode, {}, {}, {}});
            add({"FunctionInput", 1, 1, FunctionInputNode, {}, {}, {}});
            add({"FunctionOutput", 1, 1, FunctionOutputNode, {}, {}, {}});
            add({"MaterialFunctionCall", 1, 1, MaterialFunctionCallNode, {}, {}, {}});
            add({"MaterialLayerBlend", 1, 1, MaterialLayerBlendNode, {}, {}, {}});
            add({"Split", 1, 1, Split, {}, {}, {}});
            add({"Combine", 1, 1, Combine, {}, {}, {}});
            add({"Swizzle", 1, 1, SwizzleNode, {}, {}, {}});
            add({"TilingAndOffset", 1, 1, TilingAndOffset, {}, {}, {}});
            add({"RotateUV", 1, 1, RotateUVNode, {}, {}, {}});
            add({"Panner", 1, 1, PannerNode, {}, {}, {}});
            add({"SimplexNoise", 1, 1, SimplexNoiseNode, {}, {}, {}});
            add({"VoronoiNoise", 1, 1, VoronoiNoiseNode, {}, {}, {}});
            add({"FBM", 1, 1, FBMNode, {}, {}, {}});
            add({"SampleTexture2D", 2, 2, Texture, "texturePath", "colorSpace", "sampler", "fallback"});
            add({"SampleTexture2DLOD", 1, 1, TextureLOD, "texturePath", "colorSpace", "sampler", "fallback", false, {}, std::string("parameterName")});
            add({"TextureParameter2D", 1, 1, Texture, "texturePath", "colorSpace", "sampler", "fallback", false, {}, std::string("parameterName")});
            add({"TriplanarSample", 1, 1, TriplanarSampleNode, "texturePath", "colorSpace", "sampler", "fallback", false, {}, std::string("parameterName")});
            add({"ParallaxOcclusionMapping", 1, 1, ParallaxOcclusionMappingNode, "texturePath", "colorSpace", "sampler", "fallback", false, {}, std::string("parameterName")});
            add({"UnpackNormal", 1, 1, UnpackNormal, {}, {}, {}});
            add({"BlendNormal", 1, 1, BlendNormal, {}, {}, {}});
            add({"Fresnel", 1, 1, Fresnel, {}, {}, {}});
            add({"ParticleColor", 1, 1, ParticleColor, {}, {}, {}});
            add({"ParticleAge", 1, 1, ParticleAge, {}, {}, {}});
            add({"ParticleVelocity", 1, 1, ParticleVelocity, {}, {}, {}});
            add({"ParticleRandom", 1, 1, ParticleRandom, {}, {}, {}});
            add({"ParticleCustomData", 1, 1, ParticleCustomData, {}, {}, {}});
            add({"FlipbookUV", 1, 1, FlipbookUV, {}, {}, {}});
            add({"SoftParticleFade", 1, 1, SoftParticleFade, {}, {}, {}});
            add({"CameraDistanceFade", 1, 1, CameraDistanceFade, {}, {}, {}});
            add({"TerrainSplatBlend", 1, 1, TerrainSplatBlend, {}, {}, {}, {}, true, {
                {"AlbedoArray", "sRGB", "LinearRepeat", "White", true},
                {"NormalArray", "Linear", "LinearRepeat", "FlatNormal", true},
                {"ORMArray", "Linear", "LinearRepeat", "White", true},
                {"SplatWeightArray0", "Linear", "LinearClamp", "White", true},
                {"SplatWeightArray1", "Linear", "LinearClamp", "White", true}
            }});
            add({"TerrainVirtualSplatBlend", 1, 1, EmitTerrainVirtualSplatBlendHLSL, {}, {}, {}, {}, false, {
                {"SplatAtlas0", "Linear", "LinearClamp", "White", false},
                {"SplatAtlas1", "Linear", "LinearClamp", "White", false},
                {"SplatIndirection", "Linear", "PointClamp", "White", false},
                {"LayerAlbedoAtlas", "sRGB", "LinearRepeat", "White", false},
                {"LayerNormalAtlas", "Linear", "LinearRepeat", "FlatNormal", false},
                {"LayerORMAtlas", "Linear", "LinearRepeat", "White", false}
            }});
            add({"WaterRibbonSurface", 1, 1, WaterRibbonSurface, {}, {}, {}});
            add({"FoliageWindBend", 1, 1, FoliageWindBend, {}, {}, {}});
            add({"MakeMaterialAttributes", 1, 1, MakeMaterialAttributesNode, {}, {}, {}});
            add({"BreakMaterialAttributes", 1, 1, BreakMaterialAttributesNode, {}, {}, {}});
            add({"SetMaterialAttributes", 1, 1, SetMaterialAttributesNode, {}, {}, {}});
            add({"BlendMaterialAttributes", 1, 1, BlendMaterialAttributesNode, {}, {}, {}});
            add({"CommentBox", 1, 1, CommentBoxNode, {}, {}, {}});
            add({"NamedRerouteDeclaration", 1, 1, NamedRerouteDeclarationNode, {}, {}, {}});
            add({"NamedRerouteUsage", 1, 1, NamedRerouteUsageNode, {}, {}, {}});
            add({"PBRMasterOutput", 1, 1, Surface, {}, {}, {}});
            return result;
        }();
        return registry;
    }
}
