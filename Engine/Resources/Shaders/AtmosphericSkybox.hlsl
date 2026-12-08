// =============================================================================
// Kite Engine - AtmosphericSkybox.hlsl
// Procedural Rayleigh & Mie Atmospheric Scattering Skybox (HLSL 2021)
// Direct3D 12 (DXIL) & Vulkan 1.3 (SPIR-V) Unified Shader Codebase
// =============================================================================

#include "KiteDepthCommon.hlsli"
#include "AtmosphereCommon.hlsli"

struct VSOutput {
    float4 Position : SV_Position;
    float3 ViewRay  : TEXCOORD0;
};

// -----------------------------------------------------------------------------
// Uniform Constant Buffer (b0, space 0) - Exactly 256 bytes (CBV aligned)
// -----------------------------------------------------------------------------
cbuffer SkyboxConstants : register(b0, space0) {
    float4x4 u_InvViewProjection;   // 64 bytes (offset 0)
    float4   u_CameraPosition;      // 16 bytes (xyz = world cam pos, w = 1.0) (offset 64)
    float4   u_SunDirection;        // 16 bytes (xyz = normalized dir, w = solar elevation) (offset 80)
    float4   u_SunColor;            // 16 bytes (rgb = sun color * intensity, w = day factor) (offset 96)
    float4   u_ZenithColor;         // 16 bytes (rgb = zenith color, w = sunset factor) (offset 112)
    float4   u_HorizonColor;        // 16 bytes (rgb = horizon color, w = turbidity) (offset 128)
    float4   u_GroundColor;         // 16 bytes (rgb = ground floor color, w = exposure) (offset 144)
    float4   u_Params;              // 16 bytes (x = SunSize, y = SunGlow, z = ToneMappingMode, w = Gamma) (offset 160)
    float4   u_Reserved[5];         // 80 bytes padding -> Total 256 bytes (CBV aligned) (offset 176..256)
};

// =============================================================================
// VERTEX SHADER ENTRY POINT - Full-Screen Triangle with Inverse Unproject
// =============================================================================
VSOutput VSMain(uint vertexID : SV_VertexID) {
    VSOutput output;

    // Generate full-screen triangle in NDC covering [-1, 1] x [-1, 1]
    // vertexID 0: (-1, 1), vertexID 1: (3, 1), vertexID 2: (-1, -3)
    float2 uv = float2((vertexID << 1) & 2, vertexID & 2);
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);

    // Far plane depth (Reversed-Z z = 0.0)
    output.Position = float4(ndc, KiteFarDepth, 1.0);

    // Unproject clip coordinates to world-space far plane position
    float4 worldPosH = mul(u_InvViewProjection, float4(ndc, KiteFarDepth, 1.0));
    float3 worldPos = worldPosH.xyz / worldPosH.w;

    // View ray from camera position to far plane
    output.ViewRay = worldPos - u_CameraPosition.xyz;

    return output;
}

// =============================================================================
// TONE MAPPING & GAMMA FUNCTIONS
// =============================================================================
float3 ToneMapACES(float3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float3 ToneMapReinhard(float3 x) {
    return x / (x + 1.0);
}

float3 Uncharted2Tonemap(float3 x) {
    const float A = 0.15;
    const float B = 0.50;
    const float C = 0.10;
    const float D = 0.20;
    const float E = 0.02;
    const float F = 0.30;
    return ((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - E / F;
}

float3 ToneMapUncharted2(float3 x) {
    const float W = 11.2;
    float3 curr = Uncharted2Tonemap(x * 2.0);
    float3 whiteScale = 1.0 / Uncharted2Tonemap(W.xxx);
    return saturate(curr * whiteScale);
}

float3 ApplySkyboxDither(float3 sdrColor, float2 pixelPos) {
    float ign = frac(52.9829189 * frac(dot(floor(pixelPos), float2(0.06711056, 0.00583715))));
    float dither = (ign - 0.5) / 255.0;
    float3 mask = step(1e-4.xxx, sdrColor) * step(sdrColor, (1.0 - 1e-4).xxx);
    return saturate(sdrColor + dither * mask);
}

// Pseudo-random 3D hash for isotropic cubemap-cell starfield
float4 StarHash34(float3 p) {
    float4 p4 = frac(float4(p.xyzx) * float4(0.1031, 0.1030, 0.0973, 0.1099));
    p4 += dot(p4, p4.wzxy + 33.33);
    return frac((p4.xxyz + p4.yzzw) * p4.zywx);
}

float3 EvaluateIsotropicStars(float3 dir, float nightVisibility) {
    if (nightVisibility <= 0.001 || dir.y <= 0.01) {
        return float3(0.0, 0.0, 0.0);
    }
    float3 ad = abs(dir);
    float faceId = 0.0;
    float2 cubeUV = float2(0.0, 0.0);
    if (ad.x >= ad.y && ad.x >= ad.z) {
        faceId = (dir.x >= 0.0) ? 0.0 : 1.0;
        cubeUV = float2(-dir.z / dir.x, dir.y / ad.x);
    } else if (ad.y >= ad.z) {
        faceId = (dir.y >= 0.0) ? 2.0 : 3.0;
        cubeUV = float2(dir.x / ad.y, dir.z / dir.y);
    } else {
        faceId = (dir.z >= 0.0) ? 4.0 : 5.0;
        cubeUV = float2(dir.x / ad.z, dir.y / ad.z);
    }

    float2 equiUV = atan(cubeUV) * (4.0 / 3.14159265);
    float2 grid = equiUV * 68.0;
    float2 cellId = floor(grid);
    float2 cellLocal = frac(grid) - 0.5;

    float4 rnd = StarHash34(float3(cellId, faceId * 19.0 + 7.0));
    if (rnd.x <= 0.968) {
        return float3(0.0, 0.0, 0.0);
    }
    float starNorm = (rnd.x - 0.968) / 0.032;
    float2 jitter = (rnd.yz - 0.5) * 0.44;
    float radius = lerp(0.18, 0.34, starNorm);
    float dist = length(cellLocal - jitter);
    float core = smoothstep(radius, 0.0, dist);
    core *= core;
    float3 tint = lerp(float3(1.0, 0.85, 0.70), float3(0.75, 0.88, 1.0), rnd.w);
    return tint * (core * lerp(0.65, 2.2, starNorm) * nightVisibility);
}

// =============================================================================
// PIXEL SHADER ENTRY POINT - Analytical Rayleigh & Mie Scattering
// =============================================================================
TextureCube       u_EnvironmentCube      : register(t0, space1);
Texture2D<float4> u_AtmoSkyViewLUT       : register(t1, space1);
Texture2D<float4> u_AtmoTransmittanceLUT : register(t2, space1);
SamplerState      u_EnvironmentSampler   : register(s0, space1);

float2 SkyboxAtmoTransmittanceUV(float r, float mu, float groundR, float topR) {
    return AtmoTransmittanceTexelUV(r, mu, groundR, topR);
}

float4 PSMain(VSOutput input) : SV_Target {
    if (u_Reserved[0].x > 1.5) {
        float3 dir = normalize(input.ViewRay);
        float3 sunDir = normalize(u_SunDirection.xyz);
        float camAltKm = u_Reserved[1].x;
        float groundR = max(u_Reserved[1].y, 100.0);
        float topR = max(u_Reserved[1].z, groundR + 5.0);
        float r = groundR + camAltKm;

        float lat = 0.0;
        float horizonLat = 0.0;
        uint skyW = 192u;
        uint skyH = 108u;
        u_AtmoSkyViewLUT.GetDimensions(skyW, skyH);
        float2 skyUV = AtmoSkyViewDirToUVDims(dir, r, groundR, float2(skyW, skyH), lat, horizonLat);

        float3 skyColor = max(u_AtmoSkyViewLUT.SampleLevel(u_EnvironmentSampler, skyUV, 0.0).rgb, 0.0);

        if (u_GroundColor.w > 0.5 && lat < horizonLat) {
            float belowBlend = smoothstep(horizonLat, horizonLat - 0.045, lat);
            skyColor = lerp(skyColor, max(u_GroundColor.rgb, 0.0), belowBlend);
        }

        float cosTheta = dot(dir, sunDir);
        float dayFactor = u_SunColor.w;
        float sunRadius = clamp(u_Reserved[1].w > 0.0 ? u_Reserved[1].w : u_Params.x, 0.001, 0.25);
        float2 transUV = SkyboxAtmoTransmittanceUV(r, sunDir.y, groundR, topR);
        float3 sunT = max(u_AtmoTransmittanceLUT.SampleLevel(u_EnvironmentSampler, transUV, 0.0).rgb, 0.0);
        if (u_Reserved[2].w > 0.5 && cosTheta > 0.0 && lat >= horizonLat - 0.08 && dot(u_SunColor.rgb, u_SunColor.rgb) > 0.0) {
            // Ultra mode: per-pixel high-frequency forward Mie corona around sun halo
            float g = clamp(u_Reserved[2].z, 0.1, 0.95);
            float g2 = g * g;
            float phaseCorona = (3.0 * (1.0 - g2) * (1.0 + cosTheta * cosTheta)) /
                                max(8.0 * 3.14159265 * (2.0 + g2) * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4), 1.5), 1e-5);
            float coronaMask = smoothstep(horizonLat - 0.08, horizonLat + 0.02, lat) * pow(saturate(cosTheta), 32.0);
            skyColor += u_SunColor.rgb * sunT * (phaseCorona * 0.018 * coronaMask * dayFactor);
        }
        if (cosTheta > 0.0 && lat >= horizonLat - sunRadius && dot(u_SunColor.rgb, u_SunColor.rgb) > 0.0) {
            float sunAngle = acos(clamp(cosTheta, -1.0, 1.0));
            float aaWidth = max(fwidth(sunAngle) * 1.25, sunRadius * 0.10);
            float disk = 1.0 - smoothstep(max(sunRadius - aaWidth, 0.0), sunRadius + aaWidth, sunAngle);
            float horizonMask = smoothstep(horizonLat - sunRadius, horizonLat + sunRadius * 0.25, lat);
            skyColor += u_SunColor.rgb * sunT * disk * horizonMask * 18.0 * dayFactor;
        }

        if (u_Reserved[3].w > 0.0) {
            float3 moonDir = normalize(u_Reserved[3].xyz);
            float moonIntensity = max(u_Reserved[3].w, 0.0);
            float3 moonColor = max(u_Reserved[4].rgb, 0.0);
            float moonRadius = clamp(u_Reserved[4].w > 0.0 ? u_Reserved[4].w : 0.00454, 0.001, 0.25);
            float cosMoon = dot(dir, moonDir);
            if (cosMoon > 0.0 && lat >= horizonLat - moonRadius) {
                float moonAngle = acos(clamp(cosMoon, -1.0, 1.0));
                float aaWidth = max(fwidth(moonAngle) * 1.25, moonRadius * 0.12);
                float moonDisk = 1.0 - smoothstep(max(moonRadius - aaWidth, 0.0), moonRadius + aaWidth, moonAngle);
                float horizonMask = smoothstep(horizonLat - moonRadius, horizonLat + moonRadius * 0.25, lat);
                float3 refUp = (abs(moonDir.y) < 0.99) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
                float3 mRight = normalize(cross(refUp, moonDir));
                float3 mUp = cross(moonDir, mRight);
                float sinMax = max(sin(moonRadius), 1e-4);
                float dx = dot(dir, mRight) / sinMax;
                float dy = dot(dir, mUp) / sinMax;
                float r2 = saturate(dx * dx + dy * dy);
                float3 moonSurfN = normalize(mRight * dx + mUp * dy - moonDir * sqrt(max(0.0, 1.0 - r2)));
                float mare = 0.80 + 0.20 * sin(moonSurfN.x * 7.5 + sin(moonSurfN.y * 5.2 + moonSurfN.z * 6.1));
                float phaseLit = saturate(dot(moonSurfN, sunDir) * 1.25 + 0.28);
                float2 mTransUV = SkyboxAtmoTransmittanceUV(r, moonDir.y, groundR, topR);
                float3 moonT = max(u_AtmoTransmittanceLUT.SampleLevel(u_EnvironmentSampler, mTransUV, 0.0).rgb, 0.0);
                skyColor += moonColor * moonT * moonDisk * horizonMask * (phaseLit * mare * moonIntensity * 4.5);
            }
        }

        if (dir.y > 0.02 && dayFactor < 0.6) {
            float nightFade = (1.0 - dayFactor) * smoothstep(0.02, 0.18, dir.y);
            float2 starTransUV = SkyboxAtmoTransmittanceUV(r, dir.y, groundR, topR);
            float3 starExt = max(u_AtmoTransmittanceLUT.SampleLevel(u_EnvironmentSampler, starTransUV, 0.0).rgb, 0.0);
            skyColor += EvaluateIsotropicStars(dir, nightFade) * lerp(float3(1.0, 1.0, 1.0), starExt, 0.55);
        }

        skyColor = clamp(skyColor, 0.0, 65000.0);
        int toneMapMode = (int)u_Params.z;
        if (toneMapMode < 0) {
            return float4(skyColor, 1.0);
        }
        float expVal = (u_Reserved[0].y > 0.0) ? u_Reserved[0].y : 1.0;
        float3 exposed = skyColor * expVal;
        float3 mappedColor = (toneMapMode == 0) ? ToneMapACES(exposed)
                           : (toneMapMode == 1) ? ToneMapReinhard(exposed)
                           : (toneMapMode == 2) ? ToneMapUncharted2(exposed)
                           : saturate(exposed);
        float gamma = (u_Params.w > 0.0) ? u_Params.w : 2.2;
        float3 sdrSky = pow(max(mappedColor, 0.0.xxx), 1.0 / gamma);
        return float4(ApplySkyboxDither(sdrSky, input.Position.xy), 1.0);
    }
    if(u_Reserved[0].x>0.5) {
        float3 environmentRay=normalize(input.ViewRay);
        float angle=u_Reserved[0].z;
        float s=sin(angle), c=cos(angle);
        environmentRay=float3(c*environmentRay.x-s*environmentRay.z,environmentRay.y,s*environmentRay.x+c*environmentRay.z);
        float3 radiance=clamp(u_EnvironmentCube.SampleLevel(u_EnvironmentSampler,environmentRay,0).rgb*max(u_Reserved[0].y,0),0,65000);
        if(u_Params.z<0) return float4(radiance,1);
        return float4(pow(ToneMapACES(radiance),1.0/2.2),1);
    }
    float3 dir = normalize(input.ViewRay);
    float3 sunDir = normalize(u_SunDirection.xyz);

    float sunElev = u_SunDirection.w;
    float dayFactor = u_SunColor.w;
    float sunsetFactor = u_ZenithColor.w;
    float turbidity = u_HorizonColor.w;
    float exposure = u_GroundColor.w;

    // Dynamic Sunset Horizon & Night Zenith Colors
    float3 sunsetHorizon = float3(1.0, 0.45, 0.15);
    float3 dynamicHorizon = lerp(u_HorizonColor.rgb, sunsetHorizon, sunsetFactor * 0.85);

    float3 nightZenith = float3(0.015, 0.025, 0.06);
    float3 nightHorizon = float3(0.04, 0.05, 0.08);
    float3 dynamicZenith = lerp(nightZenith, u_ZenithColor.rgb, dayFactor);
    dynamicHorizon = lerp(nightHorizon, dynamicHorizon, dayFactor);

    // 1. Rayleigh Atmospheric Scattering Gradient
    float3 skyColor;
    if (dir.y >= 0.0) {
        // Upper hemisphere (Horizon -> Zenith)
        float t = pow(dir.y, clamp(0.55 * turbidity, 0.2, 2.0));
        skyColor = lerp(dynamicHorizon, dynamicZenith, t);
    } else {
        // Lower hemisphere (Horizon -> Ground floor)
        float t = pow(-dir.y, 0.5);
        skyColor = lerp(dynamicHorizon, u_GroundColor.rgb * (0.3 + 0.7 * dayFactor), t);
    }

    // 2. Solar Scattering & Sun Disk
    float cosTheta = dot(dir, sunDir);
    if (cosTheta > 0.0 && dot(u_SunColor.rgb, u_SunColor.rgb) > 0.0) {
        // Forward Mie scattering corona halo
        float sunGlow = u_Params.y;
        float glowExp = max(16.0 / max(sunGlow, 0.01), 1.0);
        float glow = pow(cosTheta, glowExp) * dayFactor;
        float3 haloColor = lerp(u_SunColor.rgb, sunsetHorizon, sunsetFactor * 0.5);
        skyColor += haloColor * glow * 1.8;

        // Sharp analytical sun disk with soft anti-aliased limb
        float sunSize = u_Params.x;
        float sunAngle = acos(clamp(cosTheta, -1.0, 1.0));
        float radius = max(sunSize, 0.005);
        float disk = 1.0 - smoothstep(radius * 0.90, radius * 1.08, sunAngle);
        disk *= step(0.0, sunElev + radius); // Hide sun when fully below horizon
        skyColor += u_SunColor.rgb * disk * 12.0 * dayFactor;
    }

    // 3. Subtle Night Sky Stars (Isotropic 3D cubemap cells)
    if (dir.y > 0.02 && dayFactor < 0.6) {
        float nightFade = (1.0 - dayFactor) * smoothstep(0.02, 0.18, dir.y);
        skyColor += EvaluateIsotropicStars(dir, nightFade);
    }

    // 4. Photometric Exposure, Tone Mapping & Display Gamma EOTF
    float expVal = (exposure > 0.0) ? exposure : 1.0;
    float3 exposed = skyColor * expVal;

    int toneMapMode = (int)u_Params.z;
    if (toneMapMode < 0) {
        // Linear HDR Radiance Output for subsequent Tone Mapping Post-Processing Pass
        return float4(skyColor, 1.0);
    }

    float3 mappedColor;
    if (toneMapMode == 0) {
        mappedColor = ToneMapACES(exposed);
    } else if (toneMapMode == 1) {
        mappedColor = ToneMapReinhard(exposed);
    } else if (toneMapMode == 2) {
        mappedColor = ToneMapUncharted2(exposed);
    } else {
        mappedColor = saturate(exposed);
    }

    float gamma = (u_Params.w > 0.0) ? u_Params.w : 2.2;
    float3 srgbColor = pow(max(mappedColor, 0.0.xxx), 1.0 / gamma);

    return float4(ApplySkyboxDither(srgbColor, input.Position.xy), 1.0);
}
