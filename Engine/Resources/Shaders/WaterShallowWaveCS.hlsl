// Shallow-Water Equation (SWE) 512x512 Rolling World-Locked Ripple & Sediment Wake Simulation
// Channels (RGBA16_FLOAT):
//   R = h_curr, G = h_prev, B = sediment_turbidity, A = foam_trail

#define KITE_MAX_WATER_WAKE_STAMPS 32

struct WaterWakeStampGPU
{
    float4 WorldRelPosXZAndRadius; // xy = relPosXZ, z = radiusMeters, w = strength
    float4 VelocityXZAndTurbidity; // xy = velXZ, z = turbidityDeposit, w = flags (bit0 = entry splash)
};

cbuffer WaterShallowWaveConstants : register(b0, space0)
{
    float4 u_GridOriginAndSize;     // xy = worldRelOriginXZ, z = worldSpanMeters, w = invSpan
    int4   u_ShiftAndGridInfo;      // xy = scrollDeltaTexels, z = gridRes (512), w = stampCount
    float4 u_SimParams;             // x = dt, y = waveSpeedSq, z = damping, w = clearFlag (1 = reset)
    float4 u_BodyBoundsXZ;          // xy = active water minXZ (or huge), zw = active water maxXZ
    WaterWakeStampGPU u_Stamps[KITE_MAX_WATER_WAKE_STAMPS];
};

Texture2D<float4>   g_PrevWakeGrid : register(t0, space1);
SamplerState        g_PointSampler : register(s0, space1);
[[vk::image_format("rgba16f")]]
RWTexture2D<float4> g_OutWakeGrid  : register(u0, space2);

[numthreads(8, 8, 1)]
void CSShallowWaveStep(uint3 dtid : SV_DispatchThreadID)
{
    int res = max(u_ShiftAndGridInfo.z, 1);
    if (int(dtid.x) >= res || int(dtid.y) >= res)
    {
        return;
    }

    if (u_SimParams.w > 0.5)
    {
        g_OutWakeGrid[dtid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    int2 prevCoord = int2(dtid.xy) + u_ShiftAndGridInfo.xy;
    if (prevCoord.x < 1 || prevCoord.y < 1 || prevCoord.x >= (res - 1) || prevCoord.y >= (res - 1))
    {
        // Absorbing sponge border / newly scrolled edge
        g_OutWakeGrid[dtid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float4 c = g_PrevWakeGrid.Load(int3(prevCoord, 0));
    float l = g_PrevWakeGrid.Load(int3(prevCoord + int2(-1, 0), 0)).r;
    float r = g_PrevWakeGrid.Load(int3(prevCoord + int2( 1, 0), 0)).r;
    float d = g_PrevWakeGrid.Load(int3(prevCoord + int2( 0,-1), 0)).r;
    float u = g_PrevWakeGrid.Load(int3(prevCoord + int2( 0, 1), 0)).r;

    float cellSize = u_GridOriginAndSize.z / float(res);
    float2 cellWorldXZ = u_GridOriginAndSize.xy + (float2(dtid.xy) + 0.5) * cellSize;

    // Obstacle / shoreline reflective boundary bounce: if neighbor steps across domain wall, mirror height
    bool insideDomain = (cellWorldXZ.x >= u_BodyBoundsXZ.x && cellWorldXZ.x <= u_BodyBoundsXZ.z &&
                         cellWorldXZ.y >= u_BodyBoundsXZ.y && cellWorldXZ.y <= u_BodyBoundsXZ.w);
    if (!insideDomain)
    {
        g_OutWakeGrid[dtid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float c2 = clamp(u_SimParams.y, 0.01, 0.42); // CFL stable (< 0.5 for 2D stencil)
    float damping = clamp(u_SimParams.z, 0.0, 0.15);

    float hCurr = c.r;
    float hPrev = c.g;
    float laplacian = (l + r + d + u - 4.0 * hCurr);
    float hNext = (2.0 * hCurr - hPrev + c2 * laplacian) * (1.0 - damping);

    // Sediment & foam advection/decay
    float dt = clamp(u_SimParams.x, 0.001, 0.05);
    float sediment = max(0.0, c.b * exp(-dt * 0.22));
    float foam = max(0.0, c.a * exp(-dt * 0.75));

    // Inject wake / splash / wading stamps
    uint stampCount = min(uint(max(u_ShiftAndGridInfo.w, 0)), KITE_MAX_WATER_WAKE_STAMPS);
    for (uint i = 0u; i < stampCount; ++i)
    {
        float2 sp = u_Stamps[i].WorldRelPosXZAndRadius.xy;
        float rad = max(u_Stamps[i].WorldRelPosXZAndRadius.z, cellSize);
        float strength = u_Stamps[i].WorldRelPosXZAndRadius.w;
        float2 vel = u_Stamps[i].VelocityXZAndTurbidity.xy;
        float turb = u_Stamps[i].VelocityXZAndTurbidity.z;

        float2 diff = cellWorldXZ - sp;
        float dist = length(diff);
        if (dist < rad * 2.2)
        {
            float w = exp(-(dist * dist) / max(rad * rad * 0.55, 1e-4));
            float speed = length(vel);
            float kelvinLobe = 1.0;
            if (speed > 0.25 && dist > 1e-3)
            {
                float2 dir = vel / speed;
                float align = dot(diff / dist, -dir);
                kelvinLobe = lerp(0.55, 1.35, saturate(align * 0.5 + 0.5));
            }
            // Negative depression under displaced hull + outer ring crest
            float ringWave = cos(clamp(dist / rad, 0.0, 1.0) * 3.14159265) * 0.65;
            hNext += strength * w * ringWave * kelvinLobe * 0.12;
            sediment = max(sediment, saturate(turb * w));
            foam = max(foam, saturate(abs(strength) * w * 0.55));
        }
    }

    hNext = clamp(hNext, -2.5, 2.5);
    g_OutWakeGrid[dtid.xy] = float4(hNext, hCurr, sediment, foam);
}
