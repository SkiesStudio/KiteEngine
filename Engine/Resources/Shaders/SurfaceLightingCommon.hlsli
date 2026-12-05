#ifndef KITE_SURFACE_LIGHTING_COMMON_INCLUDED
#define KITE_SURFACE_LIGHTING_COMMON_INCLUDED

// Canonical shared forward PBR surface lighting kernel for both built-in materials
// (ForwardPBR.hlsl) and authored Material Graph shaders (MaterialSurface.hlsl).
// Expects PBRCommon.hlsli, Occlusion.hlsli, FroxelFogCommon.hlsli, LocalShadows.hlsli,
// ReflectionProbeCommon.hlsli, DDGICommon.hlsli, MultiLightBuffer, CascadeReceiver,
// Scene constants, environment/shadow maps, and samplers to be declared prior to inclusion.

#ifndef KITE_FOG_SAMPLER
#define KITE_FOG_SAMPLER u_EnvironmentSampler
#endif

// Clamp utilities compatible across DXC HLSL and Slang
float ClampZeroOne(float value) {
    return clamp(value, 0.0, 1.0);
}
float2 ClampZeroOne(float2 value) {
    return clamp(value, float2(0.0, 0.0), float2(1.0, 1.0));
}
float3 ClampZeroOne(float3 value) {
    return clamp(value, float3(0.0, 0.0, 0.0), float3(1.0, 1.0, 1.0));
}
float4 ClampZeroOne(float4 value) {
    return clamp(value, float4(0.0, 0.0, 0.0, 0.0), float4(1.0, 1.0, 1.0, 1.0));
}

// GLSL-compatible modulo utility: mod(x, y) = x - y * floor(x / y)
float glsl_mod(float x, float y) {
    return x - y * floor(x / y);
}

// -----------------------------------------------------------------------------
// Physical Unit Conversion (M15-U1-01.1: Frozen)
// -----------------------------------------------------------------------------
static const float DIRECT_LUX_TO_RADIANCE = 0.000035;
static const float LOCAL_INTENSITY_SCALE = 0.05;

// -----------------------------------------------------------------------------
// Solar Angular Radius Policy (M15-U1-01.2: Frozen)
// -----------------------------------------------------------------------------
static const float SUN_DEFAULT_ANGULAR_RADIUS = 0.00462512;
static const float SUN_MAX_ANGULAR_RADIUS = 0.25;

// -----------------------------------------------------------------------------
// BRDF Normalization Contract (M15-U1-01.3: Frozen)
// -----------------------------------------------------------------------------
static const float BRDF_DIFFUSE_NORMALIZATION = 0.31830988618379067154; // 1.0 / PI
static const float BRDF_SPECULAR_DENOMINATOR_SCALE = 4.0;

struct MaterialSurface {
    float3 BaseColor;
    float Metallic;
    float Roughness;
    float3 Normal; // Tangent-space direction; default (0, 0, 1).
    float3 Emission;
    float AO;
    float Clearcoat;
    float ClearcoatRoughness;
    float Anisotropy;
    float AnisotropyRotation;
    float3 SheenColor;
    float SheenRoughness;
    float3 SubsurfaceColor;
    float SubsurfaceRadius;
    float3 AbsorptionColor;
    float IOR;
    float Dispersion;
    uint FeatureFlags;
    float Opacity;
    float RefractionStrength;
    float Thickness;
    float3 RefractionTint;
    uint SurfaceType; // 0: Opaque, 1: Cutout, 2: Transparent, 3: Additive
};

struct ForwardSurfaceEval {
    float4 Color;
    float3 Environment;
    float3 Response;
    float Roughness;
    float ReflectionEnabled;
    float3 DiffuseSSS;
    float4 ControlSSS;
    float3 CrispSpecularAndEmissive;
};

ForwardSurfaceEval MakeForwardSurfaceEval(
    float4 color,
    float3 environment,
    float3 response,
    float roughness,
    float reflectionEnabled,
    float3 diffuseSSS,
    float4 controlSSS,
    float3 crispSpecularAndEmissive) {
    ForwardSurfaceEval result;
    result.Color = color;
    result.Environment = environment;
    result.Response = response;
    result.Roughness = roughness;
    result.ReflectionEnabled = reflectionEnabled;
    result.DiffuseSSS = diffuseSSS;
    result.ControlSSS = controlSSS;
    result.CrispSpecularAndEmissive = crispSpecularAndEmissive;
    return result;
}

float3 KiteSafeNormal(float3 value, float3 fallback) {
    return dot(value, value) > 1e-12 ? normalize(value) : fallback;
}

void KiteComputeOrthonormalTBN(
    float3 worldNormal,
    float4 worldTangent,
    out float3 geometricNormal,
    out float3 tangent,
    out float3 bitangent) {
    geometricNormal = KiteSafeNormal(worldNormal, float3(0, 1, 0));
    float3 fallbackTangent = abs(geometricNormal.z) < 0.99
        ? cross(float3(0, 0, 1), geometricNormal)
        : cross(float3(0, 1, 0), geometricNormal);
    tangent = KiteSafeNormal(worldTangent.xyz - geometricNormal * dot(worldTangent.xyz, geometricNormal),
                             normalize(fallbackTangent));
    bitangent = normalize(cross(geometricNormal, tangent)) * (worldTangent.w < 0.0 ? -1.0 : 1.0);
}

void KiteRotateAnisotropicBasis(
    inout float3 tangent,
    inout float3 bitangent,
    float rotationTurns) {
    float sn, cs;
    sincos(rotationTurns * 2.0 * PI, sn, cs);
    float3 rotatedT = tangent * cs + bitangent * sn;
    bitangent = bitangent * cs - tangent * sn;
    tangent = rotatedT;
}

void KiteBuildShadingBasis(float3 shadedNormal, float4 worldTangent, out float3 tangent, out float3 bitangent) {
    float3 t = worldTangent.xyz - shadedNormal * dot(shadedNormal, worldTangent.xyz);
    if (dot(t, t) < 1e-8) {
        t = cross(abs(shadedNormal.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0), shadedNormal);
    }
    tangent = normalize(t);
    bitangent = normalize(cross(shadedNormal, tangent)) * (worldTangent.w < 0.0 ? -1.0 : 1.0);
}

float3 KiteEvaluateWorldNormalFromTBN(float3 worldNormal, float4 worldTangent, float3 surfaceNormalTS) {
    float3 geometricNormal, tangent, bitangent;
    KiteComputeOrthonormalTBN(worldNormal, worldTangent, geometricNormal, tangent, bitangent);
    return KiteSafeNormal(
        tangent * surfaceNormalTS.x + bitangent * surfaceNormalTS.y + geometricNormal * surfaceNormalTS.z,
        geometricNormal);
}

float3 RotateEnvironmentDirection(float3 direction) {
    float angle = u_LightReserved[0].w;
    float s = sin(angle), c = cos(angle);
    return float3(c * direction.x - s * direction.z, direction.y, s * direction.x + c * direction.z);
}

float CascadeVisibility(uint cascade, float3 world, float3 normal, float3 sun) {
    float ndl = saturate(dot(normal, sun));
    float3 offset = normal * u_CascadeBias.z * (1 - ndl);
    float4 clipPosition = mul(u_CascadeMatrices[cascade], float4(world + offset, 1));
    if (clipPosition.w <= 0) return 1;
    float3 clip = clipPosition.xyz / clipPosition.w;
    if (any(abs(clip.xy) > 1) || clip.z < 0 || clip.z > 1) return 1;
    float2 local = clip.xy * float2(.5, -.5) + .5;
    float2 tile = float2(cascade % 2, cascade / 2) * .5;
    float2 uv = tile + local * .5;
    float halfTexel = u_CascadeAtlas.y * .5;
    float reference = clip.z - u_CascadeBias.x - u_CascadeBias.y * (1 - ndl);
    float visibility = 0;
    [unroll] for (int y = -2; y <= 2; ++y) [unroll] for (int x = -2; x <= 2; ++x) {
        float2 tap = clamp(uv + float2(x, y) * u_CascadeAtlas.y * u_CascadeBias.w,
                           tile + halfTexel, tile + .5 - halfTexel);
        visibility += u_CascadeDepth.SampleCmpLevelZero(u_ShadowSampler, tap, reference);
    }
    return visibility / 25;
}

float SunShadowVisibility(float3 world, float3 normal, float3 sun, float depth) {
    uint count = (uint)u_CascadeAtlas.x;
    if (count == 0) return 1;
    if (depth < u_CascadeAtlas.w || depth > u_CascadeSplits[count - 1]) return 1;
    uint cascade = 0;
    [unroll] for (uint c = 0; c < 3; ++c) if (c + 1 < count && depth > u_CascadeSplits[c]) cascade = c + 1;
    float value = CascadeVisibility(cascade, world, normal, sun);
    // Blend the final 10% of a split, and fade out at max shadow distance.
    float start = cascade == 0 ? u_CascadeAtlas.w : u_CascadeSplits[cascade - 1];
    float end = u_CascadeSplits[cascade];
    float blend = saturate((depth - lerp(start, end, .9)) / max((end - start) * .1, 1e-6));
    if (blend > 0) value = lerp(value, cascade + 1 < count ? CascadeVisibility(cascade + 1, world, normal, sun) : 1, blend);
    return value;
}

float KiteComputeViewDepthFromClip(float3 worldPos) {
    float4 cameraClip = mul(u_ViewProjection, float4(worldPos, 1.0));
    float4 unproject = float4(-u_Projection[3][3], u_Projection[2][3], u_Projection[3][2], -u_Projection[2][2]);
    return -KiteOcclusionViewDepth(cameraClip.z / max(cameraClip.w, 1e-6), unproject);
}

float KiteSunShadowVisibility(float3 world, float3 normal, float3 sun) {
    return SunShadowVisibility(world, normal, sun, KiteComputeViewDepthFromClip(world));
}

float2 AnisotropicAxes(float roughness, float anisotropy) {
    float aspect = sqrt(1.0 - 0.9 * abs(clamp(anisotropy, -1.0, 1.0)));
    float a = max(roughness * roughness, 0.001);
    return anisotropy >= 0 ? float2(a / aspect, a * aspect) : float2(a * aspect, a / aspect);
}

float MaterialDistribution(float3 N, float3 H, float3 T, float3 B, float roughness, float anisotropy) {
    float2 axes = AnisotropicAxes(roughness, anisotropy);
    float3 v = float3(dot(T, H) / axes.x, dot(B, H) / axes.y, dot(N, H));
    float d = dot(v, v);
    return 1.0 / max(PI * axes.x * axes.y * d * d, 1e-8);
}

float AnisotropicLambda(float3 N, float3 W, float3 T, float3 B, float2 axes) {
    float nw = max(abs(dot(N, W)), 0.001);
    float2 projected = float2(dot(T, W), dot(B, W)) * axes;
    return 0.5 * (sqrt(1.0 + dot(projected, projected) / (nw * nw)) - 1.0);
}

float MaterialGeometry(float3 N, float3 V, float3 L, float3 T, float3 B, float roughness, float anisotropy) {
    float2 axes = AnisotropicAxes(roughness,anisotropy);
    return 1.0 / (1.0 + AnisotropicLambda(N,V,T,B,axes) + AnisotropicLambda(N,L,T,B,axes));
}

// The fitted LTC is isotropic. Preserve authored anisotropic material response with
// the existing representative-point approximation until an anisotropic LTC fit is available.
float3 EvaluateAnisotropicAreaSpecular(RectLightData light, float3 P, float3 N, float3 V,
    float3 T, float3 B, float roughness, float anisotropy, float3 F0, float diffuseFormFactor) {
    float3 D = normalize(light.DirectionAndHeight.xyz);
    float3 U = normalize(light.UpAndRange.xyz);
    float3 R = normalize(cross(D, U));
    U = cross(R, D);
    float3 center = light.PositionAndWidth.xyz;
    float3 samplePosition = center;
    float denominator = dot(reflect(-V, N), D);
    if (abs(denominator) > 1e-5) {
        float distance = dot(center - P, D) / denominator;
        if (distance > 0.0) samplePosition = P + reflect(-V, N) * distance;
    }
    float2 halfSize = max(float2(light.PositionAndWidth.w, abs(light.DirectionAndHeight.w)) * 0.5, 0.005);
    float2 local = float2(dot(samplePosition - center, R), dot(samplePosition - center, U));
    if (light.DirectionAndHeight.w < 0.0) {
        float radius = length(local / halfSize);
        if (radius > 1.0) local /= radius;
    } else {
        local = clamp(local, -halfSize, halfSize);
    }
    samplePosition = center + R * local.x + U * local.y;
    float3 toPoint = samplePosition - P;
    float pointLength = length(toPoint);
    if (pointLength < 1e-5) return 0.0;
    float3 L = toPoint / pointLength;
    float nl = saturate(dot(N, L));
    float nv = max(dot(N, V), 0.001);
    float3 H = normalize(V + L);
    float3 brdf = MaterialDistribution(N, H, T, B, roughness, anisotropy) *
        MaterialGeometry(N, V, L, T, B, roughness, anisotropy) *
        FresnelSchlick(saturate(dot(V, H)), F0) / max(4.0 * nv * nl, 0.001);
    float centerLength = length(center - P);
    float centerNl = centerLength > 1e-5 ? saturate(dot(N, (center - P) / centerLength)) : 1.0;
    float solidAngle = min(2.0 * PI, PI * diffuseFormFactor / max(centerNl, 0.05));
    return brdf * nl * solidAngle;
}

void ApplyClearcoatSplit(
    inout float3 diffLighting,
    inout float3 specLighting,
    float3 N,
    float3 V,
    float3 L,
    float nl,
    float coatStrength,
    float coatRoughness,
    float specularToggle) {
    float coat = saturate(coatStrength) * specularToggle;
    if (coat <= 0.0) return;
    float r = clamp(coatRoughness, 0.04, 1.0);
    float3 H = normalize(V + L);
    float f = 0.04 + 0.96 * pow(1.0 - saturate(dot(V, H)), 5.0);
    float nv = max(dot(N, V), 0.001);
    float coatBRDF = DistributionGGX(N, H, r) * GeometrySmith(N, V, L, r) * f / max(4.0 * nv * max(nl, 0.001), 0.0001);
    float atten = (1.0 - coat * f) * (1.0 - coat * f);
    diffLighting *= atten;
    specLighting = specLighting * atten + coat * coatBRDF * nl;
}

struct KiteSurfaceLightingInput {
    float3 WorldPos;
    float4 PositionCS;
    float3 Normal;
    float3 ViewDir;
    float3 Tangent;
    float3 Bitangent;
    float SpecularToggle;
    float EnvToggle;
    float ShadowDepth;
    float FogViewDepth;
    float Alpha;
    float SubsurfaceObjectKey;
    bool IsOpaqueSurface;
    bool IsTransparent;
    bool IsAdditive;
    bool ApplyForwardFog;
    bool HasRefractionBackdrop;
    bool LegacyLuxThreshold;
};

struct KiteLocalLightEvalContext {
    float3 WorldPos;
    float3 N;
    float3 V;
    float  NdotV;
    float3 Tangent;
    float3 Bitangent;
    float3 Albedo;
    float  Metallic;
    float  Roughness;
    float3 F0;
    float3 GGXEnergyComp;
    float  SpecularToggle;
    float  CoatStrength;
    float  CoatRoughness;
    float  Anisotropy;
    float3 SheenColor;
    float  SheenRoughness;
    bool   HasSSS;
    float3 SSSTint;
    float  SSSGain;
    float2 ScreenPx;
};

void KiteAccumulatePointOrDir(
    KiteLocalLightEvalContext ctx,
    float4 posAndRadius,
    float4 colorAndIntensity,
    float  falloffExp,
    float  minRadiusSq,
    bool   isDirectional,
    uint   shadowSlot,
    inout float3 diffLo,
    inout float3 specLo) {
    float3 L;
    float3 radiance;
    if (isDirectional) {
        L = normalize(posAndRadius.xyz);
        radiance = max(colorAndIntensity.rgb, 0.0) * colorAndIntensity.w;
    } else {
        float radius = posAndRadius.w;
        if (radius <= 0.0) return;
        float3 lightVec = posAndRadius.xyz - ctx.WorldPos;
        float dist = length(lightVec);
        if (dist >= radius || dist <= 0.0001) return;
        L = lightVec / dist;

        float minRadius = max(0.0025, minRadiusSq);
        float distSq = max(dist * dist, minRadius);
        float ratio = dist / radius;
        float ratio4 = ratio * ratio * ratio * ratio;
        float window = ClampZeroOne(1.0 - ratio4);
        float attenuation = (window * window) / distSq;
        if (falloffExp > 0.1 && abs(falloffExp - 1.0) > 0.01) {
            attenuation = pow(max(attenuation, 0.0), falloffExp);
        }
#ifdef KITE_VSM_ENABLED
        float shadowVis = (shadowSlot < 16u)
            ? (KiteVSMIsActive()
                ? KiteVSMPointShadowVisibility(shadowSlot, posAndRadius.xyz, ctx.WorldPos, ctx.N, L, ctx.ScreenPx)
                : PointShadowVisibility(shadowSlot, posAndRadius.xyz, ctx.WorldPos, ctx.N, L))
            : 1.0;
#else
        float shadowVis = (shadowSlot < 16u)
            ? PointShadowVisibility(shadowSlot, posAndRadius.xyz, ctx.WorldPos, ctx.N, L)
            : 1.0;
#endif
        radiance = max(colorAndIntensity.rgb, 0.0) * (colorAndIntensity.w * attenuation * LOCAL_INTENSITY_SCALE) * shadowVis;
    }

    float NdotL = max(dot(ctx.N, L), 0.0);
    float pWrap = 0.0;
    float NdotL_Diff = saturate((dot(ctx.N, L) + pWrap) / ((1.0 + pWrap) * (1.0 + pWrap)));
    if (ctx.HasSSS)
        diffLo += EvaluateDirectSubsurfaceDiffuse(ctx.N, ctx.V, L, ctx.Metallic, ctx.SSSTint, ctx.SSSGain) * radiance;
    if (NdotL <= 0.0 && NdotL_Diff <= 0.0) return;

    float3 H = KiteSafeNormal(ctx.V + L, ctx.N);
    float  NDF = MaterialDistribution(ctx.N, H, ctx.Tangent, ctx.Bitangent, ctx.Roughness, ctx.Anisotropy);
    float  G   = MaterialGeometry(ctx.N, ctx.V, L, ctx.Tangent, ctx.Bitangent, ctx.Roughness, ctx.Anisotropy);
    float3 F   = FresnelSchlick(max(dot(H, ctx.V), 0.0), ctx.F0);

    float3 numerator   = NDF * G * F;
    float  denominator = BRDF_SPECULAR_DENOMINATOR_SCALE * ctx.NdotV * max(NdotL, 0.001) + 0.0001;
    float3 specular    = numerator / denominator * ctx.SpecularToggle * ctx.GGXEnergyComp;

    float3 kS = F;
    float3 kD = (float3(1.0, 1.0, 1.0) - kS) * (1.0 - ctx.Metallic);
    float3 diffuse = kD * ctx.Albedo * BRDF_DIFFUSE_NORMALIZATION;

    float3 pointDiff = diffuse * NdotL_Diff;
    float3 pointSpec = specular * NdotL;
    ApplyClearcoatSplit(pointDiff, pointSpec, ctx.N, ctx.V, L, NdotL, ctx.CoatStrength, ctx.CoatRoughness, ctx.SpecularToggle);
    ApplyCharlieSheenDirectSplit(pointDiff, pointSpec, ctx.N, H, NdotL, ctx.NdotV, ctx.SheenColor, ctx.SheenRoughness, ctx.SpecularToggle);
    diffLo += pointDiff * radiance;
    specLo += pointSpec * radiance;
}

void KiteAccumulateSpotLight(
    KiteLocalLightEvalContext ctx,
    float4 posAndRange,
    float4 dirAndIntensity,
    float4 colorAndInner,
    float  cosOuter,
    uint   shadowSlot,
    inout float3 diffLo,
    inout float3 specLo) {
    float range = posAndRange.w;
    if (range <= 0.0) return;

    float3 lightVec = posAndRange.xyz - ctx.WorldPos;
    float dist = length(lightVec);
    if (dist >= range || dist <= 0.0001) return;

    float3 L = lightVec / dist;
    float NdotL = max(dot(ctx.N, L), 0.0);

    float3 spotDir = normalize(dirAndIntensity.xyz);
    float cosTheta = dot(-L, spotDir);
    float cosInner = colorAndInner.w;
    if (cosTheta <= cosOuter) return;

    float spotAtten = ClampZeroOne((cosTheta - cosOuter) / max(0.0001, cosInner - cosOuter));
    spotAtten = spotAtten * spotAtten;

    float distSq = max(dist * dist, 0.0025);
    float ratio = dist / range;
    float ratio4 = ratio * ratio * ratio * ratio;
    float window = ClampZeroOne(1.0 - ratio4);
    float distAtten = (1.0 / distSq) * (window * window);

    float totalAtten = distAtten * spotAtten;
#ifdef KITE_VSM_ENABLED
    float shadowVis = (shadowSlot < 16u)
        ? (KiteVSMIsActive()
            ? KiteVSMSpotShadowVisibility(shadowSlot, ctx.WorldPos, ctx.N, L, ctx.ScreenPx)
            : LocalShadowVisibility(u_LocalShadowViews[4u + shadowSlot / 4u][shadowSlot % 4u], ctx.WorldPos, ctx.N, L))
        : 1.0;
#else
    float shadowVis = (shadowSlot < 16u)
        ? LocalShadowVisibility(u_LocalShadowViews[4u + shadowSlot / 4u][shadowSlot % 4u], ctx.WorldPos, ctx.N, L)
        : 1.0;
#endif
    float3 radiance = max(colorAndInner.rgb, 0.0) * (dirAndIntensity.w * totalAtten * LOCAL_INTENSITY_SCALE) * shadowVis;
    if (ctx.HasSSS)
        diffLo += EvaluateDirectSubsurfaceDiffuse(ctx.N, ctx.V, L, ctx.Metallic, ctx.SSSTint, ctx.SSSGain) * radiance;
    if (NdotL <= 0.0) return;

    float3 H = KiteSafeNormal(ctx.V + L, ctx.N);
    float  NDF = MaterialDistribution(ctx.N, H, ctx.Tangent, ctx.Bitangent, ctx.Roughness, ctx.Anisotropy);
    float  G   = MaterialGeometry(ctx.N, ctx.V, L, ctx.Tangent, ctx.Bitangent, ctx.Roughness, ctx.Anisotropy);
    float3 F   = FresnelSchlick(max(dot(H, ctx.V), 0.0), ctx.F0);

    float3 numerator   = NDF * G * F;
    float  denominator = BRDF_SPECULAR_DENOMINATOR_SCALE * ctx.NdotV * max(NdotL, 0.001) + 0.0001;
    float3 specular    = numerator / denominator * ctx.SpecularToggle * ctx.GGXEnergyComp;

    float3 kS = F;
    float3 kD = (float3(1.0, 1.0, 1.0) - kS) * (1.0 - ctx.Metallic);
    float3 diffuse = kD * ctx.Albedo * BRDF_DIFFUSE_NORMALIZATION;

    float3 spotDiff = diffuse * NdotL;
    float3 spotSpec = specular * NdotL;
    ApplyClearcoatSplit(spotDiff, spotSpec, ctx.N, ctx.V, L, NdotL, ctx.CoatStrength, ctx.CoatRoughness, ctx.SpecularToggle);
    ApplyCharlieSheenDirectSplit(spotDiff, spotSpec, ctx.N, H, NdotL, ctx.NdotV, ctx.SheenColor, ctx.SheenRoughness, ctx.SpecularToggle);
    diffLo += spotDiff * radiance;
    specLo += spotSpec * radiance;
}

void KiteAccumulateRectLight(
    KiteLocalLightEvalContext ctx,
    RectLightData rLight,
    inout float3 diffLo,
    inout float3 specLo) {
    LTCAreaLightResult ltc = EvaluateLTCAreaLightTerms(
        rLight.PositionAndWidth,
        rLight.DirectionAndHeight,
        rLight.UpAndRange,
        rLight.ColorAndIntensity,
        ctx.WorldPos,
        ctx.N,
        ctx.V,
        ctx.Albedo,
        ctx.Metallic,
        ctx.Roughness,
        ctx.F0,
        LOCAL_INTENSITY_SCALE);
    if (ltc.RangeAttenuation <= 0.0) return;

    float3 areaDiff = ltc.DiffuseLighting;
    float3 areaSpecular = ltc.SpecularLighting;
    if (abs(ctx.Anisotropy) > 0.00001) {
        float3 anisotropicSpecular = EvaluateAnisotropicAreaSpecular(rLight, ctx.WorldPos, ctx.N, ctx.V,
            ctx.Tangent, ctx.Bitangent, ctx.Roughness, ctx.Anisotropy, ctx.F0, ltc.DiffuseFormFactor);
        float anisotropyBlend = smoothstep(0.0, 0.1, abs(ctx.Anisotropy));
        areaSpecular = lerp(areaSpecular, anisotropicSpecular, anisotropyBlend * anisotropyBlend);
    }
    float3 areaSpec = areaSpecular * ctx.SpecularToggle * ctx.GGXEnergyComp;
    float coat = ctx.CoatStrength * ctx.SpecularToggle;
    if (coat > 0.0) {
        LTCAreaLightResult coatLTC = EvaluateLTCAreaLightTerms(
            rLight.PositionAndWidth, rLight.DirectionAndHeight, rLight.UpAndRange, rLight.ColorAndIntensity,
            ctx.WorldPos, ctx.N, ctx.V, 1.0, 1.0, ctx.CoatRoughness, 0.04, LOCAL_INTENSITY_SCALE);
        float3 attenuation = 1.0 - coat * coatLTC.SpecularAlbedo;
        float3 atten2 = attenuation * attenuation;
        areaDiff *= atten2;
        areaSpec = areaSpec * atten2 + coat * coatLTC.SpecularLighting;
    }
    ApplyCharlieSheenAreaSplit(
        areaDiff,
        areaSpec,
        rLight.PositionAndWidth,
        rLight.DirectionAndHeight,
        rLight.UpAndRange,
        ctx.WorldPos,
        ctx.N,
        ctx.V,
        ltc.DiffuseFormFactor,
        ctx.SheenColor,
        ctx.SheenRoughness,
        ctx.SpecularToggle);
    diffLo += areaDiff * ltc.Radiance;
    specLo += areaSpec * ltc.Radiance;
    if (ctx.HasSSS) {
        diffLo += ltc.DiffuseFormFactor * ctx.SSSTint * ctx.SSSGain * (1.0 - ctx.Metallic) * ltc.Radiance;
    }
}

#ifdef KITE_CLUSTERED_LIGHTING_COMMON_INCLUDED
void KiteAccumulateClusteredRecord(
    KiteLocalLightEvalContext ctx,
    ClusteredLightRecord rec,
    inout float3 diffLo,
    inout float3 specLo) {
    uint lType = rec.Meta.x;
    uint shadowSlot = rec.Meta.y;
    if (lType == KITE_CLUSTER_LIGHT_TYPE_DIRECTIONAL) {
        KiteAccumulatePointOrDir(
            ctx,
            float4(rec.DirectionAndIntensity.xyz, 0.0),
            float4(rec.ColorAndParam0.rgb, rec.DirectionAndIntensity.w),
            1.0, 0.0025, true, 0xFFFFFFFFu, diffLo, specLo);
    } else if (lType == KITE_CLUSTER_LIGHT_TYPE_POINT) {
        KiteAccumulatePointOrDir(
            ctx,
            rec.PositionAndRange,
            float4(rec.ColorAndParam0.rgb, rec.DirectionAndIntensity.w),
            rec.ColorAndParam0.w, rec.AuxAndParam1.w, false, shadowSlot, diffLo, specLo);
    } else if (lType == KITE_CLUSTER_LIGHT_TYPE_SPOT) {
        KiteAccumulateSpotLight(
            ctx,
            rec.PositionAndRange,
            rec.DirectionAndIntensity,
            float4(rec.ColorAndParam0.rgb, rec.ColorAndParam0.w),
            rec.AuxAndParam1.w, shadowSlot, diffLo, specLo);
    } else if (lType == KITE_CLUSTER_LIGHT_TYPE_RECT) {
        RectLightData rLight;
        rLight.PositionAndWidth = float4(rec.PositionAndRange.xyz, rec.ColorAndParam0.w);
        rLight.DirectionAndHeight = float4(rec.DirectionAndIntensity.xyz, rec.AuxAndParam1.w);
        rLight.UpAndRange = float4(rec.AuxAndParam1.xyz, rec.PositionAndRange.w);
        rLight.ColorAndIntensity = float4(rec.ColorAndParam0.rgb, rec.DirectionAndIntensity.w);
        KiteAccumulateRectLight(ctx, rLight, diffLo, specLo);
    }
}
#endif

// Shared physically based forward lighting integration kernel:
// Direct sun/point/spot/LTC-area + Anisotropy + Clearcoat + Charlie Sheen +
// Separable SSS + GGX energy compensation + Multi-bounce AO + IBL/Multi-Probe/DDGI +
// Froxel fog + Legacy SDR ACES Filmic/Gamma fallback.
ForwardSurfaceEval KiteEvaluateSurfaceLighting(MaterialSurface surface, KiteSurfaceLightingInput input) {
    float4 albedo = float4(max(surface.BaseColor, float3(0.0, 0.0, 0.0)), input.Alpha);
    float metallic = saturate(surface.Metallic);
    float roughness = clamp(surface.Roughness, 0.04, 1.0);
    float3 emissive = max(surface.Emission, float3(0.0, 0.0, 0.0));
    float coatStrength = saturate(surface.Clearcoat);
    float coatRoughness = clamp(surface.ClearcoatRoughness, 0.04, 1.0);
    float anisotropy = clamp(surface.Anisotropy, -1.0, 1.0);
    float specularToggle = saturate(input.SpecularToggle);
    float envToggle = saturate(input.EnvToggle);

    float3 N = input.Normal;
    float3 V = input.ViewDir;
    if (dot(N, V) < 0.0) {
        N = -N;
    }
    float NdotV = max(dot(N, V), 0.001);
    float3 tangent = input.Tangent;
    float3 bitangent = input.Bitangent;

    // 5. Base Reflectivity F0 (Dielectric = 0.04, Metal = Albedo)
    float3 F0 = float3(0.04, 0.04, 0.04);
    F0 = lerp(F0, albedo.rgb, metallic);

    // M14-U1.1: Kulla-Conty/Filament GGX energy compensation.
    float2 ggxDFG = u_BRDFLUT.SampleLevel(u_EnvironmentSampler, float2(NdotV, roughness), 0.0).rg;
    float ggxSingleScatterEnergy = ggxDFG.x + ggxDFG.y;
    if (!isfinite(ggxSingleScatterEnergy) || ggxSingleScatterEnergy <= 0.0)
        ggxSingleScatterEnergy = 1.0;
    ggxSingleScatterEnergy = clamp(ggxSingleScatterEnergy, 0.05, 1.0);
    float3 ggxEnergyCompensation = min(1.0 + F0 * (1.0 / ggxSingleScatterEnergy - 1.0), 8.0);

    // Direct Radiance Accumulation (split into diffuse + crisp specular for SSS)
    float2 screenVisibility = input.IsOpaqueSurface
        ? KiteForwardVisibility(input.PositionCS.xyz, u_Projection, u_LightReserved[1].yz)
        : float2(1.0, 1.0);
    float ao = saturate(surface.AO) * screenVisibility.x;
    float3 diffLo = float3(0.0, 0.0, 0.0);
    float3 specLo = float3(0.0, 0.0, 0.0);
    const bool hasSSS = (input.IsOpaqueSurface && surface.SubsurfaceRadius > 0.001);
    const float sssGain = hasSSS ? min(surface.SubsurfaceRadius, 1.0) * 0.25 : 0.0;
    const float3 sssTint = saturate(surface.SubsurfaceColor);

    // 6. Primary Directional Sun Light (Physical Illuminance in Lux)
    bool hasMultiLightSun = (u_LightCounts.z > 0u);
    float3 sunDir = hasMultiLightSun ? normalize(u_SunLight.DirectionAndIlluminance.xyz)
                                     : (length(u_SunDirection.xyz) > 0.01 ? normalize(u_SunDirection.xyz) : normalize(float3(0.45, 0.85, 0.25)));
    float sunIntensity = hasMultiLightSun ? max(u_SunLight.DirectionAndIlluminance.w,0.0) * DIRECT_LUX_TO_RADIANCE
                                          : (input.LegacyLuxThreshold && u_SunDirection.w > 10.0 ? u_SunDirection.w * DIRECT_LUX_TO_RADIANCE : max(u_SunDirection.w, 0.0));
    float3 sunColor = hasMultiLightSun ? u_SunLight.ColorAndAmbient.rgb : u_SunColor.rgb;
    float shadowDepth = input.ShadowDepth;
#ifdef KITE_VSM_ENABLED
    float rawSunVis = KiteVSMIsActive()
        ? KiteVSMSunShadowVisibility(input.WorldPos, N, sunDir, input.PositionCS.xy)
        : SunShadowVisibility(input.WorldPos, N, sunDir, shadowDepth);
#else
    float rawSunVis = SunShadowVisibility(input.WorldPos, N, sunDir, shadowDepth);
#endif
    float3 sunRadiance = max(sunColor, float3(0.0, 0.0, 0.0)) * sunIntensity *
        KiteDirectionalVisibility(rawSunVis, screenVisibility.y);

    float NdotL_Sun = max(dot(N, sunDir), 0.0);
    float sunWrap = 0.0;
    float NdotL_Sun_Diff = saturate((dot(N, sunDir) + sunWrap) / ((1.0 + sunWrap) * (1.0 + sunWrap)));

    if (hasSSS)
        diffLo += EvaluateDirectSubsurfaceDiffuse(N, V, sunDir, metallic, sssTint, sssGain) * sunRadiance;
    if (NdotL_Sun > 0.0 || NdotL_Sun_Diff > 0.0) {
        float3 H = KiteSafeNormal(V + sunDir, N);
        float sunAngularRadius = hasMultiLightSun ? clamp(u_SunLight.ShadowParams.z, 0.0, SUN_MAX_ANGULAR_RADIUS) : SUN_DEFAULT_ANGULAR_RADIUS;
        float sunConvolvedRoughness = sqrt(saturate(roughness * roughness + sunAngularRadius * sunAngularRadius));
        float  NDF = MaterialDistribution(N, H, tangent, bitangent, sunConvolvedRoughness, anisotropy);
        float  G   = MaterialGeometry(N, V, sunDir, tangent, bitangent, sunConvolvedRoughness, anisotropy);
        float3 F   = FresnelSchlick(max(dot(H, V), 0.0), F0);

        float3 numerator   = NDF * G * F;
        float  denominator = BRDF_SPECULAR_DENOMINATOR_SCALE * NdotV * max(NdotL_Sun, 0.001) + 0.0001;
        float3 specular    = numerator / denominator * specularToggle * ggxEnergyCompensation;

        float3 kS = F;
        float3 kD = (float3(1.0, 1.0, 1.0) - kS) * (1.0 - metallic);
        float3 diffuse = kD * albedo.rgb * BRDF_DIFFUSE_NORMALIZATION;

        float3 sunDiff = diffuse * NdotL_Sun_Diff;
        float3 sunSpec = specular * NdotL_Sun;
        ApplyClearcoatSplit(sunDiff, sunSpec, N, V, sunDir, NdotL_Sun, coatStrength, coatRoughness, specularToggle);
        ApplyCharlieSheenDirectSplit(sunDiff, sunSpec, N, H, NdotL_Sun, NdotV, surface.SheenColor, surface.SheenRoughness, specularToggle);
        diffLo += sunDiff * sunRadiance;
        specLo += sunSpec * sunRadiance;
    }

    // 7/8/8b. Local Lights (Clustered Forward+ space3 when active; legacy fixed arrays otherwise)
    KiteLocalLightEvalContext localCtx;
    localCtx.WorldPos = input.WorldPos;
    localCtx.N = N;
    localCtx.V = V;
    localCtx.NdotV = NdotV;
    localCtx.Tangent = tangent;
    localCtx.Bitangent = bitangent;
    localCtx.Albedo = albedo.rgb;
    localCtx.Metallic = metallic;
    localCtx.Roughness = roughness;
    localCtx.F0 = F0;
    localCtx.GGXEnergyComp = ggxEnergyCompensation;
    localCtx.SpecularToggle = specularToggle;
    localCtx.CoatStrength = coatStrength;
    localCtx.CoatRoughness = coatRoughness;
    localCtx.Anisotropy = anisotropy;
    localCtx.SheenColor = surface.SheenColor;
    localCtx.SheenRoughness = surface.SheenRoughness;
    localCtx.HasSSS = hasSSS;
    localCtx.SSSTint = sssTint;
    localCtx.SSSGain = sssGain;
    localCtx.ScreenPx = input.PositionCS.xy;

#ifdef KITE_CLUSTERED_LIGHTING_COMMON_INCLUDED
    if (KiteClusteredLightingEnabled()) {
        ClusterLightHeader clHdr = g_ClusterLightHeader[0];
        uint clusterIdx = KiteComputeClusterIndexFromFragment(input.PositionCS.xy, input.WorldPos);
        uint4 clCell = g_ClusterGrid[clusterIdx];
        uint listCount = clCell.y;
        [loop] for (uint ci = 0u; ci < listCount; ++ci) {
            uint lightIdx = g_ClusterLightIndices[clCell.x + ci];
            KiteAccumulateClusteredRecord(localCtx, g_ClusteredLights[lightIdx], diffLo, specLo);
        }
        if (clCell.z != KITE_CLUSTER_NO_OVERFLOW &&
            (clHdr.LightAndMode.y & KITE_CLUSTER_MODE_OVERFLOW_FALLBACK) != 0u) {
            uint tailEnd = min(clHdr.LightAndMode.x, clHdr.CapacityParams.z);
            [loop] for (uint fi = clCell.z; fi < tailEnd; ++fi) {
                KiteAccumulateClusteredRecord(localCtx, g_ClusteredLights[fi], diffLo, specLo);
            }
        }
    } else
#endif
    {
        // 7. Point & Additional Directional Lights (up to 16 combined)
        uint numPointLights = min(u_LightCounts.x, 16u);
        [loop] for (uint p = 0; p < numPointLights; ++p) {
            PointLightData pLight = u_PointLights[p];
            float3 L;
            float3 radiance;
            if (pLight.Params.z > 0.5) {
                L = normalize(pLight.PositionAndRadius.xyz);
                radiance = max(pLight.ColorAndIntensity.rgb, 0.0) * pLight.ColorAndIntensity.w;
            } else {
                float radius = pLight.PositionAndRadius.w;
                if (radius <= 0.0) continue;
                float3 lightVec = pLight.PositionAndRadius.xyz - input.WorldPos;
                float dist = length(lightVec);
                if (dist >= radius || dist <= 0.0001) continue;
                L = lightVec / dist;

                float minRadius = max(0.0025, pLight.Params.y);
                float distSq = max(dist * dist, minRadius);
                float ratio = dist / radius;
                float ratio4 = ratio * ratio * ratio * ratio;
                float window = ClampZeroOne(1.0 - ratio4);
                float attenuation = (window * window) / distSq;
                float falloffExp = pLight.Params.x;
                if (falloffExp > 0.1 && abs(falloffExp - 1.0) > 0.01) {
                    attenuation = pow(max(attenuation, 0.0), falloffExp);
                }
#ifdef KITE_VSM_ENABLED
                float legacyPointVis = KiteVSMIsActive()
                    ? KiteVSMPointShadowVisibility(p, pLight.PositionAndRadius.xyz, input.WorldPos, N, L, input.PositionCS.xy)
                    : PointShadowVisibility(p,pLight.PositionAndRadius.xyz,input.WorldPos,N,L);
#else
                float legacyPointVis = PointShadowVisibility(p,pLight.PositionAndRadius.xyz,input.WorldPos,N,L);
#endif
                radiance = max(pLight.ColorAndIntensity.rgb, 0.0) * (pLight.ColorAndIntensity.w * attenuation * LOCAL_INTENSITY_SCALE) *
                    legacyPointVis;
            }
            float NdotL = max(dot(N, L), 0.0);
            float pWrap = 0.0;
            float NdotL_Diff = saturate((dot(N, L) + pWrap) / ((1.0 + pWrap) * (1.0 + pWrap)));
            if (hasSSS)
                diffLo += EvaluateDirectSubsurfaceDiffuse(N, V, L, metallic, sssTint, sssGain) * radiance;
            if (NdotL <= 0.0 && NdotL_Diff <= 0.0) continue;

            float3 H = KiteSafeNormal(V + L, N);
            float  NDF = MaterialDistribution(N, H, tangent, bitangent, roughness, anisotropy);
            float  G   = MaterialGeometry(N, V, L, tangent, bitangent, roughness, anisotropy);
            float3 F   = FresnelSchlick(max(dot(H, V), 0.0), F0);

            float3 numerator   = NDF * G * F;
            float  denominator = BRDF_SPECULAR_DENOMINATOR_SCALE * NdotV * max(NdotL, 0.001) + 0.0001;
            float3 specular    = numerator / denominator * specularToggle * ggxEnergyCompensation;

            float3 kS = F;
            float3 kD = (float3(1.0, 1.0, 1.0) - kS) * (1.0 - metallic);
            float3 diffuse = kD * albedo.rgb * BRDF_DIFFUSE_NORMALIZATION;

            float3 pointDiff = diffuse * NdotL_Diff;
            float3 pointSpec = specular * NdotL;
            ApplyClearcoatSplit(pointDiff, pointSpec, N, V, L, NdotL, coatStrength, coatRoughness, specularToggle);
            ApplyCharlieSheenDirectSplit(pointDiff, pointSpec, N, H, NdotL, NdotV, surface.SheenColor, surface.SheenRoughness, specularToggle);
            diffLo += pointDiff * radiance;
            specLo += pointSpec * radiance;
        }

        // 8. Spot Lights (up to 16)
        uint numSpotLights = min(u_LightCounts.y, 16u);
        [loop] for (uint s = 0; s < numSpotLights; ++s) {
            SpotLightData sLight = u_SpotLights[s];
            float range = sLight.PositionAndRange.w;
            if (range <= 0.0) continue;

            float3 lightVec = sLight.PositionAndRange.xyz - input.WorldPos;
            float dist = length(lightVec);
            if (dist >= range || dist <= 0.0001) continue;

            float3 L = lightVec / dist;
            float NdotL = max(dot(N, L), 0.0);

            float3 spotDir = normalize(sLight.DirectionAndIntensity.xyz);
            float cosTheta = dot(-L, spotDir);
            float cosInner = sLight.ColorAndInnerAngle.w;
            float cosOuter = sLight.AngleParams.x;

            if (cosTheta <= cosOuter) continue;

            float spotAtten = ClampZeroOne((cosTheta - cosOuter) / max(0.0001, cosInner - cosOuter));
            spotAtten = spotAtten * spotAtten;

            float distSq = max(dist * dist, 0.0025);
            float ratio = dist / range;
            float ratio4 = ratio * ratio * ratio * ratio;
            float window = ClampZeroOne(1.0 - ratio4);
            float distAtten = (1.0 / distSq) * (window * window);

            float totalAtten = distAtten * spotAtten;
#ifdef KITE_VSM_ENABLED
            float legacySpotVis = KiteVSMIsActive()
                ? KiteVSMSpotShadowVisibility(s, input.WorldPos, N, L, input.PositionCS.xy)
                : LocalShadowVisibility(u_LocalShadowViews[4+s/4][s%4],input.WorldPos,N,L);
#else
            float legacySpotVis = LocalShadowVisibility(u_LocalShadowViews[4+s/4][s%4],input.WorldPos,N,L);
#endif
            float3 radiance = max(sLight.ColorAndInnerAngle.rgb, 0.0) *
                (sLight.DirectionAndIntensity.w * totalAtten * LOCAL_INTENSITY_SCALE) *
                legacySpotVis;
            if (hasSSS)
                diffLo += EvaluateDirectSubsurfaceDiffuse(N, V, L, metallic, sssTint, sssGain) * radiance;
            if (NdotL <= 0.0) continue;

            float3 H = KiteSafeNormal(V + L, N);
            float  NDF = MaterialDistribution(N, H, tangent, bitangent, roughness, anisotropy);
            float  G   = MaterialGeometry(N, V, L, tangent, bitangent, roughness, anisotropy);
            float3 F   = FresnelSchlick(max(dot(H, V), 0.0), F0);

            float3 numerator   = NDF * G * F;
            float  denominator = BRDF_SPECULAR_DENOMINATOR_SCALE * NdotV * max(NdotL, 0.001) + 0.0001;
            float3 specular    = numerator / denominator * specularToggle * ggxEnergyCompensation;

            float3 kS = F;
            float3 kD = (float3(1.0, 1.0, 1.0) - kS) * (1.0 - metallic);
            float3 diffuse = kD * albedo.rgb * BRDF_DIFFUSE_NORMALIZATION;

            float3 spotDiff = diffuse * NdotL;
            float3 spotSpec = specular * NdotL;
            ApplyClearcoatSplit(spotDiff, spotSpec, N, V, L, NdotL, coatStrength, coatRoughness, specularToggle);
            ApplyCharlieSheenDirectSplit(spotDiff, spotSpec, N, H, NdotL, NdotV, surface.SheenColor, surface.SheenRoughness, specularToggle);
            diffLo += spotDiff * radiance;
            specLo += spotSpec * radiance;
        }

        // 8b. Rect / Disk Area Lights (Validated LTC Diffuse & Specular)
        uint numRectLights = min((uint)u_LightReserved[1].x, 2u);
        [loop] for (uint r = 0; r < numRectLights; ++r) {
            RectLightData rLight = u_RectLights[r];
            LTCAreaLightResult ltc = EvaluateLTCAreaLightTerms(
                rLight.PositionAndWidth,
                rLight.DirectionAndHeight,
                rLight.UpAndRange,
                rLight.ColorAndIntensity,
                input.WorldPos,
                N,
                V,
                albedo.rgb,
                metallic,
                roughness,
                F0,
                LOCAL_INTENSITY_SCALE);
            if (ltc.RangeAttenuation <= 0.0) continue;

            float3 areaDiff = ltc.DiffuseLighting;
            float3 areaSpecular = ltc.SpecularLighting;
            if (abs(anisotropy) > 0.00001) {
                float3 anisotropicSpecular = EvaluateAnisotropicAreaSpecular(rLight, input.WorldPos, N, V,
                    tangent, bitangent, roughness, anisotropy, F0, ltc.DiffuseFormFactor);
                float anisotropyBlend = smoothstep(0.0, 0.1, abs(anisotropy));
                areaSpecular = lerp(areaSpecular, anisotropicSpecular, anisotropyBlend * anisotropyBlend);
            }
            float3 areaSpec = areaSpecular * specularToggle * ggxEnergyCompensation;
            float coat = coatStrength * specularToggle;
            if (coat > 0.0) {
                LTCAreaLightResult coatLTC = EvaluateLTCAreaLightTerms(
                    rLight.PositionAndWidth, rLight.DirectionAndHeight, rLight.UpAndRange, rLight.ColorAndIntensity,
                    input.WorldPos, N, V, 1.0, 1.0, coatRoughness, 0.04, LOCAL_INTENSITY_SCALE);
                float3 attenuation = 1.0 - coat * coatLTC.SpecularAlbedo;
                float3 atten2 = attenuation * attenuation;
                areaDiff *= atten2;
                areaSpec = areaSpec * atten2 + coat * coatLTC.SpecularLighting;
            }
            ApplyCharlieSheenAreaSplit(
                areaDiff,
                areaSpec,
                rLight.PositionAndWidth,
                rLight.DirectionAndHeight,
                rLight.UpAndRange,
                input.WorldPos,
                N,
                V,
                ltc.DiffuseFormFactor,
                surface.SheenColor,
                surface.SheenRoughness,
                specularToggle);
            diffLo += areaDiff * ltc.Radiance;
            specLo += areaSpec * ltc.Radiance;
            if (hasSSS) {
                diffLo += ltc.DiffuseFormFactor * sssTint * sssGain * (1.0 - metallic) * ltc.Radiance;
            }
        }
    }

    // 9. Ambient Lighting: Image-Based Lighting (IBL), Multi-Probe Parallax, DDGI & Sky Fallback
    float3 ambientF = FresnelSchlickRoughness(NdotV, F0, roughness);
    float3 ambientKD = (float3(1.0, 1.0, 1.0) - ambientF) * (1.0 - metallic);
    float3 diffuseAmbient = float3(0.0, 0.0, 0.0);
    float3 specularAmbient = float3(0.0, 0.0, 0.0);
    float3 reflectionEnvironment = float3(0.0, 0.0, 0.0);
    float3 reflectionResponse = float3(0.0, 0.0, 0.0);

    bool hasSplitSumIBL = (u_LightCounts.w == 1u);
    uint envWidth = 0, envHeight = 0, envLevels = 1;
    if (hasSplitSumIBL) {
        u_PrefilterMap.GetDimensions(0, envWidth, envHeight, envLevels);
    }
    float MAX_REFLECTION_LOD = max(0.0, float(envLevels) - 1.0);
    float3 R = reflect(-V, N);
    float2 envBRDF = u_BRDFLUT.SampleLevel(u_EnvironmentSampler, float2(max(NdotV, 0.0), roughness), 0.0).rg;
    float envIntensity = max(u_LightReserved[0].y, 0.0);
    float3 diffuseAO = ComputeMultiBounceAO(ao, albedo.rgb, saturate(u_LightReserved[1].w));
    float specAO = ComputeSpecularOcclusion(NdotV, ao, roughness);
    float4 ddgiSample = float4(0.0, 0.0, 0.0, 0.0);
    float3 ddgiDiffuse = float3(0.0, 0.0, 0.0);
    if (metallic < 0.9999) {
        ddgiSample = DDGISampleVolumeIrradiance(u_DDGIIrradiance, u_DDGIDistance, u_EnvironmentSampler, input.WorldPos, N, V);
        ddgiDiffuse = ddgiSample.rgb * albedo.rgb * ambientKD;
    }

    if (hasSplitSumIBL) {
        float3 irradiance = u_IrradianceMap.SampleLevel(u_EnvironmentSampler, RotateEnvironmentDirection(N), 0.0).rgb;
        diffuseAmbient = lerp(irradiance * albedo.rgb * ambientKD * envIntensity, ddgiDiffuse, ddgiSample.a);

        float3 skyPrefilter = u_PrefilterMap.SampleLevel(u_EnvironmentSampler, RotateEnvironmentDirection(R), roughness * MAX_REFLECTION_LOD).rgb * envIntensity;
        MultiProbeBlendResult envBlend = EvaluateMultiProbeBlendHLSL(input.WorldPos, R, roughness, u_EnvironmentSampler, skyPrefilter);
        float3 prefilteredColor = envBlend.BlendedEnvColor;

        specularAmbient = prefilteredColor * (ambientF * envBRDF.x + envBRDF.y) * ggxEnergyCompensation;

        float coatF = coatStrength * (0.04 + 0.96 * pow(1.0 - NdotV, 5.0));
        float coatSpecAO = coatStrength > 0.0 ? ComputeSpecularOcclusion(NdotV, ao, coatRoughness) : specAO;
        float3 skyCoatEnv = u_PrefilterMap.SampleLevel(u_EnvironmentSampler, RotateEnvironmentDirection(R), coatRoughness * MAX_REFLECTION_LOD).rgb * envIntensity;
        float3 coatEnvironment = coatStrength > 0.0
            ? EvaluateMultiProbeBlendHLSL(input.WorldPos, R, coatRoughness, u_EnvironmentSampler, skyCoatEnv).BlendedEnvColor
            : float3(0.0, 0.0, 0.0);
        diffuseAmbient *= (1.0 - coatF) * (1.0 - coatF);
        specularAmbient = (specularAmbient * (1.0 - coatF) * (1.0 - coatF) * specAO + coatEnvironment * coatF * coatSpecAO) * envToggle;
        reflectionEnvironment = specularAmbient;
        reflectionResponse = ((ambientF * envBRDF.x + envBRDF.y) * ggxEnergyCompensation *
            (1.0 - coatF) * (1.0 - coatF) * specAO + coatF * coatSpecAO) * envToggle;
    } else {
        float3 ambientColor = u_SunLight.AmbientColor.rgb;
        diffuseAmbient = lerp(ambientColor * albedo.rgb * ambientKD * envIntensity, ddgiDiffuse, ddgiSample.a);
        float3 analyticalSpec = ambientColor * ambientF * (1.0 - roughness * 0.5) * envToggle * ggxEnergyCompensation * (1.0 - saturate(u_LightReserved[0].z)) * envIntensity;
        MultiProbeBlendResult envBlend = EvaluateMultiProbeBlendHLSL(input.WorldPos, R, roughness, u_EnvironmentSampler, float3(0.0, 0.0, 0.0));
        float3 probeSpec = envBlend.ProbeColor * (ambientF * envBRDF.x + envBRDF.y) * ggxEnergyCompensation * envToggle;
        specularAmbient = lerp(analyticalSpec, probeSpec, envBlend.ProbeCoverage) * specAO;
        reflectionResponse = (ambientF * envBRDF.x + envBRDF.y) * ggxEnergyCompensation * envToggle * specAO;
        if (coatStrength > 0.0 && envBlend.ProbeCoverage > 0.0) {
            float coatF = coatStrength * (0.04 + 0.96 * pow(1.0 - NdotV, 5.0));
            float coatSpecAO = ComputeSpecularOcclusion(NdotV, ao, coatRoughness);
            float3 coatProbeEnv = EvaluateMultiProbeBlendHLSL(input.WorldPos, R, coatRoughness, u_EnvironmentSampler, float3(0.0, 0.0, 0.0)).ProbeColor;
            float coatBlend = coatF * envBlend.ProbeCoverage;
            diffuseAmbient *= (1.0 - coatBlend) * (1.0 - coatBlend);
            specularAmbient = specularAmbient * (1.0 - coatBlend) * (1.0 - coatBlend) + coatProbeEnv * coatBlend * envToggle * coatSpecAO;
            reflectionResponse = reflectionResponse * (1.0 - coatBlend) * (1.0 - coatBlend) + coatBlend * envToggle * coatSpecAO;
        }
        reflectionEnvironment = specularAmbient;
    }
    diffuseAmbient *= diffuseAO;

    if (surface.SheenRoughness >= 0.0) {
        float sheenRough = clamp(surface.SheenRoughness, 0.04, 1.0);
        float3 sheenSky = (hasSplitSumIBL ? u_PrefilterMap.SampleLevel(u_EnvironmentSampler, RotateEnvironmentDirection(R), sheenRough * MAX_REFLECTION_LOD).rgb : u_SunLight.AmbientColor.rgb) * envIntensity;
        float3 sheenEnv = EvaluateMultiProbeBlendHLSL(input.WorldPos, R, sheenRough, u_EnvironmentSampler, sheenSky).BlendedEnvColor;
        ApplyCharlieSheenIBLSplit(diffuseAmbient, specularAmbient, reflectionEnvironment, reflectionResponse, sheenEnv, NdotV, ao, surface.SheenColor, surface.SheenRoughness, envToggle);
    }
    if (hasSSS) {
        float3 sssEnv = (hasSplitSumIBL ? u_IrradianceMap.SampleLevel(u_EnvironmentSampler, RotateEnvironmentDirection(N), 0.0).rgb : u_SunLight.AmbientColor.rgb);
        float3 sssAmbient = sssEnv * albedo.rgb * sssTint * sssGain * 0.5 * (1.0 - metallic);
        diffuseAmbient += sssAmbient * envIntensity * diffuseAO;
    }

    // 10. Total Radiance Accumulation (Linear HDR Radiance)
    float3 ambient = diffuseAmbient + specularAmbient;
    float3 Lo = diffLo + specLo;
    float3 diffuseTotal = clamp(diffuseAmbient + diffLo, 0.0, 65000.0);
    float3 crispSpecEmissive = clamp(specularAmbient + specLo + emissive, 0.0, 65000.0);
    float3 color = ambient + Lo + emissive;
    float4 controlSSS = hasSSS ? float4(sssTint, clamp(surface.SubsurfaceRadius, 0.01, 16.0)) : float4(0.0, 0.0, 0.0, 0.0);
    color = clamp(color, 0.0, 65000.0);

    if (input.ApplyForwardFog && !input.HasRefractionBackdrop && u_FogParams.x > 0.0) {
        float2 fogUV = input.PositionCS.xy * u_FogScreenSize.zw;
        float4 fogSample = EvaluateFroxelFogSample(u_FroxelIntegrated, u_FroxelMedia, KITE_FOG_SAMPLER,
            fogUV, input.FogViewDepth, u_FogInvView, u_FogInvProjection,
            u_FogParams, u_FogGridParams, u_FogDepthParams);
        bool suppressAdd = input.IsAdditive || (u_FogParams.w > 0.5);
        color = clamp(color * fogSample.a + (suppressAdd ? 0.0 : fogSample.rgb), 0.0, 65000.0);
        diffuseTotal = clamp(diffuseTotal * fogSample.a, 0.0, 65000.0);
        crispSpecEmissive = clamp(crispSpecEmissive * fogSample.a + (suppressAdd ? 0.0 : fogSample.rgb), 0.0, 65000.0);
    }

    // 11. Tone Mapping & Color Polish (ACES Filmic Operator & Gamma Correction)
    // If u_CameraPosition.w > 0.0 (HDR Post-Processing Mode): Output pure linear HDR radiance
    // If u_CameraPosition.w <= 0.0 (Legacy SDR Fallback): Apply ACES Filmic & 2.2 Gamma
    if (u_CameraPosition.w <= 0.0) {
        const float a = 2.51;
        const float b = 0.03;
        const float c = 2.43;
        const float d = 0.59;
        const float e = 0.14;
        color = saturate((color * (a * color + b)) / (color * (c * color + d) + e));
        color = pow(color, float3(1.0 / 2.2, 1.0 / 2.2, 1.0 / 2.2));
    }

    return MakeForwardSurfaceEval(
        float4(color, albedo.a),
        reflectionEnvironment,
        reflectionResponse,
        roughness,
        envToggle,
        hasSSS ? diffuseTotal : float3(0.0, 0.0, 0.0),
        controlSSS,
        crispSpecEmissive);
}

#ifdef KITE_HAS_REFRACTION_RESOURCES
float3 KiteRefractedBackground(float3 background, float2 uv, float viewDepth, float4 frontFog) {
    if (u_FogParams.x <= 0.0) return background;
    float4 sampledFront = EvaluateFroxelFogSample(u_FroxelIntegrated, u_FroxelMedia, u_ScreenSampler,
        uv, viewDepth, u_FogInvView, u_FogInvProjection, u_FogParams, u_FogGridParams, u_FogDepthParams);
    if (sampledFront.a <= 1e-4) return float3(0.0, 0.0, 0.0);
    return max(background - sampledFront.rgb, 0.0) * (frontFog.a / sampledFront.a);
}

float KiteNearestRefractedDepth(float2 uv) {
    uint2 size;
    u_OpaqueSceneDepth.GetDimensions(size.x, size.y);
    float2 footprint = uv * float2(size) - 0.5;
    int2 first = int2(floor(footprint));
    int2 last = first + int2(frac(footprint) > 0.0);
    int2 limit = int2(size) - 1;
    first = clamp(first, 0, limit);
    last = clamp(last, 0, limit);
    float top = min(u_OpaqueSceneDepth.Load(int3(first, 0)),
                    u_OpaqueSceneDepth.Load(int3(last.x, first.y, 0)));
    float bottom = min(u_OpaqueSceneDepth.Load(int3(first.x, last.y, 0)),
                       u_OpaqueSceneDepth.Load(int3(last, 0)));
    return min(top, bottom);
}

float2 KiteRefractionFilterStep(float2 gradient, float2 screenSize) {
    float lengthInTexels = length(gradient * screenSize);
    return gradient * (0.25 * clamp(lengthInTexels, 2.5, 6.0) / max(lengthInTexels, 1e-4));
}

struct KiteRefractionFootprint {
    float2 Center;
    float2 StepX;
    float2 StepY;
};

KiteRefractionFootprint KiteMakeRefractionFootprint(float2 uv, float2 screenSize) {
    KiteRefractionFootprint footprint;
    footprint.Center = uv;
    footprint.StepX = KiteRefractionFilterStep(ddx_fine(uv), screenSize);
    footprint.StepY = KiteRefractionFilterStep(ddy_fine(uv), screenSize);
    return footprint;
}

struct KiteRefractionSampling {
    float2 HalfPixel;
    float ForegroundDepth;
    float ViewDepth;
    float4 FrontFog;
    bool Filter;
};

float4 KiteReadRefractionTap(float2 uv, KiteRefractionSampling sampling) {
    float4 tap = u_OpaqueSceneColor.SampleLevel(u_ScreenSampler, uv, 0.0);
    tap.rgb = KiteRefractedBackground(tap.rgb, uv, sampling.ViewDepth, sampling.FrontFog);
    return tap;
}

float4 KiteFilterRefractedRay(KiteRefractionFootprint footprint, KiteRefractionSampling sampling) {
    float4 center = KiteReadRefractionTap(footprint.Center, sampling);
    if (!sampling.Filter || center.a <= 0.001) return center;
    float3 color = center.rgb;
    float weight = 1.0;
    [unroll] for (int y = -1; y <= 1; y += 2) {
        [unroll] for (int x = -1; x <= 1; x += 2) {
            float2 uv = clamp(footprint.Center + x * footprint.StepX + y * footprint.StepY,
                              sampling.HalfPixel, 1.0 - sampling.HalfPixel);
            if (KiteNearestRefractedDepth(uv) >= sampling.ForegroundDepth) {
                float4 tap = KiteReadRefractionTap(uv, sampling);
                if (tap.a > 0.001) {
                    color += tap.rgb;
                    weight += 1.0;
                }
            }
        }
    }
    return float4(color / weight, center.a);
}

ForwardSurfaceEval KiteEvaluateScreenRefraction(
    ForwardSurfaceEval eval,
    float4 positionCS,
    float3 worldPos,
    float3 V,
    float3 N,
    float viewDepth,
    float2 screenSize,
    float refractStrength,
    float ior,
    float thicknessIn,
    float3 refractTint,
    float3 absorption,
    float dispersion) {
    float3 color = eval.Color.rgb;
    float4 fogSample = float4(0.0, 0.0, 0.0, 1.0);
    if (u_FogParams.x > 0.0) {
        fogSample = EvaluateFroxelFogSample(u_FroxelIntegrated, u_FroxelMedia, u_ScreenSampler,
            positionCS.xy * u_FogScreenSize.zw, viewDepth, u_FogInvView, u_FogInvProjection,
            u_FogParams, u_FogGridParams, u_FogDepthParams);
    }
    float2 screenUV = positionCS.xy / screenSize;
    float thickness = clamp(thicknessIn, 0.0, 100.0);
    float4 startClip = mul(u_ViewProjection, float4(worldPos, 1.0));
    float2 halfPixel = 0.5 / screenSize;
    float3 cauchyIOR = EvaluateCauchyIORs(ior, dispersion);

    KiteRefractionSampling sampling;
    sampling.HalfPixel = halfPixel;
    sampling.ForegroundDepth = positionCS.z - 1e-5;
    sampling.ViewDepth = viewDepth;
    sampling.FrontFog = fogSample;
    sampling.Filter = thickness > 0.0 && refractStrength > 0.0 && cauchyIOR.y > 1.001;
    float2 uvG = ProjectSnellRefractedUV(V, N, cauchyIOR.y, thickness, refractStrength, worldPos, u_ViewProjection, startClip, screenUV, halfPixel);
    KiteRefractionFootprint greenRay = KiteMakeRefractionFootprint(uvG, screenSize);
    float4 background = KiteNearestRefractedDepth(uvG) < sampling.ForegroundDepth
        ? KiteReadRefractionTap(screenUV, sampling) : KiteFilterRefractedRay(greenRay, sampling);
    background.rgb = max(background.rgb, 0.0);
    float3 transmitted = background.rgb;
    if (dispersion > 0.001 && cauchyIOR.y > 1.001) {
        float2 uvR = ProjectSnellRefractedUV(V, N, cauchyIOR.x, thickness, refractStrength, worldPos, u_ViewProjection, startClip, screenUV, halfPixel);
        float2 uvB = ProjectSnellRefractedUV(V, N, cauchyIOR.z, thickness, refractStrength, worldPos, u_ViewProjection, startClip, screenUV, halfPixel);
        KiteRefractionFootprint redRay = KiteMakeRefractionFootprint(uvR, screenSize);
        KiteRefractionFootprint blueRay = KiteMakeRefractionFootprint(uvB, screenSize);
        if (KiteNearestRefractedDepth(uvR) >= sampling.ForegroundDepth)
            transmitted.r = KiteFilterRefractedRay(redRay, sampling).r;
        if (KiteNearestRefractedDepth(uvB) >= sampling.ForegroundDepth)
            transmitted.b = KiteFilterRefractedRay(blueRay, sampling).b;
    }

    if (background.a > 0.001) {
        float NdotV = max(dot(N, V), 0.001);
        float f0 = (cauchyIOR.y - 1.0) / (cauchyIOR.y + 1.0);
        float fresnel = f0 * f0 + (1.0 - f0 * f0) * pow(1.0 - NdotV, 5.0);
        if (u_CameraPosition.w <= 0.0) {
            transmitted = pow(max(transmitted, 0.0), 2.2);
            color = pow(max(color, 0.0), 2.2);
        }
        float3 transmittance = EvaluateBeerLambertTransmittance(absorption, thickness, NdotV, cauchyIOR.y);
        transmitted *= transmittance;
        color = clamp(fogSample.rgb + transmitted * refractTint * (1.0 - fresnel) +
            color * fogSample.a * fresnel, 0.0, 65000.0);
        if (u_CameraPosition.w <= 0.0) color = pow(max(color, 0.0), 1.0 / 2.2);
        return MakeForwardSurfaceEval(float4(color, 1.0), 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, color);
    }
    if (u_FogParams.x > 0.0) {
        color = clamp(color * fogSample.a + fogSample.rgb, 0.0, 65000.0);
        eval.Color.rgb = color;
    }
    return eval;
}
#endif // KITE_HAS_REFRACTION_RESOURCES

#endif // KITE_SURFACE_LIGHTING_COMMON_INCLUDED
