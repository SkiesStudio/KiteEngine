#ifndef KITE_VIS_GBUFFER_COMMON_INCLUDED
#define KITE_VIS_GBUFFER_COMMON_INCLUDED

#include "SurfaceNormalCommon.hlsli"

#define KITE_VIS_SHADING_MODEL_EMPTY_OR_FORWARD   0u
#define KITE_VIS_SHADING_MODEL_STANDARD_PBR       1u
#define KITE_VIS_SHADING_MODEL_CLEARCOAT_ANISO    2u
#define KITE_VIS_SHADING_MODEL_SHEEN              3u
#define KITE_VIS_SHADING_MODEL_TWO_SIDED_FOLIAGE  4u
#define KITE_VIS_SHADING_MODEL_EXTENDED_PBR       5u

#define KITE_VIS_GBUFFER_FLAG_HAS_REFLECTION      8u
#define KITE_VIS_GBUFFER_FLAG_ANISO_SIGN_NEG      16u
#define KITE_VIS_GBUFFER_FLAG_DISABLE_MICRO_SHADOW 32u

#ifndef KITE_SURFACE_FLAG_HAS_EXPLICIT_SPECULAR
#define KITE_SURFACE_FLAG_HAS_EXPLICIT_SPECULAR 256u
#define KITE_SURFACE_FLAG_HAS_MICRO_SHADOW      512u
#define KITE_SURFACE_FLAG_TWO_SIDED_FOLIAGE     1024u
#endif

#ifndef KITE_OCT_NORMAL_HELPERS_DEFINED
#define KITE_OCT_NORMAL_HELPERS_DEFINED
float2 KiteOctEncodeNormal(float3 n) {
    float3 vn = normalize(n);
    float denom = abs(vn.x) + abs(vn.y) + abs(vn.z);
    float2 oct = (denom > 1e-8) ? (vn.xy / denom) : float2(0.0, 0.0);
    if (vn.z < 0.0) {
        float2 signVal = float2(oct.x >= 0.0 ? 1.0 : -1.0, oct.y >= 0.0 ? 1.0 : -1.0);
        oct = (1.0 - abs(oct.yx)) * signVal;
    }
    return oct;
}

float3 KiteOctDecodeNormal(float2 oct) {
    float3 n = float3(oct.x, oct.y, 1.0 - abs(oct.x) - abs(oct.y));
    if (n.z < 0.0) {
        float2 signVal = float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
        n.xy = (1.0 - abs(n.yx)) * signVal;
    }
    return normalize(n);
}
#endif

void KiteBuildCanonicalTangentFrame(float3 N, out float3 refT, out float3 refB) {
    float3 up = (abs(N.z) < 0.99) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    refT = normalize(cross(up, N));
    refB = cross(N, refT);
}

float KiteEncodeAnisoTangentAngle(float3 N, float3 T) {
    float3 refT;
    float3 refB;
    KiteBuildCanonicalTangentFrame(N, refT, refB);
    float3 orthoT = T - N * dot(N, T);
    float lenSq = dot(orthoT, orthoT);
    orthoT = (lenSq > 1e-8) ? (orthoT * rsqrt(lenSq)) : refT;
    return atan2(dot(orthoT, refB), dot(orthoT, refT));
}

void KiteDecodeAnisoTangentFrame(float3 N, float angle, bool negBitangent, out float3 outT, out float3 outB) {
    float3 refT;
    float3 refB;
    KiteBuildCanonicalTangentFrame(N, refT, refB);
    float s = sin(angle);
    float c = cos(angle);
    outT = normalize(refT * c + refB * s);
    outB = normalize(cross(N, outT)) * (negBitangent ? -1.0 : 1.0);
}

float KitePackGBufferShadingMeta(uint modelID, uint flags) {
    return float((modelID & 7u) | (flags & 0x38u));
}

void KiteUnpackGBufferShadingMeta(float encoded, out uint outModelID, out uint outFlags) {
    uint bits = uint(round(max(encoded, 0.0)));
    outModelID = bits & 7u;
    outFlags = bits & 0x38u;
}

#endif // KITE_VIS_GBUFFER_COMMON_INCLUDED
