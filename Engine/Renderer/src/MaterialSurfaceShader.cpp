#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/WindRenderTypes.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <algorithm>
#include <stdexcept>

namespace Kite {
    bool IsMaterialSurfaceEngineBuffer(const RHI::RHIShaderConstantBuffer& buffer) {
        return (buffer.Name == "MultiLightBuffer" && buffer.Space == 3 && buffer.BindPoint == 0) ||
               (buffer.Name == "MaterialBindlessIndices" && buffer.Space == 0 && buffer.BindPoint == 3) ||
               (buffer.Name == "BindlessGraphParamOffset" && buffer.Space == 0 && buffer.BindPoint == 3) ||
               (buffer.Name == "EngineRefraction" && buffer.Space == 0 && buffer.BindPoint == 9) ||
               (buffer.Name == "EngineDecalReceiver" && buffer.Space == 0 && buffer.BindPoint == 9) ||
               (buffer.Name == "SkinnedDrawConstants" && buffer.Space == 0 && buffer.BindPoint == 10) ||
               (buffer.Name == "VFXDrawConstantsBuffer" && buffer.Space == 0 && buffer.BindPoint == 11) ||
               (buffer.Name == "CascadeReceiver" && buffer.Space == 0 && buffer.BindPoint == 4) ||
               (buffer.Name == "LocalShadowReceiver" && buffer.Space == 0 && buffer.BindPoint == 5) ||
               (buffer.Name == "ReflectionProbeBuffer" && buffer.Space == 0 && buffer.BindPoint == 6) ||
               (buffer.Name == "VolumetricFogConstants" && buffer.Space == 0 && buffer.BindPoint == 7) ||
               (buffer.Name == "DDGIConstants" && buffer.Space == 0 && buffer.BindPoint == 8) ||
               (buffer.Name == "EngineWind" && buffer.Space == 0 && buffer.BindPoint == 12) ||
               (buffer.Name == "VSMReceiverConstants" && buffer.Space == 2 && buffer.BindPoint == 13);
    }

    bool IsMaterialSurfaceEngineResource(const RHI::RHIShaderResourceBinding& resource) {
        using RHI::RHIResourceType;
        if (resource.Type == RHIResourceType::ConstantBuffer)
            return (resource.Name == "MultiLightBuffer" && resource.Space == 3 && resource.BindPoint == 0) ||
                   (resource.Name == "MaterialBindlessIndices" && resource.Space == 0 && resource.BindPoint == 3) ||
                   (resource.Name == "BindlessGraphParamOffset" && resource.Space == 0 && resource.BindPoint == 3) ||
                   (resource.Name == "EngineRefraction" && resource.Space == 0 && resource.BindPoint == 9) ||
                   (resource.Name == "EngineDecalReceiver" && resource.Space == 0 && resource.BindPoint == 9) ||
                   (resource.Name == "SkinnedDrawConstants" && resource.Space == 0 && resource.BindPoint == 10) ||
                   (resource.Name == "VFXDrawConstantsBuffer" && resource.Space == 0 && resource.BindPoint == 11) ||
                   (resource.Name == "CascadeReceiver" && resource.Space == 0 && resource.BindPoint == 4) ||
                   (resource.Name == "LocalShadowReceiver" && resource.Space == 0 && resource.BindPoint == 5) ||
                   (resource.Name == "ReflectionProbeBuffer" && resource.Space == 0 && resource.BindPoint == 6) ||
                   (resource.Name == "VolumetricFogConstants" && resource.Space == 0 && resource.BindPoint == 7) ||
                   (resource.Name == "DDGIConstants" && resource.Space == 0 && resource.BindPoint == 8) ||
                   (resource.Name == "EngineWind" && resource.Space == 0 && resource.BindPoint == 12) ||
                   (resource.Name == "VSMReceiverConstants" && resource.Space == 2 && resource.BindPoint == 13);
        if (resource.Type == RHIResourceType::StructuredBuffer && resource.Space == 3) {
            return (resource.BindPoint == 1 && resource.Name == "g_ClusterLightHeader") ||
                   (resource.BindPoint == 2 && resource.Name == "g_ClusterGrid") ||
                   (resource.BindPoint == 3 && resource.Name == "g_ClusterLightIndices") ||
                   (resource.BindPoint == 4 && resource.Name == "g_ClusteredLights");
        }
        if (resource.Type == RHIResourceType::StructuredBuffer && resource.Space == 6) {
            return resource.BindPoint == 0 && resource.Name == "g_SkinBonePalette";
        }
        if (resource.Type == RHIResourceType::StructuredBuffer && resource.Space == 7) {
            return (resource.BindPoint == 0 && resource.Name == "g_VFXParticles") ||
                   (resource.BindPoint == 1 && resource.Name == "g_VFXDrawIndices") ||
                   (resource.BindPoint == 2 && resource.Name == "g_VFXRibbonNodes") ||
                   (resource.BindPoint == 3 && resource.Name == "g_VFXEmitterHeaders") ||
                   (resource.BindPoint == 4 && resource.Name == "g_VFXCustomData");
        }
        if (resource.Type == RHIResourceType::Texture && resource.Space == 5) {
            return (resource.BindPoint == 0 && resource.Name == "u_FroxelIntegrated") ||
                   (resource.BindPoint == 1 && resource.Name == "u_FroxelMedia") ||
                   (resource.BindPoint == 2 && resource.Name == "u_CloudShadowMap") ||
                   (resource.BindPoint == 3 && resource.Name == "u_AerialPerspectiveLUT") ||
                   (resource.BindPoint == 4 && resource.Name == "u_AerialTransmittanceLUT");
        }
        if (resource.Type == RHIResourceType::Texture && resource.Space == 4) {
            if (resource.BindPoint == 16u && resource.Name == "u_RTShadowMask") {
                return true;
            }
            static constexpr std::string_view space4Names[]{
                "u_ForwardOcclusion", "u_ForwardOcclusionDepth",
                "u_ReflectionProbeCube0", "u_ReflectionProbeCube1",
                "u_ReflectionProbeCube2", "u_ReflectionProbeCube3", "u_AreaLightLTC",
                "u_DDGIIrradiance", "u_DDGIDistance",
                "u_ReflectionProbeOct0", "u_ReflectionProbeOct1",
                "u_ReflectionProbeOct2", "u_ReflectionProbeOct3",
                "u_DecalDBufferBaseColor", "u_DecalDBufferNormal", "u_DecalDBufferRoughMetalWeight"
            };
            return resource.BindPoint < std::size(space4Names) && resource.Name == space4Names[resource.BindPoint];
        }
        if (resource.Space == 9) {
            return (resource.Type == RHIResourceType::StructuredBuffer && resource.BindPoint == 1u && resource.Name == "g_MaterialGraphParamHeap") ||
                   (resource.Type == RHIResourceType::StructuredBuffer && resource.BindPoint == 2u && resource.Name == "g_MaterialReliefRecords") ||
                   (resource.Type == RHIResourceType::Texture && resource.BindPoint == 512u && resource.Name == "g_BindlessTextures2DArray") ||
                   (resource.Type == RHIResourceType::Texture && resource.BindPoint == 2048u && resource.Name == "g_BindlessTextures2D") ||
                   (resource.Type == RHIResourceType::Sampler && resource.BindPoint == 2600u && resource.Name == "g_BindlessSamplers");
        }
        if (resource.Space != 2) return false;
        if (resource.Type == RHIResourceType::Texture) {
            if (resource.BindPoint == 14u && resource.Name == "u_VSMPhysicalShadowPages") {
                return true;
            }
            static constexpr std::string_view names[]{
                "u_IrradianceMap", "u_PrefilterMap", "u_BRDFLUT", "u_CascadeDepth", "u_LocalShadowDepth",
                "u_OpaqueSceneColor", "u_OpaqueSceneDepth"
            };
            return resource.BindPoint < std::size(names) && resource.Name == names[resource.BindPoint];
        }
        if (resource.Type == RHIResourceType::StructuredBuffer) {
            return (resource.BindPoint == 15u && resource.Name == "g_VSMPageTable") ||
                   (resource.BindPoint == 16u && resource.Name == "g_VSMViews");
        }
        return resource.Type == RHIResourceType::Sampler &&
               ((resource.BindPoint == 0 && resource.Name == "u_EnvironmentSampler") ||
                (resource.BindPoint == 1 && resource.Name == "u_ShadowSampler") ||
                (resource.BindPoint == 2 && resource.Name == "u_ScreenSampler"));
    }

    void StripMaterialSurfaceEngineBindings(RHI::RHIShaderReflection& reflection) {
        std::erase_if(reflection.Resources, IsMaterialSurfaceEngineResource);
        std::erase_if(reflection.ConstantBuffers, IsMaterialSurfaceEngineBuffer);
    }

    bool ValidateMaterialSurfaceEngineBuffers(const RHI::RHIShaderReflection& reflection, std::string& diagnostic) {
        for (const auto& buffer : reflection.ConstantBuffers) {
            if (!IsMaterialSurfaceEngineBuffer(buffer)) continue;
            // Logical shader bytes; native CBV allocations may include padding.
            const uint32_t expected = buffer.Name == "MultiLightBuffer" ? 2560u
                : buffer.Name == "MaterialBindlessIndices" ? 64u
                : buffer.Name == "BindlessGraphParamOffset" ? 16u
                : buffer.Name == "EngineRefraction" ? 16u
                : buffer.Name == "EngineDecalReceiver" ? 16u
                : buffer.Name == "SkinnedDrawConstants" ? 16u
                : buffer.Name == "VFXDrawConstantsBuffer" ? 256u
                : buffer.Name == "CascadeReceiver" ? 304u
                : buffer.Name == "ReflectionProbeBuffer" ? 512u
                : buffer.Name == "VolumetricFogConstants" ? 384u
                : buffer.Name == "DDGIConstants" ? 512u
                : buffer.Name == "EngineWind" ? static_cast<uint32_t>(sizeof(RenderWindEnvironment))
                : buffer.Name == "VSMReceiverConstants" ? 256u
                : 1680u;
            if (buffer.Size != expected) {
                diagnostic = "Reserved material surface buffer has incompatible layout: " + buffer.Name;
                return false;
            }
        }
        return true;
    }

    std::string AssembleMaterialSurfaceShader(std::string_view declarations, std::string_view surfaceFunction) {
        auto& lib = RHI::RHIShaderLibrary::Get();
        std::string result = lib.LoadShaderSource("PBRCommon.hlsli");
        if (result.empty()) {
            throw std::runtime_error("Missing PBRCommon.hlsli in RHIShaderLibrary");
        }
        std::string depthCommon = lib.LoadShaderSource("KiteDepthCommon.hlsli");
        if (depthCommon.empty()) {
            throw std::runtime_error("Missing KiteDepthCommon.hlsli in RHIShaderLibrary");
        }
        result += "\n" + depthCommon;
        result += "\n#line 1 \"mg_surface_template\"\n";
        std::string body = lib.LoadShaderSource("MaterialSurface.hlsl");
        if (body.empty()) {
            throw std::runtime_error("Missing MaterialSurface.hlsl in RHIShaderLibrary");
        }
        auto replace = [&](std::string_view marker, std::string_view value) {
            const auto position = body.find(marker);
            if (position == std::string::npos) throw std::logic_error("Missing material surface template marker");
            body.replace(position, marker.size(), value);
        };
        replace("// @KITE_GRAPH_FUNCTION@", surfaceFunction);
        replace("// @KITE_GRAPH_DECLARATIONS@", declarations);
        return result + body;
    }

    std::string AssembleVisMaterialGraphEvaluateShader(std::string_view declarations, std::string_view surfaceFunction) {
        auto& lib = RHI::RHIShaderLibrary::Get();
        std::string body = lib.LoadShaderSource("VisMaterialGraphEvaluate.hlsl");
        if (body.empty()) {
            throw std::runtime_error("Missing VisMaterialGraphEvaluate.hlsl in RHIShaderLibrary");
        }
        auto replace = [&](std::string_view marker, std::string_view value) {
            const auto position = body.find(marker);
            if (position == std::string::npos) throw std::logic_error("Missing VisMaterialGraphEvaluate template marker");
            body.replace(position, marker.size(), value);
        };
        replace("// @KITE_GRAPH_FUNCTION@", surfaceFunction);
        replace("// @KITE_GRAPH_DECLARATIONS@", declarations);
        return body;
    }

    namespace {
        std::string AssembleWPOSubgraphTemplate(const char* shaderName,
                                                std::string_view declarations,
                                                std::string_view wpoFunction) {
            auto& lib = RHI::RHIShaderLibrary::Get();
            std::string body = lib.LoadShaderSource(shaderName);
            if (body.empty()) {
                throw std::runtime_error(std::string("Missing ") + shaderName + " in RHIShaderLibrary");
            }
            auto replace = [&](std::string_view marker, std::string_view value) {
                const auto position = body.find(marker);
                if (position == std::string::npos) throw std::logic_error(std::string("Missing WPO template marker in ") + shaderName);
                body.replace(position, marker.size(), value);
            };
            replace("// @KITE_GRAPH_WPO_FUNCTION@", wpoFunction);
            replace("// @KITE_GRAPH_DECLARATIONS@", declarations);
            return body;
        }
    }

    std::string AssembleVisBufferWPORasterShader(std::string_view declarations, std::string_view wpoFunction) {
        return AssembleWPOSubgraphTemplate("VisBufferRasterWPO.hlsl", declarations, wpoFunction);
    }

    std::string AssembleVisBufferWPOMeshShader(std::string_view declarations, std::string_view wpoFunction) {
        return AssembleWPOSubgraphTemplate("VisBufferMeshShaderWPO.hlsl", declarations, wpoFunction);
    }

    std::string AssembleVisBufferStage1ExtractWPOShader(std::string_view declarations, std::string_view wpoFunction) {
        return AssembleWPOSubgraphTemplate("VisBufferStage1ExtractWPO.hlsl", declarations, wpoFunction);
    }

    std::string AssembleVisBufferCutoutGraphPS(std::string_view declarations, std::string_view surfaceFunction) {
        auto& lib = RHI::RHIShaderLibrary::Get();
        std::string body = lib.LoadShaderSource("VisBufferRasterCutoutGraph.hlsl");
        if (body.empty()) {
            throw std::runtime_error("Missing VisBufferRasterCutoutGraph.hlsl in RHIShaderLibrary");
        }
        auto replace = [&](std::string_view marker, std::string_view value) {
            const auto position = body.find(marker);
            if (position == std::string::npos) throw std::logic_error("Missing VisBufferRasterCutoutGraph template marker");
            body.replace(position, marker.size(), value);
        };
        replace("// @KITE_GRAPH_FUNCTION@", surfaceFunction);
        replace("// @KITE_GRAPH_DECLARATIONS@", declarations);
        return body;
    }

    std::string AssembleVSMClusterRasterWPOShader(std::string_view declarations, std::string_view wpoFunction) {
        return AssembleWPOSubgraphTemplate("VSMClusterRasterHW.hlsl", declarations, wpoFunction);
    }

    uint32_t ComputeAutoPipelineLayoutRootDwords(const RHI::RHIAutoPipelineLayout& layout) {
        uint32_t dwords = 0u;
        for (const auto& rc : layout.RootConstants) {
            dwords += (rc.size + 3u) / 4u;
        }
        dwords += static_cast<uint32_t>(layout.RootDescriptors.size()) * 2u;
        for (const auto& set : layout.DescriptorSets) {
            bool hasSampler = false;
            bool hasNonSampler = false;
            for (const auto& range : set.Ranges) {
                if (range.descriptorType == nri::DescriptorType::SAMPLER) {
                    hasSampler = true;
                } else {
                    hasNonSampler = true;
                }
            }
            // D3D12 cannot mix SAMPLER and CBV_SRV_UAV ranges inside a single descriptor table.
            dwords += (hasSampler ? 1u : 0u) + (hasNonSampler ? 1u : 0u);
        }
        return dwords;
    }
}
