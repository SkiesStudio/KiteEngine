#pragma once

#include <Kite/DDGIShaderConstants.hpp>
#include <Kite/FroxelShaderConstants.hpp>
#include <Kite/ReflectionService.hpp>
#include <glm/glm.hpp>
#include <cstdint>

namespace Kite {

    // 256-byte CBV aligned constants for Atmospheric Skybox pass
    struct RHISkyboxConstants {
        glm::mat4 InvViewProjection;   // 64 bytes
        glm::vec4 CameraPosition;      // 16 bytes
        glm::vec4 SunDirection;        // 16 bytes (xyz = normalized dir, w = solar elevation)
        glm::vec4 SunColor;            // 16 bytes (rgb = sun color * intensity, w = day factor)
        glm::vec4 ZenithColor;         // 16 bytes (rgb = zenith color, w = sunset factor)
        glm::vec4 HorizonColor;        // 16 bytes (rgb = horizon color, w = turbidity)
        glm::vec4 GroundColor;         // 16 bytes (rgb = ground color, w = exposure)
        glm::vec4 Params;              // 16 bytes (x = SunSize, y = SunGlow, z = ToneMappingMode, w = Gamma)
        glm::vec4 Reserved[5];         // 80 bytes padding -> Total: 256 bytes
    };

    // 256-byte CBV aligned constants for Tone Mapping post-processing pass
    struct alignas(256) RHIToneMappingConstants {
        glm::vec4 Params{ 1.0f, 2.2f, 0.0f, 4.0f };                  // x: Exposure, y: Gamma, z: ToneMappingMode (0..5), w: WhitePoint
        glm::vec4 ColorGrading{ 1.0f, 1.0f, 0.0f, 0.0f };            // x: Contrast, y: Saturation, z: VignetteIntensity, w: ColorLUTIntensity
        glm::vec4 FlagsAndWhiteBalance{ 0.0f, 0.0f, 6500.0f, 0.0f }; // x: UseAutoExposure, y: AgXPunchy, z: WBTempK, w: WBTint
        glm::vec4 ColorLift{ 0.0f, 0.0f, 0.0f, 1.0f };               // xyz: Lift, w: ExposureCompensationScale
        glm::vec4 ColorGamma{ 1.0f, 1.0f, 1.0f, 32.0f };             // xyz: Gamma, w: LUTDimension
        glm::vec4 ColorGain{ 1.0f, 1.0f, 1.0f, 1.0f };               // xyz: Gain, w: UseExactSRGBOETF (>= 0.5)
        glm::vec4 Reserved[10]{};                                    // 160 bytes padding -> Total: 256 bytes
    };
    static_assert(sizeof(RHIToneMappingConstants) == 256, "RHIToneMappingConstants must be 256 bytes aligned!");

    // 256-byte CBV aligned constants for Bokeh Depth of Field pass
    struct alignas(256) RHIDOFConstants {
        glm::mat4 Projection{ 1.0f };                                             // 64 bytes
        glm::vec4 ScreenSize{ 1920.0f, 1080.0f, 1.0f / 1920.0f, 1.0f / 1080.0f }; // 16 bytes
        glm::vec4 DOFParams{ 10.0f, 0.050f, 2.8f, 0.024f };                       // 16 bytes: FocusDistM, FocalLengthM, Aperture, SensorHeightM
        glm::vec4 BlurParams{ 12.0f, 24.0f, 0.1f, 1000.0f };                      // 16 bytes: MaxBlurRadiusPx, SampleCount, NearPlane, FarPlane
        glm::vec4 Reserved[9]{};                                                  // 144 bytes -> Total: 256 bytes
    };
    static_assert(sizeof(RHIDOFConstants) == 256, "RHIDOFConstants must be 256 bytes aligned!");

    // 256-byte CBV aligned constants for Per-Object & Camera Motion Blur pass
    struct alignas(256) RHIMotionBlurConstants {
        glm::mat4 InvViewProj{ 1.0f };                                            // 64 bytes
        glm::mat4 PrevViewProj{ 1.0f };                                           // 64 bytes
        glm::vec4 ScreenSize{ 1920.0f, 1080.0f, 1.0f / 1920.0f, 1.0f / 1080.0f }; // 16 bytes
        glm::vec4 BlurParams{ 0.5f, 32.0f, 12.0f, 0.0f };                         // 16 bytes: Intensity, MaxVelocityPx, SampleCount, HasVelocityTex
        glm::vec4 DepthParams{ 0.02f, 0.0f, 0.0f, 0.0f };                         // 16 bytes: SoftZExtent, JitterX, JitterY, FrameIndex
        glm::vec4 Reserved[5]{};                                                  // 80 bytes -> Total: 256 bytes
    };
    static_assert(sizeof(RHIMotionBlurConstants) == 256, "RHIMotionBlurConstants must be 256 bytes aligned!");

    // 512-byte CBV aligned constants for GTAO & Contact Shadows pass
    struct alignas(256) RHIGTAOConstants {
        glm::mat4 InvProjection{ 1.0f };                                          // 64 bytes
        glm::mat4 View{ 1.0f };                                                   // 64 bytes
        glm::mat4 Projection{ 1.0f };                                             // 64 bytes
        glm::vec4 ScreenSize{ 1920.0f, 1080.0f, 1.0f / 1920.0f, 1.0f / 1080.0f }; // 16 bytes: (width, height, 1/w, 1/h)
        glm::vec4 GTAOParams{ 8.0f, 1.0f, 0.0025f, 2.0f };                        // 16 bytes: (radius px, strength, depth bias, power)
        glm::vec4 SunDirView{ 0.0f, 0.0f, 0.0f, 0.0f };                           // 16 bytes: (xyz: view-space dir, w: enabled)
        glm::vec4 ContactParams{ 16.0f, 16.0f, 1.0f, 0.05f };                     // 16 bytes: (max dist px, steps, strength, thickness)
        glm::vec4 Reserved[16]{};                                                 // 256 bytes padding -> Total: 512 bytes
    };
    static_assert(sizeof(RHIGTAOConstants) == 512, "RHIGTAOConstants must be 512 bytes aligned!");

    // 512-byte CBV aligned constants for SSR & Reflection Probes pass
    struct alignas(256) RHISSRConstants {
        glm::mat4 View{ 1.0f };                                    // 64 bytes
        glm::mat4 InvView{ 1.0f };                                 // 64 bytes
        glm::mat4 Projection{ 1.0f };                              // 64 bytes
        glm::mat4 InvProjection{ 1.0f };                           // 64 bytes
        glm::vec4 ScreenSize{ 1920.0f, 1080.0f, 1.0f / 1920.0f, 1.0f / 1080.0f }; // 16 bytes
        glm::vec4 SSRParams{ 50.0f, 32.0f, 1.0f, 0.5f };           // 16 bytes: (max dist, steps, strength, thickness)
        glm::vec4 ProbeBoxMin{ -10.0f, -10.0f, -10.0f, 1.0f };     // 16 bytes: (xyz: min, w: ParallaxCorrected)
        glm::vec4 ProbeBoxMax{ 10.0f, 10.0f, 10.0f, 1.0f };        // 16 bytes: (xyz: max, w: Intensity)
        glm::vec4 ProbePosition{ 0.0f, 0.0f, 0.0f, 0.0f };         // 16 bytes: (xyz: center, w: HasProbe)
        glm::vec4 SSRExtra{ 7.0f, 32.0f, 0.0f, 0.0f };             // 16 bytes: (x: maxHiZMip, y: maxConeRadiusPx, zw: reserved)
        glm::mat4 PrevViewProjection{ 1.0f };                      // 64 bytes: previous unjittered view-proj (for temporal reprojection)
        glm::vec4 StochasticParams{ 0.45f, 0.0f, 0.0f, 0.88f };    // 16 bytes: (x: maxRoughness, y: frameIndex, z: hasPrevHistory, w: temporalWeight)
        glm::vec4 DenoiserParams{ 1.0f, 1.0f, 0.02f, 32.0f };      // 16 bytes: (x: temporalEnable, y: spatialEnable, z: depthDiscontinuity, w: varianceClampSigma)
        glm::vec4 Padding[4]{};                                    // 64 bytes -> 512 bytes total
    };
    static_assert(sizeof(RHISSRConstants) == 512, "RHISSRConstants must be 512 bytes aligned!");

    struct alignas(16) RHIGPUReflectionProbe {
        glm::vec4 PositionAndShape{ 0.0f };
        glm::vec4 HalfExtentsAndRadius{ 5.0f, 5.0f, 5.0f, 10.0f };
        glm::vec4 Params{ 1.0f, 1.0f, 1.0f, 0.0f };
        glm::vec4 AxisX{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 AxisY{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 AxisZ{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 PrefilterInfo{ 0.0f };
    };
    static_assert(sizeof(RHIGPUReflectionProbe) == 112, "RHIGPUReflectionProbe must be 112 bytes!");

    struct alignas(256) RHIReflectionProbeBufferData {
        glm::uvec4 Header{ 0u, 0u, 0u, 0u };
        glm::vec4 Params{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 SkyAmbient{ 0.0f };
        glm::vec4 Reserved{ 0.0f };
        RHIGPUReflectionProbe Probes[MaxActiveReflectionProbes]{};
    };
    static_assert(sizeof(RHIReflectionProbeBufferData) == 512, "RHIReflectionProbeBufferData must be 512 bytes aligned!");

    // 512-byte CBV aligned constants for Planar Reflection unified resolve pass
    struct alignas(256) RHIPlanarReflectionConstants {
        glm::mat4 View{ 1.0f };                                        // 64 bytes
        glm::mat4 InvView{ 1.0f };                                     // 64 bytes
        glm::mat4 InvProjection{ 1.0f };                               // 64 bytes
        glm::mat4 ReflectedViewProj{ 1.0f };                           // 64 bytes
        glm::vec4 PlaneWorld{ 0.0f, 1.0f, 0.0f, 0.0f };                // 16 bytes
        glm::vec4 PlaneOriginExtent{ 0.0f, 0.0f, 0.0f, 5.0f };         // 16 bytes
        glm::vec4 PlaneTangentExtent{ 1.0f, 0.0f, 0.0f, 5.0f };        // 16 bytes
        glm::vec4 PlaneBitangentFade{ 0.0f, 0.0f, 1.0f, 0.15f };       // 16 bytes
        glm::vec4 PlanarParams{ 1.0f, 0.45f, 0.02f, 1.0f };            // 16 bytes
        glm::vec4 PlanarScreenSize{ 1280.0f, 720.0f, 640.0f, 360.0f }; // 16 bytes
        glm::vec4 Padding[10]{};                                       // 160 bytes -> 512 bytes total
    };
    static_assert(sizeof(RHIPlanarReflectionConstants) == 512, "RHIPlanarReflectionConstants must be 512 bytes aligned!");

    // 256-byte CBV aligned constants for Screen-Space Separable Subsurface Scattering
    struct alignas(256) RHISSSConstants {
        glm::mat4 InvProjection{ 1.0f };
        glm::vec4 ScreenSize{ 1280.0f, 720.0f, 1.0f / 1280.0f, 1.0f / 720.0f };
        glm::vec4 DirectionAndProj{ 1.0f, 0.0f, 1.0f, 0.035f };
        glm::vec4 SSSParams{ 0.06f, 0.25f, 0.65f, 1.0f };
        glm::vec4 Reserved[9]{};
    };
    static_assert(sizeof(RHISSSConstants) == 256, "RHISSSConstants must be 256 bytes aligned!");

    // 256-byte CBV aligned constants for one Hi-Z depth reduction level.
    struct alignas(256) RHIHiZConstants {
        glm::vec4 SourceSize{ 1.0f, 1.0f, 1.0f, 1.0f }; // source width/height and inverse size
        glm::vec4 DestinationSize{ 1.0f, 1.0f, 1.0f, 1.0f }; // destination width/height and inverse size
        glm::vec4 Params{ 0.0f, 0.0f, 0.0f, 0.0f }; // x: source is hardware depth, y: mip level
        glm::vec4 Reserved[13]{};
    };
    static_assert(sizeof(RHIHiZConstants) == 256, "RHIHiZConstants must be 256 bytes aligned!");

    // 512-byte CBV aligned constants for 3D Froxel Volumetric Fog pass
    using RHIVolumetricFogConstants = FroxelFogContract::FroxelShaderConstants;
    static_assert(sizeof(RHIVolumetricFogConstants) == 512);

    // 256-byte CBV aligned constants for FXAA 3.11 post-processing pass
    struct alignas(256) RHIFXAAConstants {
        glm::vec4 ScreenSize{ 1920.0f, 1080.0f, 1.0f / 1920.0f, 1.0f / 1080.0f }; // (width, height, 1/w, 1/h)
        glm::vec4 FXAAParams{ 0.75f, 0.166f, 0.0833f, 0.0f };                     // (subpixQuality, edgeThreshold, edgeThresholdMin, reserved)
        glm::vec4 Reserved[14]{};                                                 // 224 bytes padding -> Total: 256 bytes
    };
    static_assert(sizeof(RHIFXAAConstants) == 256, "RHIFXAAConstants must be 256 bytes aligned!");

    // 256-byte CBV aligned constants for Bloom Kawase downsample/upsample pass
    struct alignas(256) RHIBloomConstants {
        glm::vec4 ScreenSize{ 1920.0f, 1080.0f, 1.0f / 1920.0f, 1.0f / 1080.0f }; // (dstWidth, dstHeight, 1/dstW, 1/dstH)
        glm::vec4 BloomParams{ 1.0f, 0.8f, 0.5f, 0.0f };                           // (threshold, intensity, knee, mode)
        glm::vec4 BloomTint{ 1.0f, 1.0f, 1.0f, 1.5f };                             // (rgb: tint, w: tent radius)
        glm::vec4 SourceSize{ 1920.0f, 1080.0f, 1.0f / 1920.0f, 1.0f / 1080.0f }; // (srcWidth, srcHeight, 1/srcW, 1/srcH)
        glm::vec4 Reserved[12]{};                                                  // 192 bytes padding -> Total: 256 bytes
    };
    static_assert(sizeof(RHIBloomConstants) == 256, "RHIBloomConstants must be 256 bytes aligned!");

    struct alignas(256) RHIExposureConstants {
        glm::vec4 ScreenSize{ 1920.0f, 1080.0f, 1.0f / 1920.0f, 1.0f / 1080.0f };
        glm::vec4 ExposureParams{ -10.0f, 10.0f, 3.0f, 1.0f / 60.0f };
        glm::vec4 ExposureLimits{ 0.1f, 10.0f, 0.18f, 0.0f };
        glm::vec4 ExposureFallback{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 Reserved[12]{};
    };
    static_assert(sizeof(RHIExposureConstants) == 256, "RHIExposureConstants must be 256 bytes aligned!");

    using RHIDDGIConstants = DDGIContract::DDGIShaderConstants;
    static_assert(sizeof(RHIDDGIConstants) == 512);

    // 256-byte CBV aligned constants for TAA pass
    struct alignas(256) RHITAAConstants {
        glm::mat4 InvViewProj{ 1.0f };                                            // 64 bytes
        glm::mat4 PrevViewProj{ 1.0f };                                           // 64 bytes
        glm::vec4 ScreenSize{ 1920.0f, 1080.0f, 1.0f / 1920.0f, 1.0f / 1080.0f }; // 16 bytes
        glm::vec4 TAAParams{ 0.0f, 0.0f, 0.88f, 0.96f };                          // 16 bytes (jitterX, jitterY, feedbackMin, feedbackMax)
        glm::vec4 Reserved[6]{};                                                  // 96 bytes padding -> Total: 256 bytes
    };
    static_assert(sizeof(RHITAAConstants) == 256, "RHITAAConstants must be 256 bytes aligned!");

    struct alignas(256) RHIVelocitySceneConstants {
        glm::mat4 CurrJitteredVP{ 1.0f };
        glm::mat4 CurrUnjitteredVP{ 1.0f };
        glm::mat4 PrevUnjitteredVP{ 1.0f };
        glm::mat4 InvCurrUnjitteredVP{ 1.0f };
        glm::vec4 VelocityParams{ 0.0f, 1.0f, 1.0f, 0.0f }; // x: historyValid, y: width, z: height
        glm::vec4 Reserved[15]{};
    };
    static_assert(sizeof(RHIVelocitySceneConstants) == 512, "RHIVelocitySceneConstants must be 512 bytes aligned!");

    struct alignas(16) RHIVelocityObjectConstants {
        glm::mat4 CurrModel{ 1.0f };
        glm::mat4 PrevModel{ 1.0f };
    };
    static_assert(sizeof(RHIVelocityObjectConstants) == 128, "RHIVelocityObjectConstants must be 128 bytes aligned!");

    // 256-byte CBV aligned constants for dynamic reflection cubemap orientation pass
    struct alignas(256) RHICubemapCaptureConstants {
        glm::uvec4 Params{ 128u, 1u, 0u, 0u }; // x: Resolution, y: FlipHorizontal (1/0), z: FaceIndex, w: Reserved
        glm::vec4 Reserved[15]{};
    };
    static_assert(sizeof(RHICubemapCaptureConstants) == 256, "RHICubemapCaptureConstants must be 256 bytes aligned!");

    // 256-byte CBV aligned constants for dynamic reflection cubemap downsample / GGX prefilter pass
    struct alignas(256) RHICubemapPrefilterConstants {
        glm::uvec4 Dims{ 128u, 128u, 0u, 5u }; // x: DstSize, y: SrcBaseSize, z: MipIndex, w: MipCount
        glm::vec4 Params{ 0.0f, 64.0f, 0.0f, 0.0f }; // x: Roughness, y: SampleCount, z/w: Reserved
        glm::vec4 Reserved[14]{};
    };
    static_assert(sizeof(RHICubemapPrefilterConstants) == 256, "RHICubemapPrefilterConstants must be 256 bytes aligned!");

    inline constexpr uint32_t MaxInstancedBatchCount = 64;

    // 256-byte CBV aligned batch transform buffer for built-in ForwardPBR / SurfaceNormal hardware instancing (b9).
    struct alignas(256) RHIBatchInstanceConstants {
        glm::mat4 Models[MaxInstancedBatchCount]{};
        glm::uvec4 BatchInfo{ 0u, 0u, 0u, 0u }; // x: InstanceCount (0 = single-draw u_Model, >0 = u_InstanceModels[SV_InstanceID])
        glm::vec4 Padding[15]{};
    };
    static_assert(sizeof(RHIBatchInstanceConstants) == 4352 && (sizeof(RHIBatchInstanceConstants) % 256) == 0,
                  "RHIBatchInstanceConstants must be 4352 bytes (256-byte CBV aligned)!");

} // namespace Kite
