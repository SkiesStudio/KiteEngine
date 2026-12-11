#include <Kite/MaterialGraphHLSL.hpp>
#include "MaterialGraphInternal.hpp"
#include <sstream>

namespace Kite {

bool EmitTerrainVirtualSplatBlendHLSL(
    const MaterialHLSLNodeContext& context,
    MaterialHLSLNodeEmission& output,
    MaterialGraphDiagnostic& error) {
    if (!context.NamedTextureSlots) {
        error = {"MG_HLSL_RESOURCE", "TerrainVirtualSplatBlend requires named 2D texture slots", {}, context.Node.ID, {}};
        return false;
    }
    auto findSlot = [&](const char* name, std::string& texExpr, std::string& smpExpr) -> bool {
        const auto it = context.NamedTextureSlots->find(name);
        if (it == context.NamedTextureSlots->end()) return false;
        texExpr = it->second.first;
        smpExpr = it->second.second;
        return true;
    };

    std::string tSp0, sSp0, tSp1, sSp1, tInd, sInd;
    std::string tAlb, sAlb, tNrm, sNrm, tOrm, sOrm;
    if (!findSlot("SplatAtlas0", tSp0, sSp0) ||
        !findSlot("SplatAtlas1", tSp1, sSp1) ||
        !findSlot("SplatIndirection", tInd, sInd) ||
        !findSlot("LayerAlbedoAtlas", tAlb, sAlb) ||
        !findSlot("LayerNormalAtlas", tNrm, sNrm) ||
        !findSlot("LayerORMAtlas", tOrm, sOrm)) {
        error = {"MG_HLSL_RESOURCE", "TerrainVirtualSplatBlend missing required 2D atlas/indirection slot", {}, context.Node.ID, {}};
        return false;
    }

    const std::string& p = context.Temporary;
    const std::string& inUV = context.Inputs.at("uv");
    const std::string& inTileCoord = context.Inputs.at("tileCoord");
    const std::string& inIndirSize = context.Inputs.at("indirectionSize");
    const std::string& inAtlasParams = context.Inputs.at("atlasParams");
    const std::string& inLayers = context.Inputs.at("layerCount");
    const std::string& inTile0 = context.Inputs.at("layerTiling0");
    const std::string& inTile1 = context.Inputs.at("layerTiling1");
    const std::string& inRgh0 = context.Inputs.at("layerRoughness0");
    const std::string& inRgh1 = context.Inputs.at("layerRoughness1");
    const std::string& inMet0 = context.Inputs.at("layerMetallic0");
    const std::string& inMet1 = context.Inputs.at("layerMetallic1");
    const std::string& inFarTile = context.Inputs.at("farTilingScale");
    const std::string& inFarStart = context.Inputs.at("farBlendStart");
    const std::string& inFarEnd = context.Inputs.at("farBlendEnd");
    const std::string& inHContrast = context.Inputs.at("heightContrast");
    const std::string& inTriThresh = context.Inputs.at("triplanarThreshold");
    const std::string& inWorldOriginXZ = context.Inputs.at("worldOriginXZ");

    const char* wpDx = context.UseBindlessCompute ? "g_KiteGraphWorldPosDX" : "ddx(g_KiteGraphWorldPos)";
    const char* wpDy = context.UseBindlessCompute ? "g_KiteGraphWorldPosDY" : "ddy(g_KiteGraphWorldPos)";

    auto hasDeclOutput = [&](std::string_view pinName) {
        for (const auto& o : context.Node.Outputs) {
            if (o.first == pinName) return true;
        }
        return false;
    };

    std::ostringstream ss;
    // 1. O(1) Virtual Splat Indirection lookup (supports >= 4096 logical tiles).
    ss << "    float2 " << p << "_iSz = max(float2(1.0, 1.0), " << inIndirSize << ");\n"
       << "    int2 " << p << "_tc = int2(floor((" << inTileCoord << ") + 0.5));\n"
       << "    int2 " << p << "_iSzi = int2(" << p << "_iSz);\n"
       << "    int2 " << p << "_wrapTC = ((" << p << "_tc % " << p << "_iSzi) + " << p << "_iSzi) % " << p << "_iSzi;\n"
       << "    float2 " << p << "_indirUV = (float2(" << p << "_wrapTC) + 0.5) / " << p << "_iSz;\n"
       << "    float4 " << p << "_ind = " << tInd << ".SampleLevel(" << sInd << ", " << p << "_indirUV, 0.0);\n"
       << "    float " << p << "_slotValid = step(0.5, " << p << "_ind.b);\n"
       << "    float2 " << p << "_slotXY = floor(" << p << "_ind.rg * 255.0 + 0.5);\n"
       << "    float2 " << p << "_atlasSlots = max(float2(1.0, 1.0), (" << inAtlasParams << ").xy);\n"
       << "    float " << p << "_pageRes = max(4.0, (" << inAtlasParams << ").z);\n"
       << "    float2 " << p << "_halfTex = float2(0.5 / " << p << "_pageRes, 0.5 / " << p << "_pageRes);\n"
       << "    float2 " << p << "_spLocal = lerp(" << p << "_halfTex, float2(1.0, 1.0) - " << p << "_halfTex, saturate(" << inUV << "));\n"
       << "    float2 " << p << "_spUV = (" << p << "_slotXY + " << p << "_spLocal) / " << p << "_atlasSlots;\n"
       << "    float4 " << p << "_sw0 = lerp(float4(1.0, 0.0, 0.0, 0.0), " << tSp0 << ".SampleLevel(" << sSp0 << ", " << p << "_spUV, 0.0), " << p << "_slotValid);\n"
       << "    float4 " << p << "_sw1 = lerp(float4(0.0, 0.0, 0.0, 0.0), " << tSp1 << ".SampleLevel(" << sSp1 << ", " << p << "_spUV, 0.0), " << p << "_slotValid);\n"
       << "    float " << p << "_lc = clamp(" << inLayers << ", 1.0, 8.0);\n"
       << "    float " << p << "_w[8];\n"
       << "    " << p << "_w[0] = " << p << "_sw0.x;\n"
       << "    " << p << "_w[1] = " << p << "_sw0.y * step(1.5, " << p << "_lc);\n"
       << "    " << p << "_w[2] = " << p << "_sw0.z * step(2.5, " << p << "_lc);\n"
       << "    " << p << "_w[3] = " << p << "_sw0.w * step(3.5, " << p << "_lc);\n"
       << "    " << p << "_w[4] = " << p << "_sw1.x * step(4.5, " << p << "_lc);\n"
       << "    " << p << "_w[5] = " << p << "_sw1.y * step(5.5, " << p << "_lc);\n"
       << "    " << p << "_w[6] = " << p << "_sw1.z * step(6.5, " << p << "_lc);\n"
       << "    " << p << "_w[7] = " << p << "_sw1.w * step(7.5, " << p << "_lc);\n"
       << "    float " << p << "_ltile[8];\n"
       << "    " << p << "_ltile[0] = (" << inTile0 << ").x; " << p << "_ltile[1] = (" << inTile0 << ").y;\n"
       << "    " << p << "_ltile[2] = (" << inTile0 << ").z; " << p << "_ltile[3] = (" << inTile0 << ").w;\n"
       << "    " << p << "_ltile[4] = (" << inTile1 << ").x; " << p << "_ltile[5] = (" << inTile1 << ").y;\n"
       << "    " << p << "_ltile[6] = (" << inTile1 << ").z; " << p << "_ltile[7] = (" << inTile1 << ").w;\n"
       << "    float " << p << "_lrgh[8];\n"
       << "    " << p << "_lrgh[0] = (" << inRgh0 << ").x; " << p << "_lrgh[1] = (" << inRgh0 << ").y;\n"
       << "    " << p << "_lrgh[2] = (" << inRgh0 << ").z; " << p << "_lrgh[3] = (" << inRgh0 << ").w;\n"
       << "    " << p << "_lrgh[4] = (" << inRgh1 << ").x; " << p << "_lrgh[5] = (" << inRgh1 << ").y;\n"
       << "    " << p << "_lrgh[6] = (" << inRgh1 << ").z; " << p << "_lrgh[7] = (" << inRgh1 << ").w;\n"
       << "    float " << p << "_lmet[8];\n"
       << "    " << p << "_lmet[0] = (" << inMet0 << ").x; " << p << "_lmet[1] = (" << inMet0 << ").y;\n"
       << "    " << p << "_lmet[2] = (" << inMet0 << ").z; " << p << "_lmet[3] = (" << inMet0 << ").w;\n"
       << "    " << p << "_lmet[4] = (" << inMet1 << ").x; " << p << "_lmet[5] = (" << inMet1 << ").y;\n"
       << "    " << p << "_lmet[6] = (" << inMet1 << ").z; " << p << "_lmet[7] = (" << inMet1 << ").w;\n";

    // 2. Top-4 sparse active layer selection & normalization.
    ss << "    uint " << p << "_topIdx[4] = { 0u, 0u, 0u, 0u };\n"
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
       << "        " << p << "_topIdx[0] = 0u; " << p << "_topW[0] = 1.0; " << p << "_wSum = 1.0;\n"
       << "    }\n"
       << "    float " << p << "_invSum = 1.0 / " << p << "_wSum;\n"
       << "    " << p << "_topW[0] *= " << p << "_invSum; " << p << "_topW[1] *= " << p << "_invSum;\n"
       << "    " << p << "_topW[2] *= " << p << "_invSum; " << p << "_topW[3] *= " << p << "_invSum;\n";

    if (context.IsDisplacementStage) {
        ss << "    float2 " << p << "_cellScale = float2(0.25, 0.5);\n"
           << "    float3 " << p << "_wPos = g_KiteGraphWorldPos + float3((" << inWorldOriginXZ << ").x, 0.0, (" << inWorldOriginXZ << ").y);\n"
           << "    float " << p << "_hAccum = 0.0;\n"
           << "    float " << p << "_wAccum = 0.0;\n"
           << "    [unroll] for (int " << p << "_dk = 0; " << p << "_dk < 4; ++" << p << "_dk) {\n"
           << "        float " << p << "_dw = " << p << "_topW[" << p << "_dk];\n"
           << "        if (" << p << "_dw <= 0.001) continue;\n"
           << "        uint " << p << "_li2 = " << p << "_topIdx[" << p << "_dk];\n"
           << "        float2 " << p << "_cellOff = float2(float(" << p << "_li2 & 3u), float(" << p << "_li2 >> 2u));\n"
           << "        float " << p << "_ts = max(1e-4, " << p << "_ltile[" << p << "_li2]);\n"
           << "        float2 " << p << "_uNear = (" << p << "_cellOff + clamp(frac(" << p << "_wPos.xz * " << p << "_ts), 0.004, 0.996)) * " << p << "_cellScale;\n"
           << "        float " << p << "_rawA = " << tOrm << ".SampleLevel(" << sOrm << ", " << p << "_uNear, 0.0).a;\n"
           << "        float " << p << "_lh = (" << p << "_rawA < KITE_ORM_ALPHA_HEIGHT_SENTINEL) ? KiteDecodeORMAlphaHeight(" << p << "_rawA) : 0.5;\n"
           << "        " << p << "_hAccum += " << p << "_lh * " << p << "_dw;\n"
           << "        " << p << "_wAccum += " << p << "_dw;\n"
           << "    }\n"
           << "    float " << p << "_outHeight = (" << p << "_wAccum > 1e-5) ? (" << p << "_hAccum / " << p << "_wAccum) : 0.5;\n";
        output.Statements = ss.str();
        auto pushDispOut = [&](const char* k, const std::string& expr) {
            if (hasDeclOutput(k)) output.Outputs[k] = expr;
        };
        pushDispOut("baseColor", "float3(0.5, 0.5, 0.5)");
        pushDispOut("normal", "float3(0.0, 0.0, 1.0)");
        pushDispOut("roughness", "0.5");
        pushDispOut("metallic", "0.0");
        pushDispOut("ao", "1.0");
        pushDispOut("groundTint", "float3(0.5, 0.5, 0.5)");
        pushDispOut("height", p + "_outHeight");
        return true;
    }

    // 3. Shared World-space Position + Camera Distance Macro Blend + Slope Triplanar Weights.
    ss << "    float3 " << p << "_wPos = g_KiteGraphWorldPos + float3((" << inWorldOriginXZ << ").x, 0.0, (" << inWorldOriginXZ << ").y);\n"
       << "    float3 " << p << "_wpDx = " << wpDx << ";\n"
       << "    float3 " << p << "_wpDy = " << wpDy << ";\n"
       << "    float " << p << "_camDist = length(g_KiteGraphWorldPos - g_KiteGraphCameraPos);\n"
       << "    float " << p << "_farBlend = saturate((" << p << "_camDist - (" << inFarStart << ")) / max(1.0, (" << inFarEnd << ") - (" << inFarStart << ")));\n"
       << "    float3 " << p << "_absN = abs(KiteSafeNormal(g_KiteGraphWorldNormal, float3(0.0, 1.0, 0.0)));\n"
       << "    bool " << p << "_useTri = ((1.0 - " << p << "_absN.y) > (" << inTriThresh << "));\n"
       << "    float3 " << p << "_triW = pow(max(" << p << "_absN, float3(1e-4, 1e-4, 1e-4)), 4.0);\n"
       << "    " << p << "_triW /= max(1e-5, " << p << "_triW.x + " << p << "_triW.y + " << p << "_triW.z);\n"
       << "    float2 " << p << "_cellScale = float2(0.25, 0.5);\n";

    // 4. Evaluate each active layer in the 4x2 2D atlas with RNM Triplanar + far macro blend across Albedo, Normal & ORM.
    ss << "    float3 " << p << "_albL[4];\n"
       << "    float3 " << p << "_nrmL[4];\n"
       << "    float4 " << p << "_ormL[4];\n"
       << "    float " << p << "_maxH = -1e6;\n"
       << "    [unroll] for (int " << p << "_k = 0; " << p << "_k < 4; ++" << p << "_k) {\n"
       << "        " << p << "_albL[" << p << "_k] = float3(0.0, 0.0, 0.0);\n"
       << "        " << p << "_nrmL[" << p << "_k] = float3(0.0, 0.0, 1.0);\n"
       << "        " << p << "_ormL[" << p << "_k] = float4(1.0, 0.5, 0.0, 0.5);\n"
       << "        if (" << p << "_topW[" << p << "_k] <= 0.001) continue;\n"
       << "        uint " << p << "_li2 = " << p << "_topIdx[" << p << "_k];\n"
       << "        float2 " << p << "_cellOff = float2(float(" << p << "_li2 & 3u), float(" << p << "_li2 >> 2u));\n"
       << "        float " << p << "_ts = max(1e-4, " << p << "_ltile[" << p << "_li2]);\n"
       << "        float " << p << "_fs = max(1e-4, " << inFarTile << ");\n"
       << "        float2 " << p << "_uvOff = float2(0.0, 0.0);\n"
       << "        float2 " << p << "_pomDeltaUV = float2(0.0, 0.0);\n"
       << "        float " << p << "_pomFade = 0.0;\n"
       << "        float " << p << "_grazingNormMul = 1.0;\n"
       << "        KiteComputeTerrainLayerPOMSetup(g_KiteGraphWorldPos, g_KiteGraphCameraPos, g_KiteGraphWorldNormal, " << p << "_ts, " << p << "_pomDeltaUV, " << p << "_pomFade, " << p << "_grazingNormMul);\n"
       << "        float " << p << "_layerShadow = 1.0;\n"
       << "        if (" << p << "_pomFade > 0.01 && dot(" << p << "_pomDeltaUV, " << p << "_pomDeltaUV) > 1e-8) {\n"
       << "            float2 " << p << "_tap0 = (" << p << "_cellOff + clamp(frac((" << p << "_wPos.xz - " << p << "_pomDeltaUV * 0.5 / " << p << "_ts) * " << p << "_ts), 0.004, 0.996)) * " << p << "_cellScale;\n"
       << "            float2 " << p << "_tap1 = (" << p << "_cellOff + clamp(frac((" << p << "_wPos.xz + " << p << "_pomDeltaUV * 0.5 / " << p << "_ts) * " << p << "_ts), 0.004, 0.996)) * " << p << "_cellScale;\n"
       << "            float " << p << "_a0 = " << tOrm << ".SampleLevel(" << sOrm << ", " << p << "_tap0, 0.0).a;\n"
       << "            float " << p << "_a1 = " << tOrm << ".SampleLevel(" << sOrm << ", " << p << "_tap1, 0.0).a;\n"
       << "            if (0.5 * (" << p << "_a0 + " << p << "_a1) < KITE_ORM_ALPHA_HEIGHT_SENTINEL) {\n"
       << "                float " << p << "_prevH = KiteDecodeORMAlphaHeight(" << p << "_a0);\n"
       << "                float " << p << "_prevT = 0.0, " << p << "_curT = 0.0, " << p << "_curRayH = 1.0, " << p << "_curH = " << p << "_prevH;\n"
       << "                if (" << p << "_prevH < 0.999) {\n"
       << "                    [loop] for (uint " << p << "_ps = 1u; " << p << "_ps <= 8u; ++" << p << "_ps) {\n"
       << "                        " << p << "_curT = float(" << p << "_ps) * 0.125;\n"
       << "                        " << p << "_curRayH = 1.0 - " << p << "_curT;\n"
       << "                        float2 " << p << "_stUV = (" << p << "_cellOff + clamp(frac((" << p << "_wPos.xz + " << p << "_pomDeltaUV * (" << p << "_curT - 0.5) / " << p << "_ts) * " << p << "_ts), 0.004, 0.996)) * " << p << "_cellScale;\n"
       << "                        " << p << "_curH = KiteDecodeORMAlphaHeight(" << tOrm << ".SampleLevel(" << sOrm << ", " << p << "_stUV, 0.0).a);\n"
       << "                        if (" << p << "_curH >= " << p << "_curRayH) break;\n"
       << "                        " << p << "_prevT = " << p << "_curT; " << p << "_prevH = " << p << "_curH;\n"
       << "                    }\n"
       << "                }\n"
       << "                float " << p << "_afterD = " << p << "_curH - " << p << "_curRayH;\n"
       << "                float " << p << "_beforeD = " << p << "_prevH - (1.0 - " << p << "_prevT);\n"
       << "                float " << p << "_den = " << p << "_afterD - " << p << "_beforeD;\n"
       << "                float " << p << "_hitT = lerp(" << p << "_curT, " << p << "_prevT, (abs(" << p << "_den) > 1e-5) ? saturate(" << p << "_afterD / " << p << "_den) : 0.5);\n"
       << "                " << p << "_uvOff = " << p << "_pomDeltaUV * (" << p << "_hitT - 0.5) / " << p << "_ts;\n"
       << "                " << p << "_layerShadow = lerp(1.0, 0.72 + 0.34 * saturate(1.0 - " << p << "_hitT), " << p << "_pomFade);\n"
       << "            }\n"
       << "        }\n"
       << "        float2 " << p << "_uNear = (" << p << "_cellOff + clamp(frac((" << p << "_wPos.xz + " << p << "_uvOff) * " << p << "_ts), 0.004, 0.996)) * " << p << "_cellScale;\n"
       << "        float2 " << p << "_dxNear = clamp(" << p << "_wpDx.xz * " << p << "_ts, -0.05, 0.05) * " << p << "_cellScale;\n"
       << "        float2 " << p << "_dyNear = clamp(" << p << "_wpDy.xz * " << p << "_ts, -0.05, 0.05) * " << p << "_cellScale;\n"
       << "        float3 " << p << "_aS = " << tAlb << ".SampleGrad(" << sAlb << ", " << p << "_uNear, " << p << "_dxNear, " << p << "_dyNear).rgb;\n"
       << "        float3 " << p << "_nSxy = (" << tNrm << ".SampleGrad(" << sNrm << ", " << p << "_uNear, " << p << "_dxNear, " << p << "_dyNear).xyz * 2.0 - 1.0) * " << p << "_grazingNormMul;\n"
       << "        float3 " << p << "_nSY = normalize(float3(" << p << "_nSxy.xy, max(sqrt(saturate(1.0 - dot(" << p << "_nSxy.xy, " << p << "_nSxy.xy))), 1e-4)));\n"
       << "        float4 " << p << "_oS = " << tOrm << ".SampleGrad(" << sOrm << ", " << p << "_uNear, " << p << "_dxNear, " << p << "_dyNear);\n"
       << "        " << p << "_oS.r = saturate(" << p << "_oS.r * " << p << "_layerShadow);\n"
       << "        if (" << p << "_farBlend > 0.01) {\n"
       << "            float2 " << p << "_uFar = (" << p << "_cellOff + clamp(frac(" << p << "_wPos.xz * " << p << "_fs), 0.004, 0.996)) * " << p << "_cellScale;\n"
       << "            float2 " << p << "_dxFar = clamp(" << p << "_wpDx.xz * " << p << "_fs, -0.05, 0.05) * " << p << "_cellScale;\n"
       << "            float2 " << p << "_dyFar = clamp(" << p << "_wpDy.xz * " << p << "_fs, -0.05, 0.05) * " << p << "_cellScale;\n"
       << "            float3 " << p << "_aF = " << tAlb << ".SampleGrad(" << sAlb << ", " << p << "_uFar, " << p << "_dxFar, " << p << "_dyFar).rgb;\n"
       << "            float3 " << p << "_nFxy = " << tNrm << ".SampleGrad(" << sNrm << ", " << p << "_uFar, " << p << "_dxFar, " << p << "_dyFar).xyz * 2.0 - 1.0;\n"
       << "            float3 " << p << "_nFY = normalize(float3(" << p << "_nFxy.xy, max(sqrt(saturate(1.0 - dot(" << p << "_nFxy.xy, " << p << "_nFxy.xy))), 1e-4)));\n"
       << "            float4 " << p << "_oF = " << tOrm << ".SampleGrad(" << sOrm << ", " << p << "_uFar, " << p << "_dxFar, " << p << "_dyFar);\n"
       << "            " << p << "_aS = lerp(" << p << "_aS, " << p << "_aF, " << p << "_farBlend * 0.65);\n"
       << "            " << p << "_nSY = normalize(lerp(" << p << "_nSY, " << p << "_nFY, " << p << "_farBlend * 0.65));\n"
       << "            " << p << "_oS = lerp(" << p << "_oS, " << p << "_oF, " << p << "_farBlend * 0.65);\n"
       << "        }\n"
       << "        if (" << p << "_useTri) {\n"
       << "            float2 " << p << "_uX = (" << p << "_cellOff + clamp(frac(" << p << "_wPos.zy * " << p << "_ts), 0.004, 0.996)) * " << p << "_cellScale;\n"
       << "            float2 " << p << "_dxX = clamp(" << p << "_wpDx.zy * " << p << "_ts, -0.05, 0.05) * " << p << "_cellScale;\n"
       << "            float2 " << p << "_dyX = clamp(" << p << "_wpDy.zy * " << p << "_ts, -0.05, 0.05) * " << p << "_cellScale;\n"
       << "            float2 " << p << "_uZ = (" << p << "_cellOff + clamp(frac(" << p << "_wPos.xy * " << p << "_ts), 0.004, 0.996)) * " << p << "_cellScale;\n"
       << "            float2 " << p << "_dxZ = clamp(" << p << "_wpDx.xy * " << p << "_ts, -0.05, 0.05) * " << p << "_cellScale;\n"
       << "            float2 " << p << "_dyZ = clamp(" << p << "_wpDy.xy * " << p << "_ts, -0.05, 0.05) * " << p << "_cellScale;\n"
       << "            float3 " << p << "_ax = " << tAlb << ".SampleGrad(" << sAlb << ", " << p << "_uX, " << p << "_dxX, " << p << "_dyX).rgb;\n"
       << "            float3 " << p << "_az = " << tAlb << ".SampleGrad(" << sAlb << ", " << p << "_uZ, " << p << "_dxZ, " << p << "_dyZ).rgb;\n"
       << "            " << p << "_aS = " << p << "_ax * " << p << "_triW.x + " << p << "_aS * " << p << "_triW.y + " << p << "_az * " << p << "_triW.z;\n"
       << "            float3 " << p << "_nxRaw = " << tNrm << ".SampleGrad(" << sNrm << ", " << p << "_uX, " << p << "_dxX, " << p << "_dyX).xyz * 2.0 - 1.0;\n"
       << "            float3 " << p << "_nzRaw = " << tNrm << ".SampleGrad(" << sNrm << ", " << p << "_uZ, " << p << "_dxZ, " << p << "_dyZ).xyz * 2.0 - 1.0;\n"
       << "            float3 " << p << "_nxN = normalize(float3(" << p << "_nxRaw.xy, max(sqrt(saturate(1.0 - dot(" << p << "_nxRaw.xy, " << p << "_nxRaw.xy))), 1e-4)));\n"
       << "            float3 " << p << "_nzN = normalize(float3(" << p << "_nzRaw.xy, max(sqrt(saturate(1.0 - dot(" << p << "_nzRaw.xy, " << p << "_nzRaw.xy))), 1e-4)));\n"
       << "            float3 " << p << "_rnmT = " << p << "_nSY + float3(0.0, 0.0, 1.0);\n"
       << "            float3 " << p << "_rnmSide = normalize(lerp(" << p << "_nxN, " << p << "_nzN, " << p << "_triW.z / max(1e-4, " << p << "_triW.x + " << p << "_triW.z)));\n"
       << "            float3 " << p << "_rnmU = " << p << "_rnmSide * float3(-1.0, -1.0, 1.0);\n"
       << "            float3 " << p << "_rnmRes = normalize(" << p << "_rnmT * dot(" << p << "_rnmT, " << p << "_rnmU) - " << p << "_rnmU * " << p << "_rnmT.z);\n"
       << "            " << p << "_nSY = normalize(lerp(" << p << "_rnmRes, " << p << "_nSY, " << p << "_triW.y));\n"
       << "            float4 " << p << "_ox = " << tOrm << ".SampleGrad(" << sOrm << ", " << p << "_uX, " << p << "_dxX, " << p << "_dyX);\n"
       << "            float4 " << p << "_oz = " << tOrm << ".SampleGrad(" << sOrm << ", " << p << "_uZ, " << p << "_dxZ, " << p << "_dyZ);\n"
       << "            " << p << "_oS = " << p << "_ox * " << p << "_triW.x + " << p << "_oS * " << p << "_triW.y + " << p << "_oz * " << p << "_triW.z;\n"
       << "        }\n"
       << "        " << p << "_oS.g = saturate(" << p << "_oS.g * max(0.05, " << p << "_lrgh[" << p << "_li2]));\n"
       << "        " << p << "_oS.b = saturate(" << p << "_oS.b + " << p << "_lmet[" << p << "_li2]);\n"
       << "        " << p << "_albL[" << p << "_k] = " << p << "_aS;\n"
       << "        " << p << "_nrmL[" << p << "_k] = " << p << "_nSY;\n"
       << "        " << p << "_ormL[" << p << "_k] = " << p << "_oS;\n"
       << "        " << p << "_maxH = max(" << p << "_maxH, " << p << "_oS.a);\n"
       << "    }\n";

    // 5. Height-contrast final blend.
    ss << "    float " << p << "_hb[4];\n"
       << "    float " << p << "_hbSum = 0.0;\n"
       << "    float " << p << "_hc = max(0.01, " << inHContrast << ");\n"
       << "    [unroll] for (int " << p << "_j = 0; " << p << "_j < 4; ++" << p << "_j) {\n"
       << "        " << p << "_hb[" << p << "_j] = (" << p << "_topW[" << p << "_j] > 0.001) ? max(" << p << "_topW[" << p << "_j] + (" << p << "_ormL[" << p << "_j].a - " << p << "_maxH) * " << p << "_hc, 1e-4 * " << p << "_topW[" << p << "_j]) : 0.0;\n"
       << "        " << p << "_hbSum += " << p << "_hb[" << p << "_j];\n"
       << "    }\n"
       << "    float " << p << "_invHb = (" << p << "_hbSum > 1e-6) ? (1.0 / " << p << "_hbSum) : 1.0;\n"
       << "    float3 " << p << "_outAlb = float3(0.0, 0.0, 0.0);\n"
       << "    float3 " << p << "_outNrm = float3(0.0, 0.0, 0.0);\n"
       << "    float " << p << "_outAO  = 0.0;\n"
       << "    float " << p << "_outRgh = 0.0;\n"
       << "    float " << p << "_outMet = 0.0;\n"
       << "    float " << p << "_outHeight = 0.0;\n"
       << "    [unroll] for (int " << p << "_m = 0; " << p << "_m < 4; ++" << p << "_m) {\n"
       << "        float " << p << "_bw = " << p << "_hb[" << p << "_m] * " << p << "_invHb;\n"
       << "        float " << p << "_rawA = " << p << "_ormL[" << p << "_m].a;\n"
       << "        float " << p << "_lh = (" << p << "_rawA < KITE_ORM_ALPHA_HEIGHT_SENTINEL) ? KiteDecodeORMAlphaHeight(" << p << "_rawA) : 0.5;\n"
       << "        " << p << "_outAlb += " << p << "_albL[" << p << "_m] * " << p << "_bw;\n"
       << "        " << p << "_outNrm += " << p << "_nrmL[" << p << "_m] * " << p << "_bw;\n"
       << "        " << p << "_outAO  += " << p << "_ormL[" << p << "_m].r * " << p << "_bw;\n"
       << "        " << p << "_outRgh += " << p << "_ormL[" << p << "_m].g * " << p << "_bw;\n"
       << "        " << p << "_outMet += " << p << "_ormL[" << p << "_m].b * " << p << "_bw;\n"
       << "        " << p << "_outHeight += " << p << "_lh * " << p << "_bw;\n"
       << "    }\n"
       << "    " << p << "_outNrm = KiteSafeNormal(" << p << "_outNrm, float3(0.0, 0.0, 1.0));\n";

    output.Statements = ss.str();
    auto pushOut = [&](const char* k, const std::string& expr) {
        if (hasDeclOutput(k)) output.Outputs[k] = expr;
    };
    pushOut("baseColor", p + "_outAlb");
    pushOut("normal", p + "_outNrm");
    pushOut("roughness", p + "_outRgh");
    pushOut("metallic", p + "_outMet");
    pushOut("ao", p + "_outAO");
    pushOut("groundTint", p + "_outAlb");
    pushOut("height", p + "_outHeight");
    return true;
}

} // namespace Kite
