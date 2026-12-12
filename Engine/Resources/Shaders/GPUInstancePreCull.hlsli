#ifndef KITE_GPU_INSTANCE_PRE_CULL
#define KITE_GPU_INSTANCE_PRE_CULL
#include "GPUInstanceCommon.hlsli"

// Policy = default pixels, distance scale, pixel scale. Zero scales preserve contributors.
// Return 1 for distance, 2 for projected size, 0 for visible or uncertain.
void KiteInstanceBounds(GPUInstanceData inst, bool previous, out float3 lo, out float3 hi) {
    float3 localCenter = (inst.LocalBoundsMinAndScale.xyz + inst.LocalBoundsMaxAndPad.xyz) * 0.5f;
    float3 halfSize = (inst.LocalBoundsMaxAndPad.xyz - inst.LocalBoundsMinAndScale.xyz) * 0.5f;
    float3 x = previous ? inst.PrevWorldCol0.xyz : inst.WorldCol0.xyz;
    float3 y = previous ? inst.PrevWorldCol1.xyz : inst.WorldCol1.xyz;
    float3 z = previous ? inst.PrevWorldCol2.xyz : inst.WorldCol2.xyz;
    float3 t = previous ? inst.PrevWorldCol3.xyz : inst.WorldCol3.xyz;
    float3 center = t + x * localCenter.x + y * localCenter.y + z * localCenter.z;
    float3 radius = abs(x) * halfSize.x + abs(y) * halfSize.y + abs(z) * halfSize.z +
                    max(inst.LocalBoundsMaxAndPad.w, 0.0f);
    lo = center - radius;
    hi = center + radius;
}

uint KiteInstanceReject(GPUInstanceData inst, GPUInstanceCullMeta meta, float3 camera,
                        float2 viewport, float3 policy, float4 c0, float4 c1, float4 c2, float4 c3) {
    float limit = meta.MaxDrawDistance * policy.y;
    float threshold = (meta.MinScreenSizePx == 0 ? policy.x : meta.MinScreenSizePx) * policy.z;
    bool distanceEnabled = limit > 0 && isfinite(limit);
    bool screenEnabled = threshold > 0 && isfinite(threshold) && all(viewport > 0);
    if ((!distanceEnabled && !screenEnabled) ||
        (inst.MaterialAndFlags.z & (KITE_GPU_INSTANCE_FLAG_IS_SKINNED |
         KITE_GPU_INSTANCE_FLAG_DEFORMED_ARENA | KITE_GPU_INSTANCE_FLAG_INSTANCED_FOLIAGE)) != 0u ||
        any(inst.LocalBoundsMinAndScale.xyz > inst.LocalBoundsMaxAndPad.xyz)) return 0u;
    float3 lo, hi;
    KiteInstanceBounds(inst, false, lo, hi);
    if ((inst.MaterialAndFlags.z & KITE_GPU_INSTANCE_FLAG_HAS_MOTION_HISTORY) != 0u) {
        float3 prevLo, prevHi;
        KiteInstanceBounds(inst, true, prevLo, prevHi);
        lo = min(lo, prevLo);
        hi = max(hi, prevHi);
    }
    if (!all(isfinite(lo)) || !all(isfinite(hi)) || !all(isfinite(camera))) return 0u;
    const float epsilon = 0.0000019073486328125;
    if (distanceEnabled) {
        float d = length(camera - clamp(camera, lo, hi));
        if (isfinite(d) && d > limit + epsilon * max(1.0f, limit)) return 1u;
    }
    if (!screenEnabled) return 0u;
    float2 low = 3.4e38f, high = -3.4e38f;
    [unroll] for (uint i = 0; i < 8; ++i) {
        float3 p = float3(i & 1u ? hi.x : lo.x, i & 2u ? hi.y : lo.y, i & 4u ? hi.z : lo.z);
        float4 clip = p.x * c0 + p.y * c1 + p.z * c2 + c3;
        if (!all(isfinite(clip)) || clip.w <= epsilon || clip.z <= 0 ||
            clip.z >= clip.w * (1.0f - epsilon)) return 0u;
        float2 ndc = clip.xy / clip.w;
        float2 err = (abs(ndc) + 1) * epsilon;
        low = min(low, ndc - err);
        high = max(high, ndc + err);
    }
    return all((high - low) * 0.5f * viewport < threshold) ? 2u : 0u;
}
#endif
