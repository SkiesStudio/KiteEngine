#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/CustomShaderInterface.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIPresentationContext.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderCache.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXGraph.hpp>
#include <Kite/VFXHlslGenerator.hpp>
#include <Kite/VisBufferInlineShaders.hpp>
#include <Kite/VisBufferBinningData.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace Kite {

    namespace {

        std::string ToLowerAscii(std::string_view s) {
            std::string out(s);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        std::string TrimAscii(std::string_view s) {
            size_t b = 0;
            while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
            size_t e = s.size();
            while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
            return std::string(s.substr(b, e - b));
        }

        bool IsCancelled(const ShaderPrewarmRequest& req) {
            return req.CancelFlag && req.CancelFlag->load();
        }

        bool ReadFileTextRaw(const std::filesystem::path& path, std::string& outText) {
            outText.clear();
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec)) {
                return false;
            }
            std::ifstream in(path, std::ios::binary);
            if (!in.is_open()) {
                return false;
            }
            std::ostringstream ss;
            ss << in.rdbuf();
            outText = ss.str();
            return in.good() || in.eof();
        }

        const char* FormatTag(RHI::RHIShaderFormat fmt) {
            switch (fmt) {
                case RHI::RHIShaderFormat::DXIL: return "dx12";
                case RHI::RHIShaderFormat::SPIRV: return "vulkan";
                case RHI::RHIShaderFormat::DXBC: return "dxbc";
                default: return "unknown";
            }
        }

        struct EngineShaderEntrySpec {
            const char* EntryPoint;
            RHI::RHIShaderStage Stage;
            std::vector<RHI::RHIShaderMacro> Macros{};
            const char* ShaderModel = "6_0";
            bool OptionalSM66Fallback = false;
        };

        struct EngineShaderFileSpec {
            const char* Filename;
            std::vector<EngineShaderEntrySpec> Entries;
        };

        std::vector<EngineShaderFileSpec> BuildCanonicalEngineShaderSpecs() {
            using S = RHI::RHIShaderStage;
            const std::vector<RHI::RHIShaderMacro> fogNoShadow = { { "KITE_FOG_SHADOWS_DISABLED", "1" } };

            static constexpr const char* kBindlessCubeCaps[] = { "64", "32", "8" };
            auto expandBindlessCubeCaps = [](const std::vector<EngineShaderEntrySpec>& baseEntries) {
                std::vector<EngineShaderEntrySpec> expanded;
                expanded.reserve(baseEntries.size() * 3u);
                for (const char* cubeCap : kBindlessCubeCaps) {
                    for (const auto& base : baseEntries) {
                        EngineShaderEntrySpec entry = base;
                        entry.Macros.push_back({ "KITE_BINDLESS_CUBE_CAPACITY", cubeCap });
                        expanded.push_back(std::move(entry));
                    }
                }
                return expanded;
            };

            auto forwardPbrEntries = expandBindlessCubeCaps({
                { "VSMain", S::Vertex },
                { "VSMainSkinned", S::Vertex, { { "KITE_SKINNED_VERTEX", "1" } } },
                { "VSMainIndirectArena", S::Vertex, { { "KITE_INDIRECT_ARENA_FORWARD", "1" } } },
                { "PSMain", S::Fragment },
                { "PSMain", S::Fragment, { { "KITE_ENABLE_POM_PDO", "1" } } },
                { "PSMain", S::Fragment, { { "KITE_INDIRECT_ARENA_FORWARD", "1" } } },
                { "PSReflectionMain", S::Fragment },
                { "PSReflectionMain", S::Fragment, { { "KITE_ENABLE_POM_PDO", "1" } } },
                { "PSReflectionMain", S::Fragment, { { "KITE_INDIRECT_ARENA_FORWARD", "1" } } },
                { "PSSSSMain", S::Fragment },
                { "PSSSSMain", S::Fragment, { { "KITE_ENABLE_POM_PDO", "1" } } },
                { "PSSSSMain", S::Fragment, { { "KITE_INDIRECT_ARENA_FORWARD", "1" } } },
                { "PSReflectionSSSMain", S::Fragment },
                { "PSReflectionSSSMain", S::Fragment, { { "KITE_ENABLE_POM_PDO", "1" } } },
                { "PSReflectionSSSMain", S::Fragment, { { "KITE_INDIRECT_ARENA_FORWARD", "1" } } },
                { "PSMain", S::Fragment, { { "KITE_ENABLE_POM_PDO", "1" } } },
                { "PSReflectionMain", S::Fragment, { { "KITE_ENABLE_POM_PDO", "1" } } },
                { "PSSSSMain", S::Fragment, { { "KITE_ENABLE_POM_PDO", "1" } } },
                { "PSReflectionSSSMain", S::Fragment, { { "KITE_ENABLE_POM_PDO", "1" } } },
                { "PSDDGICapture", S::Fragment },
                { "PSReceiverPrepMain", S::Fragment },
                { "PSReceiverPrepMain", S::Fragment, { { "KITE_INDIRECT_ARENA_FORWARD", "1" } } },
                { "PSDepthOnlyMain", S::Fragment },
                { "PSDepthOnlyMain", S::Fragment, { { "KITE_INDIRECT_ARENA_FORWARD", "1" } } }
            });

            auto visProgRasterEntries = expandBindlessCubeCaps({
                { "CSVisBufferSWRasterProgrammable", S::Compute, {}, "6_6", true },
                { "CSVisBufferSWRasterProgrammable", S::Compute, { { "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" } }, "6_6", true }
            });

            auto visTessDiceEntries = expandBindlessCubeCaps({
                { "CSClearTessStats", S::Compute, {}, "6_6", true },
                { "CSClearTessStats", S::Compute, { { "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" } }, "6_6", true },
                { "CSVisBufferTessellateDice", S::Compute, {}, "6_6", true },
                { "CSVisBufferTessellateDice", S::Compute, { { "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" } }, "6_6", true }
            });

            return {
                { "ForwardPBR.hlsl", std::move(forwardPbrEntries) },
                { "AtmosphericSkybox.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "SurfaceNormal.hlsl", {
                    { "PSMain", S::Fragment }
                } },
                { "Velocity.hlsl", {
                    { "VSBackground", S::Vertex },
                    { "PSBackground", S::Fragment },
                    { "VSMesh", S::Vertex },
                    { "VSMeshSkinned", S::Vertex, { { "KITE_SKINNED_VERTEX", "1" } } },
                    { "VSMeshParticle", S::Vertex, { { "KITE_PARTICLE_MESH_VERTEX", "1" } } },
                    { "PSMesh", S::Fragment },
                    { "PSReactive", S::Fragment }
                } },
                { "VFXParticleUber.hlsl", {
                    { "VSMain", S::Vertex },
                    { "VSMainRibbon", S::Vertex },
                    { "VSMainMesh", S::Vertex },
                    { "PSMain", S::Fragment },
                    { "PSReactive", S::Fragment },
                    { "PSNormal", S::Fragment },
                    { "PSReceiverPrep", S::Fragment }
                } },
                { "VFXGpuUberCS.hlsl", {
                    { "PrepareEventRingCS", S::Compute },
                    { "InitPoolCS", S::Compute },
                    { "PrepareTickCS", S::Compute },
                    { "UpdateAndCompactCS", S::Compute },
                    { "ReserveSpawnCS", S::Compute },
                    { "SpawnCS", S::Compute },
                    { "FinalizeIndirectCS", S::Compute }
                } },
                { "VFXGpuRibbonCS.hlsl", {
                    { "InitRibbonTrailsCS", S::Compute },
                    { "PrepareRibbonTickCS", S::Compute },
                    { "UpdateRibbonTrailsAndBuildCS", S::Compute },
                    { "FinalizeRibbonIndirectCS", S::Compute }
                } },
                { "VFXOffscreenComposite.hlsl", {
                    { "VSMainFullscreen", S::Vertex },
                    { "PSDownsampleDepth", S::Fragment },
                    { "PSBilateralComposite", S::Fragment }
                } },
                { "VFXMergeParticleLights.hlsl", {
                    { "ClearParticleLightStagingCS", S::Compute },
                    { "ExtractGpuParticleLightsCS", S::Compute },
                    { "VFXMergeParticleLightsCS", S::Compute }
                } },
                { "VFXViewPrepareCS.hlsl", {
                    { "ResetViewCountersCS", S::Compute },
                    { "ViewCullAndKeyCS", S::Compute },
                    { "BuildRadixArgsCS", S::Compute },
                    { "RadixHistogramCS", S::Compute },
                    { "RadixPrefixScanCS", S::Compute },
                    { "RadixScatterCS", S::Compute },
                    { "EmitSortedIndirectCS", S::Compute }
                } },
                { "PhysicalAtmosphere.hlsl", {
                    { "CSTransmittanceLUT", S::Compute },
                    { "CSMultiScatteringLUT", S::Compute },
                    { "CSSkyViewLUT", S::Compute },
                    { "CSAerialPerspectiveLUT", S::Compute, { { "KITE_ATMO_VOLUME_OUT", "1" } } }
                } },
                { "DynamicSkyIBL.hlsl", {
                    { "CSCaptureSkyFace", S::Compute },
                    { "CSConvolveIrradianceFace", S::Compute },
                    { "CSPrefilterSpecularFaceMip", S::Compute }
                } },
                { "VolumetricClouds.hlsl", {
                    { "VSCloudShadowMap", S::Vertex },
                    { "PSCloudShadowMap", S::Fragment },
                    { "CSVolumetricClouds", S::Compute, { { "KITE_CLOUD_PASS_RAYMARCH", "1" } } },
                    { "VSCloudComposite", S::Vertex, { { "KITE_CLOUD_PASS_COMPOSITE", "1" } } },
                    { "PSCloudComposite", S::Fragment, { { "KITE_CLOUD_PASS_COMPOSITE", "1" } } }
                } },
                { "DDGI.hlsl", {
                    { "CSSeedClear", S::Compute },
                    { "CSUpdateIrradiance", S::Compute },
                    { "CSUpdateDistanceMoments", S::Compute },
                    { "CSRelocateAndClassifyProbes", S::Compute }
                } },
                { "RayTracedShadows.hlsl", expandBindlessCubeCaps({
                    { "CSMain", S::Compute, {}, "6_6", true }
                }) },
                { "RayTracedReflections.hlsl", [&]() {
                    auto entries = expandBindlessCubeCaps({
                        { "CSTrace", S::Compute, { { "KITE_RT_REFLECTION_TRACE", "1" } }, "6_6", true }
                    });
                    entries.push_back({ "VSApply", S::Vertex });
                    entries.push_back({ "PSApply", S::Fragment });
                    return entries;
                }() },
                { "DDGIRayTrace.hlsl", [&]() {
                    auto entries = expandBindlessCubeCaps({
                        { "CSTraceProbes", S::Compute, { { "KITE_DDGI_RT_TRACE", "1" } }, "6_6", true }
                    });
                    entries.push_back({ "CSRTUpdateIrradiance", S::Compute });
                    entries.push_back({ "CSRTUpdateDistanceMoments", S::Compute });
                    entries.push_back({ "CSRTRelocateAndClassifyProbes", S::Compute });
                    return entries;
                }() },
                { "RTSVGFDenoise.hlsl", {
                    { "CSTemporal", S::Compute },
                    { "CSAtrous", S::Compute }
                } },
                { "RTDebugView.hlsl", {
                    { "CSDebugScreenBuffers", S::Compute, { { "KITE_RT_DEBUG_RAYQUERY", "0" } } },
                    { "CSDebugRayQuery", S::Compute, { { "KITE_RT_DEBUG_RAYQUERY", "1" } }, "6_6", true }
                } },
                { "GTAO.hlsl", {
                    { "CSMain", S::Compute },
                    { "CSUpsample", S::Compute },
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "HiZ.hlsl", {
                    { "CSMain", S::Compute },
                    { "VisualizeVSMain", S::Vertex },
                    { "VisualizePSMain", S::Fragment }
                } },
                { "SSR.hlsl", {
                    { "CSMain", S::Compute },
                    { "CSDenoiseTemporal", S::Compute },
                    { "DownsampleColorCS", S::Compute },
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "SSS.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSBlurH", S::Fragment },
                    { "PSBlurVComposite", S::Fragment }
                } },
                { "VolumetricFog.hlsl", {
                    { "CSInjectMedia", S::Compute },
                    { "CSIntegrate", S::Compute },
                    { "CSReproject", S::Compute },
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment },
                    { "CSInjectMedia", S::Compute, fogNoShadow },
                    { "CSIntegrate", S::Compute, fogNoShadow },
                    { "CSReproject", S::Compute, fogNoShadow },
                    { "VSMain", S::Vertex, fogNoShadow },
                    { "PSMain", S::Fragment, fogNoShadow }
                } },
                { "PlanarReflection.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment },
                    { "PSCopyMain", S::Fragment }
                } },
                { "CubemapCapture.hlsl", {
                    { "OrientFaceCS", S::Compute }
                } },
                { "CubemapPrefilter.hlsl", {
                    { "DownsampleCubeCS", S::Compute },
                    { "PrefilterCubeCS", S::Compute }
                } },
                { "OctahedralPrefilter.hlsl", {
                    { "PrefilterOctahedralMipCS", S::Compute },
                    { "FillOctahedralBorderCS", S::Compute }
                } },
                { "ToneMapping.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "DepthOfField.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "MotionBlur.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "VGPageRequestClear.hlsl", {
                    { "CSClearPageRequests", S::Compute },
                    { "CSCompactPageRequests", S::Compute },
                    { "CSGenerateSyntheticPageRequests", S::Compute, { { "KITE_VG_SYNTHETIC_REQUESTS", "1" } } }
                } },
                { "VGPageFixupPatch.hlsl", {
                    { "CSClearPageTables", S::Compute },
                    { "CSApplyPageFixups", S::Compute },
                    { "CSEvaluateStreamingCut", S::Compute, { { "KITE_VG_STREAMING_CUT_EVAL", "1" } } }
                } },
                { "FXAA.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "Bloom.hlsl", {
                    { "CSMain", S::Compute },
                    { "VSMain", S::Vertex },
                    { "PSUpsample", S::Fragment },
                    { "PSApply", S::Fragment }
                } },
                { "AutoExposure.hlsl", {
                    { "CSClearHistogram", S::Compute },
                    { "CSBuildHistogram", S::Compute },
                    { "CSReduceExposure", S::Compute }
                } },
                { "TAA.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "ObjectID.hlsl", {
                    { "VSMain", S::Vertex },
                    { "VSMainSkinned", S::Vertex, { { "KITE_SKINNED_VERTEX", "1" } } },
                    { "VSMainParticleMesh", S::Vertex, { { "KITE_PARTICLE_MESH_VERTEX", "1" } } },
                    { "PSMain", S::Fragment }
                } },
                { "PhysicsWireframe.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "Canvas2D.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "CascadedShadowDepth.hlsl", {
                    { "VSMain", S::Vertex },
                    { "VSMainSkinned", S::Vertex, { { "KITE_SKINNED_VERTEX", "1" } } },
                    { "VSMainParticleMesh", S::Vertex, { { "KITE_PARTICLE_MESH_VERTEX", "1" } } },
                    { "PSMain", S::Fragment },
                    { "VSMainIndirectArena", S::Vertex, { { "KITE_INDIRECT_ARENA_SHADOW", "1" } } },
                    { "PSMainIndirectArena", S::Fragment, { { "KITE_INDIRECT_ARENA_SHADOW", "1" } } }
                } },
                { "GPUFrustumLODCull.hlsl", {
                    { "EvaluateAndBlockScanCS", S::Compute },
                    { "ScanBlockSumsCS", S::Compute },
                    { "EmitIndirectCS", S::Compute }
                } },
                { "GPUClusterCull.hlsl", {
                    { "ClusterEvalBlockScanCS", S::Compute },
                    { "ClusterScanBlockSumsCS", S::Compute },
                    { "ClusterEmitCS", S::Compute },
                    { "ClusterFinalizeMeshArgCS", S::Compute }
                } },
                { "ClusterLightCull.hlsl", {
                    { "ClusterClearActiveMaskCS", S::Compute },
                    { "ClusterMarkActiveCS", S::Compute },
                    { "ClusterLightCountCS", S::Compute },
                    { "ClusterLightScanBlocksCS", S::Compute },
                    { "ClusterLightWriteCS", S::Compute }
                } },
                { "GPUArenaIndirectDraw.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "ClusterDAGCutSelect.hlsl", {
                    { "CSClear", S::Compute },
                    { "CSSelectCut", S::Compute },
                    { "CSFinalizeMeshTaskArg", S::Compute }
                } },
                { "BVHTraverseLevel.hlsl", {
                    { "CSClear", S::Compute },
                    { "ClusterDAGInstancePreCullCS", S::Compute },
                    { "CSInstancePrefix", S::Compute },
                    { "CSInstanceScatter", S::Compute },
                    { "CSSeedRootQueue", S::Compute },
                    { "CSPreparePhase2", S::Compute },
                    { "CSSeedPhase2Queue", S::Compute, { { "KITE_BVH_TRAVERSE_PASS", "1" } } },
                    { "CSPrepareIndirectArgs", S::Compute },
                    { "CSBVHTraverseLevel", S::Compute, { { "KITE_BVH_TRAVERSE_PASS", "1" } } },
                    { "CSFinalizeMeshTaskArg", S::Compute }
                } },
                { "VisBufferBinning.hlsl", {
                    { "CSBinClear", S::Compute },
                    { "CSBinClassify", S::Compute },
                    { "CSBinFinalize", S::Compute }
                } },
                { "VisBufferStage1Extract.hlsl", {
                    { "CSMain", S::Compute }
                } },
                { "GrassBendMapUpdateCS.hlsl", {
                    { "CSMain", S::Compute }
                } },
                { "FoliageImpostorPass.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "MotionVectorsVisComposite.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "DecalTileCullCS.hlsl", {
                    { "CSClearTelemetry", S::Compute },
                    { "CSMain", S::Compute }
                } },
                { "DecalProjectCS.hlsl", {
                    { "CSMain", S::Compute, { { "KITE_BINDLESS_CUBE_CAPACITY", "64" } } },
                    { "CSMain", S::Compute, { { "KITE_BINDLESS_CUBE_CAPACITY", "32" } } },
                    { "CSMain", S::Compute, { { "KITE_BINDLESS_CUBE_CAPACITY", "16" } } },
                    { "CSMain", S::Compute, { { "KITE_BINDLESS_CUBE_CAPACITY", "8" } } }
                } },
                { "DecalClearCorrespondenceCS.hlsl", {
                    { "CSClearCorrespondence", S::Compute }
                } },
                { "CSClearVisBuffer64.hlsl", {
                    { "CSClearVisBuffer64", S::Compute, {}, "6_6", true },
                    { "CSClearVisBuffer64", S::Compute, { { "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" } }, "6_6", true }
                } },
                { "VisBufferSWRaster.hlsl", {
                    { "CSClearSWRasterStats", S::Compute, {}, "6_6", true },
                    { "CSClearSWRasterStats", S::Compute, { { "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" } }, "6_6", true },
                    { "CSVisBufferSWRaster", S::Compute, {}, "6_6", true },
                    { "CSVisBufferSWRaster", S::Compute, { { "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" } }, "6_6", true }
                } },
                { "VisBufferSWRasterProgrammable.hlsl", std::move(visProgRasterEntries) },
                { "VisBufferTessellateDice.hlsl", std::move(visTessDiceEntries) },
                { "VisBufferSplineDeform.hlsl", {
                    { "CSSplineDeformVertices", S::Compute },
                    { "CSRefitSplineClusters", S::Compute },
                    { "CSRefitSplineBVHInitAndLeaves", S::Compute },
                    { "CSRefitSplineBVHInternal", S::Compute }
                } },
                { "VisBufferDepthExport.hlsl", {
                    { "VSMain", S::Vertex, {}, "6_6", true },
                    { "PSMain", S::Fragment, {}, "6_6", true },
                    { "VSMain", S::Vertex, { { "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" } }, "6_6", true },
                    { "PSMain", S::Fragment, { { "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" } }, "6_6", true }
                } },
                { "VSMMarkPages.hlsl", {
                    { "CSClearRequests", S::Compute },
                    { "CSMain", S::Compute },
                    { "CSClearDirtyTiles", S::Compute, { { "KITE_VSM_CLEAR_TILES", "1" } } }
                } },
                { "VSMDirtyPyramid.hlsl", {
                    { "CSBuildDirtyMip0", S::Compute },
                    { "CSReduceDirtyMip", S::Compute }
                } },
                { "VSMClusterCull.hlsl", {
                    { "CSClearCullState", S::Compute },
                    { "CSClearCullState", S::Compute, { { "KITE_VSM_USE_WAVE_OPS", "1" } } },
                    { "CSSeedRoots", S::Compute },
                    { "CSSeedRoots", S::Compute, { { "KITE_VSM_USE_WAVE_OPS", "1" } } },
                    { "CSPrepareTraverseArgs", S::Compute },
                    { "CSPrepareTraverseArgs", S::Compute, { { "KITE_VSM_USE_WAVE_OPS", "1" } } },
                    { "CSFinalizeIndirectArgs", S::Compute },
                    { "CSFinalizeIndirectArgs", S::Compute, { { "KITE_VSM_USE_WAVE_OPS", "1" } } },
                    { "CSTraverseBVHLevel", S::Compute, { { "KITE_VSM_TRAVERSE_PASS", "1" } } },
                    { "CSTraverseBVHLevel", S::Compute, { { "KITE_VSM_TRAVERSE_PASS", "1" }, { "KITE_VSM_USE_WAVE_OPS", "1" } } }
                } },
                { "VSMClusterRasterSW.hlsl", {
                    { "CSRasterSW", S::Compute },
                    { "CSFinalizePageTable", S::Compute, { { "KITE_VSM_FINALIZE_PAGE_TABLE", "1" } } }
                } },
                { "VSMClusterRasterHW.hlsl", {
                    { "VSFallbackMain", S::Vertex, { { "KITE_VSM_HW_VERTEX_FALLBACK", "1" } } },
                    { "PSMain", S::Fragment },
                    { "VSFallbackMain", S::Vertex, { { "KITE_VSM_HW_VERTEX_FALLBACK", "1" }, { "KITE_VSM_HW_USE_SPACE9", "1" } } },
                    { "PSMain", S::Fragment, { { "KITE_VSM_HW_USE_SPACE9", "1" } } },
                    { "MSMain", S::Mesh, { { "KITE_VSM_HW_MESH_SHADER", "1" } }, "6_5" },
                    { "PSMain", S::Fragment, {}, "6_5" },
                    { "MSMain", S::Mesh, { { "KITE_VSM_HW_MESH_SHADER", "1" }, { "KITE_VSM_HW_USE_SPACE9", "1" } }, "6_5" },
                    { "PSMain", S::Fragment, { { "KITE_VSM_HW_USE_SPACE9", "1" } }, "6_5" }
                } },
                { "VisBufferSkeletalSkin.hlsl", {
                    { "CSSkinVertices", S::Compute },
                    { "CSRefitClusters", S::Compute },
                    { "CSRefitBVHInitAndLeaves", S::Compute },
                    { "CSRefitBVHInternal", S::Compute }
                } },
                { "NaniteVisualize.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "PhysicalAtmosphere.hlsl", {
                    { "CSTransmittanceLUT", S::Compute },
                    { "CSMultiScatteringLUT", S::Compute },
                    { "CSSkyViewLUT", S::Compute },
                    { "CSAerialPerspectiveLUT", S::Compute, { { "KITE_ATMO_VOLUME_OUT", "1" } } }
                } },
                { "DynamicSkyIBL.hlsl", {
                    { "CSCaptureSkyFace", S::Compute },
                    { "CSConvolveIrradianceFace", S::Compute },
                    { "CSPrefilterSpecularFaceMip", S::Compute }
                } },
                { "VolumetricClouds.hlsl", {
                    { "VSCloudShadowMap", S::Vertex },
                    { "PSCloudShadowMap", S::Fragment },
                    { "CSVolumetricClouds", S::Compute, { { "KITE_CLOUD_PASS_RAYMARCH", "1" } } },
                    { "VSCloudComposite", S::Vertex, { { "KITE_CLOUD_PASS_COMPOSITE", "1" } } },
                    { "PSCloudComposite", S::Fragment, { { "KITE_CLOUD_PASS_COMPOSITE", "1" } } }
                } },
                { "VGPageRequestClear.hlsl", {
                    { "CSClearPageRequests", S::Compute },
                    { "CSCompactPageRequests", S::Compute },
                    { "CSGenerateSyntheticPageRequests", S::Compute, { { "KITE_VG_SYNTHETIC_REQUESTS", "1" } } }
                } },
                { "VGPageFixupPatch.hlsl", {
                    { "CSClearPageTables", S::Compute },
                    { "CSApplyPageFixups", S::Compute },
                    { "CSEvaluateStreamingCut", S::Compute, { { "KITE_VG_STREAMING_CUT_EVAL", "1" } } }
                } },
                { "WaterSurface.hlsl", {
                    { "VSWaterMain", S::Vertex },
                    { "PSWaterMain", S::Fragment },
                    { "PSWaterVelocityReactive", S::Fragment }
                } },
                { "WaterReflection.hlsl", {
                    { "CSWaterReflect", S::Compute }
                } },
                { "WaterReflectionRayQuery.hlsl", expandBindlessCubeCaps({
                    { "CSTraceWaterRT", S::Compute, {}, "6_6", true }
                }) },
                { "WaterFFTSpectrumCS.hlsl", {
                    { "CSWaterFFT", S::Compute }
                } },
                { "WaterShallowWaveCS.hlsl", {
                    { "CSShallowWaveStep", S::Compute }
                } },
                { "WaterCaustics.hlsl", {
                    { "VSCausticsMain", S::Vertex },
                    { "PSCausticsMain", S::Fragment }
                } },
                { "UnderwaterPost.hlsl", {
                    { "VSUnderwaterMain", S::Vertex },
                    { "PSUnderwaterMain", S::Fragment }
                } },
                { "TerrainHeightfieldVis.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMainVis", S::Fragment },
                    { "PSMainForward", S::Fragment },
                    { "CSTerrainMaterialEval", S::Compute }
                } },
                { "TerrainShadowDepth.hlsl", {
                    { "CSRenderTerrainVSMShadows", S::Compute },
                    { "CSBuildTerrainRTProxy", S::Compute }
                } },
                { "TerrainDeformCS.hlsl", {
                    { "CSDeformTerrainGrid", S::Compute }
                } }
            };
        }

        struct CompilerPrewarmScopeGuard {
            RHI::RHIShaderCompiler& Compiler;
            bool PrevFallback;
            bool PrevWrite;
            std::string PrevPrewarmDir;
            std::filesystem::path PrevShaderRoot;
            bool OverrodeShaderRoot = false;

            explicit CompilerPrewarmScopeGuard(RHI::RHIShaderCompiler& compiler,
                                               const std::filesystem::path& shaderDir)
                : Compiler(compiler),
                  PrevFallback(compiler.IsDXCFallbackAllowed()),
                  PrevWrite(compiler.IsWritePrewarmOnCompile()),
                  PrevPrewarmDir(compiler.GetPrewarmDirectory()),
                  PrevShaderRoot(RHI::RHIShaderLibrary::Get().GetShaderRootDirectory()) {
                Compiler.SetWritePrewarmOnCompile(false);
                Compiler.SetAllowDXCFallback(true);
                Compiler.SetPrewarmDirectory("__kite_offline_cook_no_vfs_prewarm_hit__");
                if (!shaderDir.empty()) {
                    RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(shaderDir);
                    OverrodeShaderRoot = true;
                }
            }

            ~CompilerPrewarmScopeGuard() {
                if (OverrodeShaderRoot) {
                    RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(PrevShaderRoot);
                }
                Compiler.SetPrewarmDirectory(std::move(PrevPrewarmDir));
                Compiler.SetAllowDXCFallback(PrevFallback);
                Compiler.SetWritePrewarmOnCompile(PrevWrite);
            }
        };

    } // namespace

    bool ShaderPrewarmer::ParseBackends(std::string_view spec,
                                        std::vector<ShaderPrewarmBackend>& outBackends,
                                        std::string& outError) {
        outBackends.clear();
        outError.clear();

        std::string current;
        auto pushToken = [&](const std::string& rawTok) -> bool {
            const std::string tok = ToLowerAscii(TrimAscii(rawTok));
            if (tok.empty()) return true;
            if (tok == "none") return true;

            ShaderPrewarmBackend b{};
            if (tok == "dx12" || tok == "d3d12" || tok == "direct3d12" || tok == "dxil") {
                b = ShaderPrewarmBackend::DX12;
            } else if (tok == "vulkan" || tok == "vk" || tok == "spirv") {
                b = ShaderPrewarmBackend::Vulkan;
            } else {
                outError = "Unsupported target backend in --backends: '" + tok + "' (expected dx12, vulkan, or none)";
                return false;
            }
            if (std::find(outBackends.begin(), outBackends.end(), b) == outBackends.end()) {
                outBackends.push_back(b);
            }
            return true;
        };

        for (char c : spec) {
            if (c == ',' || c == ';') {
                if (!pushToken(current)) return false;
                current.clear();
            } else {
                current.push_back(c);
            }
        }
        return pushToken(current);
    }

    namespace Detail {
        bool IsOpenWorldShader(std::string_view file);
        ShaderPrewarmResult PrewarmImpl(const ShaderPrewarmRequest& request, bool openWorldOnly);
    }

    ShaderPrewarmResult ShaderPrewarmer::Prewarm(const ShaderPrewarmRequest& request) {
        return Detail::PrewarmImpl(request,false);
    }

    ShaderPrewarmResult Detail::PrewarmImpl(const ShaderPrewarmRequest& request, bool openWorldOnly) {
        ShaderPrewarmResult result;

        std::vector<ShaderPrewarmBackend> backends;
        if (!ShaderPrewarmer::ParseBackends(request.TargetBackends, backends, result.ErrorMessage)) {
            return result;
        }

        std::vector<RHI::RHIShaderFormat> targetFormats;
        for (const auto b : backends) {
            if (b == ShaderPrewarmBackend::DX12) {
                targetFormats.push_back(RHI::RHIShaderFormat::DXIL);
            } else if (b == ShaderPrewarmBackend::Vulkan) {
                targetFormats.push_back(RHI::RHIShaderFormat::SPIRV);
            }
        }

        if (targetFormats.empty()) {
            result.Success = true;
            return result;
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        CompilerPrewarmScopeGuard guard(compiler, request.ShaderDirectory);

        std::unordered_set<std::string> emittedVirtualPaths;

        auto compileAndCollect = [&](const RHI::RHIShaderCompileDesc& desc,
                                     const std::string& label,
                                     size_t* outCounter,
                                     RHI::RHIShaderReflection* outReflection = nullptr) -> bool {
            if (IsCancelled(request)) {
                result.Cancelled = true;
                result.ErrorMessage = "Shader prewarm cancelled";
                return false;
            }

            if (openWorldOnly && !IsOpenWorldShader(desc.SourcePath)) return true;
            const SHA256Digest contentKey = compiler.ComputeContentKey(desc);
            const std::string virtPath = "shaders/compiled/" + contentKey.ToHex() + ".kiteshader";
            const bool alreadyEmitted = !emittedVirtualPaths.insert(virtPath).second;
            if (alreadyEmitted && outReflection == nullptr) {
                return true;
            }

            std::vector<u8> ktdcBytes;
            std::string cacheErr;
            bool fromCache = false;

            auto produceShader = [&](std::vector<u8>& outBytes, std::string& outErr) -> bool {
                const RHI::RHIShaderCompileResult compRes = compiler.Compile(desc);
                if (!compRes.Success || !compRes.Bytecode.IsValid()) {
                    outErr = "ShaderCompileError [" + label + " (" + FormatTag(desc.Format) + ")]: " + compRes.ErrorMessage;
                    return false;
                }

                RHI::CookedShaderMetadata meta;
                meta.Format = desc.Format;
                meta.Stage = desc.Stage;
                meta.Optimization = desc.Optimization;
                meta.GenerateDebugInfo = desc.GenerateDebugInfo;
                meta.EnableVulkanDXLayout = desc.EnableVulkanDXLayout;
                meta.BytecodeSize = static_cast<uint32_t>(compRes.Bytecode.Data.size());
                meta.ContentKey = contentKey;
                meta.EntryPoint = desc.EntryPoint;
                meta.ShaderModel = desc.ShaderModel;
                meta.HLSLVersion = desc.HLSLVersion;
                meta.VulkanTargetEnv = desc.VulkanTargetEnv;
                meta.SourcePath = desc.SourcePath;

                std::string serErr;
                if (!RHI::CookedShaderCodec::Serialize(meta, compRes.Bytecode.Data, compRes.Reflection, outBytes, &serErr)) {
                    outErr = "ShaderSerializeError [" + label + "]: " + serErr;
                    return false;
                }
                if (outReflection) {
                    *outReflection = compRes.Reflection;
                }
                return true;
            };

            if (request.DerivedCache) {
                if (!request.DerivedCache->GetOrBuild(contentKey, "SHDR", produceShader, ktdcBytes, &fromCache, &cacheErr)) {
                    result.ErrorMessage = cacheErr.empty() ? ("Failed shader prewarm: " + label) : cacheErr;
                    return false;
                }
                if (!alreadyEmitted) {
                    if (fromCache) ++result.CacheHits;
                    else ++result.CacheMisses;
                }
                if (outReflection && fromCache) {
                    RHI::CookedShaderMetadata tmpMeta;
                    RHI::RHIShaderBytecode tmpBc;
                    std::string deserErr;
                    if (!RHI::CookedShaderCodec::Deserialize(ktdcBytes, tmpMeta, tmpBc, *outReflection, &deserErr)) {
                        result.ErrorMessage = "Corrupt cached .kiteshader reflection [" + label + "]: " + deserErr;
                        return false;
                    }
                }
            } else {
                if (!produceShader(ktdcBytes, cacheErr)) {
                    result.ErrorMessage = cacheErr;
                    return false;
                }
            }

            if (!alreadyEmitted) {
                ShaderPrewarmArtifact artifact;
                artifact.VirtualPath = virtPath;
                artifact.ContentKey = contentKey;
                artifact.Bytes = std::move(ktdcBytes);
                artifact.BackendTag = FormatTag(desc.Format);
                artifact.Label = label;
                result.Artifacts.push_back(std::move(artifact));
                if (outCounter) {
                    ++(*outCounter);
                }
            }
            return true;
        };

        // -----------------------------------------------------------------
        // 1. Canonical Engine VFS Shaders + Genuine Inline HLSL Strings
        // -----------------------------------------------------------------
        if (request.IncludeEngineShaders && !request.ShaderDirectory.empty()) {
            auto& shaderLibrary = RHI::RHIShaderLibrary::Get();
            const auto specs = BuildCanonicalEngineShaderSpecs();
            for (const auto& fileSpec : specs) {
                if (openWorldOnly && !IsOpenWorldShader(fileSpec.Filename)) continue;
                RHI::LoadedShaderSource loaded;
                std::string loadErr;
                if (!shaderLibrary.LoadShader(fileSpec.Filename, loaded, &loadErr)) {
                    if (request.StrictEngineInventory) {
                        result.ErrorMessage = "Missing required Engine shader for prewarm: " + std::string(fileSpec.Filename);
                        return result;
                    }
                    continue;
                }

                for (const auto& entrySpec : fileSpec.Entries) {
                    for (const auto fmt : targetFormats) {
                        RHI::RHIShaderCompileDesc desc;
                        desc.Source = loaded.Source;
                        desc.SourcePath = fileSpec.Filename;
                        desc.EntryPoint = entrySpec.EntryPoint;
                        desc.Stage = entrySpec.Stage;
                        desc.Format = fmt;
                        desc.ShaderModel = entrySpec.ShaderModel;
                        desc.HLSLVersion = "2021";
                        desc.Optimization = true;
                        desc.EnableVulkanDXLayout = true;
                        desc.Macros = entrySpec.Macros;
                        desc.IncludeDirs = loaded.IncludeDirs;
                        const std::string label = std::string(fileSpec.Filename) + ":" + entrySpec.EntryPoint;
                        if (!compileAndCollect(desc, label, &result.EngineShadersCompiled)) {
                            if (entrySpec.OptionalSM66Fallback && !openWorldOnly) {
                                KITE_CORE_WARN("ShaderPrewarmer: Optional SM {} entry '{}' skipped (fallback path available): {}",
                                               entrySpec.ShaderModel, label, result.ErrorMessage);
                                result.ErrorMessage.clear();
                                continue;
                            }
                            return result;
                        }
                    }
                }
            }

            // Genuine Inline C++ Strings (RHIPresentationContext blit, VisWaveTelemetryClear, VisBufferComposite)
            auto prewarmInlineEntries = [&](const std::string& inlineSource,
                                            const char* sourcePath,
                                            const std::vector<EngineShaderEntrySpec>& entries,
                                            const char* labelPrefix) -> bool {
                for (const auto fmt : targetFormats) {
                    for (const auto& entry : entries) {
                        RHI::RHIShaderCompileDesc desc;
                        desc.Source = inlineSource;
                        desc.SourcePath = sourcePath;
                        desc.EntryPoint = entry.EntryPoint;
                        desc.Stage = entry.Stage;
                        desc.Format = fmt;
                        desc.ShaderModel = entry.ShaderModel;
                        desc.Macros = entry.Macros;
                        if (!compileAndCollect(desc, std::string(labelPrefix) + ":" + entry.EntryPoint,
                                               &result.InlineShadersCompiled)) {
                            return false;
                        }
                    }
                }
                return true;
            };

            if (!prewarmInlineEntries(RHI::RHIPresentationContext::GetBlitShaderSource(), "", {
                    { "VSMain", RHI::RHIShaderStage::Vertex },
                    { "PSMain", RHI::RHIShaderStage::Fragment }
                }, "RHIPresentationContext") ||
                !prewarmInlineEntries(kVisWaveClearShaderSource, "VisWaveTelemetryClear.hlsl", {
                    { "CSMain", RHI::RHIShaderStage::Compute }
                }, "InlineVisWaveTelemetryClear") ||
                !prewarmInlineEntries(kVisCompositeShaderHLSL, "VisBufferComposite.hlsl", {
                    { "VSMain", RHI::RHIShaderStage::Vertex },
                    { "PSMain", RHI::RHIShaderStage::Fragment }
                }, "InlineVisBufferComposite")) {
                return result;
            }

            // VisibilityBuffer Raster, Mesh Shader, Two-Stage Resolve (+ Binned Families & Deferred Tile Binning) loaded raw via RHIShaderLibrary
            RHI::LoadedShaderSource visRasterLoaded, visMeshLoaded, visMatEvalLoaded, visDeferredLightLoaded, visStage1ExtractLoaded, visDeferredClassifyLoaded;
            std::string visLoadErr;
            const bool hasVisRaster = shaderLibrary.LoadShader("VisBufferRaster.hlsl", visRasterLoaded, &visLoadErr);
            const bool hasVisMesh = shaderLibrary.LoadShader("VisBufferMeshShader.hlsl", visMeshLoaded, &visLoadErr);
            const bool hasVisMatEval = shaderLibrary.LoadShader("VisMaterialEvaluate.hlsl", visMatEvalLoaded, &visLoadErr);
            const bool hasVisDeferredLight = shaderLibrary.LoadShader("VisDeferredLighting.hlsl", visDeferredLightLoaded, &visLoadErr);
            const bool hasVisStage1Extract = shaderLibrary.LoadShader("VisBufferStage1Extract.hlsl", visStage1ExtractLoaded, &visLoadErr);
            const bool hasVisDeferredClassify = shaderLibrary.LoadShader("VisDeferredTileClassify.hlsl", visDeferredClassifyLoaded, &visLoadErr);

            auto prewarmVisEntries = [&](RHI::RHIShaderFormat fmt,
                                         const RHI::LoadedShaderSource& loaded,
                                         const char* sourcePath,
                                         const std::vector<EngineShaderEntrySpec>& entries,
                                         const char* labelPrefix) -> bool {
                for (const auto& entry : entries) {
                    RHI::RHIShaderCompileDesc desc;
                    desc.Source = loaded.Source;
                    desc.SourcePath = sourcePath;
                    desc.EntryPoint = entry.EntryPoint;
                    desc.Stage = entry.Stage;
                    desc.Format = fmt;
                    desc.ShaderModel = entry.ShaderModel;
                    desc.Macros = entry.Macros;
                    desc.IncludeDirs = loaded.IncludeDirs;
                    if (!compileAndCollect(desc, std::string(labelPrefix) + ":" + entry.EntryPoint,
                                           &result.EngineShadersCompiled)) {
                        return false;
                    }
                }
                return true;
            };

            struct VisVariantSpec {
                const char* CubeCap;
                const char* WaveFast;
                bool IncludeBinnedFamilies;
            };
            for (const auto fmt : targetFormats) {
                if (hasVisDeferredClassify) {
                    for (const char* waveFlag : { "1", "0" }) {
                        const std::vector<RHI::RHIShaderMacro> dcMacros = {
                            { "KITE_VIS_WAVE_FAST_PATH", waveFlag }
                        };
                        if (!prewarmVisEntries(fmt, visDeferredClassifyLoaded, "VisDeferredTileClassify.hlsl", {
                                { "CSDefBinClear", RHI::RHIShaderStage::Compute, dcMacros },
                                { "CSDefBinClassify", RHI::RHIShaderStage::Compute, dcMacros },
                                { "CSDefBinFinalize", RHI::RHIShaderStage::Compute, dcMacros }
                            }, "VisDeferredTileClassify")) {
                            return result;
                        }
                    }
                }
                const std::vector<VisVariantSpec> variants = (fmt == RHI::RHIShaderFormat::SPIRV)
                    ? std::vector<VisVariantSpec>{
                        { "64", "1", true  },
                        { "64", "0", false },
                        { "32", "1", true  },
                        { "32", "0", false },
                        { "8",  "0", false }
                    }
                    : std::vector<VisVariantSpec>{
                        { "64", "1", true  },
                        { "64", "0", false },
                        { "32", "1", false },
                        { "8",  "0", false }
                    };
                for (const auto& v : variants) {
                    const std::vector<RHI::RHIShaderMacro> visMacros = {
                        { "KITE_BINDLESS_CUBE_CAPACITY", v.CubeCap },
                        { "KITE_VIS_WAVE_FAST_PATH", v.WaveFast }
                    };
                    auto visCutoutMacros = visMacros;
                    visCutoutMacros.push_back({ "KITE_VIS_CUTOUT", "1" });
                    if (hasVisRaster && !prewarmVisEntries(fmt, visRasterLoaded, "VisBufferRaster.hlsl", {
                            { "VSMain", RHI::RHIShaderStage::Vertex, visMacros },
                            { "VSIndirectMain", RHI::RHIShaderStage::Vertex, visMacros },
                            { "PSMain", RHI::RHIShaderStage::Fragment, visMacros },
                            { "VSMain", RHI::RHIShaderStage::Vertex, visCutoutMacros },
                            { "VSIndirectMain", RHI::RHIShaderStage::Vertex, visCutoutMacros },
                            { "PSMain", RHI::RHIShaderStage::Fragment, visCutoutMacros }
                        }, "VisBufferRaster")) {
                        return result;
                    }
                    if (hasVisMesh && !prewarmVisEntries(fmt, visMeshLoaded, "VisBufferMeshShader.hlsl", {
                            { "TSMain", RHI::RHIShaderStage::Task, visMacros, "6_5" },
                            { "MSMain", RHI::RHIShaderStage::Mesh, visMacros, "6_5" },
                            { "PSMain", RHI::RHIShaderStage::Fragment, visMacros, "6_5" },
                            { "TSMain", RHI::RHIShaderStage::Task, visCutoutMacros, "6_5" },
                            { "MSMain", RHI::RHIShaderStage::Mesh, visCutoutMacros, "6_5" },
                            { "PSMain", RHI::RHIShaderStage::Fragment, visCutoutMacros, "6_5" }
                        }, "VisBufferMeshShader")) {
                        return result;
                    }
                    if (hasVisMatEval) {
                        std::vector<EngineShaderEntrySpec> meEntries;
                        meEntries.push_back({ "CSMain", RHI::RHIShaderStage::Compute, visMacros });
                        if (v.IncludeBinnedFamilies) {
                            for (uint32_t fam = 0u; fam < kVisBinFamilyCount; ++fam) {
                                auto famMacros = visMacros;
                                famMacros.push_back({ "KITE_VIS_FIXED_FAMILY", std::to_string(fam) });
                                meEntries.push_back({ "CSMain", RHI::RHIShaderStage::Compute, std::move(famMacros) });
                            }
                        }
                        if (!prewarmVisEntries(fmt, visMatEvalLoaded, "VisMaterialEvaluate.hlsl", meEntries, "VisMaterialEvaluate")) {
                            return result;
                        }
                    }
                    if (hasVisDeferredLight) {
                        std::vector<EngineShaderEntrySpec> dlEntries = {
                            { "CSMain", RHI::RHIShaderStage::Compute, visMacros }
                        };
                        if (std::string_view(v.WaveFast) == "1") {
                            auto dlSimpleMacros = visMacros;
                            dlSimpleMacros.push_back({ "KITE_VIS_SIMPLE_PBR_FAST_PATH", "1" });
                            auto dlExtMacros = visMacros;
                            dlExtMacros.push_back({ "KITE_VIS_SIMPLE_PBR_FAST_PATH", "0" });
                            dlEntries.push_back({ "CSMainSimplePBR", RHI::RHIShaderStage::Compute, std::move(dlSimpleMacros) });
                            dlEntries.push_back({ "CSMainFullExtended", RHI::RHIShaderStage::Compute, std::move(dlExtMacros) });
                        }
                        if (!prewarmVisEntries(fmt, visDeferredLightLoaded, "VisDeferredLighting.hlsl", dlEntries, "VisDeferredLighting")) {
                            return result;
                        }
                    }
                    if (hasVisStage1Extract) {
                        const std::vector<EngineShaderEntrySpec> s1Entries = {
                            { "CSMain", RHI::RHIShaderStage::Compute, visMacros }
                        };
                        if (!prewarmVisEntries(fmt, visStage1ExtractLoaded, "VisBufferStage1Extract.hlsl", s1Entries, "VisBufferStage1Extract")) {
                            return result;
                        }
                    }
                }
            }
        }

        // -----------------------------------------------------------------
        // 2. Reachable MaterialGraph & MaterialInstance (StaticSwitch) Assets
        // -----------------------------------------------------------------
        std::unordered_set<std::string> seenMaterialVariants;
        auto prewarmMaterialGraphDoc = [&](const MaterialGraphDocument& doc, const std::string& labelPrefix) -> bool {
            MaterialGraphDiagnostic diag;
            MaterialHLSLSource hlsl;
            std::string semanticKey = doc.Name;
            if (MaterialGraphHLSL::Lower(doc, hlsl, &diag)) {
                semanticKey = hlsl.SemanticKey;
            }
            const std::string variantKey = std::to_string(doc.Identity) + "|" + semanticKey + "|" + doc.SurfaceType;
            if (!seenMaterialVariants.insert(variantKey).second) {
                return true;
            }
            for (const auto fmt : targetFormats) {
                const RHI::RHIType backendType = (fmt == RHI::RHIShaderFormat::SPIRV)
                    ? RHI::RHIType::Vulkan : RHI::RHIType::Direct3D12;
                std::vector<RHI::RHIShaderCompileDesc> descs;
                if (!MaterialGraphProgram::EnumerateCompileDescs(
                        doc, fmt, descs, &diag,
                        MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(), backendType)) {
                    result.ErrorMessage = "ShaderCompileError [" + labelPrefix + "]: " + diag.Code + ": " + diag.Message;
                    return false;
                }

                std::vector<RHI::RHIShaderReflection> stageReflections(descs.size());
                for (size_t i = 0; i < descs.size(); ++i) {
                    const std::string label = labelPrefix + ":" + descs[i].EntryPoint;
                    if (!compileAndCollect(descs[i], label, &result.MaterialGraphBlobsCompiled, &stageReflections[i])) {
                        return false;
                    }
                }

                if (!MaterialGraphProgram::ValidatePrewarmedReflections(
                        doc, fmt, stageReflections, &diag,
                        MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(), backendType)) {
                    result.ErrorMessage = "ShaderCompileError [MaterialGraph Validate " + labelPrefix + "]: " + diag.Code + ": " + diag.Message;
                    return false;
                }
            }
            return true;
        };

        for (const auto& mgPath : request.MaterialGraphAssets) {
            if (IsCancelled(request)) {
                result.Cancelled = true;
                result.ErrorMessage = "Shader prewarm cancelled";
                return result;
            }
            MaterialGraphDocument doc;
            MaterialGraphDiagnostic diag;
            if (!MaterialGraph::Load(mgPath, doc, &diag)) {
                result.ErrorMessage = "ShaderCompileError [MaterialGraph " + PathToUtf8(mgPath) + "]: " + diag.Code + ": " + diag.Message;
                return result;
            }
            if (!prewarmMaterialGraphDoc(doc, PathToUtf8(mgPath.filename()))) {
                return result;
            }
        }

        struct ScopedPrewarmAssetDir {
            std::filesystem::path Prev;
            bool Active = false;
            explicit ScopedPrewarmAssetDir(const std::filesystem::path& next) : Prev(FileSystem::GetAssetDirectory()) {
                if (!next.empty()) {
                    FileSystem::SetAssetDirectory(next);
                    Active = true;
                }
            }
            ~ScopedPrewarmAssetDir() {
                if (Active) FileSystem::SetAssetDirectory(Prev);
            }
        } prewarmAssetDirGuard(request.AssetDirectory);

        for (const auto& miPath : request.MaterialInstanceAssets) {
            if (IsCancelled(request)) {
                result.Cancelled = true;
                result.ErrorMessage = "Shader prewarm cancelled";
                return result;
            }
            ResolvedMaterialInstance resolvedInst;
            MaterialGraphDiagnostic diag;
            MaterialInstanceLookupFn lookup = [&](std::string_view assetPath, UUID assetUUID) -> MaterialInstanceLoadedAsset {
                (void)assetUUID;
                MaterialInstanceLoadedAsset loaded;
                if (const auto* builtin = BuiltinMasterMaterials::FindBuiltin(assetPath)) {
                    loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
                    loaded.CanonicalPath = std::string(assetPath);
                    loaded.IdentityUUID = builtin->Identity;
                    loaded.Graph = *builtin;
                    return loaded;
                }
                std::filesystem::path resolvedDisk;
                if (!assetPath.empty()) {
                    const std::filesystem::path p = PathFromUtf8(assetPath);
                    std::error_code ec;
                    if (p.is_absolute() && std::filesystem::is_regular_file(p, ec)) {
                        resolvedDisk = p;
                    } else if (!miPath.empty() && std::filesystem::is_regular_file(miPath.parent_path() / p, ec)) {
                        resolvedDisk = (miPath.parent_path() / p).lexically_normal();
                    } else if (!request.AssetDirectory.empty() && std::filesystem::is_regular_file(request.AssetDirectory / p, ec)) {
                        resolvedDisk = (request.AssetDirectory / p).lexically_normal();
                    }
                }
                if (resolvedDisk.empty()) {
                    loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Missing;
                    return loaded;
                }
                const AssetKind ak = AssetDSL::PeekAssetKindFromFile(resolvedDisk);
                loaded.CanonicalPath = PathToUtf8(resolvedDisk);
                const std::string src = FileSystem::ReadTextFile(resolvedDisk);
                if (ak == AssetKind::MaterialInstance) {
                    if (MaterialInstanceCodec::Parse(src, loaded.Instance, nullptr)) {
                        loaded.IdentityUUID = loaded.Instance.Identity;
                        loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Instance;
                    } else {
                        loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
                    }
                } else if (ak == AssetKind::Material) {
                    if (MaterialGraph::Parse(src, loaded.Graph, nullptr)) {
                        loaded.IdentityUUID = loaded.Graph.Identity;
                        loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
                    } else {
                        loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
                    }
                }
                return loaded;
            };
            MaterialInstanceDocument leafInst;
            if (!MaterialInstanceCodec::Load(miPath, leafInst, &diag) ||
                !MaterialInstanceResolver::Resolve(leafInst, PathToUtf8(miPath), lookup, resolvedInst, &diag)) {
                result.ErrorMessage = "ShaderCompileError [MaterialInstance " + PathToUtf8(miPath) + "]: " + diag.Code + ": " + diag.Message;
                return result;
            }
            if (!prewarmMaterialGraphDoc(resolvedInst.EffectiveMasterGraph, PathToUtf8(miPath.filename()))) {
                return result;
            }
        }

        // -----------------------------------------------------------------
        // 3. Reachable M20 Custom-Graph ParticleEmitters (SpawnCS + UpdateAndCompactCS)
        // -----------------------------------------------------------------
        for (const auto& vfxPath : request.ParticleEmitterAssets) {
            if (IsCancelled(request)) {
                result.Cancelled = true;
                result.ErrorMessage = "Shader prewarm cancelled";
                return result;
            }
            ParticleEffectDefinition def;
            uint64_t identityUUID = 0;
            std::vector<VFXDiagnostic> vfxDiags;
            if (!VFXAssetCodec::LoadFromFile(PathToUtf8(vfxPath), def, &identityUUID, &vfxDiags, false)) {
                result.ErrorMessage = "ShaderCompileError [VFXAsset " + PathToUtf8(vfxPath) + "]: failed loading particle asset";
                return result;
            }
            for (const auto& emitter : def.Emitters) {
                VFXCompiledEmitterIR ir;
                std::vector<VFXGraphDiagnostic> irDiags;
                if (!VFXEffectCompiler::CompileEmitter(def, emitter, 1ull, ir, irDiags)) {
                    std::string errMsg = "VFXCompileError [" + PathToUtf8(vfxPath) + "]";
                    if (!irDiags.empty()) {
                        errMsg += ": " + irDiags.front().Message;
                    }
                    result.ErrorMessage = std::move(errMsg);
                    return result;
                }
                if (!ir.UsesCustomShader) {
                    continue;
                }
                const VFXHlslGenerateResult gen = VFXHlslGenerator::GenerateComputeShader(ir);
                if (!gen.Success) {
                    result.ErrorMessage = "VFXHlslGenerateError [" + PathToUtf8(vfxPath) + "]: " + gen.Error;
                    return result;
                }
                for (const auto fmt : targetFormats) {
                    for (const char* entryName : { "SpawnCS", "UpdateAndCompactCS" }) {
                        RHI::RHIShaderCompileDesc desc{};
                        desc.Source = gen.HlslSource;
                        desc.SourcePath = "Generated/" + ir.PrewarmKey + ".hlsl";
                        desc.EntryPoint = entryName;
                        desc.Stage = RHI::RHIShaderStage::Compute;
                        desc.Format = fmt;
                        desc.ShaderModel = "6_0";
                        desc.HLSLVersion = "2021";
                        desc.EnableVulkanDXLayout = true;
                        const std::string label = PathToUtf8(vfxPath.filename()) + ":" + emitter.Id + ":" + entryName;
                        if (!compileAndCollect(desc, label, &result.VFXGraphBlobsCompiled)) {
                            return result;
                        }
                    }
                }
            }
        }

        // -----------------------------------------------------------------
        // 4. Reachable Custom .hlsl Shaders
        // -----------------------------------------------------------------
        static const std::regex kNormalMainRegex(R"(\bPSNormalMain\s*\()");
        static const std::regex kReceiverPrepMainRegex(R"(\bPSReceiverPrepMain\s*\()");
        static const std::regex kReflectionMainRegex(R"(ReflectionSurfaceOutput\s+PSReflectionMain\s*\()");
        static const std::regex kSssMainRegex(R"(SubsurfaceSurfaceOutput\s+PSSSSMain\s*\()");
        static const std::regex kReflectionSssMainRegex(R"(ReflectionSubsurfaceSurfaceOutput\s+PSReflectionSSSMain\s*\()");

        for (const auto& customPath : request.CustomShaderAssets) {
            if (IsCancelled(request)) {
                result.Cancelled = true;
                result.ErrorMessage = "Shader prewarm cancelled";
                return result;
            }
            std::string rawSource;
            if (!ReadFileTextRaw(customPath, rawSource) || rawSource.empty()) {
                result.ErrorMessage = "ShaderCompileError [CustomShader]: missing or empty file '" + PathToUtf8(customPath) + "'";
                return result;
            }
            const std::string normalizedSource = CustomShaderInterface::NormalizeLegacyBindings(rawSource);

            std::vector<std::string> includeDirs;
            if (customPath.has_parent_path()) {
                includeDirs.push_back(PathToUtf8(customPath.parent_path()));
            }
            if (!request.ShaderDirectory.empty()) {
                includeDirs.push_back(PathToUtf8(request.ShaderDirectory));
            }

            const bool hasNormalPass = std::regex_search(normalizedSource, kNormalMainRegex);
            const bool hasReceiverPrepPass = std::regex_search(normalizedSource, kReceiverPrepMainRegex);
            const bool hasReflectionTerms = std::regex_search(normalizedSource, kReflectionMainRegex);
            const bool hasSssTerms =
                normalizedSource.find("u_SubsurfaceObjectKey") != std::string::npos &&
                std::regex_search(normalizedSource, kSssMainRegex) &&
                (!hasReflectionTerms || std::regex_search(normalizedSource, kReflectionSssMainRegex));

            std::vector<std::pair<const char*, RHI::RHIShaderStage>> customEntries = {
                { "VSMain", RHI::RHIShaderStage::Vertex },
                { "PSMain", RHI::RHIShaderStage::Fragment }
            };
            if (hasNormalPass) customEntries.push_back({ "PSNormalMain", RHI::RHIShaderStage::Fragment });
            if (hasReflectionTerms) customEntries.push_back({ "PSReflectionMain", RHI::RHIShaderStage::Fragment });
            if (hasSssTerms) {
                customEntries.push_back({ "PSSSSMain", RHI::RHIShaderStage::Fragment });
                if (hasReflectionTerms) customEntries.push_back({ "PSReflectionSSSMain", RHI::RHIShaderStage::Fragment });
            }

            for (const auto fmt : targetFormats) {
                for (const auto& [entryName, stg] : customEntries) {
                    RHI::RHIShaderCompileDesc desc{};
                    desc.Source = normalizedSource;
                    desc.SourcePath = PathToUtf8(customPath);
                    desc.EntryPoint = entryName;
                    desc.Stage = stg;
                    desc.Format = fmt;
                    desc.IncludeDirs = includeDirs;
                    const std::string label = PathToUtf8(customPath.filename()) + ":" + entryName;
                    if (!compileAndCollect(desc, label, &result.CustomShadersCompiled)) {
                        return result;
                    }
                }
                if (hasReceiverPrepPass) {
                    RHI::RHIShaderCompileDesc desc{};
                    desc.Source = normalizedSource;
                    desc.SourcePath = PathToUtf8(customPath);
                    desc.EntryPoint = "PSReceiverPrepMain";
                    desc.Stage = RHI::RHIShaderStage::Fragment;
                    desc.Format = fmt;
                    desc.IncludeDirs = includeDirs;
                    desc.Macros = { { "KITE_STAGE1_RECEIVER_PREP", "1" } };
                    const std::string label = PathToUtf8(customPath.filename()) + ":PSReceiverPrepMain";
                    if (!compileAndCollect(desc, label, &result.CustomShadersCompiled)) {
                        return result;
                    }
                }
            }
        }

        std::sort(result.Artifacts.begin(), result.Artifacts.end(), [](const ShaderPrewarmArtifact& a, const ShaderPrewarmArtifact& b) {
            return a.VirtualPath < b.VirtualPath;
        });

        result.Success = true;
        return result;
    }

    uint32_t ShaderPrewarmer::EstimateD3D12RootSignatureDwords(const RHI::RHIShaderReflection& reflection) {
        auto isPushConstantName = [](const std::string& name) {
            const std::string lower = ToLowerAscii(name);
            return lower.find("pushconstant") != std::string::npos ||
                   lower.find("rootconstant") != std::string::npos ||
                   lower.find("push_constant") != std::string::npos ||
                   lower.find("root_constant") != std::string::npos;
        };

        uint32_t dwords = 0u;
        bool hasSpace0TableResource = false;
        std::map<uint32_t, std::pair<bool, bool>> nonZeroSpaceTables; // space -> (hasCbvSrvUav, hasSampler)
        std::set<std::pair<uint32_t, uint32_t>> seenSpace0RootDescs;   // (type, bindPoint)
        std::set<uint32_t> seenRootConstSlots;

        for (const auto& res : reflection.Resources) {
            if (res.Type == RHI::RHIResourceType::ConstantBuffer && isPushConstantName(res.Name)) {
                if (seenRootConstSlots.insert(res.BindPoint).second) {
                    const auto* cb = reflection.FindConstantBuffer(res.Name);
                    uint32_t size = (cb && cb->Size > 0u) ? cb->Size : 128u;
                    size = (size + 3u) & ~3u;
                    dwords += size / 4u;
                }
                continue;
            }

            if (res.Space == 0u) {
                switch (res.Type) {
                    case RHI::RHIResourceType::ConstantBuffer:
                    case RHI::RHIResourceType::StructuredBuffer:
                    case RHI::RHIResourceType::StorageBuffer:
                    case RHI::RHIResourceType::AccelerationStructure:
                        if (seenSpace0RootDescs.insert({ static_cast<uint32_t>(res.Type), res.BindPoint }).second) {
                            dwords += 2u; // Root descriptor (64-bit GPU VA)
                        }
                        break;
                    case RHI::RHIResourceType::Sampler:
                        // Static root sampler costs 0 root signature DWORDs
                        break;
                    default:
                        hasSpace0TableResource = true;
                        break;
                }
            } else {
                auto& flags = nonZeroSpaceTables[res.Space];
                if (res.Type == RHI::RHIResourceType::Sampler) {
                    flags.second = true;
                } else {
                    flags.first = true;
                }
            }
        }

        if (hasSpace0TableResource) {
            dwords += 1u;
        }
        for (const auto& [space, flags] : nonZeroSpaceTables) {
            (void)space;
            if (flags.first) dwords += 1u;
            if (flags.second) dwords += 1u;
        }
        return dwords;
    }

    bool ShaderPrewarmer::AuditM37Shaders(const std::filesystem::path& shaderDirectory,
                                          std::vector<M37ShaderAuditIssue>& outIssues,
                                          const std::unordered_set<std::string>* prewarmedVirtualPaths) {
        outIssues.clear();
        if (shaderDirectory.empty() || !std::filesystem::is_directory(shaderDirectory)) {
            outIssues.push_back(M37ShaderAuditIssue{
                "Engine/Resources/Shaders",
                "",
                "missing_shader",
                "Shader directory for M37 prewarm audit is missing: " + PathToUtf8(shaderDirectory),
                0u
            });
            return false;
        }

        struct M37AuditStage {
            std::string EntryPoint;
            RHI::RHIShaderStage Stage;
            std::vector<RHI::RHIShaderMacro> Macros;
        };
        struct M37AuditGroup {
            std::string Filename;
            std::string GroupLabel;
            std::vector<M37AuditStage> Stages; // 1 for compute, 2 (VS+PS) for graphics
        };

        using S = RHI::RHIShaderStage;
        const std::vector<M37AuditGroup> groups = {
            { "PhysicalAtmosphere.hlsl", "CSTransmittanceLUT", { { "CSTransmittanceLUT", S::Compute, {} } } },
            { "PhysicalAtmosphere.hlsl", "CSMultiScatteringLUT", { { "CSMultiScatteringLUT", S::Compute, {} } } },
            { "PhysicalAtmosphere.hlsl", "CSSkyViewLUT", { { "CSSkyViewLUT", S::Compute, {} } } },
            { "PhysicalAtmosphere.hlsl", "CSAerialPerspectiveLUT", { { "CSAerialPerspectiveLUT", S::Compute, { { "KITE_ATMO_VOLUME_OUT", "1" } } } } },
            { "AtmosphericSkybox.hlsl", "AtmosphericSkybox (VS+PS)", {
                { "VSMain", S::Vertex, {} },
                { "PSMain", S::Fragment, {} }
            } },
            { "DynamicSkyIBL.hlsl", "CSCaptureSkyFace", { { "CSCaptureSkyFace", S::Compute, {} } } },
            { "DynamicSkyIBL.hlsl", "CSConvolveIrradianceFace", { { "CSConvolveIrradianceFace", S::Compute, {} } } },
            { "DynamicSkyIBL.hlsl", "CSPrefilterSpecularFaceMip", { { "CSPrefilterSpecularFaceMip", S::Compute, {} } } },
            { "VolumetricFog.hlsl", "CSInjectMedia", { { "CSInjectMedia", S::Compute, {} } } },
            { "VolumetricFog.hlsl", "CSIntegrate", { { "CSIntegrate", S::Compute, {} } } },
            { "VolumetricFog.hlsl", "CSReproject", { { "CSReproject", S::Compute, {} } } },
            { "VolumetricFog.hlsl", "ApplyFogAndAerial (VS+PS)", {
                { "VSMain", S::Vertex, {} },
                { "PSMain", S::Fragment, {} }
            } },
            { "VolumetricClouds.hlsl", "CloudShadowMap (VS+PS)", {
                { "VSCloudShadowMap", S::Vertex, {} },
                { "PSCloudShadowMap", S::Fragment, {} }
            } },
            { "VolumetricClouds.hlsl", "CSVolumetricClouds", { { "CSVolumetricClouds", S::Compute, { { "KITE_CLOUD_PASS_RAYMARCH", "1" } } } } },
            { "VolumetricClouds.hlsl", "CloudComposite (VS+PS)", {
                { "VSCloudComposite", S::Vertex, { { "KITE_CLOUD_PASS_COMPOSITE", "1" } } },
                { "PSCloudComposite", S::Fragment, { { "KITE_CLOUD_PASS_COMPOSITE", "1" } } }
            } },
            { "DDGI.hlsl", "CSSeedClear", { { "CSSeedClear", S::Compute, {} } } },
            { "DDGI.hlsl", "CSUpdateIrradiance", { { "CSUpdateIrradiance", S::Compute, {} } } },
            { "DDGI.hlsl", "CSUpdateDistanceMoments", { { "CSUpdateDistanceMoments", S::Compute, {} } } },
            { "DDGI.hlsl", "CSRelocateAndClassifyProbes", { { "CSRelocateAndClassifyProbes", S::Compute, {} } } },
            { "SSR.hlsl", "CSMain", { { "CSMain", S::Compute, {} } } },
            { "SSR.hlsl", "CSDenoiseTemporal", { { "CSDenoiseTemporal", S::Compute, {} } } },
            { "SSR.hlsl", "DownsampleColorCS", { { "DownsampleColorCS", S::Compute, {} } } },
            { "SSR.hlsl", "Apply (VS+PS)", {
                { "VSMain", S::Vertex, {} },
                { "PSMain", S::Fragment, {} }
            } },
            { "ToneMapping.hlsl", "ToneMapping (VS+PS)", {
                { "VSMain", S::Vertex, {} },
                { "PSMain", S::Fragment, {} }
            } },
            { "DepthOfField.hlsl", "DepthOfField (VS+PS)", {
                { "VSMain", S::Vertex, {} },
                { "PSMain", S::Fragment, {} }
            } },
            { "MotionBlur.hlsl", "MotionBlur (VS+PS)", {
                { "VSMain", S::Vertex, {} },
                { "PSMain", S::Fragment, {} }
            } }
        };

        struct CachedStageResult {
            bool Success = false;
            std::string ErrorMessage;
            RHI::RHIShaderReflection Reflection{};
        };
        static std::mutex s_AuditMutex;
        static std::unordered_map<std::string, CachedStageResult> s_StageCache;

        std::lock_guard<std::mutex> auditLock(s_AuditMutex);
        auto& compiler = RHI::RHIShaderCompiler::Get();
        CompilerPrewarmScopeGuard guard(compiler, shaderDirectory);
        auto& shaderLibrary = RHI::RHIShaderLibrary::Get();

        std::unordered_set<std::string> missingFiles;
        std::unordered_map<std::string, RHI::LoadedShaderSource> loadedFiles;

        for (const auto& group : groups) {
            if (missingFiles.contains(group.Filename)) {
                continue;
            }
            if (!loadedFiles.contains(group.Filename)) {
                RHI::LoadedShaderSource loaded;
                std::string loadErr;
                if (!shaderLibrary.LoadShader(group.Filename, loaded, &loadErr)) {
                    missingFiles.insert(group.Filename);
                    outIssues.push_back(M37ShaderAuditIssue{
                        group.Filename,
                        "",
                        "missing_shader",
                        "Missing required M37 shader '" + group.Filename + "'" +
                            (loadErr.empty() ? std::string{} : (": " + loadErr)),
                        0u
                    });
                    continue;
                }
                loadedFiles.emplace(group.Filename, std::move(loaded));
            }

            const auto& loaded = loadedFiles.at(group.Filename);
            std::vector<RHI::RHIShaderReflection> stageReflections;
            stageReflections.reserve(group.Stages.size());
            bool groupCompiled = true;

            for (const auto& st : group.Stages) {
                RHI::RHIShaderCompileDesc desc;
                desc.Source = loaded.Source;
                desc.SourcePath = group.Filename;
                desc.EntryPoint = st.EntryPoint;
                desc.Stage = st.Stage;
                desc.Format = RHI::RHIShaderFormat::DXIL;
                desc.ShaderModel = "6_0";
                desc.HLSLVersion = "2021";
                desc.Optimization = true;
                desc.EnableVulkanDXLayout = true;
                desc.Macros = st.Macros;
                desc.IncludeDirs = loaded.IncludeDirs;

                const SHA256Digest contentKey = compiler.ComputeContentKey(desc);
                const std::string keyHex = contentKey.ToHex();
                if (prewarmedVirtualPaths) {
                    const std::string virtPath = "shaders/compiled/" + keyHex + ".kiteshader";
                    if (!prewarmedVirtualPaths->contains(virtPath)) {
                        outIssues.push_back(M37ShaderAuditIssue{
                            group.Filename,
                            st.EntryPoint,
                            "prewarm_artifact_missing",
                            "Prewarmed .kiteshader missing for '" + group.Filename + ":" + st.EntryPoint + "' (" + virtPath + ")",
                            0u
                        });
                    }
                }

                auto cacheIt = s_StageCache.find(keyHex);
                if (cacheIt == s_StageCache.end()) {
                    const RHI::RHIShaderCompileResult compRes = compiler.Compile(desc);
                    CachedStageResult cached;
                    cached.Success = compRes.Success && compRes.Bytecode.IsValid();
                    cached.ErrorMessage = compRes.ErrorMessage;
                    cached.Reflection = compRes.Reflection;
                    cacheIt = s_StageCache.emplace(keyHex, std::move(cached)).first;
                }

                if (!cacheIt->second.Success) {
                    groupCompiled = false;
                    outIssues.push_back(M37ShaderAuditIssue{
                        group.Filename,
                        st.EntryPoint,
                        "prewarm_compile_failed",
                        "M37 shader '" + group.Filename + ":" + st.EntryPoint + "' failed DXIL compile: " +
                            cacheIt->second.ErrorMessage,
                        0u
                    });
                } else {
                    stageReflections.push_back(cacheIt->second.Reflection);
                }
            }

            if (groupCompiled && !stageReflections.empty()) {
                const RHI::RHIShaderReflection merged = (stageReflections.size() == 1u)
                    ? stageReflections.front()
                    : RHI::RHIShaderReflection::Merge(stageReflections);
                const uint32_t dwords = EstimateD3D12RootSignatureDwords(merged);
                if (dwords > 64u) {
                    outIssues.push_back(M37ShaderAuditIssue{
                        group.Filename,
                        group.GroupLabel,
                        "root_signature_overflow",
                        "M37 shader '" + group.Filename + "' (" + group.GroupLabel + ") exceeds D3D12 64-DWORD Root Signature limit (" +
                            std::to_string(dwords) + " DWORDs)",
                        dwords
                    });
                }
            }
        }

        return outIssues.empty();
    }

} // namespace Kite
