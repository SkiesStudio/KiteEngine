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

#endif // KITE_SURFACE_NORMAL_COMMON_INCLUDED
