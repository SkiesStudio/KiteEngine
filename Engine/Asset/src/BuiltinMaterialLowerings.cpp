#include <Kite/MaterialGraphHLSL.hpp>
#include "MaterialGraphInternal.hpp"
#include <stdexcept>

namespace Kite {
namespace {
    bool UV(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["uv"] = "graphUV"; return true;
    }
    bool InputTime(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["time"] = "g_KiteGraphTime"; return true;
    }
    bool InputWorldPosition(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission& output, MaterialGraphDiagnostic&) {
        output.Outputs["position"] = "g_KiteGraphWorldPos"; return true;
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
            add({"ParameterRef", 1, 1, Parameter, {}, {}, {}});
            add({"Constant", 1, 1, Constant, {}, {}, {}});
            add({"Multiply", 1, 1, Multiply, {}, {}, {}});
            add({"Add", 1, 1, Add, {}, {}, {}});
            add({"Subtract", 1, 1, Subtract, {}, {}, {}});
            add({"OneMinus", 1, 1, OneMinus, {}, {}, {}});
            add({"Clamp", 1, 1, Clamp, {}, {}, {}});
            add({"Power", 1, 1, Power, {}, {}, {}});
            add({"Lerp", 1, 1, Lerp, {}, {}, {}});
            add({"Sin", 1, 1, Sin, {}, {}, {}});
            add({"Cos", 1, 1, Cos, {}, {}, {}});
            add({"Split", 1, 1, Split, {}, {}, {}});
            add({"Combine", 1, 1, Combine, {}, {}, {}});
            add({"TilingAndOffset", 1, 1, TilingAndOffset, {}, {}, {}});
            add({"SampleTexture2D", 2, 2, Texture, "texturePath", "colorSpace", "sampler", "fallback"});
            add({"SampleTexture2DLOD", 1, 1, TextureLOD, "texturePath", "colorSpace", "sampler", "fallback"});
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
            add({"PBRMasterOutput", 1, 1, Surface, {}, {}, {}});
            return result;
        }();
        return registry;
    }
}
