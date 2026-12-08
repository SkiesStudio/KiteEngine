// =============================================================================
// KiteEngine - Shared SVGF Spatiotemporal Variance-Guided RT Denoiser (M47-C1)
// Compiles to D3D12 DXIL 6.0 and Vulkan 1.3 SPIR-V.
//
// CSTemporal: Motion/ViewProj reprojection, 2x2 bilateral depth/normal validation,
//             3x3 neighborhood clamping, M1/M2 moment tracking, and guide snapshot.
// CSAtrous:   Variance-guided 3x3 A-Trous spatial wavelet filter (steps 1/2/4).
// =============================================================================

#include "KiteDepthCommon.hlsli"

cbuffer RTSVGFConstants : register(b0, space0) {
    float4x4 u_InvViewProj;
    float4x4 u_PrevViewProj;
    float4   u_ScreenSize;     // (width, height, 1/width, 1/height)
    float4   u_Params;         // (mode: 0=Shadow/1=Refl, stepWidth, maxHistory, alphaMin)
    float4   u_EdgeParams;     // (depthSigma, normalPower, hasVelocity, hasHistory)
    float4   u_ProjLinearize;  // (P22, P23, P32, phiLuminance)
    float4   u_ClampParams;    // (clampSigma, disocclusionDepthRelTol, normalDotMin, reserved)
    float4   u_Reserved[3];    // Total 256 bytes aligned
};

Texture2D<float4> u_RawSignal      : register(t0, space1);
Texture2D<float4> u_HistorySignal  : register(t1, space1);
Texture2D<float4> u_HistoryMoments : register(t2, space1);
Texture2D<float>  u_HistoryDepth   : register(t3, space1);
Texture2D<float>  u_CurrDepth      : register(t4, space1);
Texture2D<float4> u_CurrNormal     : register(t5, space1);
Texture2D<float4> u_PrevNormal     : register(t6, space1);
Texture2D<float2> u_Velocity       : register(t7, space1);
SamplerState      u_LinearSampler  : register(s0, space1);

#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_OutSignal         : register(u0, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_OutMoments        : register(u1, space2);
#if defined(__spirv__)
[[vk::image_format("r32f")]]
#endif
RWTexture2D<float>  u_OutDepthSnapshot  : register(u2, space2);
#if defined(__spirv__)
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> u_OutNormalSnapshot : register(u3, space2);

float SVGFLinearizeDepth(float rawDepth) {
    if (abs(u_ProjLinearize.z) > 1e-4) {
        float denom = rawDepth + u_ProjLinearize.x;
        float safeDenom = (abs(denom) < 1e-6) ? (denom < 0.0 ? -1e-6 : 1e-6) : denom;
        return max(0.0, u_ProjLinearize.y / safeDenom);
    }
    float orthoScale = (abs(u_ProjLinearize.x) > 1e-6) ? u_ProjLinearize.x : -1.0;
    return max(0.0, abs((rawDepth - u_ProjLinearize.y) / orthoScale));
}

float SVGFMetricLuminance(float4 sig, float mode) {
    if (mode < 0.5) {
        return saturate(dot(sig.rgb, float3(0.5, 0.25, 0.25)));
    }
    return max(0.0, dot(sig.rgb, float3(0.2126, 0.7152, 0.0722)));
}

float3 SVGFReconstructNormal(Texture2D<float4> normalTex, Texture2D<float> depthTex, uint2 px, uint2 size, float2 invSize) {
    uint2 nSize;
    normalTex.GetDimensions(nSize.x, nSize.y);
    uint2 nPx = min(px, max(nSize, uint2(1u, 1u)) - 1u);
    float4 nSample = normalTex.Load(int3(nPx, 0));
    if (dot(nSample.xyz, nSample.xyz) > 0.01) {
        return normalize(nSample.xyz);
    }
    uint2 maxPx = size - 1u;
    float dC = depthTex.Load(int3(px, 0));
    float dR = depthTex.Load(int3(min(px + uint2(1u, 0u), maxPx), 0));
    float dL = depthTex.Load(int3(uint2(px.x > 0u ? px.x - 1u : 0u, px.y), 0));
    float dD = depthTex.Load(int3(min(px + uint2(0u, 1u), maxPx), 0));
    float dU = depthTex.Load(int3(uint2(px.x, px.y > 0u ? px.y - 1u : 0u), 0));
    float2 uvC = (float2(px) + 0.5) * invSize;
    float4 wC = mul(u_InvViewProj, float4(uvC.x * 2.0 - 1.0, (1.0 - uvC.y) * 2.0 - 1.0, dC, 1.0));
    float3 pC = wC.xyz / max(abs(wC.w), 1e-6);
    float dxR = (abs(dR - dC) < abs(dL - dC)) ? dR : dL;
    float2 uvX = uvC + float2((abs(dR - dC) < abs(dL - dC)) ? invSize.x : -invSize.x, 0.0);
    float4 wX = mul(u_InvViewProj, float4(uvX.x * 2.0 - 1.0, (1.0 - uvX.y) * 2.0 - 1.0, dxR, 1.0));
    float3 pX = wX.xyz / max(abs(wX.w), 1e-6);
    float dyD = (abs(dD - dC) < abs(dU - dC)) ? dD : dU;
    float2 uvY = uvC + float2(0.0, (abs(dD - dC) < abs(dU - dC)) ? invSize.y : -invSize.y);
    float4 wY = mul(u_InvViewProj, float4(uvY.x * 2.0 - 1.0, (1.0 - uvY.y) * 2.0 - 1.0, dyD, 1.0));
    float3 pY = wY.xyz / max(abs(wY.w), 1e-6);
    float3 dpdx = (abs(dR - dC) < abs(dL - dC)) ? (pX - pC) : (pC - pX);
    float3 dpdy = (abs(dD - dC) < abs(dU - dC)) ? (pY - pC) : (pC - pY);
    float3 c = cross(dpdy, dpdx);
    return (dot(c, c) > 1e-12) ? normalize(c) : float3(0.0, 1.0, 0.0);
}

[numthreads(8, 8, 1)]
void CSTemporal(uint3 dtid : SV_DispatchThreadID) {
    uint2 size = max(uint2(u_ScreenSize.xy), uint2(1u, 1u));
    if (dtid.x >= size.x || dtid.y >= size.y) return;
    uint2 px = dtid.xy;

    float currDepth = u_CurrDepth.Load(int3(px, 0));
    float3 currNormal = SVGFReconstructNormal(u_CurrNormal, u_CurrDepth, px, size, u_ScreenSize.zw);
    u_OutDepthSnapshot[px] = currDepth;
    u_OutNormalSnapshot[px] = float4(currNormal, 1.0);

    float4 rawCenter = u_RawSignal.Load(int3(px, 0));
    float mode = u_Params.x;
    if (!KiteIsValidSceneDepth(currDepth)) {
        u_OutSignal[px] = rawCenter;
        u_OutMoments[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float currLinZ = max(SVGFLinearizeDepth(currDepth), 0.05);
    float2 uv = (float2(px) + 0.5) * u_ScreenSize.zw;
    float4 worldH = mul(u_InvViewProj, float4(uv.x * 2.0 - 1.0, (1.0 - uv.y) * 2.0 - 1.0, currDepth, 1.0));
    float3 worldPos = worldH.xyz / max(abs(worldH.w), 1e-6);
    float4 prevClip = mul(u_PrevViewProj, float4(worldPos, 1.0));

    float2 prevUV = uv;
    bool prevValidProj = prevClip.w > 1e-5;
    float expectedPrevZ = currLinZ;
    if (prevValidProj) {
        float3 prevNDC = prevClip.xyz / prevClip.w;
        prevUV = float2(prevNDC.x * 0.5 + 0.5, 0.5 - prevNDC.y * 0.5);
        expectedPrevZ = max(SVGFLinearizeDepth(prevNDC.z), 0.05);
    }
    if (u_EdgeParams.z > 0.5) {
        uint2 velSize;
        u_Velocity.GetDimensions(velSize.x, velSize.y);
        if (velSize.x > 0u && velSize.y > 0u) {
            float2 velPx = float2(px) * (float2(velSize) * u_ScreenSize.zw);
            float2 vel = u_Velocity.Load(int3(min(uint2(velPx), velSize - 1u), 0));
            if (all(isfinite(vel))) {
                prevUV = uv - vel;
                prevValidProj = true;
            }
        }
    }

    // 3x3 neighborhood raw statistics for disocclusion/ghosting suppression
    float4 m1 = float4(0.0, 0.0, 0.0, 0.0);
    float4 m2 = float4(0.0, 0.0, 0.0, 0.0);
    float4 minRaw = rawCenter;
    float4 maxRaw = rawCenter;
    float wSum = 0.0;
    int2 maxPx = int2(size) - int2(1, 1);
    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            uint2 nPx = uint2(clamp(int2(px) + int2(dx, dy), int2(0, 0), maxPx));
            float nDepth = u_CurrDepth.Load(int3(nPx, 0));
            if (!KiteIsValidSceneDepth(nDepth)) continue;
            float nLinZ = max(SVGFLinearizeDepth(nDepth), 0.05);
            if (abs(nLinZ - currLinZ) > currLinZ * 0.12 + 0.05) continue;
            float4 s = u_RawSignal.Load(int3(nPx, 0));
            m1 += s;
            m2 += s * s;
            minRaw = min(minRaw, s);
            maxRaw = max(maxRaw, s);
            wSum += 1.0;
        }
    }
    float4 avgRaw = (wSum > 0.5) ? (m1 / wSum) : rawCenter;
    float4 varRaw = (wSum > 0.5) ? max(m2 / wSum - avgRaw * avgRaw, float4(0.0, 0.0, 0.0, 0.0)) : float4(0.0, 0.0, 0.0, 0.0);
    float4 stdRaw = sqrt(varRaw);

    float4 accumSignal = rawCenter;
    float currLum = SVGFMetricLuminance(rawCenter, mode);
    float m1Lum = currLum;
    float m2Lum = currLum * currLum;
    float historyLen = 1.0;

    bool useHistory = (u_EdgeParams.w > 0.5) && prevValidProj && all(prevUV >= 0.0) && all(prevUV <= 1.0);
    if (useHistory) {
        float2 pCoords = prevUV * float2(size) - 0.5;
        int2 pBase = int2(floor(pCoords));
        float2 f = pCoords - float2(pBase);
        float bw[4] = {
            (1.0 - f.x) * (1.0 - f.y),
            f.x * (1.0 - f.y),
            (1.0 - f.x) * f.y,
            f.x * f.y
        };
        int2 bo[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };

        float4 histSigSum = float4(0.0, 0.0, 0.0, 0.0);
        float4 histMomSum = float4(0.0, 0.0, 0.0, 0.0);
        float histWSum = 0.0;
        float relZTol = max(u_ClampParams.y, 0.03);
        float minNDot = clamp(u_ClampParams.z, 0.0, 0.99);

        [unroll]
        for (int k = 0; k < 4; ++k) {
            int2 tp = pBase + bo[k];
            if (any(tp < int2(0, 0)) || any(tp > maxPx)) continue;
            float tapD = u_HistoryDepth.Load(int3(tp, 0));
            if (!KiteIsValidSceneDepth(tapD)) continue;
            float tapZ = max(SVGFLinearizeDepth(tapD), 0.05);
            if (abs(tapZ - expectedPrevZ) > expectedPrevZ * relZTol + 0.05) continue;
            float3 tapN = u_PrevNormal.Load(int3(tp, 0)).xyz;
            if (dot(tapN, tapN) > 0.01 && dot(currNormal, normalize(tapN)) < minNDot) continue;
            float w = bw[k];
            histSigSum += u_HistorySignal.Load(int3(tp, 0)) * w;
            histMomSum += u_HistoryMoments.Load(int3(tp, 0)) * w;
            histWSum += w;
        }

        if (histWSum > 0.05) {
            float4 prevSig = histSigSum / histWSum;
            float4 prevMom = histMomSum / histWSum;
            float clampSigma = max(u_ClampParams.x, 1.0);
            float4 cLo = (mode < 0.5) ? max(minRaw - stdRaw * 0.5, float4(0.0, 0.0, 0.0, 0.0)) : max(avgRaw - stdRaw * clampSigma, float4(0.0, 0.0, 0.0, 0.0));
            float4 cHi = (mode < 0.5) ? min(maxRaw + stdRaw * 0.5, float4(1.0, 1.0, 1.0, 1.0)) : (avgRaw + stdRaw * clampSigma);
            prevSig.rgb = clamp(prevSig.rgb, cLo.rgb, cHi.rgb);

            float maxHist = max(u_Params.z, 1.0);
            historyLen = min(prevMom.a + 1.0, maxHist);
            float alpha = max(1.0 / historyLen, clamp(u_Params.w, 0.02, 1.0));
            accumSignal.rgb = lerp(prevSig.rgb, rawCenter.rgb, alpha);
            accumSignal.a = rawCenter.a;
            m1Lum = lerp(prevMom.r, currLum, alpha);
            m2Lum = lerp(prevMom.g, currLum * currLum, alpha);
        }
    }

    float variance = max(m2Lum - m1Lum * m1Lum, 0.0);
    if (historyLen < 3.5) {
        float lumAvg = SVGFMetricLuminance(avgRaw, mode);
        float spatialVar = max(dot(varRaw.rgb, float3(0.3333, 0.3333, 0.3333)), (currLum - lumAvg) * (currLum - lumAvg));
        variance = max(variance, spatialVar);
    }

    u_OutSignal[px] = accumSignal;
    u_OutMoments[px] = float4(m1Lum, m2Lum, variance, historyLen);
}

[numthreads(8, 8, 1)]
void CSAtrous(uint3 dtid : SV_DispatchThreadID) {
    uint2 size = max(uint2(u_ScreenSize.xy), uint2(1u, 1u));
    if (dtid.x >= size.x || dtid.y >= size.y) return;
    uint2 px = dtid.xy;

    float4 centerSig = u_RawSignal.Load(int3(px, 0));
    float4 centerMom = u_HistoryMoments.Load(int3(px, 0));
    float centerDepth = u_CurrDepth.Load(int3(px, 0));
    if (!KiteIsValidSceneDepth(centerDepth) || centerSig.a <= 1e-4) {
        u_OutSignal[px] = centerSig;
        u_OutMoments[px] = centerMom;
        return;
    }

    float centerZ = max(SVGFLinearizeDepth(centerDepth), 0.05);
    float3 centerN = SVGFReconstructNormal(u_CurrNormal, u_CurrDepth, px, size, u_ScreenSize.zw);
    float centerLum = SVGFMetricLuminance(centerSig, u_Params.x);

    // 3x3 pre-filtered center variance so isolated outliers do not suppress smoothing
    int2 maxPx = int2(size) - int2(1, 1);
    float varSum = centerMom.b * 0.25;
    float varW = 0.25;
    const int2 kGaussOff[4] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1) };
    [unroll]
    for (int v = 0; v < 4; ++v) {
        int2 vp = clamp(int2(px) + kGaussOff[v], int2(0, 0), maxPx);
        varSum += u_HistoryMoments.Load(int3(vp, 0)).b * 0.1875;
        varW += 0.1875;
    }
    float filteredVar = max(varSum / max(varW, 1e-4), 0.0);
    float stdLuma = sqrt(filteredVar);
    float phiLum = max(u_ProjLinearize.w, 0.25) * max(stdLuma, 0.02) + 0.015;
    float stepW = max(u_Params.y, 1.0);
    float depthSigma = max(u_EdgeParams.x, 0.005) * centerZ * stepW;
    float normalPow = clamp(u_EdgeParams.y, 4.0, 128.0);

    static const float kKernel[3] = { 0.25, 0.125, 0.0625 };
    float4 sigSum = centerSig * 0.25;
    float momentVarSum = centerMom.b * (0.25 * 0.25);
    float totalWeight = 0.25;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            int2 qPx = int2(px) + int2(dx, dy) * int(stepW);
            if (any(qPx < int2(0, 0)) || any(qPx > maxPx)) continue;

            float qDepth = u_CurrDepth.Load(int3(qPx, 0));
            if (!KiteIsValidSceneDepth(qDepth)) continue;
            float4 qSig = u_RawSignal.Load(int3(qPx, 0));
            if (qSig.a <= 1e-4) continue;

            float qZ = max(SVGFLinearizeDepth(qDepth), 0.05);
            float3 qN = SVGFReconstructNormal(u_CurrNormal, u_CurrDepth, uint2(qPx), size, u_ScreenSize.zw);
            float qLum = SVGFMetricLuminance(qSig, u_Params.x);

            float wDepth = exp(-abs(qZ - centerZ) / max(depthSigma, 1e-4));
            float wNorm = pow(saturate(dot(centerN, qN)), normalPow);
            float wLum = exp(-abs(qLum - centerLum) / max(phiLum, 1e-4));
            float kW = kKernel[abs(dx) + abs(dy)];
            float w = kW * wDepth * wNorm * wLum;
            if (w <= 1e-5) continue;

            sigSum += qSig * w;
            float qVar = u_HistoryMoments.Load(int3(qPx, 0)).b;
            momentVarSum += qVar * (w * w);
            totalWeight += w;
        }
    }

    float4 finalSig = sigSum / max(totalWeight, 1e-5);
    finalSig.a = centerSig.a;
    float finalVar = momentVarSum / max(totalWeight * totalWeight, 1e-5);
    u_OutSignal[px] = finalSig;
    u_OutMoments[px] = float4(centerMom.r, centerMom.g, finalVar, centerMom.a);
}
