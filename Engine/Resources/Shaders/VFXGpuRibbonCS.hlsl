// =============================================================================
// Kite Engine - VFXGpuRibbonCS.hlsl
// SM 6.0 GPU Compute Ribbon Topology Synthesis (D3D12 DXIL & Vulkan SPIR-V)
// Zero Push Constants (256B Root Descriptor CBV at b0, space0)
// Populates VFXRibbonNode + uint32 strip indices + DrawIndexedCommand in VRAM.
// =============================================================================

struct VFXGpuParticleState {
    float3 Position;
    float  Age;
    float3 Velocity;
    float  Lifetime;
    float  StartSize;
    float  EndSize;
    float  Rotation;
    float  AngularVelocity;
    float4 StartColor;
    float4 CustomData;
    uint   SeedUID;
    uint   AliveFlags;
    uint   Pad0;
    uint   Pad1;
};

struct VFXRenderParticle {
    float3 Position;         float ScaleX;
    float3 Velocity;         float ScaleY;
    float  ScaleZ;           uint  QuatSnorm16_XY;
    uint   QuatSnorm16_ZW;   uint  ParticleUID;
    uint   ColorRG_Half;     uint  ColorBA_Half;
    uint   FlipbookFrames16; uint  AgeAndSubBlend_Half2;
};

struct VFXGpuRibbonTrailHeader {
    uint  LastParticleUID;
    uint  LastGeneration;
    uint  Head;
    uint  Count;
    float TotalArcLength;
    uint  TrailActive;   // 0=inactive, 1=alive, 2=detached-fading
    uint  Reserved0;     // float bits of DetachedElapsed when TrailActive==2
    uint  Reserved1;
};

struct VFXGpuRibbonSample {
    float3 Position;
    float  SpawnTime;
    float3 Velocity;
    float  BaseHalfWidth;
    uint   ColorRG_Half;
    uint   ColorBA_Half;
    float  ArcDist;
    uint   SampleFlags;
};

struct VFXRibbonNode {
    float3 Position;
    float  HalfWidth;
    float3 Tangent;
    float  VCoord;
    uint   ColorRG_Half;
    uint   ColorBA_Half;
    uint   AgeAndFade_Half2;
    uint   SegmentFlags; // bit0=Start, bit1=End, bit2=Axial
};

struct DrawIndexedCommand {
    uint indexNum;
    uint instanceNum;
    uint baseIndex;
    int  baseVertex;
    uint baseInstance;
};

cbuffer VFXGpuRibbonParamsCB : register(b0, space0) {
    uint   u_PoolCapacity;
    uint   u_MaxNodesPerTrail;
    uint   u_RibbonFlags;      // bit0=TaperTailWidth, bit1=FadeTailAlpha, bit2=Axial, bit3=UVWrap
    uint   u_ResetAllTrails;
    float  u_CurrentTime;
    float  u_DeltaTime;
    float  u_MinVertexDistSq;
    float  u_MaxLifetime;
    float  u_DefaultHalfWidth;
    float  u_MaxMiterRatio;
    float  u_InvUVTileLength;
    float  u_ReservedScalar;
    float4 u_AxialAxis;
    float4 u_LwcOriginShift;
    uint4  u_Padding[11];
};

RWStructuredBuffer<VFXGpuParticleState>     g_SimStateBuffer     : register(u0, space1);
RWStructuredBuffer<VFXGpuRibbonTrailHeader> g_RibbonTrailHeaders : register(u1, space1);
RWStructuredBuffer<VFXGpuRibbonSample>      g_RibbonSamples      : register(u2, space1);
RWStructuredBuffer<VFXRibbonNode>           g_RibbonNodes        : register(u3, space1);
RWStructuredBuffer<uint>                    g_RibbonIndices      : register(u4, space1);
RWStructuredBuffer<uint>                    g_RibbonCounters     : register(u5, space1); // [0]=ActiveTrails, [1]=TotalNodes, [2]=TotalIndices
RWStructuredBuffer<DrawIndexedCommand>      g_IndirectArgs       : register(u6, space1);
RWStructuredBuffer<VFXRenderParticle>       g_RenderParticles    : register(u7, space1);

float3 SafeNormalizeFallback(float3 v, float3 fallback) {
    float lenSq = dot(v, v);
    if (lenSq > 1e-10) {
        return v * rsqrt(lenSq);
    }
    return fallback;
}

uint PackHalf2(float a, float b) {
    uint lo = f32tof16(a) & 0xFFFFu;
    uint hi = f32tof16(b) & 0xFFFFu;
    return lo | (hi << 16u);
}

[numthreads(64, 1, 1)]
void InitRibbonTrailsCS(uint3 tid : SV_DispatchThreadID) {
    uint slot = tid.x;
    if (slot == 0u) {
        g_RibbonCounters[0] = 0u;
        g_RibbonCounters[1] = 0u;
        g_RibbonCounters[2] = 0u;
        g_RibbonCounters[3] = 0u;
    }
    if (slot >= u_PoolCapacity) return;

    VFXGpuRibbonTrailHeader hdr;
    hdr.LastParticleUID = 0u;
    hdr.LastGeneration = 0u;
    hdr.Head = 0u;
    hdr.Count = 0u;
    hdr.TotalArcLength = 0.0;
    hdr.TrailActive = 0u;
    hdr.Reserved0 = 0u;
    hdr.Reserved1 = 0u;
    g_RibbonTrailHeaders[slot] = hdr;
}

[numthreads(1, 1, 1)]
void PrepareRibbonTickCS(uint3 tid : SV_DispatchThreadID) {
    g_RibbonCounters[0] = 0u;
    g_RibbonCounters[1] = 0u;
    g_RibbonCounters[2] = 0u;
    g_RibbonCounters[3] = 0u;
}

[numthreads(64, 1, 1)]
void UpdateRibbonTrailsAndBuildCS(uint3 tid : SV_DispatchThreadID) {
    uint slot = tid.x;
    if (slot >= u_PoolCapacity) return;

    uint M = clamp(u_MaxNodesPerTrail, 2u, 64u);
    uint sampleBase = slot * M;

    VFXGpuParticleState p = g_SimStateBuffer[slot];
    VFXRenderParticle rp = g_RenderParticles[slot];
    VFXGpuRibbonTrailHeader hdr = g_RibbonTrailHeaders[slot];

    // Apply LWC origin shift to existing historical trail points
    bool hasShift = dot(u_LwcOriginShift.xyz, u_LwcOriginShift.xyz) > 0.0;
    if (hasShift && hdr.TrailActive != 0u && hdr.Count > 0u) {
        for (uint si = 0u; si < hdr.Count; ++si) {
            uint rk = (hdr.Head + M - hdr.Count + si) % M;
            VFXGpuRibbonSample rs = g_RibbonSamples[sampleBase + rk];
            rs.Position -= u_LwcOriginShift.xyz;
            g_RibbonSamples[sampleBase + rk] = rs;
        }
    }

    float maxLife = max(0.01, u_MaxLifetime);
    float safeDt = max(0.0, u_DeltaTime);
    float halfW = max(0.0, u_DefaultHalfWidth * max(0.0, rp.ScaleX));
    float ageNorm = saturate(p.Age / max(1e-5, p.Lifetime));
    uint ageBits = f32tof16(ageNorm) & 0xFFFFu;

    if (p.AliveFlags != 0u) {
        VFXGpuRibbonSample curSample;
        curSample.Position = p.Position;
        curSample.SpawnTime = u_CurrentTime;
        curSample.Velocity = p.Velocity;
        curSample.BaseHalfWidth = halfW;
        curSample.ColorRG_Half = rp.ColorRG_Half;
        curSample.ColorBA_Half = rp.ColorBA_Half;
        curSample.ArcDist = 0.0;
        curSample.SampleFlags = ageBits;

        if (hdr.TrailActive != 1u || hdr.LastParticleUID != p.SeedUID || u_ResetAllTrails != 0u || hdr.Count == 0u) {
            hdr.LastParticleUID = p.SeedUID;
            hdr.LastGeneration = 0u;
            hdr.Head = 1u % M;
            hdr.Count = 1u;
            hdr.TotalArcLength = 0.0;
            hdr.TrailActive = 1u;
            hdr.Reserved0 = 0u;
            g_RibbonSamples[sampleBase + 0u] = curSample;
        } else if (hdr.Count == 1u) {
            uint firstIdx = (hdr.Head + M - 1u) % M;
            VFXGpuRibbonSample firstS = g_RibbonSamples[sampleBase + firstIdx];
            float segLen = length(p.Position - firstS.Position);
            if (segLen >= 1e-5) {
                curSample.ArcDist = firstS.ArcDist + segLen;
                g_RibbonSamples[sampleBase + hdr.Head] = curSample;
                hdr.Head = (hdr.Head + 1u) % M;
                hdr.Count = 2u;
                hdr.TotalArcLength = curSample.ArcDist;
            } else {
                curSample.ArcDist = firstS.ArcDist;
                g_RibbonSamples[sampleBase + firstIdx] = curSample;
            }
        } else {
            uint tipIdx = (hdr.Head + M - 1u) % M;
            uint prevIdx = (hdr.Head + M - 2u) % M;
            VFXGpuRibbonSample tipS = g_RibbonSamples[sampleBase + tipIdx];
            float3 diff = p.Position - tipS.Position;
            float stepSq = dot(diff, diff);
            if (stepSq >= u_MinVertexDistSq) {
                float stepLen = sqrt(stepSq);
                curSample.ArcDist = tipS.ArcDist + stepLen;
                g_RibbonSamples[sampleBase + hdr.Head] = curSample;
                hdr.Head = (hdr.Head + 1u) % M;
                if (hdr.Count < M) {
                    hdr.Count += 1u;
                }
                hdr.TotalArcLength = curSample.ArcDist;
            } else {
                VFXGpuRibbonSample prevS = g_RibbonSamples[sampleBase + prevIdx];
                float stepFromPrev = length(p.Position - prevS.Position);
                curSample.ArcDist = prevS.ArcDist + stepFromPrev;
                g_RibbonSamples[sampleBase + tipIdx] = curSample;
                hdr.TotalArcLength = curSample.ArcDist;
            }
        }
    } else {
        if (hdr.TrailActive == 1u) {
            hdr.TrailActive = 2u;
            hdr.Reserved0 = asuint(0.0);
        }
        if (hdr.TrailActive == 2u) {
            float detached = asfloat(hdr.Reserved0) + safeDt;
            hdr.Reserved0 = asuint(detached);
            float deathFadeDuration = clamp(maxLife * 0.5, 0.05, 0.5);
            if (hdr.Count < 2u || detached >= deathFadeDuration) {
                hdr.TrailActive = 0u;
                hdr.Count = 0u;
            }
        }
    }

    // Expire tail samples past MaxLifetime while preserving >= 2 nodes until full retirement
    while (hdr.Count > 2u) {
        uint tailIdx = (hdr.Head + M - hdr.Count) % M;
        VFXGpuRibbonSample tailS = g_RibbonSamples[sampleBase + tailIdx];
        if ((u_CurrentTime - tailS.SpawnTime) > maxLife) {
            hdr.Count -= 1u;
        } else {
            break;
        }
    }

    g_RibbonTrailHeaders[slot] = hdr;

    if (hdr.TrailActive == 0u || hdr.Count < 2u) {
        return;
    }

    uint n = hdr.Count;
    uint numIndices = (n - 1u) * 6u;
    uint dummyTrail = 0u;
    uint baseNode = 0u;
    uint baseIndex = 0u;
    InterlockedAdd(g_RibbonCounters[0], 1u, dummyTrail);
    InterlockedAdd(g_RibbonCounters[1], n, baseNode);
    InterlockedAdd(g_RibbonCounters[2], numIndices, baseIndex);

    uint maxTotalNodes = u_PoolCapacity * M;
    uint maxTotalIndices = u_PoolCapacity * (M - 1u) * 6u;
    if (baseNode + n > maxTotalNodes || baseIndex + numIndices > maxTotalIndices) {
        return;
    }

    float deathFactor = 1.0;
    if (hdr.TrailActive == 2u) {
        float deathFadeDuration = clamp(maxLife * 0.5, 0.05, 0.5);
        deathFactor = saturate(1.0 - asfloat(hdr.Reserved0) / max(1e-4, deathFadeDuration));
    }

    bool taperWidth = (u_RibbonFlags & 1u) != 0u;
    bool fadeAlpha  = (u_RibbonFlags & 2u) != 0u;
    bool isAxial    = (u_RibbonFlags & 4u) != 0u;
    bool isWrapUV   = (u_RibbonFlags & 8u) != 0u;
    float maxMiter  = max(1.0, u_MaxMiterRatio);
    float invNm1    = 1.0 / float(n - 1u);

    float3 prevTangent = float3(0.0, 1.0, 0.0);
    for (uint k = 0u; k < n; ++k) {
        uint rkCur = (hdr.Head + M - n + k) % M;
        VFXGpuRibbonSample curS = g_RibbonSamples[sampleBase + rkCur];

        float3 tangent = float3(0.0, 1.0, 0.0);
        float miterScale = 1.0;
        if (k == 0u) {
            uint rkNext = (hdr.Head + M - n + 1u) % M;
            tangent = SafeNormalizeFallback(g_RibbonSamples[sampleBase + rkNext].Position - curS.Position, prevTangent);
        } else if (k + 1u == n) {
            uint rkPrev = (hdr.Head + M - n + k - 1u) % M;
            tangent = SafeNormalizeFallback(curS.Position - g_RibbonSamples[sampleBase + rkPrev].Position, prevTangent);
        } else {
            uint rkPrev = (hdr.Head + M - n + k - 1u) % M;
            uint rkNext = (hdr.Head + M - n + k + 1u) % M;
            float3 tIn = SafeNormalizeFallback(curS.Position - g_RibbonSamples[sampleBase + rkPrev].Position, prevTangent);
            float3 tOut = SafeNormalizeFallback(g_RibbonSamples[sampleBase + rkNext].Position - curS.Position, tIn);
            float3 avg = tIn + tOut;
            float avgLenSq = dot(avg, avg);
            if (avgLenSq > 1e-8) {
                tangent = avg * rsqrt(avgLenSq);
                float halfCosSq = clamp(0.5 * (1.0 + dot(tIn, tOut)), 0.05, 1.0);
                miterScale = clamp(rsqrt(halfCosSq), 1.0, maxMiter);
            } else {
                tangent = tIn;
                miterScale = maxMiter;
            }
        }
        prevTangent = tangent;

        float uStrip = float(k) * invNm1;
        float widthTaper = taperWidth ? (0.15 + 0.85 * uStrip) : 1.0;
        float sampleAge = max(0.0, u_CurrentTime - curS.SpawnTime);
        float ageFade = saturate(1.0 - sampleAge / maxLife);
        float tailAlpha = (fadeAlpha ? uStrip : 1.0) * ageFade * deathFactor;
        float effHalfWidth = curS.BaseHalfWidth * widthTaper * miterScale;
        float vCoord = isWrapUV ? (curS.ArcDist * u_InvUVTileLength) : uStrip;

        uint segFlags = 0u;
        if (k == 0u) segFlags |= 1u;
        if (k + 1u == n) segFlags |= 2u;
        if (isAxial) segFlags |= 4u;

        VFXRibbonNode node;
        node.Position = curS.Position;
        node.HalfWidth = effHalfWidth;
        node.Tangent = tangent;
        node.VCoord = vCoord;
        node.ColorRG_Half = curS.ColorRG_Half;
        node.ColorBA_Half = curS.ColorBA_Half;
        node.AgeAndFade_Half2 = (curS.SampleFlags & 0xFFFFu) | ((f32tof16(tailAlpha) & 0xFFFFu) << 16u);
        node.SegmentFlags = segFlags;
        g_RibbonNodes[baseNode + k] = node;
    }

    for (uint sIdx = 0u; sIdx + 1u < n; ++sIdx) {
        uint v00 = (baseNode + sIdx) * 2u + 0u;
        uint v01 = (baseNode + sIdx) * 2u + 1u;
        uint v10 = (baseNode + sIdx + 1u) * 2u + 0u;
        uint v11 = (baseNode + sIdx + 1u) * 2u + 1u;
        uint outBase = baseIndex + sIdx * 6u;
        g_RibbonIndices[outBase + 0u] = v00;
        g_RibbonIndices[outBase + 1u] = v01;
        g_RibbonIndices[outBase + 2u] = v11;
        g_RibbonIndices[outBase + 3u] = v11;
        g_RibbonIndices[outBase + 4u] = v10;
        g_RibbonIndices[outBase + 5u] = v00;
    }
}

[numthreads(1, 1, 1)]
void FinalizeRibbonIndirectCS(uint3 tid : SV_DispatchThreadID) {
    uint M = clamp(u_MaxNodesPerTrail, 2u, 64u);
    uint maxTotalIndices = u_PoolCapacity * (M - 1u) * 6u;
    uint totalIdx = min(g_RibbonCounters[2], maxTotalIndices);

    DrawIndexedCommand cmd;
    cmd.indexNum = totalIdx;
    cmd.instanceNum = (totalIdx > 0u) ? 1u : 0u;
    cmd.baseIndex = 0u;
    cmd.baseVertex = 0;
    cmd.baseInstance = 0u;
    g_IndirectArgs[0] = cmd;
}
