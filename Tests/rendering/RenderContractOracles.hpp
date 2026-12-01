#pragma once

// CPU mathematical verification & reference oracles split from Engine/Renderer/RenderContracts.
// Linked strictly into test binaries (KiteRenderContractOracles); production Engine/Editor/Runtime
// binaries depend only on the slim runtime ABI/policy declarations in <Kite/RenderContracts.hpp>.
#include <Kite/RenderContracts.hpp>

namespace Kite {

    namespace VertexLayoutContract {
        bool VerifyVertexLayout(const RHI::RHIVertexInputDesc& desc);
    }

    namespace ConstantBufferContract {
        bool VerifyMaterialConstantPacking();
    }

    // =========================================================================
    // 4. Color Space & Tone Mapping Ownership Contracts
    // =========================================================================
    namespace ColorSpaceContract {
        // Linear pipeline rule: Lighting accumulation and intermediate shading evaluate strictly in Linear HDR space
        // Tone mapping and final sRGB conversion are strictly owned by post-processing passes (ToneMapping.hlsl)

        float LinearToSRGB(float linearValue);
        float SRGBToLinear(float srgbValue);
        glm::vec3 LinearToSRGB(const glm::vec3& linearColor);
        glm::vec3 SRGBToLinear(const glm::vec3& srgbColor);
        glm::vec4 LinearToSRGB(const glm::vec4& linearColor);
        glm::vec4 SRGBToLinear(const glm::vec4& srgbColor);
    }

    namespace OcclusionContract {
        struct ShadingComponents {
            glm::vec3 Ambient{0.0f};        // Indirect diffuse + indirect specular (IBL or analytical)
            glm::vec3 DirectDiffuse{0.0f};  // Total direct diffuse (backward compatible)
            glm::vec3 DirectSpecular{0.0f}; // Total direct specular (backward compatible)
            glm::vec3 Emissive{0.0f};       // Authored material emissive radiance

            // Detailed light term separation (M15-U4-B: directional sun vs local lights)
            glm::vec3 SunDiffuse{0.0f};     // Matching directional sun diffuse contribution
            glm::vec3 SunSpecular{0.0f};    // Matching directional sun specular contribution
            glm::vec3 LocalDiffuse{0.0f};   // Local / punctual light diffuse (point, spot)
            glm::vec3 LocalSpecular{0.0f};  // Local / punctual light specular (point, spot)

            bool HasSun{true};              // Directional sun light present in scene
            bool HasLocalLights{false};     // Local lights present in scene
            bool EnableAO{true};            // Ambient occlusion evaluation enabled
            bool EnableContactShadows{true};// Contact shadow evaluation enabled
            bool EnableCSM{true};           // Cascaded shadow maps enabled
            float CSMVisibility{1.0f};      // [0, 1] visibility from CSM
        };

        // Evaluates final surface radiance under the pre-lighting occlusion contract:
        // - AO modulates strictly Ambient; Emissive remains 100% invariant.
        // - Contact shadow modulates strictly the matching directional sun contribution.
        // - Local lights (point, spot) are NEVER attenuated by directional contact shadows.
        // - Combined directional visibility avoids CSM/contact double attenuation via min(csm, contact).
        // - When contact shadows are disabled, normal direct-light behavior is preserved.
        glm::vec3 EvaluateShading(const ShadingComponents& comp, float ambientOcclusion, float contactShadow = 1.0f);

        // Combines CSM visibility and contact shadow visibility, preventing double attenuation.
        // Returns the effective directional light visibility factor in [0.0, 1.0].
        float CombineDirectionalVisibility(float csmVisibility, float contactShadow,
                                           bool enableContactShadows = true, bool enableCSM = true);

        // Verification helpers:
        // 1. Verifies that direct lighting and emissive are invariant under AO variation.
        bool VerifyAmbientOnlyModulation(const ShadingComponents& comp);

        // 2. M15-U4-04.1: Verifies contact shadow modulates strictly the matching directional sun contribution;
        //    local lights, ambient, and emissive remain strictly invariant.
        bool VerifySunOnlyContactModulation(const ShadingComponents& comp);

        // 3. M15-U4-04.2: Verifies that CSM and contact shadows avoid double attenuation:
        //    - Fully in CSM shadow (CSM=0) -> combined visibility is 0 (contact shadow cannot double-darken).
        //    - Partial penumbra (CSM=0.5, contact=0.5) -> combined visibility is 0.5 (not 0.25).
        //    - Local lights are never attenuated by contact shadows.
        bool VerifyNoCSMDoubleAttenuation(float csmVisibility, float contactShadow);

        // 4. M15-U4-04.1: Verifies that when sun is absent (HasSun = false), contact shadows have zero effect.
        bool VerifySunAbsenceBehavior(const ShadingComponents& comp);

        // 5. M15-U4-04.1: Verifies that when contact shadows are disabled, normal direct-light behavior is preserved.
        bool VerifyContactDisabledBehavior(const ShadingComponents& comp);

        // Bilateral reconstruction weights and depth-edge filter evaluation
        struct BilateralTapResult {
            float SpatialWeight = 0.0f;
            float DepthWeight = 0.0f;
            float TotalWeight = 0.0f;
            bool IsEdgeRejected = false;
        };

        // Evaluates cross-bilateral filter weight for a sample tap:
        // centerZ: view-space depth of center pixel
        // tapZ: view-space depth of neighbor tap
        // tapOffsetX, tapOffsetY: integer half-resolution texel offset in [-2, 2].
        // Rejected/invalid depth taps contribute zero weight, matching GTAO.hlsl.
        BilateralTapResult EvaluateBilateralWeight(float centerZ, float tapZ, int tapOffsetX, int tapOffsetY);

        // Verification helpers for M15-U4-C:
        // 1. M15-U4-05.1: Verifies half-resolution computation across standard and odd dimensions.
        bool VerifyHalfResolutionDimensions(uint32_t fullW, uint32_t fullH);

        // 2. M15-U4-05.2: Verifies 5x5 spatial kernel normalization and smooth reconstruction stability.
        bool VerifyBilateralReconstructionStability();

        // 3. M15-U4-05.3: Verifies depth-edge rejection (edge isolation) across depth discontinuities.
        bool VerifyDepthEdgeProtection(float centerZ, float foregroundZ, float backgroundZ);

        // 4. M15-U4-05.4: Verifies odd-resolution boundary safety (1919x1079, 127x63, 1x1).
        bool VerifyOddResolutionSafety(uint32_t oddW, uint32_t oddH);

        // =====================================================================
        // M15-U4-D: Regression Fixtures & Invariance Contracts (U4-06.1 - U4-06.5)
        // =====================================================================
        // 1. M15-U4-06.1: Verifies that when sun is absent (HasSun = false), contact shadows have zero effect
        //    and total radiance matches ambient + local + emissive, with all outputs finite.
        bool VerifyNoSunRegression(const ShadingComponents& comp);

        // 2. M15-U4-06.2: Verifies that when AO is disabled, ambient receives neutral factor and all outputs are finite.
        bool VerifyNoAORegression(const ShadingComponents& comp);

        // 3. M15-U4-06.3: Verifies that when contact shadows are disabled, directional sun receives normal CSM visibility
        //    without contact attenuation and all outputs are finite.
        bool VerifyNoContactRegression(const ShadingComponents& comp);

        // 4. M15-U4-06.4: Verifies that emissive radiance is strictly invariant under both AO and contact variations,
        //    is never darkened, and all outputs are finite.
        bool VerifyEmissiveInvariance(const ShadingComponents& comp);

        // 5. M15-U4-06.5: Verifies that unoccluded specular highlights (e.g. mirror/metallic sphere) are strictly invariant
        //    under AO variations, are never darkened, and all outputs are finite.
        bool VerifyUnoccludedSpecularInvariance(const ShadingComponents& comp);

        // =====================================================================
        // M15-U4-E: Normal-Map & Animated/Deformed Mesh Contracts (U4-07.1 - U4-07.2)
        // =====================================================================
        struct NormalMapSample {
            glm::vec2 TangentRG{0.5f, 0.5f}; // Raw texture sample in [0, 1]
            float Strength{1.0f};            // Normal map strength scale
            glm::vec3 GeometricNormal{0.0f, 0.0f, 1.0f};
            glm::vec4 Tangent{1.0f, 0.0f, 0.0f, 1.0f}; // xyz = tangent, w = handedness
        };

        // 1. M15-U4-07.1: Evaluates world-space perturbed normal from tangent-space normal map
        //    using canonical TBN construction matching ForwardPBR.hlsl and SurfaceNormal.hlsl.
        glm::vec3 EvaluateTangentSpaceNormal(const NormalMapSample& sample);

        // 2. M15-U4-07.1: Verifies that normal-mapped surface occlusion and contact shadows
        //    remain stable, bounded, and finite across normal map strengths, grazing angles,
        //    and back-facing perturbations without faceting or NaNs.
        bool VerifyNormalMapOcclusionStability(const NormalMapSample& sample, const glm::mat4& viewMatrix,
                                               const glm::vec3& viewDir, const glm::vec3& lightDirView);

        struct DeformedVertexSample {
            glm::vec3 RestPosition{0.0f};
            glm::vec3 RestNormal{0.0f, 0.0f, 1.0f};
            glm::vec4 RestTangent{1.0f, 0.0f, 0.0f, 1.0f};
            glm::mat4 DeformationTransform{1.0f}; // Linear blend skinning or dynamic deform matrix
        };

        // 3. M15-U4-07.2: Evaluates deformed vertex position, normal, and tangent.
        void EvaluateDeformedVertex(const DeformedVertexSample& sample,
                                    glm::vec3& outPosition, glm::vec3& outNormal, glm::vec4& outTangent);

        // 4. M15-U4-07.2: Verifies that deformed/animated mesh depth reconstruction and bilateral occlusion
        //    remain stable without faceting, halos, disocclusion bleeding, or NaNs.
        bool VerifyDeformedMeshOcclusionStability(const DeformedVertexSample& sample, float backgroundDepth,
                                                 const glm::mat4& viewMatrix, const glm::mat4& projMatrix);

        // =====================================================================
        // M15-U4-GTAO-HALO-FIX: World-Space Falloff, Normal-Depth Upsample, Specular & Multi-Bounce
        // =====================================================================
        struct NormalDepthBilateralTapResult {
            float SpatialWeight = 0.0f;
            float DepthWeight = 0.0f;
            float NormalWeight = 0.0f;
            float TotalWeight = 0.0f;
            bool IsEdgeRejected = false;
        };

        // Smooth cubic distance falloff for GTAO horizon samples:
        // 1 inside falloffStart, smoothly decaying to 0 at worldRadius.
        float EvaluateGTAODistanceFalloff(float distance, float worldRadius, float falloffStartFraction);

        // Lagarde/de Rousiers specular occlusion factor preserving unoccluded Fresnel grazing (ao=1)
        // and blocking corner IBL leaks (ao=0) while attenuating tight smooth crevices by (NdotV, roughness).
        float ComputeSpecularOcclusion(float NdotV, float ao, float roughness);

        // Jimenez multi-bounce colored AO approximation blended by strength in [0, 1].
        glm::vec3 ComputeMultiBounceAO(float ao, const glm::vec3& albedo, float strength = 1.0f);

        // Evaluates subpixel spatial + plane-depth + normal edge-stopping bilateral weight matching GTAO CSUpsample.
        NormalDepthBilateralTapResult EvaluateNormalDepthBilateralWeight(
            const glm::vec3& centerPos, const glm::vec3& centerNormal,
            const glm::vec3& tapPos, const glm::vec3& tapNormal, bool hasTapNormal,
            const glm::vec2& deltaFullResPx);
    }

    namespace HiZContract {
        std::string_view GetDepthConventionSummary();
        std::string_view GetEdgePolicySummary();

        // Builds the CPU conservative min-reduction reference matching HiZ.hlsl:
        // - Level 0 copies finite [0, 1] input depth.
        // - Subsequent levels compute min over 2x2 blocks, conservatively folding trailing
        //   odd column/row (3rd tap at max edge when srcExtent > 1 is odd) so no closer blocker
        //   can be dropped at odd viewports (e.g. 3x5, 1919x1079).
        bool BuildMinReductionPyramid(const std::vector<float>& depthLevel0,
                                      uint32_t width, uint32_t height, uint32_t levelCount,
                                      std::vector<std::vector<float>>& outLevels,
                                      std::vector<PyramidExtent>& outExtents);

        // Verifies conservative nearest-blocker coverage: global minimum is preserved at every
        // level and every coarse texel is <= all covered finer texels.
        bool VerifyConservativeMinReduction(const std::vector<float>& depthLevel0,
                                            uint32_t width, uint32_t height);

        // Verifies dimensions, boundary coverage, and trailing-edge propagation for arbitrary odd/minimal sizes.
        bool VerifyOddResolutionPyramid(uint32_t width, uint32_t height);
    }

    namespace ReflectionCaptureContract {
        glm::vec3 ComputeCubeTexelDirection(uint32_t faceIndex, float u, float v);
        glm::vec3 SampleCubemapBilinear3D(
            const std::array<std::vector<glm::vec3>, FaceCount>& faces,
            uint32_t faceResolution,
            const glm::vec3& direction);
        glm::vec3 EvaluatePrefilterDirectionCPU(
            const std::array<std::vector<glm::vec3>, FaceCount>& sourceFaces,
            uint32_t sourceResolution,
            const glm::vec3& normalDir,
            float roughness,
            uint32_t sampleCount = DefaultPrefilterSampleCount);
    }

    namespace SSRRaymarchContract {
        struct RaySetup {
            glm::vec3 OriginView{0.0f};
            glm::vec3 StartView{0.0f};
            glm::vec3 StartUVZ{0.0f};
            glm::vec3 EndView{0.0f};
            glm::vec3 EndUVZ{0.0f};
            float MaxTraceDist = 0.0f;
            float MaxDistance = 0.0f;
            uint32_t StartMip = 0u;
            uint32_t MaxUsefulMip = 0u;
            bool Valid = false;
        };

        struct HiZTraceResult {
            bool Hit = false;
            glm::vec2 HitUV{0.0f};
            float HitDepth = 1.0f;
            float HitDistance = 0.0f;
            float Confidence = 0.0f;
            uint32_t StepsExecuted = 0u;
            uint32_t HighestMipReached = 0u;
        };

        glm::vec3 ProjectViewToUVZ(const glm::vec3& viewPos, const glm::mat4& projZO);
        glm::vec3 ReconstructViewPos(const glm::vec2& uv, float depth, const glm::mat4& invProjZO);
        glm::uvec2 ComputeHiZMipSize(uint32_t baseWidth, uint32_t baseHeight, uint32_t mip);
        bool ClipScreenRay(const glm::vec3& startUVZ, const glm::vec3& endUVZ, float* outTMax);
        RaySetup BuildInitialSSRRay(
            const glm::vec2& uv,
            float depth,
            const glm::vec3& viewNormal,
            const glm::mat4& projZO,
            const glm::mat4& invProjZO,
            uint32_t width,
            uint32_t height,
            uint32_t usefulHiZLevels,
            float maxDistance);
        HiZTraceResult TraceHiZDepthBuffer(
            const std::vector<std::vector<float>>& hiZPyramid,
            uint32_t width,
            uint32_t height,
            const RaySetup& ray,
            const glm::mat4& projZO,
            const glm::mat4& invProjZO,
            float thickness,
            uint32_t maxSteps);
        float EvaluateRoughnessFade(float roughness);
        float ComputeRoughnessConePixelRadius(
            float roughness,
            float hitDistanceMeters,
            float hitViewZ,
            const glm::mat4& projZO,
            uint32_t width,
            uint32_t height);
    }

    namespace AreaLightLTCContract {
        static constexpr uint32_t kMaxClipVertices = 36u;

        struct AreaLightEvaluation {
            float DiffuseFormFactor = 0.0f;
            float SpecularFormFactor = 0.0f;
            float RangeAttenuation = 0.0f;
            glm::vec3 SpecularAlbedo{ 0.0f };
            glm::vec3 DiffuseRadiance{ 0.0f };
            glm::vec3 SpecularRadiance{ 0.0f };
            glm::vec3 TotalRadiance{ 0.0f };
        };

        glm::vec4 SampleLTC1(float roughness, float NdotV);
        glm::vec4 SampleLTC2(float roughness, float NdotV);

        glm::vec3 IntegrateEdgeVector(const glm::vec3& v1, const glm::vec3& v2);
        std::vector<glm::vec3> ClipPolygonToHorizon(const std::vector<glm::vec3>& poly);
        void ComputeOrthonormalAreaBasis(
            const glm::vec3& rawDir,
            const glm::vec3& rawUp,
            glm::vec3& outRight,
            glm::vec3& outUp,
            glm::vec3& outDir);
        float ComputeEmitterClosestDistance(
            const LightingRectFrame& light,
            const glm::vec3& worldPos);

        AreaLightEvaluation EvaluateLTCAreaLightCPU(
            const LightingRectFrame& light,
            const glm::vec3& worldPos,
            const glm::vec3& normalWS,
            const glm::vec3& viewDirWS,
            const glm::vec3& baseColor,
            float metallic,
            float roughness);

        // Dense 32x32 surface quadrature reference over the emitter domain.
        AreaLightEvaluation EvaluateAreaLightNumericalReferenceCPU(
            const LightingRectFrame& light,
            const glm::vec3& worldPos,
            const glm::vec3& normalWS,
            const glm::vec3& viewDirWS,
            const glm::vec3& baseColor,
            float metallic,
            float roughness,
            uint32_t samplesPerAxis = 32u);
    }

    namespace PlanarReflectionContract {
        float EvaluatePlanarReflectionConfidence(
            const PlanarReflectionSurface& surface,
            const glm::vec3& worldPos,
            const glm::vec3& normalWS,
            float roughness,
            float maxRoughnessOverride = -1.0f, float viewDistance = 0.0f, float globalStrength = 1.0f);
    }

    namespace FroxelFogContract {
        struct FroxelSampleIntegral {
            glm::vec3 InScattering{ 0.0f };
            float Transmittance = 1.0f;
        };

        float SliceBoundaryToViewDistance(uint32_t sliceBoundary, uint32_t sliceCount, float nearDistance, float maxDistance);
        float SliceCenterToViewDistance(uint32_t sliceIndex, uint32_t sliceCount, float nearDistance, float maxDistance);
        float EvaluateSliceThickness(uint32_t sliceIndex, uint32_t sliceCount, float nearDistance, float maxDistance);
        float ViewDistanceToSliceCoord(float viewDistance, uint32_t sliceCount, float nearDistance, float maxDistance);
        float SliceCoordToViewDistance(float sliceCoord, float nearDistance, float maxDistance);

        float EvaluateHenyeyGreenstein(float cosTheta, float asymmetryG);
        FroxelSampleIntegral EvaluateHomogeneousFogStep(const glm::vec3& inScatterPerMeter, float sigmaT, float pathLength);
        FroxelSampleIntegral EvaluateAnalyticHomogeneousFog(const FroxelMediaState& state,
                                                            const glm::vec3& rayDirWS,
                                                            float viewZ,
                                                            float rayLengthPerUnitZ = 1.0f);
        FroxelSampleIntegral EvaluateFroxelColumnQuadrature(const FroxelMediaState& state,
                                                            const glm::vec3& rayOriginWS,
                                                            const glm::vec3& rayDirWorldPerUnitZ,
                                                            uint32_t sliceCount,
                                                            float targetViewZ);
        FroxelSampleIntegral EvaluateReferenceRayQuadrature(const FroxelMediaState& state,
                                                            const glm::vec3& rayOriginWS,
                                                            const glm::vec3& rayDirWorldPerUnitZ,
                                                            float targetViewZ,
                                                            uint32_t quadratureSteps = 2048u);

        // U6-C local light volumetric in-scattering reference evaluators (matching VolumetricFog.hlsl).
        glm::vec3 EvaluatePointLightInScatter(const FroxelMediaState& state,
                                              const LightingPointFrame& light,
                                              const glm::vec3& sampleWS,
                                              const glm::vec3& unitRayWS,
                                              float shadowVisibility = 1.0f);
        glm::vec3 EvaluateSpotLightInScatter(const FroxelMediaState& state,
                                             const LightingSpotFrame& light,
                                             const glm::vec3& sampleWS,
                                             const glm::vec3& unitRayWS,
                                             float shadowVisibility = 1.0f);
        glm::vec3 EvaluateRectLightInScatter(const FroxelMediaState& state,
                                             const LightingRectFrame& light,
                                             const glm::vec3& sampleWS,
                                             const glm::vec3& unitRayWS);
    }

    namespace AutoExposureContract {
        struct ReferenceExposureResult {
            float AdaptedExposure = 1.0f;
            float AverageLuminance = 0.0f;
            float TargetExposure = 1.0f;
            uint64_t ValidPixelCount = 0;
            bool BlackFrame = false;
        };

        // Quantizes a linear luminance into a 256-bin log2 histogram slot [0..255].
        // Returns false for non-finite or black (<= BlackPixelEpsilon) pixels.
        bool QuantizeLogLuminanceBin(float luminance, float minLogLuma, float maxLogLuma, uint32_t& outBin);

        // Exact CPU reference matching AutoExposure.hlsl global histogram reduction,
        // first-frame/camera-cut reset, black-frame retention/fallback, and dt-invariant adaptation.
        ReferenceExposureResult ComputeReferenceAdaptation(float prevExposure,
                                                           const float* pixelRGBData,
                                                           uint32_t pixelCount,
                                                           const SceneRenderSettings& settings,
                                                           float deltaSeconds,
                                                           bool resetExposure,
                                                           float minLogLuma = MinLogLuminance,
                                                           float maxLogLuma = MaxLogLuminance);
    }

    namespace BloomContract {
        glm::vec3 EvaluatePrefilter(const glm::vec3& color, float threshold, float knee);
        glm::vec3 EvaluateAdditiveApply(const glm::vec3& sceneColor, const glm::vec3& bloomLevel0,
                                        const glm::vec3& tint, float intensity);
        bool VerifySixLevelPyramidDimensions(uint32_t fullWidth, uint32_t fullHeight);
        bool VerifyAdditiveEnergyAndSingleTint(const glm::vec3& hdrRadiance,
                                               float threshold, float knee,
                                               const glm::vec3& tint, float intensity);
    }

    // M15 Unit 8 (S8.3 / U8-C): Motion vector & jitter-cancellation contract
    namespace MotionVectorContract {
        inline constexpr bool UVOriginTopLeft = true;

        glm::vec2 ProjectWorldPointToUV(const glm::mat4& unjitteredViewProjZO,
                                        const glm::vec3& worldPos,
                                        bool& outValid);
        glm::vec2 ComputeWorldVelocityUV(const glm::mat4& currUnjitteredVP,
                                         const glm::mat4& prevUnjitteredVP,
                                         const glm::vec3& currWorldPos,
                                         const glm::vec3& prevWorldPos,
                                         bool& outValid);
        glm::vec2 ComputeObjectVelocityUV(const glm::mat4& currUnjitteredVP,
                                          const glm::mat4& prevUnjitteredVP,
                                          const glm::mat4& currModel,
                                          const glm::mat4& prevModel,
                                          const glm::vec3& localPos,
                                          bool& outValid);
        inline glm::vec2 ReconstructHistoryUV(const glm::vec2& currentUV, const glm::vec2& velocityUV) {
            return currentUV - velocityUV;
        }
        bool VerifyCameraAndObjectMotionVectors();
        bool VerifyJitterCancellationConsistency();
    }

    namespace TAAContract {
        glm::ivec2 SelectClosestDepthOffset3x3(const float depthGrid3x3[9]);
        float EvaluateHistoryWeight(const glm::vec3* currentNeighborsRGB3x3,
                                    const glm::vec3& historyRGB,
                                    const glm::vec2& historyUV,
                                    float velocityPixels,
                                    float feedbackMin,
                                    float feedbackMax,
                                    float reactive = 0.0f);
        float ComputeTransparentReactiveWeight(SurfaceType surfaceType,
                                             float alpha,
                                             float emissiveStrength = 0.0f);

        bool VerifyClosestDepthDilation();
        bool VerifyDisocclusionAndBoundsRejection();
        bool VerifyNoSilentFXAAOnTAA();
        bool VerifyTransparentAndReactivePolicy();
        bool VerifyUnjitteredOverlayPolicy();
    }

    // M15 Unit 9 (S9.1 / U9-A): Charlie sheen BRDF & layering energy conservation contract
    namespace SheenContract {
        float EvaluateCharlieNDF(float nDotH, float roughness);
        float EvaluateCharlieLambda(float nDotW, float roughness);
        float EvaluateCharlieVisibility(float nDotL, float nDotV, float roughness);
        float EvaluateCharlieDirectionalAlbedo(float cosTheta, float roughness);
        float ComputeSheenBaseAttenuation(const glm::vec3& sheenColor,
                                          float nDotV,
                                          float nDotL,
                                          float sheenRoughness,
                                          bool toggleEnabled = true);
        glm::vec3 ApplyCharlieSheenDirect(const glm::vec3& baseLighting,
                                          const glm::vec3& N,
                                          const glm::vec3& V,
                                          const glm::vec3& L,
                                          bool sheenEnabled,
                                          const glm::vec3& sheenColor,
                                          float sheenRoughness,
                                          bool specularHighlightsEnabled = true);
        glm::vec3 ApplyCharlieSheenIBL(const glm::vec3& ambientBase,
                                       const glm::vec3& sheenEnv,
                                       float nDotV,
                                       float ao,
                                       bool sheenEnabled,
                                       const glm::vec3& sheenColor,
                                       float sheenRoughness,
                                       bool environmentReflectionsEnabled = true);
        double IntegrateCharlieDirectionalAlbedoReference(double nDotV, double roughness);
        bool VerifyCharlieAlbedoAndEnergyConservation();
        bool VerifyDirectVsIBLUniformHemisphereParity();
        bool VerifyGrazingRimAndRoughnessNarrowing();
        bool VerifyDisabledAndEdgeBehavior();
    }

    // M15 Unit 9 (S9.2 / U9-B): Beer-Lambert volumetric absorption & Cauchy wavelength dispersion contract
    namespace AbsorptionDispersionContract {
        inline constexpr float MinTransmissionCos = 0.20f;
        inline constexpr float MaxThickness = 100.0f;

        float EvaluateSnellTransmissionCosine(float nDotV, float ior);
        float EvaluateAbsorptionPathLength(float thickness, float nDotV, float ior);
        glm::vec3 EvaluateBeerLambertTransmittance(const glm::vec3& absorptionSigma,
                                                   float thickness,
                                                   float nDotV,
                                                   float ior);
        glm::vec3 EvaluateCauchyIORs(float baseIOR, float dispersion);
        bool VerifyBeerLambertExponentialAndClamps();
        bool VerifyCauchyWavelengthDispersion();
        bool VerifyOpaqueFallbackUnaffected();
    }

    // M15 Unit 9 (S9.3 / U9-C): Screen-space separable subsurface scattering & boundary rejection contract
    namespace SubsurfaceContract {
        struct SamplePoint {
            glm::vec3 Diffuse{ 0.0f };
            float Depth = 1.0f;
            glm::vec3 Normal{ 0.0f, 0.0f, 1.0f };
            glm::vec3 SubsurfaceColor{ 0.0f };
            float SubsurfaceRadius = 0.0f;
        };

        float ComputeBoundaryWeight(const SamplePoint& center,
                                    const SamplePoint& sample,
                                    float depthRejectScale = 0.25f,
                                    float normalMinDot = 0.65f);
        glm::vec3 EvaluateSeparableSSS1D(const SamplePoint* samples,
                                         size_t count,
                                         size_t centerIndex);
        bool VerifyNormalizedKernelAndDiffusePreservation();
        bool VerifyDepthAndBoundaryRejection();
        bool VerifySpecularSplitRecombination();
    }

} // namespace Kite
