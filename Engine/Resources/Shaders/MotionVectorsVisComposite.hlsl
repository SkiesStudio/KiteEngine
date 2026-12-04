// =============================================================================
// MotionVectorsVisComposite.hlsl - VisibilityBuffer Motion Vector Composite
// Standardized HLSL 2021 (DXIL & SPIR-V SM 6.0) for M28-D0.3b.
// Composites VisibilityBuffer ReceiverMotionValidity (.xy = prevUV - currUV,
// .z = correspondence validity, .w = saturate(1.0 - prevDepth) or -2.0 empty)
// onto MotionVectors / MotionPreviousDepth MRT targets after forward/skeletal/
// background motion vectors are rendered, discarding empty or forward-owned pixels.
// =============================================================================

Texture2D<float4> g_ReceiverMotionValidity : register(t0, space1);

struct VSOutput {
    float4 Position : SV_Position;
};

VSOutput VSMain(uint vertexID : SV_VertexID) {
    float2 uv = float2((vertexID << 1) & 2, vertexID & 2);
    VSOutput o;
    o.Position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

struct PSOutput {
    float2 Velocity      : SV_Target0;
    float  PreviousDepth : SV_Target1;
};

PSOutput PSMain(VSOutput input) {
    int2 px = int2(input.Position.xy);
    float4 mv = g_ReceiverMotionValidity.Load(int3(px, 0));
    if (mv.w < -1.0) {
        discard;
    }
    PSOutput o;
    o.Velocity = -mv.xy; // Convert (prevUV - currUV) -> (currUV - prevUV)
    o.PreviousDepth = (mv.z > 0.5 && mv.w >= 0.0) ? saturate(1.0 - mv.w) : -1.0;
    return o;
}
