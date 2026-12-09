// ============================================================================
// KiteEngine M49 AsyncCompute Rolling Toroidal Terrain Deformation Shader
// Output RG16_FLOAT: R = signed height delta (m), G = mud/scorch weight [0..1]
// ============================================================================

cbuffer TerrainDeformConstants : register(b0, space0) {
    float4 GridOriginAndSpan;    // x = GridOriginRelX, y = GridOriginRelZ, z = GridWorldSpan, w = asfloat(Resolution)
    int4   ScrollAndStampMeta;   // xy = ScrollDeltaTexels, z = StampCount, w = ResetGrid
    float4 ClampAndDecay;        // x = MinHeightDelta, y = MaxHeightDelta, z = WearDecayFactor, w = Reserved
    uint4  ControlFlags;         // x = Flags, yzw = reserved
};

struct TerrainDeformStampGPU {
    float3 Position;
    float  RadiusMeters;
    float3 PrevPosition;
    float  DepthDeltaMeters;
    float  RimHeightMeters;
    float  ScorchOrMudFactor;
    uint   Kind;   // 0 = Crater, 1 = WheelTrack, 2 = MudSink, 3 = Flatten
    uint   Flags;  // bit 4 (0x10): ReprojectIntoNewlyScrolledTexelsOnly
};

Texture2D<float2>                       g_DeformPrev : register(t0, space1);
StructuredBuffer<TerrainDeformStampGPU> g_Stamps     : register(t1, space1);
#if defined(__spirv__)
[[vk::image_format("rg16f")]]
#endif
RWTexture2D<float2>                     g_DeformCurr : register(u2, space1);

#define KITE_DEFORM_KIND_CRATER      0u
#define KITE_DEFORM_KIND_WHEEL_TRACK 1u
#define KITE_DEFORM_KIND_MUD_SINK    2u
#define KITE_DEFORM_KIND_FLATTEN     3u
#define KITE_DEFORM_GPU_FLAG_REPROJECT_SCROLL 16u

[numthreads(8, 8, 1)]
void CSDeformTerrainGrid(uint3 dtid : SV_DispatchThreadID) {
    const uint res = asuint(GridOriginAndSpan.w);
    if (res == 0u || dtid.x >= res || dtid.y >= res) {
        return;
    }

    const int2 prevCoord = int2(dtid.xy) + ScrollAndStampMeta.xy;
    const int iRes = int(res);
    const bool resetGrid = (ScrollAndStampMeta.w != 0);
    const bool isNewlyUncovered = resetGrid ||
        (prevCoord.x < 0 || prevCoord.x >= iRes || prevCoord.y < 0 || prevCoord.y >= iRes);

    float2 state = isNewlyUncovered ? float2(0.0, 0.0) : g_DeformPrev.Load(int3(prevCoord, 0)).rg;
    state.x *= ClampAndDecay.z;
    if (abs(state.x) < 1e-5) {
        state.x = 0.0;
    }

    const uint stampCount = uint(max(0, ScrollAndStampMeta.z));
    const float gridSpan = max(1.0, GridOriginAndSpan.z);
    const float texelMeters = gridSpan / float(res);
    const float2 texelRelXZ = GridOriginAndSpan.xy + (float2(dtid.xy) + 0.5) * texelMeters;

    [loop]
    for (uint i = 0u; i < stampCount; ++i) {
        const TerrainDeformStampGPU st = g_Stamps[i];
        if ((st.Flags & KITE_DEFORM_GPU_FLAG_REPROJECT_SCROLL) != 0u && !isNewlyUncovered) {
            continue;
        }

        const float radius = max(st.RadiusMeters, 0.05);
        if (st.Kind == KITE_DEFORM_KIND_CRATER) {
            const float dist = length(texelRelXZ - st.Position.xz);
            const float u = dist / radius;
            if (u >= 1.55) {
                continue;
            }
            const float bowl = (u < 1.0) ? pow(saturate(1.0 - u * u), 1.35) : 0.0;
            const float rimT = (u - 1.04) / 0.24;
            const float rimWeight = exp(-rimT * rimT) *
                                    smoothstep(0.75, 0.96, u) *
                                    (1.0 - smoothstep(1.25, 1.52, u));
            const float rawDelta = st.DepthDeltaMeters * bowl + st.RimHeightMeters * rimWeight;
            const float headRoom = saturate(1.0 - abs(state.x) / max(abs(ClampAndDecay.x), 1.0));
            state.x += rawDelta * lerp(0.35, 1.0, headRoom);
            const float mask = saturate(st.ScorchOrMudFactor * saturate(1.25 - u * 0.80));
            state.y = max(state.y, mask);
        } else if (st.Kind == KITE_DEFORM_KIND_WHEEL_TRACK || st.Kind == KITE_DEFORM_KIND_MUD_SINK) {
            const float2 a = st.PrevPosition.xz;
            const float2 b = st.Position.xz;
            const float2 ab = b - a;
            const float abLen2 = dot(ab, ab);
            const float t = (abLen2 > 1e-6) ? saturate(dot(texelRelXZ - a, ab) / abLen2) : 0.0;
            const float2 closest = a + ab * t;
            const float dist = length(texelRelXZ - closest);
            const float u = dist / radius;
            if (u >= 1.65) {
                continue;
            }
            const float groove = (u < 1.0)
                ? (cos(saturate(u) * 1.57079632) * saturate(1.0 - u * u))
                : 0.0;
            const float rutTarget = st.DepthDeltaMeters * groove;
            const float bermT = (u - 1.12) / 0.22;
            const float berm = exp(-bermT * bermT) *
                               smoothstep(0.74, 0.98, u) *
                               (1.0 - smoothstep(1.32, 1.60, u));
            const float bermTarget = st.RimHeightMeters * berm;

            // Monotonic envelope blending prevents double-digging overlapping swept capsule joints.
            if (groove > 0.01 && st.DepthDeltaMeters < 0.0) {
                state.x = min(state.x, rutTarget);
            }
            if (berm > 0.01 && st.RimHeightMeters > 0.0 && state.x > -0.04) {
                state.x = max(state.x, bermTarget);
            }
            const float mudMask = saturate(st.ScorchOrMudFactor * saturate(1.30 - u * 0.75));
            state.y = max(state.y, mudMask);
        } else {
            const float dist = length(texelRelXZ - st.Position.xz);
            const float u = dist / radius;
            if (u >= 1.0) {
                continue;
            }
            const float falloff = pow(saturate(1.0 - u * u), 1.25);
            state.x = lerp(state.x, st.DepthDeltaMeters, falloff);
            state.y = max(state.y, saturate(st.ScorchOrMudFactor * falloff));
        }
    }

    state.x = clamp(state.x, ClampAndDecay.x, ClampAndDecay.y);
    state.y = saturate(state.y);
    g_DeformCurr[dtid.xy] = state;
}
