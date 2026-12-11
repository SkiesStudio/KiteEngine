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

#endif // KITE_SURFACE_NORMAL_COMMON_INCLUDED
