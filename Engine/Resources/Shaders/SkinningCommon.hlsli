// =============================================================================
// SkinningCommon.hlsli - Unified SM 6.0 Hardware Skinning ABI (D3D12 DXIL & Vulkan SPIR-V)
// Bindings fit strictly inside D3D12's 64-DWORD Root Signature limit using dynamic Root CBV
// slices + register(t0, space6) 48-byte affine StructuredBuffer<float4> palettes.
// =============================================================================
#ifndef KITE_SKINNING_COMMON_HLSLI
#define KITE_SKINNING_COMMON_HLSLI

#ifndef KITE_SKIN_CONSTANTS_REGISTER
#define KITE_SKIN_CONSTANTS_REGISTER b9
#endif

cbuffer SkinnedDrawConstants : register(KITE_SKIN_CONSTANTS_REGISTER, space0) {
    uint u_SkinCurrPaletteOffset;
    uint u_SkinPrevPaletteOffset;
    uint u_SkinJointCount;
    uint u_SkinFlags;
    uint u_MorphDeltaBaseOffset;
    uint u_MorphActiveWeightOffset;
    uint u_MorphActiveCount;
    uint u_MorphReserved;
};

struct KiteMorphCSRDelta {
    float3 DeltaPos;
    uint   TargetIndexAndFlags;
    uint   DeltaNormalXY;
    uint   DeltaNormalZTangentX;
    uint   DeltaTangentYZ;
    uint   Reserved;
};

struct KiteMorphActiveWeight {
    uint  TargetIndex;
    float CurrWeight;
    float PrevWeight;
    uint  Reserved;
};

StructuredBuffer<float4>                g_SkinBonePalette    : register(t0, space6);
StructuredBuffer<KiteMorphCSRDelta>     g_MorphDeltaArena    : register(t1, space6);
StructuredBuffer<KiteMorphActiveWeight> g_MorphActiveWeights : register(t2, space6);

// 48-byte compacted vertex unpacking helpers (must match Kite::VertexPacking bit-for-bit).
float3 KiteDecodeOctahedral(float2 oct) {
    float3 n = float3(oct.x, oct.y, 1.0f - abs(oct.x) - abs(oct.y));
    float t = max(-n.z, 0.0f);
    n.x += (n.x >= 0.0f) ? -t : t;
    n.y += (n.y >= 0.0f) ? -t : t;
    float lenSq = dot(n, n);
    return (lenSq > 1e-12f) ? (n * rsqrt(lenSq)) : float3(0.0f, 1.0f, 0.0f);
}

float4 KiteDecodeOctahedralTangent(float2 tanOctSigned) {
    float handedness = (tanOctSigned.y < 0.0f) ? -1.0f : 1.0f;
    float qMag = abs(tanOctSigned.y) * 32767.0f;
    float yMag = clamp((qMag - 1.0f) / 32766.0f, 0.0f, 1.0f);
    float oy = yMag * 2.0f - 1.0f;
    return float4(KiteDecodeOctahedral(float2(tanOctSigned.x, oy)), handedness);
}

float2 KiteUnpackSnorm16x2(uint packed) {
    int lo = int(packed << 16) >> 16;
    int hi = int(packed) >> 16;
    return clamp(float2(float(lo), float(hi)) / 32767.0f, -1.0f, 1.0f);
}

float2 KiteUnpackHalf2(uint packed) {
    return float2(f16tof32(packed & 0xFFFFu), f16tof32(packed >> 16u));
}

float4 KiteUnpackUnorm8x4(uint packed) {
    return float4(
        float((packed >> 0u) & 0xFFu),
        float((packed >> 8u) & 0xFFu),
        float((packed >> 16u) & 0xFFu),
        float((packed >> 24u) & 0xFFu)) / 255.0f;
}

uint4 KiteUnpackUint16x4(uint lo, uint hi) {
    return uint4(lo & 0xFFFFu, lo >> 16u, hi & 0xFFFFu, hi >> 16u);
}

float KiteLookupActiveMorphWeight(uint targetIndex, bool usePrevWeight) {
    const uint count = min(u_MorphActiveCount, 32u);
    uint lo = 0u;
    uint hi = count;
    while (lo < hi) {
        const uint mid = (lo + hi) >> 1u;
        const KiteMorphActiveWeight entry = g_MorphActiveWeights[u_MorphActiveWeightOffset + mid];
        if (entry.TargetIndex == targetIndex) {
            return usePrevWeight ? entry.PrevWeight : entry.CurrWeight;
        }
        if (entry.TargetIndex < targetIndex) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return 0.0f;
}

void KiteApplyMorphPosition(uint morphAux, bool usePrevWeight, inout float3 pos) {
    if ((u_SkinFlags & 4u) == 0u || u_MorphActiveCount == 0u) {
        return;
    }
    const uint spanCount = (morphAux >> 24u) & 0xFFu;
    if (spanCount == 0u) {
        return;
    }
    const uint spanStart = u_MorphDeltaBaseOffset + (morphAux & 0x00FFFFFFu);
    float3 deltaPos = float3(0.0f, 0.0f, 0.0f);
    for (uint i = 0u; i < spanCount; ++i) {
        const KiteMorphCSRDelta entry = g_MorphDeltaArena[spanStart + i];
        const uint targetIdx = entry.TargetIndexAndFlags & 0xFFFFu;
        const float weight = KiteLookupActiveMorphWeight(targetIdx, usePrevWeight);
        if (abs(weight) > 1e-6f) {
            deltaPos += entry.DeltaPos * weight;
        }
    }
    pos += deltaPos;
}

void KiteApplyMorphVertex(uint morphAux, inout float3 pos, inout float3 nrm, inout float4 tan) {
    if ((u_SkinFlags & 4u) == 0u || u_MorphActiveCount == 0u) {
        return;
    }
    const uint spanCount = (morphAux >> 24u) & 0xFFu;
    if (spanCount == 0u) {
        return;
    }
    const uint spanStart = u_MorphDeltaBaseOffset + (morphAux & 0x00FFFFFFu);
    float3 deltaPos = float3(0.0f, 0.0f, 0.0f);
    float3 deltaNrm = float3(0.0f, 0.0f, 0.0f);
    float3 deltaTan = float3(0.0f, 0.0f, 0.0f);
    bool anyNrm = false;
    bool anyTan = false;
    for (uint i = 0u; i < spanCount; ++i) {
        const KiteMorphCSRDelta entry = g_MorphDeltaArena[spanStart + i];
        const uint targetIdx = entry.TargetIndexAndFlags & 0xFFFFu;
        const float weight = KiteLookupActiveMorphWeight(targetIdx, false);
        if (abs(weight) > 1e-6f) {
            deltaPos += entry.DeltaPos * weight;
            const bool hasNrm = (entry.TargetIndexAndFlags & (1u << 16u)) != 0u;
            const bool hasTan = (entry.TargetIndexAndFlags & (1u << 17u)) != 0u;
            if (hasNrm || hasTan) {
                const float2 nxy = KiteUnpackSnorm16x2(entry.DeltaNormalXY) * 2.0f;
                const float2 nzt = KiteUnpackSnorm16x2(entry.DeltaNormalZTangentX) * 2.0f;
                const float2 tyz = KiteUnpackSnorm16x2(entry.DeltaTangentYZ) * 2.0f;
                if (hasNrm) {
                    deltaNrm += float3(nxy.x, nxy.y, nzt.x) * weight;
                    anyNrm = true;
                }
                if (hasTan) {
                    deltaTan += float3(nzt.y, tyz.x, tyz.y) * weight;
                    anyTan = true;
                }
            }
        }
    }
    pos += deltaPos;
    if (anyNrm) {
        const float3 nn = nrm + deltaNrm;
        const float lenSq = dot(nn, nn);
        if (lenSq > 1e-12f) {
            nrm = nn * rsqrt(lenSq);
        }
    }
    if (anyNrm || anyTan) {
        float3 nt = tan.xyz + (anyTan ? deltaTan : float3(0.0f, 0.0f, 0.0f));
        nt -= nrm * dot(nrm, nt);
        const float lenSq = dot(nt, nt);
        if (lenSq > 1e-12f) {
            tan.xyz = nt * rsqrt(lenSq);
        }
    }
}

void KiteLoadSkinRows(uint paletteOffset, uint jointIndex, out float4 r0, out float4 r1, out float4 r2) {
    const uint clampedJoint = (u_SkinJointCount > 0u) ? min(jointIndex, u_SkinJointCount - 1u) : 0u;
    const uint baseIdx = (paletteOffset + clampedJoint) * 3u;
    r0 = g_SkinBonePalette[baseIdx + 0u];
    r1 = g_SkinBonePalette[baseIdx + 1u];
    r2 = g_SkinBonePalette[baseIdx + 2u];
}

void KiteBlendSkinMatrix(uint paletteOffset, uint4 jointIndices, float4 jointWeights,
                         out float4 outRow0, out float4 outRow1, out float4 outRow2) {
    const bool skinEnabled = ((u_SkinFlags & 2u) != 0u) && (u_SkinJointCount > 0u);
    const float wSum = jointWeights.x + jointWeights.y + jointWeights.z + jointWeights.w;
    if (!skinEnabled || wSum <= 1e-6f) {
        outRow0 = float4(1.0f, 0.0f, 0.0f, 0.0f);
        outRow1 = float4(0.0f, 1.0f, 0.0f, 0.0f);
        outRow2 = float4(0.0f, 0.0f, 1.0f, 0.0f);
        return;
    }

    const float invW = 1.0f / wSum;
    const float4 w = jointWeights * invW;

    outRow0 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    outRow1 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    outRow2 = float4(0.0f, 0.0f, 0.0f, 0.0f);

    if (w.x > 0.0f) {
        float4 r0, r1, r2;
        KiteLoadSkinRows(paletteOffset, jointIndices.x, r0, r1, r2);
        outRow0 += r0 * w.x; outRow1 += r1 * w.x; outRow2 += r2 * w.x;
    }
    if (w.y > 0.0f) {
        float4 r0, r1, r2;
        KiteLoadSkinRows(paletteOffset, jointIndices.y, r0, r1, r2);
        outRow0 += r0 * w.y; outRow1 += r1 * w.y; outRow2 += r2 * w.y;
    }
    if (w.z > 0.0f) {
        float4 r0, r1, r2;
        KiteLoadSkinRows(paletteOffset, jointIndices.z, r0, r1, r2);
        outRow0 += r0 * w.z; outRow1 += r1 * w.z; outRow2 += r2 * w.z;
    }
    if (w.w > 0.0f) {
        float4 r0, r1, r2;
        KiteLoadSkinRows(paletteOffset, jointIndices.w, r0, r1, r2);
        outRow0 += r0 * w.w; outRow1 += r1 * w.w; outRow2 += r2 * w.w;
    }
}

float3 KiteQuatRotate(float4 q, float3 v) {
    const float3 t = 2.0f * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

float3 KiteDualQuatTranslation(float4 qr, float4 qd) {
    return 2.0f * (-qd.w * qr.xyz + qr.w * qd.xyz + cross(qr.xyz, qd.xyz));
}

void KiteAccumulateDQS(uint paletteOffset,
                       uint4 jointIndices,
                       float4 w,
                       out float4 outQr,
                       out float4 outQd,
                       out float3 outScale,
                       out float outBlendFactor) {
    float4 qRef = float4(0.0f, 0.0f, 0.0f, 1.0f);
    bool hasRef = false;
    outQr = float4(0.0f, 0.0f, 0.0f, 0.0f);
    outQd = float4(0.0f, 0.0f, 0.0f, 0.0f);
    outScale = float3(0.0f, 0.0f, 0.0f);
    outBlendFactor = 0.0f;

    [unroll]
    for (uint i = 0u; i < 4u; ++i) {
        const float wi = w[i];
        if (wi > 0.0f) {
            float4 qr, qd, sc;
            KiteLoadSkinRows(paletteOffset, jointIndices[i], qr, qd, sc);
            if (!hasRef) {
                qRef = qr;
                hasRef = true;
            } else if (dot(qRef, qr) < 0.0f) {
                qr = -qr;
                qd = -qd;
            }
            outQr += qr * wi;
            outQd += qd * wi;
            outScale += sc.xyz * wi;
            outBlendFactor += sc.w * wi;
        }
    }

    const float qrLenSq = dot(outQr, outQr);
    const float invLen = (qrLenSq > 1e-12f) ? rsqrt(qrLenSq) : 1.0f;
    outQr = (qrLenSq > 1e-12f) ? (outQr * invLen) : float4(0.0f, 0.0f, 0.0f, 1.0f);
    outQd *= invLen;
    outQd -= outQr * dot(outQr, outQd);
}

float3 KiteSkinPosition(uint paletteOffset, float3 bindPos, uint4 jointIndices, float4 jointWeights) {
    const bool skinEnabled = ((u_SkinFlags & 2u) != 0u) && (u_SkinJointCount > 0u);
    const float wSum = jointWeights.x + jointWeights.y + jointWeights.z + jointWeights.w;
    if (!skinEnabled || wSum <= 1e-6f) {
        return bindPos;
    }

    const uint dqsFlags = u_SkinFlags & 48u;
    if (dqsFlags == 0u) {
        float4 r0, r1, r2;
        KiteBlendSkinMatrix(paletteOffset, jointIndices, jointWeights, r0, r1, r2);
        const float4 p = float4(bindPos, 1.0f);
        return float3(dot(r0, p), dot(r1, p), dot(r2, p));
    }

    const float4 w = jointWeights / wSum;
    float4 qr, qd;
    float3 sc;
    float blendAlpha;
    KiteAccumulateDQS(paletteOffset, jointIndices, w, qr, qd, sc, blendAlpha);
    const float3 posDQS = KiteQuatRotate(qr, bindPos * sc) + KiteDualQuatTranslation(qr, qd);
    if ((u_SkinFlags & 32u) == 0u) {
        return posDQS;
    }

    float3 posLBS = float3(0.0f, 0.0f, 0.0f);
    [unroll]
    for (uint i = 0u; i < 4u; ++i) {
        if (w[i] > 0.0f) {
            float4 r0, r1, r2;
            KiteLoadSkinRows(paletteOffset, jointIndices[i], r0, r1, r2);
            posLBS += (KiteQuatRotate(r0, bindPos * r2.xyz) + KiteDualQuatTranslation(r0, r1)) * w[i];
        }
    }
    return lerp(posLBS, posDQS, saturate(blendAlpha));
}

void KiteSkinVertex(uint paletteOffset,
                    float3 bindPos,
                    float3 bindNormal,
                    float4 bindTangent,
                    uint4 jointIndices,
                    float4 jointWeights,
                    out float3 outPos,
                    out float3 outNormal,
                    out float4 outTangent) {
    const bool skinEnabled = ((u_SkinFlags & 2u) != 0u) && (u_SkinJointCount > 0u);
    const float wSum = jointWeights.x + jointWeights.y + jointWeights.z + jointWeights.w;
    if (!skinEnabled || wSum <= 1e-6f) {
        outPos = bindPos;
        outNormal = bindNormal;
        outTangent = bindTangent;
        return;
    }

    const uint dqsFlags = u_SkinFlags & 48u;
    if (dqsFlags == 0u) {
        float4 r0, r1, r2;
        KiteBlendSkinMatrix(paletteOffset, jointIndices, jointWeights, r0, r1, r2);
        const float4 p = float4(bindPos, 1.0f);
        outPos = float3(dot(r0, p), dot(r1, p), dot(r2, p));

        // Columns of linear 3x3 skin matrix for cofactor inverse-transpose normal & signed scale.
        const float3 a = float3(r0.x, r1.x, r2.x);
        const float3 b = float3(r0.y, r1.y, r2.y);
        const float3 c = float3(r0.z, r1.z, r2.z);
        const float signDet = dot(a, cross(b, c)) < 0.0f ? -1.0f : 1.0f;
        const float3 cofN = (cross(b, c) * bindNormal.x + cross(c, a) * bindNormal.y + cross(a, b) * bindNormal.z) * signDet;
        outNormal = dot(cofN, cofN) > 1e-12f ? normalize(cofN) : float3(0.0f, 1.0f, 0.0f);

        float3 tanVec = float3(dot(r0.xyz, bindTangent.xyz), dot(r1.xyz, bindTangent.xyz), dot(r2.xyz, bindTangent.xyz));
        tanVec = tanVec - outNormal * dot(outNormal, tanVec);
        if (dot(tanVec, tanVec) <= 1e-12f) {
            const float3 fallbackAxis = abs(outNormal.z) < 0.99f ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f);
            tanVec = cross(fallbackAxis, outNormal);
        }
        tanVec = normalize(tanVec);
        outTangent = float4(tanVec, bindTangent.w * signDet);
        return;
    }

    const float4 w = jointWeights / wSum;
    float4 qr, qd;
    float3 sc;
    float blendAlpha;
    KiteAccumulateDQS(paletteOffset, jointIndices, w, qr, qd, sc, blendAlpha);

    const float3 safeSc = float3(
        abs(sc.x) > 1e-5f ? sc.x : 1e-5f,
        abs(sc.y) > 1e-5f ? sc.y : 1e-5f,
        abs(sc.z) > 1e-5f ? sc.z : 1e-5f);
    const float detSignDQS = (sc.x * sc.y * sc.z < 0.0f) ? -1.0f : 1.0f;
    const float3 posDQS = KiteQuatRotate(qr, bindPos * sc) + KiteDualQuatTranslation(qr, qd);
    const float3 nrmDQSRaw = KiteQuatRotate(qr, (bindNormal / safeSc) * detSignDQS);
    const float3 nrmDQS = dot(nrmDQSRaw, nrmDQSRaw) > 1e-12f ? normalize(nrmDQSRaw) : float3(0.0f, 1.0f, 0.0f);
    float3 tanDQS = KiteQuatRotate(qr, bindTangent.xyz * sc);

    if ((u_SkinFlags & 32u) == 0u) {
        outPos = posDQS;
        outNormal = nrmDQS;
        tanDQS -= outNormal * dot(outNormal, tanDQS);
        if (dot(tanDQS, tanDQS) <= 1e-12f) {
            const float3 fallbackAxis = abs(outNormal.z) < 0.99f ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f);
            tanDQS = cross(fallbackAxis, outNormal);
        }
        outTangent = float4(normalize(tanDQS), bindTangent.w * detSignDQS);
        return;
    }

    float3 posLBS = float3(0.0f, 0.0f, 0.0f);
    float3 nrmLBSRaw = float3(0.0f, 0.0f, 0.0f);
    float3 tanLBSRaw = float3(0.0f, 0.0f, 0.0f);
    [unroll]
    for (uint i = 0u; i < 4u; ++i) {
        const float wi = w[i];
        if (wi > 0.0f) {
            float4 r0, r1, r2;
            KiteLoadSkinRows(paletteOffset, jointIndices[i], r0, r1, r2);
            const float3 jSc = r2.xyz;
            const float3 safeJSc = float3(
                abs(jSc.x) > 1e-5f ? jSc.x : 1e-5f,
                abs(jSc.y) > 1e-5f ? jSc.y : 1e-5f,
                abs(jSc.z) > 1e-5f ? jSc.z : 1e-5f);
            const float jSign = (jSc.x * jSc.y * jSc.z < 0.0f) ? -1.0f : 1.0f;
            posLBS += (KiteQuatRotate(r0, bindPos * jSc) + KiteDualQuatTranslation(r0, r1)) * wi;
            nrmLBSRaw += KiteQuatRotate(r0, (bindNormal / safeJSc) * jSign) * wi;
            tanLBSRaw += KiteQuatRotate(r0, bindTangent.xyz * jSc) * wi;
        }
    }
    const float alpha = saturate(blendAlpha);
    outPos = lerp(posLBS, posDQS, alpha);
    const float3 nrmLBS = dot(nrmLBSRaw, nrmLBSRaw) > 1e-12f ? normalize(nrmLBSRaw) : float3(0.0f, 1.0f, 0.0f);
    const float3 nrmBlend = lerp(nrmLBS, nrmDQS, alpha);
    outNormal = dot(nrmBlend, nrmBlend) > 1e-12f ? normalize(nrmBlend) : float3(0.0f, 1.0f, 0.0f);
    float3 tanBlend = lerp(tanLBSRaw, tanDQS, alpha);
    tanBlend -= outNormal * dot(outNormal, tanBlend);
    if (dot(tanBlend, tanBlend) <= 1e-12f) {
        const float3 fallbackAxis = abs(outNormal.z) < 0.99f ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f);
        tanBlend = cross(fallbackAxis, outNormal);
    }
    outTangent = float4(normalize(tanBlend), bindTangent.w * detSignDQS);
}

#endif // KITE_SKINNING_COMMON_HLSLI
