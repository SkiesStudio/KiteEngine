#pragma once

namespace Axle {
    inline constexpr const char* kVisWaveClearShaderSource = R"AXLE_WC(
RWStructuredBuffer<uint> out_WaveTelemetry : register(u10, space2);
[numthreads(4, 1, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x < 4u) {
        out_WaveTelemetry[dtid.x] = 0u;
    }
}
)AXLE_WC";

    inline constexpr const char* kVisCompositeShaderHLSL = R"(
            Texture2D<float4> g_VisResolveTex : register(t0, space1);
            SamplerState      g_VisCompositeSampler : register(s0, space1);

            struct VSOut {
                float4 Position : SV_Position;
                float2 TexCoord : TEXCOORD0;
            };

            VSOut VSMain(uint vid : SV_VertexID) {
                float2 pos = float2((vid << 1) & 2, vid & 2);
                VSOut o;
                o.TexCoord = pos;
                o.Position = float4(pos.x * 2.0 - 1.0, 1.0 - pos.y * 2.0, 0.0, 1.0);
                return o;
            }

            float4 PSMain(VSOut i) : SV_Target0 {
                return g_VisResolveTex.SampleLevel(g_VisCompositeSampler, i.TexCoord, 0.0);
            }
        )";
}
