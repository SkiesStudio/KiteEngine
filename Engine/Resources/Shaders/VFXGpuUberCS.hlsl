// =============================================================================
// Kite Engine - VFXGpuUberCS.hlsl
// SM 6.0 Bounded GPU Compute Simulation Shader (D3D12 DXIL & Vulkan SPIR-V)
// Zero Push Constants (256B Root Descriptor CBV at b0, space0)
// Guarantees AliveCount + FreeCount == PoolCapacity at every step.
// =============================================================================

#include "VFXHashPRNG.hlsli"
#include "WindCommon.hlsli"
#include "VFXSimParityCommon.hlsli"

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

struct VFXGpuBridgeSpawn {
    float3 Position;
    float  Scale;
    float3 Velocity;
    uint   SeedSalt;
    float4 Color;
};

struct VFXRenderParticle {
    float3 Position;         float ScaleX;
    float3 Velocity;         float ScaleY;
    float  ScaleZ;           uint  QuatSnorm16_XY;
    uint   QuatSnorm16_ZW;   uint  ParticleUID;
    uint   ColorRG_Half;     uint  ColorBA_Half;
    uint   FlipbookFrames16; uint  AgeAndSubBlend_Half2;
};

struct DrawIndexedCommand {
    uint indexNum;
    uint instanceNum;
    uint baseIndex;
    int  baseVertex;
    uint baseInstance;
};

cbuffer VFXGpuUberParams : register(b0, space0) {
    float4x4 u_LocalToWorld;
    float4   u_ConstantAccelAndGravity; // xyz = ConstAccel, w = Gravity * -9.81
    float4   u_TimeAndDrag;             // x = dt, y = simTime, z = drag, w = emissionRate
    float4   u_Ranges0;                 // x = lifeMin, y = lifeMax, z = speedMin, w = speedMax
    float4   u_Ranges1;                 // x = startSizeMin, y = startSizeMax, z = endSizeMin, w = endSizeMax
    float4   u_RotRanges;               // x = startRotMin, y = startRotMax, z = angVelMin, w = angVelMax
    float4   u_StartColor;
    float4   u_EndColor;
    float4   u_ShapeParams;             // x = radius/ext.x, y = radius/ext.y, z = coneAngle/ext.z, w = lineLength
    float4   u_ShapeDirAndSurface;      // xyz = direction, w = surfaceOnly
    uint4    u_CountsAndSeed;           // x = capacity, y = pendingRateSpawns, z = instanceSeed, w = emitterSalt
    uint4    u_FlagsAndBridge;          // x = simSpace(1=Local), y = shapeType, z = bridgeSpawnCount, w = simFlags
    uint4    u_IndirectAndFlipbook;     // x = drawIndexCount, y = totalFrames, z = animCycles1000, w = flipbookPacked
    uint4    u_BridgeSliceAndReserved;  // x = bridgeSpawnOffset, y = exposedParamCount
    float4   u_VFXExposedParams[16];
    uint4    u_CurveLutRows0;
    uint4    u_CurveLutRows1;
    uint4    u_CurveLutMeta;
    float4   u_CurlNoiseParams0;
    float4   u_CurlNoiseScrollAndOctaves;
    float4   u_PrevEmitterPosAndDistance;
    float4   u_LwcOriginShiftAndBuoyancy;
    float4   u_OrbitalVelAndRadial;
    float4   u_OrbitalCenterAndFlags;
    float4   u_EmitterWorldVelocityAndFlags;
    float4   u_EmitterWindAndInfluence;
    uint4    u_CollisionAndEventMeta; // x=ColOff, y=ColCnt, z=ColFlags, w=PackedEvCh(D|C|B|L)
    float4   u_CollisionParams0;      // Restitution, Friction, MinBounceSpeed, ParticleRadius
    float4   u_CollisionParams1;      // FloorHeight, DepthThickness, SubEmitterVelScale, Reserved
    uint4    u_EventSubEmitterMeta;   // x=EmitCountPerEvent, y=EventFlags, z=Reserved, w=Reserved
    float4   u_VectorFieldBoundsMinAndIntensity;
    float4   u_VectorFieldBoundsMaxAndTightness;
    float4   u_VectorFieldScaleAndReserved;
    float4   u_VectorFieldOffsetAndReserved;
    uint4    u_VectorFieldMeta;
    uint4    u_MeshSurfaceMeta;           // x=TriCount, y=Flags(b0=Static,b1=Skinned,b2=Morph,b3=DQS,b4=Hybrid), z=CurrPaletteOffset, w=JointCount
    uint4    u_MeshSurfaceMorph;          // x=MorphDeltaBase, y=MorphActiveWeightOff, z=MorphActiveCnt, w=SkinFlags
    float4   u_MeshSurfaceScaleAndHybrid; // xyz=Scale, w=HybridDQSBlendFactor
    float4   u_ReservedM39[8];
};

struct VFXGpuMeshAliasEntry {
    float ProbThreshold;
    uint  AliasIndex;
    uint  I0;
    uint  I1;
    uint  I2;
    uint  Flags;
    uint  Pad0;
    uint  Pad1;
};

struct VFXGpuMeshSurfaceVertex {
    float3 Position;
    float  Pad0;
    float3 Normal;
    float  Pad1;
};

struct VFXGpuSkeletalVertex {
    float3 Position;
    uint   NormalOctXY;
    uint   TangentOctXY;
    uint   UV0_Half2;
    uint   ColorRGBA8;
    uint   JointIndices01;
    uint   JointIndices23;
    uint   JointWeightsUnorm8x4;
    uint   UV1_Half2;
    uint   MorphVertexIndexOrAux;
};

struct VFXMorphCSRDelta {
    float3 DeltaPos;
    uint   TargetIndexAndFlags;
    uint   DeltaNormalXY;
    uint   DeltaNormalZTangentX;
    uint   DeltaTangentYZ;
    uint   Reserved;
};

struct VFXMorphActiveWeight {
    uint  TargetIndex;
    float CurrWeight;
    float PrevWeight;
    uint  Reserved;
};

RWStructuredBuffer<VFXGpuParticleState> g_StateBuffer     : register(u0, space1);
RWStructuredBuffer<uint>                g_FreeStack       : register(u1, space1);
RWStructuredBuffer<uint>                g_FreeCount       : register(u2, space1);
RWStructuredBuffer<uint>                g_AliveA          : register(u3, space1);
RWStructuredBuffer<uint>                g_AliveB          : register(u4, space1);
RWStructuredBuffer<uint>                g_Counters        : register(u5, space1);
RWStructuredBuffer<VFXRenderParticle>   g_RenderParticles : register(u6, space1);
RWStructuredBuffer<DrawIndexedCommand>  g_IndirectArgs    : register(u7, space1);
RWStructuredBuffer<uint>                g_SimDispatchArgs : register(u8, space1); // Used ONLY by InitPoolCS/PrepareTickCS/ReserveSpawnCS

StructuredBuffer<VFXGpuBridgeSpawn>   g_BridgeSpawns     : register(t0, space2);
StructuredBuffer<VFXGpuForceField>    g_ForceFields      : register(t1, space2);
StructuredBuffer<VFXGpuCollider>      g_Colliders        : register(t2, space2);
StructuredBuffer<VFXGpuEventRecord>   g_PrevEventRing    : register(t3, space2);
Texture2D<float4>                       g_VFXCurveLutAtlas       : register(t4, space2);
Texture2D<float>                        g_PrevSceneDepth         : register(t5, space2);
Texture3D<float4>                       g_VectorField3D          : register(t6, space2);
StructuredBuffer<VFXGpuMeshAliasEntry>    g_MeshSurfaceAlias       : register(t13, space2);
StructuredBuffer<VFXGpuMeshSurfaceVertex> g_MeshSurfaceVertices    : register(t14, space2);
StructuredBuffer<VFXGpuSkeletalVertex>    g_SkeletalSourceVertices : register(t15, space2);
cbuffer VFXGpuFrameSimCB : register(b8, space2) {
    float4x4 u_DepthPrevViewProj;
    float4x4 u_DepthPrevInvViewProj;
    float4x4 u_DepthPrevProj;
    float4   u_DepthDimsAndFlags;   // x=W, y=H, z=1/W, w=1/H
    float4   u_DepthCamPosAndFlags; // xyz=prevCamPosRel, w=depthValid(>0.5)
    uint4    u_EventRingConfig;     // x=MaxChannels, y=EventsPerChannel, z=ResetCountersFlag, w=Reserved
    float4   u_FrameSimPad;
};
SamplerState                            g_VFXLutSampler          : register(s0, space2);
SamplerState                            g_VFXPointSampler        : register(s1, space2);
SamplerState                            g_VFXWrapSampler         : register(s2, space2);
RWStructuredBuffer<VFXGpuEventRecord>   g_CurrEventRing          : register(u10, space2);
RWStructuredBuffer<VFXGpuEventRecord>   g_NextEventRing          : register(u11, space2);
RWStructuredBuffer<uint>                g_EventCounters          : register(u12, space2);

StructuredBuffer<float4>                g_SkinBonePalette        : register(t0, space6);
StructuredBuffer<VFXMorphCSRDelta>      g_MorphDeltaArena        : register(t1, space6);
StructuredBuffer<VFXMorphActiveWeight>  g_MorphActiveWeights     : register(t2, space6);

float3 VFXWorldToLocalPos(float3 pWS) {
    float3 t = float3(u_LocalToWorld[0][3], u_LocalToWorld[1][3], u_LocalToWorld[2][3]);
    float3 d = pWS - t;
    float3 c0 = float3(u_LocalToWorld[0][0], u_LocalToWorld[1][0], u_LocalToWorld[2][0]);
    float3 c1 = float3(u_LocalToWorld[0][1], u_LocalToWorld[1][1], u_LocalToWorld[2][1]);
    float3 c2 = float3(u_LocalToWorld[0][2], u_LocalToWorld[1][2], u_LocalToWorld[2][2]);
    return float3(
        dot(d, c0) / max(dot(c0, c0), 1e-8),
        dot(d, c1) / max(dot(c1, c1), 1e-8),
        dot(d, c2) / max(dot(c2, c2), 1e-8));
}

float3 VFXWorldToLocalDir(float3 vWS) {
    float3 c0 = float3(u_LocalToWorld[0][0], u_LocalToWorld[1][0], u_LocalToWorld[2][0]);
    float3 c1 = float3(u_LocalToWorld[0][1], u_LocalToWorld[1][1], u_LocalToWorld[2][1]);
    float3 c2 = float3(u_LocalToWorld[0][2], u_LocalToWorld[1][2], u_LocalToWorld[2][2]);
    return float3(
        dot(vWS, c0) / max(dot(c0, c0), 1e-8),
        dot(vWS, c1) / max(dot(c1, c1), 1e-8),
        dot(vWS, c2) / max(dot(c2, c2), 1e-8));
}

float VFXGetLocalToWorldMaxScale() {
    float3 c0 = float3(u_LocalToWorld[0][0], u_LocalToWorld[1][0], u_LocalToWorld[2][0]);
    float3 c1 = float3(u_LocalToWorld[0][1], u_LocalToWorld[1][1], u_LocalToWorld[2][1]);
    float3 c2 = float3(u_LocalToWorld[0][2], u_LocalToWorld[1][2], u_LocalToWorld[2][2]);
    return max(length(c0), max(length(c1), length(c2)));
}

void VFXEmitGpuEventCurr(uint channel, uint probByte, uint subStream,
                         float3 posWS, float3 velWS, uint seedUID, float4 col) {
    if (channel >= u_EventRingConfig.x || probByte == 0u) return;
    if (probByte < 255u) {
        float roll = VFXRandFloat01(u_CountsAndSeed.z, u_CountsAndSeed.w, seedUID, VFX_SALT_SUB_EMITTER_PROB, subStream);
        if (roll > (float(probByte) / 255.0)) return;
    }
    uint evIdx = 0u;
    InterlockedAdd(g_EventCounters[channel], 1u, evIdx);
    uint evCap = max(1u, u_EventRingConfig.y);
    if (evIdx < evCap) {
        VFXGpuEventRecord rec;
        rec.Position = posWS;
        rec.Scale = 1.0;
        rec.Velocity = velWS;
        rec.SeedSalt = seedUID ^ 0xA3C59AC3u ^ (subStream * 0x9E3779B9u);
        rec.Color = col;
        g_CurrEventRing[channel * evCap + evIdx] = rec;
    }
}

void VFXEmitGpuEventNext(uint channel, uint probByte, uint subStream,
                         float3 posWS, float3 velWS, uint seedUID, float4 col) {
    if (channel >= u_EventRingConfig.x || probByte == 0u) return;
    if (probByte < 255u) {
        float roll = VFXRandFloat01(u_CountsAndSeed.z, u_CountsAndSeed.w, seedUID, VFX_SALT_SUB_EMITTER_PROB, subStream);
        if (roll > (float(probByte) / 255.0)) return;
    }
    uint evIdx = 0u;
    InterlockedAdd(g_EventCounters[128u + channel], 1u, evIdx);
    uint evCap = max(1u, u_EventRingConfig.y);
    if (evIdx < evCap) {
        VFXGpuEventRecord rec;
        rec.Position = posWS;
        rec.Scale = 1.0;
        rec.Velocity = velWS;
        rec.SeedSalt = seedUID ^ 0xA3C59AC3u ^ (subStream * 0x9E3779B9u);
        rec.Color = col;
        g_NextEventRing[channel * evCap + evIdx] = rec;
    }
}

float4 VFXSampleLutRow(uint rowIdx, float t) {
    float w = max(2.0, float(u_CurveLutMeta.x));
    float h = max(1.0, float(u_CurveLutMeta.y));
    float u = (0.5 + saturate(t) * (w - 1.0)) / w;
    float v = (float(rowIdx) + 0.5) / h;
    return g_VFXCurveLutAtlas.SampleLevel(g_VFXLutSampler, float2(u, v), 0.0);
}

float3 VFXTransformVecSpace(float3 vec, bool vecIsLocal, bool simIsLocal) {
    if (vecIsLocal == simIsLocal) return vec;
    float3 c0 = normalize(float3(u_LocalToWorld[0][0], u_LocalToWorld[1][0], u_LocalToWorld[2][0]) + float3(1e-8, 0.0, 0.0));
    float3 c1 = normalize(float3(u_LocalToWorld[0][1], u_LocalToWorld[1][1], u_LocalToWorld[2][1]) + float3(0.0, 1e-8, 0.0));
    float3 c2 = normalize(float3(u_LocalToWorld[0][2], u_LocalToWorld[1][2], u_LocalToWorld[2][2]) + float3(0.0, 0.0, 1e-8));
    if (vecIsLocal) {
        return c0 * vec.x + c1 * vec.y + c2 * vec.z;
    }
    return float3(dot(vec, c0), dot(vec, c1), dot(vec, c2));
}

float3 VFXSampleVectorField(float3 simPos, bool isLocalSim) {
    if ((u_VectorFieldMeta.x & 1u) == 0u) return float3(0.0, 0.0, 0.0);
    bool vfLocal = (u_VectorFieldMeta.x & 2u) != 0u;
    bool vfTiled = (u_VectorFieldMeta.x & 4u) != 0u;
    float3 samplePos = simPos;
    if (vfLocal && !isLocalSim) {
        samplePos = VFXWorldToLocalPos(simPos);
    } else if (!vfLocal && isLocalSim) {
        samplePos = mul(u_LocalToWorld, float4(simPos, 1.0)).xyz;
    }
    float3 vfScale = max(u_VectorFieldScaleAndReserved.xyz, float3(1e-5, 1e-5, 1e-5));
    float3 normPos = (samplePos - u_VectorFieldOffsetAndReserved.xyz) / vfScale;
    float3 bMin = u_VectorFieldBoundsMinAndIntensity.xyz;
    float3 bMax = u_VectorFieldBoundsMaxAndTightness.xyz;
    float3 extent = max(bMax - bMin, float3(1e-5, 1e-5, 1e-5));
    float3 uvw = (normPos - bMin) / extent;
    float3 sampled = float3(0.0, 0.0, 0.0);
    if (vfTiled) {
        uvw = frac(uvw);
        sampled = g_VectorField3D.SampleLevel(g_VFXWrapSampler, uvw, 0.0).xyz;
    } else {
        if (any(uvw < 0.0) || any(uvw > 1.0)) return float3(0.0, 0.0, 0.0);
        sampled = g_VectorField3D.SampleLevel(g_VFXLutSampler, uvw, 0.0).xyz;
    }
    return VFXTransformVecSpace(sampled * u_VectorFieldBoundsMinAndIntensity.w, vfLocal, isLocalSim);
}

uint PackHalf2(float2 v) {
    uint lo = f32tof16(v.x) & 0xFFFFu;
    uint hi = f32tof16(v.y) & 0xFFFFu;
    return lo | (hi << 16u);
}

uint PackSnorm16Pair(float a, float b) {
    int qa = int(round(clamp(a, -1.0, 1.0) * 32767.0));
    int qb = int(round(clamp(b, -1.0, 1.0) * 32767.0));
    return (uint(qa) & 0xFFFFu) | ((uint(qb) & 0xFFFFu) << 16u);
}

VFXRenderParticle PackRenderParticle(VFXGpuParticleState s) {
    float normAge = clamp(s.Age / max(s.Lifetime, 1e-4), 0.0, 1.0);
    float size = (((u_FlagsAndBridge.w & 1u) != 0u) ? lerp(s.StartSize, s.EndSize, normAge) : s.StartSize);
    if ((u_FlagsAndBridge.w & 1u) != 0u && u_CurveLutRows0.x != 0xFFFFFFFFu) {
        float fracSize = VFXRandFloat01(u_CountsAndSeed.z, u_CountsAndSeed.w, s.SeedUID, VFX_SALT_SIZE_CURVE_FRAC, 0u);
        float2 szPair = VFXSampleLutRow(u_CurveLutRows0.x, normAge).xy;
        size *= lerp(szPair.x, szPair.y, fracSize);
    }
    size = max(size, 0.0);

    float4 col = s.StartColor;
    if ((u_FlagsAndBridge.w & 2u) != 0u) {
        if (u_CurveLutRows0.y != 0xFFFFFFFFu) {
            col = s.StartColor * VFXSampleLutRow(u_CurveLutRows0.y, normAge);
        } else {
            col = lerp(s.StartColor, float4(u_EndColor.rgb * (s.StartColor.rgb / max(u_StartColor.rgb, float3(1e-4, 1e-4, 1e-4))), u_EndColor.a), normAge);
            if (max(u_StartColor.r, max(u_StartColor.g, u_StartColor.b)) <= 1e-4) {
                col = lerp(s.StartColor, u_EndColor, normAge);
            }
        }
    }
    if ((u_FlagsAndBridge.w & 2048u) != 0u && u_CurveLutRows0.z != 0xFFFFFFFFu) {
        float fracAlpha = VFXRandFloat01(u_CountsAndSeed.z, u_CountsAndSeed.w, s.SeedUID, VFX_SALT_ALPHA_CURVE_FRAC, 0u);
        float2 alPair = VFXSampleLutRow(u_CurveLutRows0.z, normAge).xy;
        col.a *= lerp(alPair.x, alPair.y, fracAlpha);
    }

    float halfRot = s.Rotation * 0.5;
    float qz = sin(halfRot);
    float qw = cos(halfRot);

    uint totalFrames = max(1u, u_IndirectAndFlipbook.y);
    float animCycles = float(u_IndirectAndFlipbook.z) * 0.001;
    bool clampFlip = (u_IndirectAndFlipbook.w & (1u << 16u)) != 0u;
    float rawFrame = normAge * animCycles * float(totalFrames);
    float fFrame = clampFlip ? clamp(rawFrame, 0.0, float(totalFrames - 1u)) : fmod(max(rawFrame, 0.0), float(totalFrames));
    uint frame0 = min(uint(floor(fFrame)), totalFrames - 1u);
    uint frame1 = clampFlip ? min(frame0 + 1u, totalFrames - 1u) : ((frame0 + 1u) % totalFrames);
    float subBlend = frac(fFrame);

    VFXRenderParticle rp;
    rp.Position = s.Position;
    rp.ScaleX = size;
    rp.Velocity = s.Velocity;
    rp.ScaleY = size;
    rp.ScaleZ = size;
    rp.QuatSnorm16_XY = PackSnorm16Pair(0.0, 0.0);
    rp.QuatSnorm16_ZW = PackSnorm16Pair(qz, qw);
    rp.ParticleUID = s.SeedUID;
    rp.ColorRG_Half = PackHalf2(col.rg);
    rp.ColorBA_Half = PackHalf2(col.ba);
    rp.FlipbookFrames16 = (frame0 & 0xFFFFu) | ((frame1 & 0xFFFFu) << 16u);
    rp.AgeAndSubBlend_Half2 = PackHalf2(float2(s.Age, subBlend));
    return rp;
}

void BuildBasis(float3 n, out float3 t, out float3 b) {
    float3 up = (abs(n.y) < 0.999) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

float2 VFXUnpackSnorm16x2(uint packed) {
    int lo = int(packed << 16) >> 16;
    int hi = int(packed) >> 16;
    return clamp(float2(float(lo), float(hi)) / 32767.0, -1.0, 1.0);
}

float3 VFXDecodeOctahedral(float2 oct) {
    float3 n = float3(oct.x, oct.y, 1.0 - abs(oct.x) - abs(oct.y));
    float t = max(-n.z, 0.0);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    float lenSq = dot(n, n);
    return (lenSq > 1e-12) ? (n * rsqrt(lenSq)) : float3(0.0, 1.0, 0.0);
}

float4 VFXUnpackUnorm8x4(uint packed) {
    return float4(
        float((packed >> 0u) & 0xFFu),
        float((packed >> 8u) & 0xFFu),
        float((packed >> 16u) & 0xFFu),
        float((packed >> 24u) & 0xFFu)) / 255.0;
}

float VFXLookupActiveMorphWeight(uint targetIndex) {
    uint count = min(u_MeshSurfaceMorph.z, 32u);
    uint lo = 0u;
    uint hi = count;
    while (lo < hi) {
        uint mid = (lo + hi) >> 1u;
        VFXMorphActiveWeight entry = g_MorphActiveWeights[u_MeshSurfaceMorph.y + mid];
        if (entry.TargetIndex == targetIndex) return entry.CurrWeight;
        if (entry.TargetIndex < targetIndex) lo = mid + 1u;
        else hi = mid;
    }
    return 0.0;
}

float3 VFXQuatRotate(float4 q, float3 v) {
    float3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

float3 VFXDualQuatTranslation(float4 qr, float4 qd) {
    return 2.0 * (-qd.w * qr.xyz + qr.w * qd.xyz + cross(qr.xyz, qd.xyz));
}

void VFXLoadSkinRows(uint paletteOffset, uint jointCount, uint jointIndex,
                     out float4 r0, out float4 r1, out float4 r2) {
    uint clamped = (jointCount > 0u) ? min(jointIndex, jointCount - 1u) : 0u;
    uint baseIdx = (paletteOffset + clamped) * 3u;
    r0 = g_SkinBonePalette[baseIdx + 0u];
    r1 = g_SkinBonePalette[baseIdx + 1u];
    r2 = g_SkinBonePalette[baseIdx + 2u];
}

void VFXEvalSkinnedSurfaceVertex(uint vIdx, out float3 outPos, out float3 outNormal) {
    VFXGpuSkeletalVertex sv = g_SkeletalSourceVertices[vIdx];
    float3 pos = sv.Position;
    float3 nrm = VFXDecodeOctahedral(VFXUnpackSnorm16x2(sv.NormalOctXY));

    uint skinFlags = u_MeshSurfaceMorph.w;
    if ((u_MeshSurfaceMeta.y & 4u) != 0u && (skinFlags & 4u) != 0u && u_MeshSurfaceMorph.z > 0u) {
        uint spanCount = (sv.MorphVertexIndexOrAux >> 24u) & 0xFFu;
        uint spanStart = u_MeshSurfaceMorph.x + (sv.MorphVertexIndexOrAux & 0x00FFFFFFu);
        float3 deltaPos = float3(0.0, 0.0, 0.0);
        float3 deltaNrm = float3(0.0, 0.0, 0.0);
        bool anyNrm = false;
        for (uint mi = 0u; mi < spanCount; ++mi) {
            VFXMorphCSRDelta d = g_MorphDeltaArena[spanStart + mi];
            uint tid = d.TargetIndexAndFlags & 0xFFFFu;
            float w = VFXLookupActiveMorphWeight(tid);
            if (abs(w) > 1e-6) {
                deltaPos += d.DeltaPos * w;
                if ((d.TargetIndexAndFlags & (1u << 16u)) != 0u) {
                    float2 nxy = VFXUnpackSnorm16x2(d.DeltaNormalXY) * 2.0;
                    float2 nzt = VFXUnpackSnorm16x2(d.DeltaNormalZTangentX) * 2.0;
                    deltaNrm += float3(nxy.x, nxy.y, nzt.x) * w;
                    anyNrm = true;
                }
            }
        }
        pos += deltaPos;
        if (anyNrm) {
            float3 nn = nrm + deltaNrm;
            float nLenSq = dot(nn, nn);
            if (nLenSq > 1e-12) nrm = nn * rsqrt(nLenSq);
        }
    }

    uint paletteOffset = u_MeshSurfaceMeta.z;
    uint jointCount = u_MeshSurfaceMeta.w;
    uint4 jIdx = uint4(
        sv.JointIndices01 & 0xFFFFu,
        sv.JointIndices01 >> 16u,
        sv.JointIndices23 & 0xFFFFu,
        sv.JointIndices23 >> 16u);
    float4 jW = VFXUnpackUnorm8x4(sv.JointWeightsUnorm8x4);
    float wSum = jW.x + jW.y + jW.z + jW.w;
    bool skinEnabled = ((skinFlags & 2u) != 0u) && (jointCount > 0u) && (wSum > 1e-6);
    if (!skinEnabled) {
        outPos = pos;
        outNormal = nrm;
        return;
    }

    float4 w = jW / wSum;
    uint dqsFlags = skinFlags & 48u;
    if (dqsFlags == 0u) {
        float4 r0 = float4(0.0, 0.0, 0.0, 0.0), r1 = r0, r2 = r0;
        [unroll]
        for (uint bi = 0u; bi < 4u; ++bi) {
            if (w[bi] > 0.0) {
                float4 jr0, jr1, jr2;
                VFXLoadSkinRows(paletteOffset, jointCount, jIdx[bi], jr0, jr1, jr2);
                r0 += jr0 * w[bi];
                r1 += jr1 * w[bi];
                r2 += jr2 * w[bi];
            }
        }
        float4 p4 = float4(pos, 1.0);
        outPos = float3(dot(r0, p4), dot(r1, p4), dot(r2, p4));
        float3 sn = float3(dot(r0.xyz, nrm), dot(r1.xyz, nrm), dot(r2.xyz, nrm));
        float snLenSq = dot(sn, sn);
        outNormal = (snLenSq > 1e-12) ? (sn * rsqrt(snLenSq)) : nrm;
        return;
    }

    float4 qRef = float4(0.0, 0.0, 0.0, 1.0);
    bool hasRef = false;
    float4 qr = float4(0.0, 0.0, 0.0, 0.0);
    float4 qd = float4(0.0, 0.0, 0.0, 0.0);
    float3 sc = float3(0.0, 0.0, 0.0);
    float blendAlpha = 0.0;
    [unroll]
    for (uint di = 0u; di < 4u; ++di) {
        if (w[di] > 0.0) {
            float4 jqr, jqd, jsc;
            VFXLoadSkinRows(paletteOffset, jointCount, jIdx[di], jqr, jqd, jsc);
            if (!hasRef) { qRef = jqr; hasRef = true; }
            else if (dot(qRef, jqr) < 0.0) { jqr = -jqr; jqd = -jqd; }
            qr += jqr * w[di];
            qd += jqd * w[di];
            sc += jsc.xyz * w[di];
            blendAlpha += jsc.w * w[di];
        }
    }
    float qrLenSq = dot(qr, qr);
    float invLen = (qrLenSq > 1e-12) ? rsqrt(qrLenSq) : 1.0;
    qr = (qrLenSq > 1e-12) ? (qr * invLen) : float4(0.0, 0.0, 0.0, 1.0);
    qd *= invLen;
    qd -= qr * dot(qr, qd);
    float3 posDQS = VFXQuatRotate(qr, pos * sc) + VFXDualQuatTranslation(qr, qd);
    float3 nrmDQS = VFXQuatRotate(qr, nrm);
    if ((skinFlags & 32u) == 0u) {
        outPos = posDQS;
        float nl = dot(nrmDQS, nrmDQS);
        outNormal = (nl > 1e-12) ? (nrmDQS * rsqrt(nl)) : nrm;
        return;
    }
    float3 posLBS = float3(0.0, 0.0, 0.0);
    float3 nrmLBS = float3(0.0, 0.0, 0.0);
    [unroll]
    for (uint hi = 0u; hi < 4u; ++hi) {
        if (w[hi] > 0.0) {
            float4 jr0, jr1, jr2;
            VFXLoadSkinRows(paletteOffset, jointCount, jIdx[hi], jr0, jr1, jr2);
            posLBS += (VFXQuatRotate(jr0, pos * jr2.xyz) + VFXDualQuatTranslation(jr0, jr1)) * w[hi];
            nrmLBS += VFXQuatRotate(jr0, nrm) * w[hi];
        }
    }
    outPos = lerp(posLBS, posDQS, saturate(blendAlpha));
    float3 bn = lerp(nrmLBS, nrmDQS, saturate(blendAlpha));
    float bnl = dot(bn, bn);
    outNormal = (bnl > 1e-12) ? (bn * rsqrt(bnl)) : nrm;
}

void SampleEmitterShape(uint seed, uint emitterSalt, uint uid, out float3 outOffset, out float3 outDir) {
    uint shapeType = u_FlagsAndBridge.y;
    float3 axis = normalize(u_ShapeDirAndSurface.xyz);
    bool surfaceOnly = u_ShapeDirAndSurface.w > 0.5;
    outOffset = float3(0.0, 0.0, 0.0);
    outDir = axis;

    if (shapeType == 0u) {
        outDir = axis;
    } else if (shapeType == 1u) {
        float3 d = VFXRandUnitVector(seed, emitterSalt, uid, VFX_SALT_SHAPE, 1u);
        float rScale = surfaceOnly ? 1.0 : pow(VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 2u), 1.0 / 3.0);
        outOffset = d * (u_ShapeParams.x * rScale);
        outDir = d;
    } else if (shapeType == 2u) {
        float3 d = VFXRandUnitVector(seed, emitterSalt, uid, VFX_SALT_SHAPE, 3u);
        if (dot(d, axis) < 0.0) d = -d;
        float rScale = surfaceOnly ? 1.0 : pow(VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 4u), 1.0 / 3.0);
        outOffset = d * (u_ShapeParams.x * rScale);
        outDir = d;
    } else if (shapeType == 3u) {
        float3 u = float3(
            VFXRandRange(-1.0, 1.0, seed, emitterSalt, uid, VFX_SALT_SHAPE, 5u),
            VFXRandRange(-1.0, 1.0, seed, emitterSalt, uid, VFX_SALT_SHAPE, 6u),
            VFXRandRange(-1.0, 1.0, seed, emitterSalt, uid, VFX_SALT_SHAPE, 7u));
        outOffset = u * (u_ShapeParams.xyz * 0.5);
        outDir = axis;
    } else if (shapeType == 4u) {
        float3 t, b;
        BuildBasis(axis, t, b);
        float phi = VFXRandRange(0.0, 6.28318530718, seed, emitterSalt, uid, VFX_SALT_SHAPE, 8u);
        float rad = surfaceOnly ? u_ShapeParams.x : (u_ShapeParams.x * sqrt(VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 9u)));
        float cosTheta = lerp(cos(clamp(u_ShapeParams.z, 0.0, 1.56)), 1.0, VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 10u));
        float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
        outOffset = (cos(phi) * t + sin(phi) * b) * rad;
        outDir = normalize(axis * cosTheta + (cos(phi) * t + sin(phi) * b) * sinTheta);
    } else if (shapeType == 5u) {
        float s = VFXRandRange(-0.5, 0.5, seed, emitterSalt, uid, VFX_SALT_SHAPE, 11u);
        outOffset = axis * (s * u_ShapeParams.w);
        outDir = VFXRandUnitVector(seed, emitterSalt, uid, VFX_SALT_SHAPE, 12u);
    } else if (shapeType == 6u) {
        float3 t, b;
        BuildBasis(axis, t, b);
        float phi = VFXRandRange(0.0, 6.28318530718, seed, emitterSalt, uid, VFX_SALT_SHAPE, 13u);
        float rad = surfaceOnly ? u_ShapeParams.x : (u_ShapeParams.x * sqrt(VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 14u)));
        outOffset = (cos(phi) * t + sin(phi) * b) * rad;
        outDir = axis;
    } else if (shapeType == 7u) {
        uint triCount = u_MeshSurfaceMeta.x;
        uint msFlags = u_MeshSurfaceMeta.y;
        if (triCount > 0u && ((msFlags & 3u) != 0u)) {
            float uTri  = VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 15u);
            float uCoin = VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 16u);
            float b1    = VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 17u);
            float b2    = VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 18u);
            uint bucket = min(triCount - 1u, uint(clamp(uTri, 0.0, 0.9999999) * float(triCount)));
            VFXGpuMeshAliasEntry bEntry = g_MeshSurfaceAlias[bucket];
            uint chosenIdx = (uCoin < bEntry.ProbThreshold) ? bucket : bEntry.AliasIndex;
            VFXGpuMeshAliasEntry chosen = g_MeshSurfaceAlias[min(chosenIdx, triCount - 1u)];

            float3 p0 = float3(0.0, 0.0, 0.0), p1 = p0, p2 = p0;
            float3 n0 = float3(0.0, 1.0, 0.0), n1 = n0, n2 = n0;
            if ((msFlags & 2u) != 0u) {
                VFXEvalSkinnedSurfaceVertex(chosen.I0, p0, n0);
                VFXEvalSkinnedSurfaceVertex(chosen.I1, p1, n1);
                VFXEvalSkinnedSurfaceVertex(chosen.I2, p2, n2);
            } else {
                VFXGpuMeshSurfaceVertex v0 = g_MeshSurfaceVertices[chosen.I0];
                VFXGpuMeshSurfaceVertex v1 = g_MeshSurfaceVertices[chosen.I1];
                VFXGpuMeshSurfaceVertex v2 = g_MeshSurfaceVertices[chosen.I2];
                p0 = v0.Position; n0 = v0.Normal;
                p1 = v1.Position; n1 = v1.Normal;
                p2 = v2.Position; n2 = v2.Normal;
            }
            float sqrtU1 = sqrt(clamp(b1, 0.0, 1.0));
            float bu = 1.0 - sqrtU1;
            float bv = clamp(b2, 0.0, 1.0) * sqrtU1;
            float bw = 1.0 - bu - bv;
            outOffset = (bu * p0 + bv * p1 + bw * p2) * u_MeshSurfaceScaleAndHybrid.xyz;
            if ((chosen.Flags & 1u) != 0u) {
                float3 interpN = bu * n0 + bv * n1 + bw * n2;
                float nLenSq = dot(interpN, interpN);
                if (nLenSq > 1e-8) {
                    outDir = interpN * rsqrt(nLenSq);
                    return;
                }
            }
            float3 fn = cross(p1 - p0, p2 - p0);
            float fnLenSq = dot(fn, fn);
            outDir = (fnLenSq > 1e-8) ? (fn * rsqrt(fnLenSq)) : axis;
        }
    }
}

[numthreads(64, 1, 1)]
void PrepareEventRingCS(uint3 tid : SV_DispatchThreadID) {
    uint ch = tid.x;
    if (ch < u_EventRingConfig.x) {
        if (u_EventRingConfig.z != 0u) {
            g_EventCounters[ch] = 0u;
            g_EventCounters[64u + ch] = 0u;
            g_EventCounters[128u + ch] = 0u;
        } else {
            g_EventCounters[64u + ch] = g_EventCounters[128u + ch];
            g_EventCounters[ch] = 0u;
            g_EventCounters[128u + ch] = 0u;
        }
    }
}

[numthreads(64, 1, 1)]
void InitPoolCS(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    uint capacity = u_CountsAndSeed.x;
    if (idx < capacity) {
        VFXGpuParticleState emptyState = (VFXGpuParticleState)0;
        g_StateBuffer[idx] = emptyState;
        g_FreeStack[idx] = (capacity - 1u) - idx;
        g_AliveA[idx] = 0u;
        g_AliveB[idx] = 0u;
    }
    if (idx == 0u) {
        g_FreeCount[0] = capacity;
        g_FreeCount[1] = 0u;
        g_FreeCount[2] = 1u;
        g_FreeCount[3] = 0u;
        g_Counters[0] = 0u;
        g_Counters[1] = 0u;
        g_Counters[2] = 0u;
        g_Counters[3] = 0u;
        DrawIndexedCommand cmd;
        cmd.indexNum = u_IndirectAndFlipbook.x;
        cmd.instanceNum = 0u;
        cmd.baseIndex = 0u;
        cmd.baseVertex = 0;
        cmd.baseInstance = 0u;
        g_IndirectArgs[0] = cmd;

        g_SimDispatchArgs[0] = 0u;
        g_SimDispatchArgs[1] = 1u;
        g_SimDispatchArgs[2] = 1u;
        g_SimDispatchArgs[3] = 0u;
        g_SimDispatchArgs[4] = 1u;
        g_SimDispatchArgs[5] = 1u;
        g_SimDispatchArgs[6] = 1u;
        g_SimDispatchArgs[7] = 1u;
        g_SimDispatchArgs[8] = 1u;
    }
}

[numthreads(1, 1, 1)]
void PrepareTickCS(uint3 tid : SV_DispatchThreadID) {
    uint prevAlive = min(g_Counters[0], u_CountsAndSeed.x);
    g_Counters[2] = prevAlive; // Update input count
    g_Counters[1] = 0u;        // Compacted output alive count

    g_SimDispatchArgs[0] = (prevAlive + 63u) / 64u;
    g_SimDispatchArgs[1] = 1u;
    g_SimDispatchArgs[2] = 1u;
    g_SimDispatchArgs[3] = 0u;
    g_SimDispatchArgs[4] = 1u;
    g_SimDispatchArgs[5] = 1u;
    g_SimDispatchArgs[6] = max(1u, (prevAlive + 63u) / 64u);
    g_SimDispatchArgs[7] = 1u;
    g_SimDispatchArgs[8] = 1u;
}

#if defined(KITE_VFX_NO_WAVE_INTRINSICS)
groupshared uint s_UpdateDiedFlags[64];
groupshared uint s_UpdateSurvFlags[64];
groupshared uint s_UpdateDiedBase;
groupshared uint s_UpdateSurvBase;
groupshared uint s_SpawnActiveFlags[64];
groupshared uint s_SpawnAliveBase;
#endif

[numthreads(64, 1, 1)]
void UpdateAndCompactCS(uint3 tid : SV_DispatchThreadID, uint gtid : SV_GroupIndex) {
    uint idx = tid.x;
    uint prevAlive = g_Counters[2];
    bool inBounds = (idx < prevAlive);
    uint slot = inBounds ? g_AliveA[idx] : 0xFFFFFFFFu;
    bool valid = inBounds && (slot < u_CountsAndSeed.x);

    bool died = false;
    bool survived = false;
    bool collidedEvent = false;
    float3 colEventPosWS = float3(0.0, 0.0, 0.0);
    float3 colEventVelWS = float3(0.0, 0.0, 0.0);
    bool isLocalSim = (u_FlagsAndBridge.x != 0u);
    VFXGpuParticleState s = (VFXGpuParticleState)0;
    if (valid) {
        s = g_StateBuffer[slot];
        if ((s.AliveFlags & 1u) != 0u) {
            float dt = max(u_TimeAndDrag.x, 0.0);
            s.Age += dt;
            if (s.Age >= s.Lifetime) {
                died = true;
            } else {
                float normAge = clamp(s.Age / max(s.Lifetime, 1e-4), 0.0, 1.0);
                if (!isLocalSim) {
                    s.Position += u_LwcOriginShiftAndBuoyancy.xyz;
                }
                float3 accel = float3(
                    u_ConstantAccelAndGravity.x,
                    u_ConstantAccelAndGravity.y + u_ConstantAccelAndGravity.w + u_LwcOriginShiftAndBuoyancy.w,
                    u_ConstantAccelAndGravity.z);
                if (dot(u_EmitterWindAndInfluence.xyz, u_EmitterWindAndInfluence.xyz) > 1e-10) {
                    accel += (u_EmitterWindAndInfluence.xyz - s.Velocity) * u_EmitterWindAndInfluence.w;
                }
                if ((u_FlagsAndBridge.w & 16u) != 0u) {
                    float windInf = float(u_FlagsAndBridge.w >> 16u) / 4095.0;
                    float3 pWorld = isLocalSim ? mul(u_LocalToWorld, float4(s.Position, 1.0)).xyz : s.Position;
                    float3 windWS = KiteSampleEngineWind(pWorld, g_WindSimTime);
                    float3 windSim = windWS;
                    if (isLocalSim) {
                        float3 c0 = float3(u_LocalToWorld[0][0], u_LocalToWorld[1][0], u_LocalToWorld[2][0]);
                        float3 c1 = float3(u_LocalToWorld[0][1], u_LocalToWorld[1][1], u_LocalToWorld[2][1]);
                        float3 c2 = float3(u_LocalToWorld[0][2], u_LocalToWorld[1][2], u_LocalToWorld[2][2]);
                        windSim = float3(
                            dot(windWS, c0) / max(dot(c0, c0), 1e-6),
                            dot(windWS, c1) / max(dot(c1, c1), 1e-6),
                            dot(windWS, c2) / max(dot(c2, c2), 1e-6));
                    }
                    accel += (windSim - s.Velocity) * windInf;
                }
                uint ffCount = min(u_CurveLutMeta.w, 32u);
                [loop]
                for (uint fi = 0u; fi < ffCount; ++fi) {
                    accel += KiteEvalForceField(g_ForceFields[u_CurveLutMeta.z + fi], s.Position, s.Velocity, u_TimeAndDrag.y);
                }
                if (u_CurlNoiseScrollAndOctaves.w > 0.5 && u_CurlNoiseParams0.y != 0.0) {
                    uint oct = max(1u, uint(u_CurlNoiseScrollAndOctaves.w + 0.5));
                    accel += VFXEvaluateCurlNoiseAnimated(
                        s.Position,
                        u_TimeAndDrag.y,
                        u_CurlNoiseParams0.x,
                        u_CurlNoiseParams0.y,
                        u_CurlNoiseScrollAndOctaves.xyz,
                        oct,
                        u_CurlNoiseParams0.z,
                        u_CurlNoiseParams0.w);
                }
                if (u_CurveLutRows1.y != 0xFFFFFFFFu) {
                    float3 forceVec = VFXSampleLutRow(u_CurveLutRows1.y, normAge).xyz;
                    bool forceLocal = (u_FlagsAndBridge.w & 128u) != 0u;
                    accel += VFXTransformVecSpace(forceVec, forceLocal, isLocalSim);
                }
                float dragFactor = max(0.0, 1.0 - u_TimeAndDrag.z * dt);
                s.Velocity *= dragFactor;
                s.Velocity += accel * dt;
                if ((u_VectorFieldMeta.x & 1u) != 0u) {
                    float3 vfForce = VFXSampleVectorField(s.Position, isLocalSim);
                    float vfTight = clamp(u_VectorFieldBoundsMaxAndTightness.w, 0.0, 1.0);
                    s.Velocity += vfForce * (1.0 - vfTight) * dt;
                    s.Velocity = lerp(s.Velocity, vfForce, vfTight);
                }
                float3 currentVel = s.Velocity;
                if ((u_FlagsAndBridge.w & 512u) != 0u && u_CurveLutRows0.w != 0xFFFFFFFFu) {
                    float fracSpeed = VFXRandFloat01(u_CountsAndSeed.z, u_CountsAndSeed.w, s.SeedUID, VFX_SALT_SPEED_CURVE_FRAC, 0u);
                    float2 spPair = VFXSampleLutRow(u_CurveLutRows0.w, normAge).xy;
                    currentVel *= lerp(spPair.x, spPair.y, fracSpeed);
                }
                if (u_CurveLutRows1.x != 0xFFFFFFFFu) {
                    float3 velVec = VFXSampleLutRow(u_CurveLutRows1.x, normAge).xyz;
                    bool velLocal = (u_FlagsAndBridge.w & 64u) != 0u;
                    currentVel += VFXTransformVecSpace(velVec, velLocal, isLocalSim);
                }
                if (u_OrbitalCenterAndFlags.w > 0.5) {
                    float3 centerSim = isLocalSim
                        ? u_OrbitalCenterAndFlags.xyz
                        : mul(u_LocalToWorld, float4(u_OrbitalCenterAndFlags.xyz, 1.0)).xyz;
                    float3 radialVec = s.Position - centerSim;
                    float3 omegaSim = VFXTransformVecSpace(u_OrbitalVelAndRadial.xyz, true, isLocalSim);
                    currentVel += cross(omegaSim, radialVec);
                    float rLen = length(radialVec);
                    if (rLen > 1e-5 && u_OrbitalVelAndRadial.w != 0.0) {
                        currentVel += (radialVec / rLen) * u_OrbitalVelAndRadial.w;
                    }
                }
                s.Position += currentVel * dt;
                s.Rotation += s.AngularVelocity * dt;

                bool killCol = false;
                if ((u_CollisionAndEventMeta.z & 1u) != 0u) {
                    uint colFlags = u_CollisionAndEventMeta.z;
                    float rest = u_CollisionParams0.x;
                    float fric = u_CollisionParams0.y;
                    float minBounce = u_CollisionParams0.z;
                    float rawRadius = max(u_CollisionParams0.w, 0.0);
                    float maxScale = isLocalSim ? VFXGetLocalToWorldMaxScale() : 1.0;
                    float radiusWS = isLocalSim ? (rawRadius * maxScale) : rawRadius;
                    float3 colPosWS = isLocalSim ? mul(u_LocalToWorld, float4(s.Position, 1.0)).xyz : s.Position;
                    float3 colVelWS = isLocalSim ? mul((float3x3)u_LocalToWorld, s.Velocity) : s.Velocity;
                    bool collided = false;
                    float3 hitN = float3(0.0, 1.0, 0.0);

                    if ((colFlags & 2u) != 0u) {
                        if (VFXResolveFloorCollision(u_CollisionParams1.x, radiusWS, rest, fric, minBounce, colPosWS, colVelWS, hitN)) {
                            collided = true;
                            if ((colFlags & (16u | 32u)) != 0u) killCol = true;
                        }
                    }

                    uint colCnt = min(u_CollisionAndEventMeta.y, 32u);
                    if (!killCol && colCnt > 0u) {
                        bool evalLocal = (colFlags & 8u) != 0u;
                        float3 evalPos = evalLocal ? VFXWorldToLocalPos(colPosWS) : colPosWS;
                        float3 evalVel = evalLocal ? VFXWorldToLocalDir(colVelWS) : colVelWS;
                        float evalRad = evalLocal ? rawRadius : radiusWS;
                        bool primHit = false;
                        [loop]
                        for (uint ci = 0u; ci < colCnt; ++ci) {
                            VFXGpuCollider col = g_Colliders[u_CollisionAndEventMeta.x + ci];
                            float3 cN = float3(0.0, 1.0, 0.0);
                            if (VFXResolveAnalyticCollider(col, evalPos, evalVel, evalRad, rest, fric, minBounce, cN)) {
                                primHit = true;
                                hitN = cN;
                                if ((col.Flags & 1u) != 0u || (colFlags & 16u) != 0u) {
                                    killCol = true;
                                    break;
                                }
                            }
                        }
                        if (primHit) {
                            collided = true;
                            if (evalLocal) {
                                colPosWS = mul(u_LocalToWorld, float4(evalPos, 1.0)).xyz;
                                colVelWS = mul((float3x3)u_LocalToWorld, evalVel);
                            } else {
                                colPosWS = evalPos;
                                colVelWS = evalVel;
                            }
                        }
                    }

                    if (!killCol && (colFlags & 4u) != 0u && u_DepthCamPosAndFlags.w > 0.5) {
                        float3 depthN = float3(0.0, 1.0, 0.0);
                        if (VFXResolveDepthCollision(g_PrevSceneDepth, g_VFXPointSampler,
                                u_DepthPrevViewProj, u_DepthPrevInvViewProj, u_DepthPrevProj,
                                u_DepthDimsAndFlags, u_DepthCamPosAndFlags,
                                radiusWS, u_CollisionParams1.y, rest, fric, minBounce,
                                colPosWS, colVelWS, depthN)) {
                            collided = true;
                            hitN = depthN;
                            if ((colFlags & 16u) != 0u) killCol = true;
                        }
                    }

                    if (collided) {
                        collidedEvent = true;
                        colEventPosWS = colPosWS;
                        colEventVelWS = colVelWS;
                        if (isLocalSim) {
                            s.Position = VFXWorldToLocalPos(colPosWS);
                            s.Velocity = VFXWorldToLocalDir(colVelWS);
                        } else {
                            s.Position = colPosWS;
                            s.Velocity = colVelWS;
                        }
                    }
                }
                if (killCol) {
                    died = true;
                    survived = false;
                } else {
                    survived = true;
                }
            }
        }
    }

    if (collidedEvent) {
        uint chCol = (u_CollisionAndEventMeta.w >> 8u) & 0xFFu;
        uint colProb = (u_EventSubEmitterMeta.y >> 16u) & 0xFFu;
        VFXEmitGpuEventCurr(chCol, colProb, 1u, colEventPosWS, colEventVelWS, s.SeedUID, s.StartColor);
    }
    if (died) {
        uint chDeath = u_CollisionAndEventMeta.w & 0xFFu;
        if (chDeath < u_EventRingConfig.x) {
            uint deathProb = (u_EventSubEmitterMeta.y >> 8u) & 0xFFu;
            float3 dPosWS = collidedEvent ? colEventPosWS : (isLocalSim ? mul(u_LocalToWorld, float4(s.Position, 1.0)).xyz : s.Position);
            float3 dVelWS = collidedEvent ? colEventVelWS : (isLocalSim ? mul((float3x3)u_LocalToWorld, s.Velocity) : s.Velocity);
            VFXEmitGpuEventCurr(chDeath, deathProb, 0u, dPosWS, dVelWS, s.SeedUID, s.StartColor);
        }
        s.AliveFlags = 0u;
        g_StateBuffer[slot] = s;
    } else if (survived) {
        g_StateBuffer[slot] = s;
        g_RenderParticles[slot] = PackRenderParticle(s);
    }

#if defined(KITE_VFX_NO_WAVE_INTRINSICS)
    s_UpdateDiedFlags[gtid] = died ? 1u : 0u;
    s_UpdateSurvFlags[gtid] = survived ? 1u : 0u;
    GroupMemoryBarrierWithGroupSync();
    uint diedRank = 0u;
    uint survRank = 0u;
    for (uint j = 0u; j < gtid; ++j) {
        diedRank += s_UpdateDiedFlags[j];
        survRank += s_UpdateSurvFlags[j];
    }
    if (gtid == 63u) {
        uint totalDied = diedRank + s_UpdateDiedFlags[63];
        uint totalSurv = survRank + s_UpdateSurvFlags[63];
        uint dBase = 0u;
        uint aBase = 0u;
        if (totalDied > 0u) InterlockedAdd(g_FreeCount[0], totalDied, dBase);
        if (totalSurv > 0u) InterlockedAdd(g_Counters[1], totalSurv, aBase);
        s_UpdateDiedBase = dBase;
        s_UpdateSurvBase = aBase;
    }
    GroupMemoryBarrierWithGroupSync();
    uint pushIdx = s_UpdateDiedBase + diedRank;
    uint outIdx = s_UpdateSurvBase + survRank;
#else
    uint waveDiedCount = WaveActiveCountBits(died);
    uint diedRank = WavePrefixCountBits(died);
    uint waveDiedBase = 0u;
    if (WaveIsFirstLane() && waveDiedCount > 0u) {
        InterlockedAdd(g_FreeCount[0], waveDiedCount, waveDiedBase);
    }
    waveDiedBase = WaveReadLaneFirst(waveDiedBase);
    uint pushIdx = waveDiedBase + diedRank;

    uint waveSurvCount = WaveActiveCountBits(survived);
    uint survRank = WavePrefixCountBits(survived);
    uint waveSurvBase = 0u;
    if (WaveIsFirstLane() && waveSurvCount > 0u) {
        InterlockedAdd(g_Counters[1], waveSurvCount, waveSurvBase);
    }
    waveSurvBase = WaveReadLaneFirst(waveSurvBase);
    uint outIdx = waveSurvBase + survRank;
#endif

    if (died && pushIdx < u_CountsAndSeed.x) {
        g_FreeStack[pushIdx] = slot;
    }
    if (survived && outIdx < u_CountsAndSeed.x) {
        g_AliveB[outIdx] = slot;
    }
}

[numthreads(1, 1, 1)]
void ReserveSpawnCS(uint3 tid : SV_DispatchThreadID) {
    uint freeAvail = min(g_FreeCount[0], u_CountsAndSeed.x);
    uint evCap = max(1u, u_EventRingConfig.y);
    uint listenCh = (u_CollisionAndEventMeta.w >> 24u) & 0xFFu;
    uint evSpawns = 0u;
    if (listenCh < u_EventRingConfig.x) {
        uint currEv = min(g_EventCounters[listenCh], evCap);
        uint prevEv = min(g_EventCounters[64u + listenCh], evCap);
        uint emitPerEvent = max(1u, u_EventSubEmitterMeta.x);
        evSpawns = min((currEv + prevEv) * emitPerEvent, u_CountsAndSeed.x);
    }
    uint desired = u_CountsAndSeed.y + u_FlagsAndBridge.z + evSpawns;
    uint actualSpawns = min(desired, freeAvail);
    uint reservedBase = freeAvail - actualSpawns;
    g_FreeCount[0] = reservedBase;
    g_Counters[2] = reservedBase;
    g_Counters[3] = actualSpawns;
    uint uidBase = 0u;
    InterlockedAdd(g_FreeCount[2], actualSpawns, uidBase);
    g_FreeCount[1] = uidBase;

    g_SimDispatchArgs[3] = (actualSpawns + 63u) / 64u;
    g_SimDispatchArgs[4] = 1u;
    g_SimDispatchArgs[5] = 1u;
    uint estFinalAlive = min(g_Counters[1] + actualSpawns, u_CountsAndSeed.x);
    g_SimDispatchArgs[6] = max(1u, (estFinalAlive + 63u) / 64u);
    g_SimDispatchArgs[7] = 1u;
    g_SimDispatchArgs[8] = 1u;
}

[numthreads(64, 1, 1)]
void SpawnCS(uint3 tid : SV_DispatchThreadID, uint gtid : SV_GroupIndex) {
    uint spawnIdx = tid.x;
    uint actualSpawns = g_Counters[3];
    uint popIdx = g_Counters[2] + spawnIdx;
    bool inRange = (spawnIdx < actualSpawns) && (popIdx < u_CountsAndSeed.x);
    uint slot = inRange ? g_FreeStack[popIdx] : 0xFFFFFFFFu;
    bool activeSpawn = inRange && (slot < u_CountsAndSeed.x);

    if (activeSpawn) {
        uint uid = g_FreeCount[1] + spawnIdx;
        uint seed = u_CountsAndSeed.z;
        uint salt = u_CountsAndSeed.w;
        bool simLocal = (u_FlagsAndBridge.x != 0u);
        uint bridgeCount = u_FlagsAndBridge.z;
        uint evCap = max(1u, u_EventRingConfig.y);
        uint listenCh = (u_CollisionAndEventMeta.w >> 24u) & 0xFFu;
        uint currEvCnt = 0u;
        uint prevEvCnt = 0u;
        uint emitPerEvent = max(1u, u_EventSubEmitterMeta.x);
        uint evSpawns = 0u;
        if (listenCh < u_EventRingConfig.x) {
            currEvCnt = min(g_EventCounters[listenCh], evCap);
            prevEvCnt = min(g_EventCounters[64u + listenCh], evCap);
            evSpawns = min((currEvCnt + prevEvCnt) * emitPerEvent, u_CountsAndSeed.x);
        }

        float3 localOffset = float3(0.0, 0.0, 0.0);
        float3 localDir = float3(0.0, 1.0, 0.0);
        SampleEmitterShape(seed, salt, uid, localOffset, localDir);

        float speed = VFXRandRange(u_Ranges0.z, u_Ranges0.w, seed, salt, uid, VFX_SALT_INITIAL_SPEED, 0u);
        float life = max(0.01, VFXRandRange(u_Ranges0.x, u_Ranges0.y, seed, salt, uid, VFX_SALT_LIFETIME, 0u));
        float startSize = VFXRandRange(u_Ranges1.x, u_Ranges1.y, seed, salt, uid, VFX_SALT_START_SIZE, 0u);
        float endSize = VFXRandRange(u_Ranges1.z, u_Ranges1.w, seed, salt, uid, VFX_SALT_END_SIZE, 0u);
        float startRot = VFXRandRange(u_RotRanges.x, u_RotRanges.y, seed, salt, uid, VFX_SALT_START_ROTATION, 0u);
        float angVel = VFXRandRange(u_RotRanges.z, u_RotRanges.w, seed, salt, uid, VFX_SALT_ANGULAR_VELOCITY, 0u);

        VFXGpuParticleState s;
        s.Age = 0.0;
        s.Lifetime = life;
        s.StartSize = startSize;
        s.EndSize = endSize;
        s.Rotation = startRot;
        s.AngularVelocity = angVel;
        s.StartColor = u_StartColor;
        s.CustomData = float4(0.0, 0.0, 0.0, 0.0);
        s.SeedUID = uid;
        s.AliveFlags = 1u;
        s.Pad0 = 0u;
        s.Pad1 = 0u;

        if (spawnIdx < bridgeCount) {
            VFXGpuBridgeSpawn b = g_BridgeSpawns[u_BridgeSliceAndReserved.x + spawnIdx];
            uint bridgeUid = uid ^ b.SeedSalt;
            SampleEmitterShape(seed, salt ^ 0x9E37u, bridgeUid, localOffset, localDir);
            float bSpeed = VFXRandRange(u_Ranges0.z, u_Ranges0.w, seed, salt ^ 0x9E37u, bridgeUid, VFX_SALT_INITIAL_SPEED, 0u);
            s.Position = b.Position + localOffset;
            s.Velocity = b.Velocity + localDir * bSpeed;
            s.StartColor = b.Color * u_StartColor;
            s.StartSize *= max(b.Scale, 0.01);
            s.EndSize *= max(b.Scale, 0.01);
        } else if (spawnIdx < bridgeCount + evSpawns) {
            uint evLocal = spawnIdx - bridgeCount;
            uint eIdx = evLocal / emitPerEvent;
            uint subCopy = evLocal % emitPerEvent;
            VFXGpuEventRecord ev;
            if (eIdx < currEvCnt) {
                ev = g_CurrEventRing[listenCh * evCap + eIdx];
            } else {
                ev = g_PrevEventRing[listenCh * evCap + (eIdx - currEvCnt)];
            }
            uint evUid = uid ^ ev.SeedSalt ^ (subCopy * 0x9E3779B9u);
            SampleEmitterShape(seed, salt ^ 0x9E37u, evUid, localOffset, localDir);
            float eSpeed = VFXRandRange(u_Ranges0.z, u_Ranges0.w, seed, salt ^ 0x9E37u, evUid, VFX_SALT_INITIAL_SPEED, 0u);
            uint evFlags = u_EventSubEmitterMeta.y;
            bool inheritVel = (evFlags & 1u) != 0u;
            bool inheritCol = (evFlags & 2u) != 0u;
            bool inheritPos = (evFlags & 4u) != 0u;
            if (simLocal) {
                s.Position = inheritPos ? (VFXWorldToLocalPos(ev.Position) + localOffset) : localOffset;
                s.Velocity = localDir * eSpeed;
                if (inheritVel) {
                    s.Velocity += VFXWorldToLocalDir(ev.Velocity * u_CollisionParams1.z);
                }
            } else {
                s.Position = inheritPos ? (ev.Position + localOffset) : mul(u_LocalToWorld, float4(localOffset, 1.0)).xyz;
                float3 shapeDirWS = inheritPos ? localDir : mul((float3x3)u_LocalToWorld, localDir);
                s.Velocity = shapeDirWS * eSpeed;
                if (inheritVel) {
                    s.Velocity += ev.Velocity * u_CollisionParams1.z;
                }
            }
            if (inheritCol) {
                s.StartColor = ev.Color * u_StartColor;
            }
            s.StartSize *= max(ev.Scale, 0.01);
            s.EndSize *= max(ev.Scale, 0.01);
        } else {
            uint nonBridgeBase = min(actualSpawns, bridgeCount + evSpawns);
            uint nonBridgeTotal = actualSpawns - nonBridgeBase;
            uint nonBridgeIdx = spawnIdx - nonBridgeBase;
            uint distCount = min(uint(max(0.0, u_PrevEmitterPosAndDistance.w + 0.5)), nonBridgeTotal);
            uint rateCount = nonBridgeTotal - distCount;
            if (simLocal) {
                s.Position = localOffset;
                s.Velocity = localDir * speed;
                if (u_EmitterWorldVelocityAndFlags.w != 0.0) {
                    float3 c0 = float3(u_LocalToWorld[0][0], u_LocalToWorld[1][0], u_LocalToWorld[2][0]);
                    float3 c1 = float3(u_LocalToWorld[0][1], u_LocalToWorld[1][1], u_LocalToWorld[2][1]);
                    float3 c2 = float3(u_LocalToWorld[0][2], u_LocalToWorld[1][2], u_LocalToWorld[2][2]);
                    float3 inhWS = u_EmitterWorldVelocityAndFlags.xyz * u_EmitterWorldVelocityAndFlags.w;
                    float3 inhLS = float3(
                        dot(inhWS, c0) / max(dot(c0, c0), 1e-6),
                        dot(inhWS, c1) / max(dot(c1, c1), 1e-6),
                        dot(inhWS, c2) / max(dot(c2, c2), 1e-6));
                    s.Velocity += inhLS;
                }
            } else {
                s.Position = mul(u_LocalToWorld, float4(localOffset, 1.0)).xyz;
                if (distCount > 0u && nonBridgeIdx >= rateCount) {
                    uint dk = nonBridgeIdx - rateCount;
                    float alpha = (float(dk) + 0.5) / float(distCount);
                    float3 currOrigin = mul(u_LocalToWorld, float4(0.0, 0.0, 0.0, 1.0)).xyz;
                    float3 subOrigin = lerp(u_PrevEmitterPosAndDistance.xyz, currOrigin, alpha);
                    s.Position += (subOrigin - currOrigin);
                }
                s.Velocity = mul((float3x3)u_LocalToWorld, localDir * speed);
                if (u_EmitterWorldVelocityAndFlags.w != 0.0) {
                    s.Velocity += u_EmitterWorldVelocityAndFlags.xyz * u_EmitterWorldVelocityAndFlags.w;
                }
            }
        }

        uint chBirth = (u_CollisionAndEventMeta.w >> 16u) & 0xFFu;
        if (chBirth < u_EventRingConfig.x) {
            uint birthProb = (u_EventSubEmitterMeta.y >> 24u) & 0xFFu;
            float3 bPosWS = simLocal ? mul(u_LocalToWorld, float4(s.Position, 1.0)).xyz : s.Position;
            float3 bVelWS = simLocal ? mul((float3x3)u_LocalToWorld, s.Velocity) : s.Velocity;
            VFXEmitGpuEventNext(chBirth, birthProb, 2u, bPosWS, bVelWS, s.SeedUID, s.StartColor);
        }

        g_StateBuffer[slot] = s;
        g_RenderParticles[slot] = PackRenderParticle(s);
    }

#if defined(KITE_VFX_NO_WAVE_INTRINSICS)
    s_SpawnActiveFlags[gtid] = activeSpawn ? 1u : 0u;
    GroupMemoryBarrierWithGroupSync();
    uint spawnRank = 0u;
    for (uint j = 0u; j < gtid; ++j) {
        spawnRank += s_SpawnActiveFlags[j];
    }
    if (gtid == 63u) {
        uint totalSpawn = spawnRank + s_SpawnActiveFlags[63];
        uint base = 0u;
        if (totalSpawn > 0u) InterlockedAdd(g_Counters[1], totalSpawn, base);
        s_SpawnAliveBase = base;
    }
    GroupMemoryBarrierWithGroupSync();
    uint outIdx = s_SpawnAliveBase + spawnRank;
#else
    uint waveSpawnCount = WaveActiveCountBits(activeSpawn);
    uint spawnRank = WavePrefixCountBits(activeSpawn);
    uint waveSpawnBase = 0u;
    if (WaveIsFirstLane() && waveSpawnCount > 0u) {
        InterlockedAdd(g_Counters[1], waveSpawnCount, waveSpawnBase);
    }
    waveSpawnBase = WaveReadLaneFirst(waveSpawnBase);
    uint outIdx = waveSpawnBase + spawnRank;
#endif

    if (activeSpawn && outIdx < u_CountsAndSeed.x) {
        g_AliveB[outIdx] = slot;
    }
}

[numthreads(64, 1, 1)]
void FinalizeIndirectCS(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    uint finalAlive = min(g_Counters[1], u_CountsAndSeed.x);
    if (idx < finalAlive) {
        g_AliveA[idx] = g_AliveB[idx];
    }
    if (idx == 0u) {
        g_Counters[0] = finalAlive;
        DrawIndexedCommand cmd;
        cmd.indexNum = u_IndirectAndFlipbook.x;
        cmd.instanceNum = finalAlive;
        cmd.baseIndex = 0u;
        cmd.baseVertex = 0;
        cmd.baseInstance = 0u;
        g_IndirectArgs[0] = cmd;
    }
}
