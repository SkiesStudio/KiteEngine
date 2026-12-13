#ifndef KITE_SURFACE_NORMAL_COMMON_INCLUDED
#define KITE_SURFACE_NORMAL_COMMON_INCLUDED

// Clamp a normal-mapped shading normal onto the viewer-facing hemisphere instead
// of unconditionally negating N = -N, which flips steep grazing bumps upside down
// into underground normals (causing pitch-black speckles and midground horizon bands).
// Only flips N when rawGeomN itself faces away from view (double-sided backfaces).
float3 KiteClampShadingNormalToView(float3 N, float3 V, float3 rawGeomN) {
    float vLenSq = dot(V, V);
    float3 safeV = (vLenSq > 1e-12) ? (V * rsqrt(vLenSq)) : float3(0.0, 1.0, 0.0);
    float gLenSq = dot(rawGeomN, rawGeomN);
    float3 geomN = (gLenSq > 1e-12) ? (rawGeomN * rsqrt(gLenSq)) : safeV;
    if (dot(geomN, safeV) < 0.0) {
        geomN = -geomN;
        if (dot(N, geomN) < 0.0) {
            N = -N;
        }
    }
    float nLenSq = dot(N, N);
    float3 safeN = (nLenSq > 1e-12) ? (N * rsqrt(nLenSq)) : geomN;
    float ndv = dot(safeN, safeV);
    if (ndv < 0.001) {
        float3 pushed = safeN + safeV * (0.001 - ndv);
        float pLenSq = dot(pushed, pushed);
        safeN = (pLenSq > 1e-12) ? (pushed * rsqrt(pLenSq)) : geomN;
    }
    return safeN;
}

// Compute smooth normal-perturbation damping factor at low grazing angles (3-20 deg).
// Preserves full normal strength (1.0) at normal and moderate oblique viewing angles.
float KiteComputeGrazingNormalMul(float3 rawGeomN, float3 V) {
    float vLenSq = dot(V, V);
    float3 safeV = (vLenSq > 1e-12) ? (V * rsqrt(vLenSq)) : float3(0.0, 1.0, 0.0);
    float gLenSq = dot(rawGeomN, rawGeomN);
    float3 geomN = (gLenSq > 1e-12) ? (rawGeomN * rsqrt(gLenSq)) : safeV;
    float geomNdotV = saturate(abs(dot(geomN, safeV)));
    return lerp(0.32, 1.0, smoothstep(0.02, 0.36, geomNdotV));
}

// Soften steep normal-map deviations toward the geometric normal at shallow grazing angles
// before view-hemisphere clamping, eliminating dark horizon seams without altering head-on shading.
float3 KiteEvaluateGrazingNormalSoftening(float3 N, float3 rawGeomN, float3 V) {
    float vLenSq = dot(V, V);
    float3 safeV = (vLenSq > 1e-12) ? (V * rsqrt(vLenSq)) : float3(0.0, 1.0, 0.0);
    float gLenSq = dot(rawGeomN, rawGeomN);
    float3 geomN = (gLenSq > 1e-12) ? (rawGeomN * rsqrt(gLenSq)) : safeV;
    if (dot(geomN, safeV) < 0.0) {
        geomN = -geomN;
        if (dot(N, geomN) < 0.0) {
            N = -N;
        }
    }
    float nLenSq = dot(N, N);
    float3 safeN = (nLenSq > 1e-12) ? (N * rsqrt(nLenSq)) : geomN;
    float grazingWeight = lerp(0.32, 1.0, smoothstep(0.02, 0.36, saturate(dot(geomN, safeV))));
    if (grazingWeight >= 0.9999) {
        return safeN;
    }
    float3 blended = lerp(geomN, safeN, grazingWeight);
    float bLenSq = dot(blended, blended);
    return (bLenSq > 1e-12) ? (blended * rsqrt(bLenSq)) : geomN;
}

// Decodes a tangent-space normal map sample with optional DirectX/OpenGL Y-channel flip.
float3 KiteDecodeTangentNormal(float2 rg, float strength, bool flipY) {
    float2 xy = rg * 2.0 - 1.0;
    if (flipY) {
        xy.y = -xy.y;
    }
    float z = sqrt(saturate(1.0 - dot(xy, xy)));
    return normalize(float3(xy * max(0.0, strength), max(z, 1e-4)));
}

// Reoriented Normal Mapping (Barre-Brisebois & Hill) in tangent space (+Z up).
// Derivative-free so it is safe across PS, CS, and RT shader stages.
float3 KiteBlendNormalsRNM(float3 macroN, float3 microN) {
    float3 t = float3(macroN.xy, macroN.z + 1.0);
    float3 u = float3(-microN.xy, microN.z);
    float3 r = t * dot(t, u) / max(t.z, 1e-4) - u;
    float lenSq = dot(r, r);
    return (lenSq > 1e-12) ? (r * rsqrt(lenSq)) : float3(0.0, 0.0, 1.0);
}

// Analytical geometric specular anti-aliasing (Kaplanyan & Hill variance filter).
// Safe across PS, CS, and RT shader profiles (caller supplies spatial dNdx/dNdy derivatives).
float KiteApplySpecularVariance(float variance, float roughness, float strength) {
    float s = saturate(strength);
    if (s <= 1e-4) {
        return roughness;
    }
    float kernelRoughness2 = min(variance * (0.5 * s), 0.18 * s);
    float r2 = roughness * roughness;
    return clamp(sqrt(saturate(r2 + kernelRoughness2)), 0.04, 1.0);
}

float KiteApplyAnalyticalSpecularAA(float3 dNdx, float3 dNdy, float roughness, float strength) {
    return KiteApplySpecularVariance(dot(dNdx, dNdx) + dot(dNdy, dNdy), roughness, strength);
}

#endif // KITE_SURFACE_NORMAL_COMMON_INCLUDED
