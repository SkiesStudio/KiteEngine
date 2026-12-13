#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <algorithm>
#include <array>
#include <sstream>

namespace Kite {
    namespace {
        constexpr std::array<ShaderRegisterSpaceInfo, ShaderRegisterSpaceCount> kRegisterSpaceTable = {{
            { ShaderRegisterSpace::PerDrawAndView,         "space0", "Per-draw / per-view root constants, CBVs & static samplers", "ObjectConstants, SceneConstants, MaterialConstants, CascadeReceiver, BatchInstanceConstants, s0..s3" },
            { ShaderRegisterSpace::MaterialFixedSlots,     "space1", "Per-material fixed-slot textures/samplers",                  "ForwardPBR & fixed-slot MaterialGraph fallback textures (t0..t15, s0..s15)" },
            { ShaderRegisterSpace::SharedSceneOrPassLocal, "space2", "Scene shared snapshots & pass-local compute UAV/SRVs",       "IBL/shadow atlases, Velocity Curr/Prev decal hash ping-pong (t0..t1), or pass compute UAV/SRVs" },
            { ShaderRegisterSpace::ClusteredLights,        "space3", "Direct & M23 View-Local Clustered Light Grid",               "ClusteredLightConstants, ClusterOffsetsCounts, ClusterLightIndices, LightBuffer" },
            { ShaderRegisterSpace::SecondaryGIAndProbes,   "space4", "Secondary Raster GI, Probes, LTC, GTAO & Decal DBuffer",     "u_ForwardOcclusion, u_ReflectionProbeCube0..3, u_ReflectionProbeOct0..3, u_AreaLightLTC, u_DDGI*, u_DecalDBuffer*" },
            { ShaderRegisterSpace::VolumetricFroxelFog,    "space5", "Volumetric Froxel Fog",                                      "u_FroxelIntegrated, u_FroxelMedia" },
            { ShaderRegisterSpace::HardwareSkinning,       "space6", "M19 Hardware Skinning",                                      "g_SkinBonePalette (StructuredBuffer<float4>)" },
            { ShaderRegisterSpace::VFXVertexPulling,       "space7", "M20 VFX Vertex-Pulling",                                     "g_VFXParticles, g_VFXDrawIndices, g_VFXRibbonNodes, g_VFXEmitterHeaders, g_VFXCustomData" },
            { ShaderRegisterSpace::GeometryAndVisibility,  "space8", "M23 GPU Geometry & Visibility Domain",                       "GPUInstanceData, UnifiedGeometryArena, ClusterCut buffers, VisBuffer SRV, u_DecalCorrespondenceHash (t8)" },
            { ShaderRegisterSpace::BindlessMaterials,      "space9", "M23 Global Generation-Safe Bindless Material Domain",        "RHIBindlessRegistry nonuniform Texture2D/TextureCube, SamplerState, material parameter heap" }
        }};

        constexpr uint32_t SpaceBit(ShaderRegisterSpace space) {
            return 1u << static_cast<uint32_t>(space);
        }

        void AddRange(RHI::RHIAutoPipelineLayout::DescriptorSetStorage& set,
                      nri::DescriptorType type,
                      uint32_t baseRegister,
                      uint32_t count,
                      nri::StageBits stages) {
            nri::DescriptorRangeDesc range{};
            range.baseRegisterIndex = baseRegister;
            range.descriptorNum = count;
            range.descriptorType = type;
            range.shaderStages = stages;
            set.Ranges.push_back(range);
        }

        RHI::RHIAutoPipelineLayout::DescriptorSetStorage& AddSet(RHI::RHIAutoPipelineLayout& layout,
                                                                 ShaderRegisterSpace space) {
            layout.DescriptorSets.emplace_back();
            layout.DescriptorSets.back().RegisterSpace = static_cast<uint32_t>(space);
            return layout.DescriptorSets.back();
        }
    } // namespace

    const ShaderRegisterSpaceInfo& GetShaderRegisterSpaceInfo(ShaderRegisterSpace space) {
        const uint32_t idx = static_cast<uint32_t>(space);
        return idx < ShaderRegisterSpaceCount ? kRegisterSpaceTable[idx] : kRegisterSpaceTable[0];
    }

    uint32_t GetAllowedRegisterSpaceMask(M23PipelineFamily family) {
        switch (family) {
            case M23PipelineFamily::ForwardPlusOpaque:
            case M23PipelineFamily::ForwardPlusTransparent:
                return SpaceBit(ShaderRegisterSpace::PerDrawAndView) |
                       SpaceBit(ShaderRegisterSpace::MaterialFixedSlots) |
                       SpaceBit(ShaderRegisterSpace::SharedSceneOrPassLocal) |
                       SpaceBit(ShaderRegisterSpace::ClusteredLights) |
                       SpaceBit(ShaderRegisterSpace::SecondaryGIAndProbes) |
                       SpaceBit(ShaderRegisterSpace::VolumetricFroxelFog) |
                       SpaceBit(ShaderRegisterSpace::HardwareSkinning);
            case M23PipelineFamily::ComputeCulling:
                return SpaceBit(ShaderRegisterSpace::PerDrawAndView) |
                       SpaceBit(ShaderRegisterSpace::SharedSceneOrPassLocal) |
                       SpaceBit(ShaderRegisterSpace::GeometryAndVisibility);
            case M23PipelineFamily::VisibilityRasterIndexed:
            case M23PipelineFamily::VisibilityRasterMeshShader:
                return SpaceBit(ShaderRegisterSpace::PerDrawAndView) |
                       SpaceBit(ShaderRegisterSpace::GeometryAndVisibility) |
                       SpaceBit(ShaderRegisterSpace::BindlessMaterials);
            case M23PipelineFamily::VisibilityResolveCompute:
                return SpaceBit(ShaderRegisterSpace::PerDrawAndView) |
                       SpaceBit(ShaderRegisterSpace::SharedSceneOrPassLocal) |
                       SpaceBit(ShaderRegisterSpace::ClusteredLights) |
                       SpaceBit(ShaderRegisterSpace::SecondaryGIAndProbes) |
                       SpaceBit(ShaderRegisterSpace::VolumetricFroxelFog) |
                       SpaceBit(ShaderRegisterSpace::GeometryAndVisibility) |
                       SpaceBit(ShaderRegisterSpace::BindlessMaterials);
            case M23PipelineFamily::ClusterLightCullingCompute:
                return SpaceBit(ShaderRegisterSpace::PerDrawAndView) |
                       SpaceBit(ShaderRegisterSpace::SharedSceneOrPassLocal) |
                       SpaceBit(ShaderRegisterSpace::ClusteredLights);
            case M23PipelineFamily::DecalTileCullCompute:
                return SpaceBit(ShaderRegisterSpace::PerDrawAndView) |
                       SpaceBit(ShaderRegisterSpace::SharedSceneOrPassLocal) |
                       SpaceBit(ShaderRegisterSpace::GeometryAndVisibility);
            case M23PipelineFamily::DecalProjectCompute:
                return SpaceBit(ShaderRegisterSpace::PerDrawAndView) |
                       SpaceBit(ShaderRegisterSpace::SharedSceneOrPassLocal) |
                       SpaceBit(ShaderRegisterSpace::SecondaryGIAndProbes) |
                       SpaceBit(ShaderRegisterSpace::GeometryAndVisibility) |
                       SpaceBit(ShaderRegisterSpace::BindlessMaterials);
            case M23PipelineFamily::VSMMarkPagesCompute:
                return SpaceBit(ShaderRegisterSpace::PerDrawAndView) |
                       SpaceBit(ShaderRegisterSpace::SharedSceneOrPassLocal);
            case M23PipelineFamily::VSMClusterCullCompute:
            case M23PipelineFamily::VSMShadowRasterSW:
                return SpaceBit(ShaderRegisterSpace::PerDrawAndView) |
                       SpaceBit(ShaderRegisterSpace::SharedSceneOrPassLocal) |
                       SpaceBit(ShaderRegisterSpace::GeometryAndVisibility);
            case M23PipelineFamily::VSMShadowRasterHW:
                return SpaceBit(ShaderRegisterSpace::PerDrawAndView) |
                       SpaceBit(ShaderRegisterSpace::SharedSceneOrPassLocal) |
                       SpaceBit(ShaderRegisterSpace::GeometryAndVisibility) |
                       SpaceBit(ShaderRegisterSpace::BindlessMaterials);
            case M23PipelineFamily::ComputeSkeletalSkinning:
                return SpaceBit(ShaderRegisterSpace::PerDrawAndView) |
                       SpaceBit(ShaderRegisterSpace::SharedSceneOrPassLocal) |
                       SpaceBit(ShaderRegisterSpace::HardwareSkinning) |
                       SpaceBit(ShaderRegisterSpace::GeometryAndVisibility);
            default:
                return 0u;
        }
    }

    RootSignatureValidationResult ValidateM23PipelineRootSignature(const RHI::RHIAutoPipelineLayout& layout,
                                                                   M23PipelineFamily family) {
        RootSignatureValidationResult res{};
        res.RootDwords = ComputeAutoPipelineLayoutRootDwords(layout);
        res.DescriptorSetCount = static_cast<uint32_t>(layout.DescriptorSets.size());

        const uint32_t allowedMask = GetAllowedRegisterSpaceMask(family);
        for (const auto& set : layout.DescriptorSets) {
            if (set.RegisterSpace >= ShaderRegisterSpaceCount) {
                res.Diagnostic = "Descriptor set registerSpace " + std::to_string(set.RegisterSpace) +
                                 " exceeds M23 space0..space9 contract";
                return res;
            }
            const uint32_t bit = 1u << set.RegisterSpace;
            if ((res.UsedSpaceMask & bit) != 0u) {
                res.Diagnostic = "Duplicate descriptor set for registerSpace " + std::to_string(set.RegisterSpace);
                return res;
            }
            if ((allowedMask & bit) == 0u) {
                res.Diagnostic = "Forbidden registerSpace collision: pipeline family cannot bind space" +
                                 std::to_string(set.RegisterSpace);
                return res;
            }
            res.UsedSpaceMask |= bit;
        }

        if (res.RootDwords >= MaxD3D12RootSignatureDwords) {
            res.Diagnostic = "Root signature requires " + std::to_string(res.RootDwords) +
                             " DWORDs, which meets or exceeds the D3D12 64-DWORD ceiling";
            return res;
        }

        res.Valid = true;
        return res;
    }

    RHI::RHIAutoPipelineLayout BuildReferenceM23PipelineLayout(M23PipelineFamily family) {
        RHI::RHIAutoPipelineLayout layout;
        switch (family) {
            case M23PipelineFamily::ForwardPlusOpaque:
            case M23PipelineFamily::ForwardPlusTransparent: {
                layout.ShaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
                layout.RootConstants.push_back({ 0u, 128u, nri::StageBits::VERTEX_SHADER }); // ObjectConstants
                auto& s1 = AddSet(layout, ShaderRegisterSpace::MaterialFixedSlots);
                AddRange(s1, nri::DescriptorType::TEXTURE, 0, 8, nri::StageBits::FRAGMENT_SHADER);
                AddRange(s1, nri::DescriptorType::SAMPLER, 0, 8, nri::StageBits::FRAGMENT_SHADER);
                auto& s2 = AddSet(layout, ShaderRegisterSpace::SharedSceneOrPassLocal);
                AddRange(s2, nri::DescriptorType::CONSTANT_BUFFER, 13, 1, nri::StageBits::FRAGMENT_SHADER);
                AddRange(s2, nri::DescriptorType::TEXTURE, 0, 4, nri::StageBits::FRAGMENT_SHADER);
                AddRange(s2, nri::DescriptorType::TEXTURE, 14, 1, nri::StageBits::FRAGMENT_SHADER);
                AddRange(s2, nri::DescriptorType::STRUCTURED_BUFFER, 15, 2, nri::StageBits::FRAGMENT_SHADER);
                AddRange(s2, nri::DescriptorType::SAMPLER, 0, 2, nri::StageBits::FRAGMENT_SHADER);
                auto& s3 = AddSet(layout, ShaderRegisterSpace::ClusteredLights);
                AddRange(s3, nri::DescriptorType::CONSTANT_BUFFER, 0, 1, nri::StageBits::FRAGMENT_SHADER);
                AddRange(s3, nri::DescriptorType::STRUCTURED_BUFFER, 1, 4, nri::StageBits::FRAGMENT_SHADER);
                auto& s4 = AddSet(layout, ShaderRegisterSpace::SecondaryGIAndProbes);
                AddRange(s4, nri::DescriptorType::TEXTURE, 0, 17, nri::StageBits::FRAGMENT_SHADER);
                auto& s5 = AddSet(layout, ShaderRegisterSpace::VolumetricFroxelFog);
                AddRange(s5, nri::DescriptorType::TEXTURE, 0, 2, nri::StageBits::FRAGMENT_SHADER);
                auto& s6 = AddSet(layout, ShaderRegisterSpace::HardwareSkinning);
                AddRange(s6, nri::DescriptorType::STRUCTURED_BUFFER, 0, 1, nri::StageBits::VERTEX_SHADER);
                break;
            }
            case M23PipelineFamily::ComputeCulling: {
                layout.ShaderStages = nri::StageBits::COMPUTE_SHADER;
                layout.RootConstants.push_back({ 0u, 64u, nri::StageBits::COMPUTE_SHADER });
                auto& s2 = AddSet(layout, ShaderRegisterSpace::SharedSceneOrPassLocal);
                AddRange(s2, nri::DescriptorType::TEXTURE, 0, 1, nri::StageBits::COMPUTE_SHADER);
                AddRange(s2, nri::DescriptorType::STORAGE_BUFFER, 0, 2, nri::StageBits::COMPUTE_SHADER);
                auto& s8 = AddSet(layout, ShaderRegisterSpace::GeometryAndVisibility);
                AddRange(s8, nri::DescriptorType::BUFFER, 0, 2, nri::StageBits::COMPUTE_SHADER);
                break;
            }
            case M23PipelineFamily::VisibilityRasterIndexed:
            case M23PipelineFamily::VisibilityRasterMeshShader: {
                layout.ShaderStages = (family == M23PipelineFamily::VisibilityRasterMeshShader)
                    ? (nri::StageBits::TASK_SHADER | nri::StageBits::MESH_SHADER | nri::StageBits::FRAGMENT_SHADER)
                    : (nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER);
                layout.RootConstants.push_back({ 0u, 16u, layout.ShaderStages }); // Draw/Batch index root constant
                auto& s0 = AddSet(layout, ShaderRegisterSpace::PerDrawAndView);
                AddRange(s0, nri::DescriptorType::CONSTANT_BUFFER, 1, 1, layout.ShaderStages);
                auto& s8 = AddSet(layout, ShaderRegisterSpace::GeometryAndVisibility);
                AddRange(s8, nri::DescriptorType::STRUCTURED_BUFFER, 0, 2, layout.ShaderStages);
                break;
            }
            case M23PipelineFamily::VisibilityResolveCompute: {
                layout.ShaderStages = nri::StageBits::COMPUTE_SHADER;
                layout.RootDescriptors.push_back({ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER });
                auto& s2 = AddSet(layout, ShaderRegisterSpace::SharedSceneOrPassLocal);
                AddRange(s2, nri::DescriptorType::CONSTANT_BUFFER, 13, 1, nri::StageBits::COMPUTE_SHADER);
                AddRange(s2, nri::DescriptorType::STORAGE_TEXTURE, 0, 5, nri::StageBits::COMPUTE_SHADER);
                AddRange(s2, nri::DescriptorType::TEXTURE, 5, 5, nri::StageBits::COMPUTE_SHADER);
                AddRange(s2, nri::DescriptorType::TEXTURE, 14, 1, nri::StageBits::COMPUTE_SHADER);
                AddRange(s2, nri::DescriptorType::STRUCTURED_BUFFER, 15, 2, nri::StageBits::COMPUTE_SHADER);
                auto& s3 = AddSet(layout, ShaderRegisterSpace::ClusteredLights);
                AddRange(s3, nri::DescriptorType::STRUCTURED_BUFFER, 1, 4, nri::StageBits::COMPUTE_SHADER);
                auto& s4 = AddSet(layout, ShaderRegisterSpace::SecondaryGIAndProbes);
                AddRange(s4, nri::DescriptorType::TEXTURE, 0, 17, nri::StageBits::COMPUTE_SHADER);
                auto& s5 = AddSet(layout, ShaderRegisterSpace::VolumetricFroxelFog);
                AddRange(s5, nri::DescriptorType::TEXTURE, 0, 2, nri::StageBits::COMPUTE_SHADER);
                auto& s8 = AddSet(layout, ShaderRegisterSpace::GeometryAndVisibility);
                AddRange(s8, nri::DescriptorType::TEXTURE, 0, 3, nri::StageBits::COMPUTE_SHADER);
                AddRange(s8, nri::DescriptorType::STRUCTURED_BUFFER, 3, 5, nri::StageBits::COMPUTE_SHADER);
                AddRange(s8, nri::DescriptorType::TEXTURE, 8, 1, nri::StageBits::COMPUTE_SHADER);
                auto& s9 = AddSet(layout, ShaderRegisterSpace::BindlessMaterials);
                AddRange(s9, nri::DescriptorType::STRUCTURED_BUFFER, 0, 2, nri::StageBits::COMPUTE_SHADER);
                AddRange(s9, nri::DescriptorType::TEXTURE, 16, 64, nri::StageBits::COMPUTE_SHADER);
                AddRange(s9, nri::DescriptorType::TEXTURE, 2048, 2048, nri::StageBits::COMPUTE_SHADER);
                AddRange(s9, nri::DescriptorType::SAMPLER, 2600, 16, nri::StageBits::COMPUTE_SHADER);
                break;
            }
            case M23PipelineFamily::ClusterLightCullingCompute: {
                layout.ShaderStages = nri::StageBits::COMPUTE_SHADER;
                layout.RootConstants.push_back({ 0u, 32u, nri::StageBits::COMPUTE_SHADER });
                auto& s3 = AddSet(layout, ShaderRegisterSpace::ClusteredLights);
                AddRange(s3, nri::DescriptorType::CONSTANT_BUFFER, 0, 1, nri::StageBits::COMPUTE_SHADER);
                AddRange(s3, nri::DescriptorType::STRUCTURED_BUFFER, 0, 1, nri::StageBits::COMPUTE_SHADER);
                AddRange(s3, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, 0, 3, nri::StageBits::COMPUTE_SHADER);
                break;
            }
            case M23PipelineFamily::DecalTileCullCompute: {
                layout.ShaderStages = nri::StageBits::COMPUTE_SHADER;
                layout.RootDescriptors.push_back({ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER });
                auto& s2 = AddSet(layout, ShaderRegisterSpace::SharedSceneOrPassLocal);
                AddRange(s2, nri::DescriptorType::TEXTURE, 3, 1, nri::StageBits::COMPUTE_SHADER);
                AddRange(s2, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, 0, 3, nri::StageBits::COMPUTE_SHADER);
                auto& s8 = AddSet(layout, ShaderRegisterSpace::GeometryAndVisibility);
                AddRange(s8, nri::DescriptorType::STRUCTURED_BUFFER, 0, 1, nri::StageBits::COMPUTE_SHADER);
                break;
            }
            case M23PipelineFamily::DecalProjectCompute: {
                layout.ShaderStages = nri::StageBits::COMPUTE_SHADER;
                layout.RootDescriptors.push_back({ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER });
                auto& s2 = AddSet(layout, ShaderRegisterSpace::SharedSceneOrPassLocal);
                AddRange(s2, nri::DescriptorType::STORAGE_TEXTURE, 0, 4, nri::StageBits::COMPUTE_SHADER);
                AddRange(s2, nri::DescriptorType::TEXTURE, 4, 4, nri::StageBits::COMPUTE_SHADER);
                auto& s8 = AddSet(layout, ShaderRegisterSpace::GeometryAndVisibility);
                AddRange(s8, nri::DescriptorType::STRUCTURED_BUFFER, 0, 4, nri::StageBits::COMPUTE_SHADER);
                auto& s9 = AddSet(layout, ShaderRegisterSpace::BindlessMaterials);
                AddRange(s9, nri::DescriptorType::TEXTURE, 2048, 2048, nri::StageBits::COMPUTE_SHADER);
                AddRange(s9, nri::DescriptorType::TEXTURE, 16, 64, nri::StageBits::COMPUTE_SHADER);
                AddRange(s9, nri::DescriptorType::STRUCTURED_BUFFER, 0, 2, nri::StageBits::COMPUTE_SHADER);
                AddRange(s9, nri::DescriptorType::SAMPLER, 2600, 16, nri::StageBits::COMPUTE_SHADER);
                break;
            }
            case M23PipelineFamily::VSMMarkPagesCompute: {
                layout.ShaderStages = nri::StageBits::COMPUTE_SHADER;
                layout.RootDescriptors.push_back({ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER });
                auto& s2 = AddSet(layout, ShaderRegisterSpace::SharedSceneOrPassLocal);
                AddRange(s2, nri::DescriptorType::TEXTURE, 0, 1, nri::StageBits::COMPUTE_SHADER);
                AddRange(s2, nri::DescriptorType::STRUCTURED_BUFFER, 1, 1, nri::StageBits::COMPUTE_SHADER);
                AddRange(s2, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, 2, 2, nri::StageBits::COMPUTE_SHADER);
                break;
            }
            case M23PipelineFamily::VSMClusterCullCompute: {
                layout.ShaderStages = nri::StageBits::COMPUTE_SHADER;
                layout.RootDescriptors.push_back({ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER });
                auto& s2 = AddSet(layout, ShaderRegisterSpace::SharedSceneOrPassLocal);
                AddRange(s2, nri::DescriptorType::TEXTURE, 0, 2, nri::StageBits::COMPUTE_SHADER);
                AddRange(s2, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, 2, 4, nri::StageBits::COMPUTE_SHADER);
                auto& s8 = AddSet(layout, ShaderRegisterSpace::GeometryAndVisibility);
                AddRange(s8, nri::DescriptorType::STRUCTURED_BUFFER, 0, 5, nri::StageBits::COMPUTE_SHADER);
                break;
            }
            case M23PipelineFamily::VSMShadowRasterSW: {
                layout.ShaderStages = nri::StageBits::COMPUTE_SHADER;
                layout.RootDescriptors.push_back({ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER });
                auto& s2 = AddSet(layout, ShaderRegisterSpace::SharedSceneOrPassLocal);
                AddRange(s2, nri::DescriptorType::STORAGE_TEXTURE, 0, 1, nri::StageBits::COMPUTE_SHADER);
                AddRange(s2, nri::DescriptorType::STRUCTURED_BUFFER, 1, 3, nri::StageBits::COMPUTE_SHADER);
                auto& s8 = AddSet(layout, ShaderRegisterSpace::GeometryAndVisibility);
                AddRange(s8, nri::DescriptorType::STRUCTURED_BUFFER, 0, 4, nri::StageBits::COMPUTE_SHADER);
                break;
            }
            case M23PipelineFamily::VSMShadowRasterHW: {
                layout.ShaderStages = nri::StageBits::MESH_SHADER | nri::StageBits::FRAGMENT_SHADER;
                layout.RootDescriptors.push_back({ 0u, nri::DescriptorType::CONSTANT_BUFFER, layout.ShaderStages });
                layout.RootDescriptors.push_back({ 12u, nri::DescriptorType::CONSTANT_BUFFER, layout.ShaderStages });
                auto& s2 = AddSet(layout, ShaderRegisterSpace::SharedSceneOrPassLocal);
                AddRange(s2, nri::DescriptorType::STORAGE_TEXTURE, 0, 1, nri::StageBits::FRAGMENT_SHADER);
                AddRange(s2, nri::DescriptorType::STRUCTURED_BUFFER, 1, 3, layout.ShaderStages);
                auto& s8 = AddSet(layout, ShaderRegisterSpace::GeometryAndVisibility);
                AddRange(s8, nri::DescriptorType::STRUCTURED_BUFFER, 0, 4, layout.ShaderStages);
                auto& s9 = AddSet(layout, ShaderRegisterSpace::BindlessMaterials);
                AddRange(s9, nri::DescriptorType::STRUCTURED_BUFFER, 0, 2, layout.ShaderStages);
                AddRange(s9, nri::DescriptorType::TEXTURE, 2048, 2048, layout.ShaderStages);
                AddRange(s9, nri::DescriptorType::SAMPLER, 2600, 16, layout.ShaderStages);
                break;
            }
            case M23PipelineFamily::ComputeSkeletalSkinning: {
                layout.ShaderStages = nri::StageBits::COMPUTE_SHADER;
                layout.RootConstants.push_back({ 0u, 32u, nri::StageBits::COMPUTE_SHADER });
                auto& s2 = AddSet(layout, ShaderRegisterSpace::SharedSceneOrPassLocal);
                AddRange(s2, nri::DescriptorType::STRUCTURED_BUFFER, 0, 2, nri::StageBits::COMPUTE_SHADER);
                AddRange(s2, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, 2, 2, nri::StageBits::COMPUTE_SHADER);
                auto& s6 = AddSet(layout, ShaderRegisterSpace::HardwareSkinning);
                AddRange(s6, nri::DescriptorType::STRUCTURED_BUFFER, 0, 1, nri::StageBits::COMPUTE_SHADER);
                auto& s8 = AddSet(layout, ShaderRegisterSpace::GeometryAndVisibility);
                AddRange(s8, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, 0, 2, nri::StageBits::COMPUTE_SHADER);
                break;
            }
        }
        return layout;
    }

    const char* GeometryRouteName(EffectiveGeometryRoute route) {
        switch (route) {
            case EffectiveGeometryRoute::CPUForward:                  return "CPUForward";
            case EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD: return "GPUCulledIndexedIndirectLOD";
            case EffectiveGeometryRoute::VisibilityIndexedIndirect:   return "VisibilityIndexedIndirect";
            case EffectiveGeometryRoute::VisibilityTaskMesh:          return "VisibilityTaskMesh";
            default:                                                  return "Unknown";
        }
    }

    const char* IndirectCountModeName(EffectiveIndirectCountMode mode) {
        switch (mode) {
            case EffectiveIndirectCountMode::None:                return "None";
            case EffectiveIndirectCountMode::FixedCount:          return "FixedCount";
            case EffectiveIndirectCountMode::HardwareCountBuffer: return "HardwareCountBuffer";
            default:                                              return "Unknown";
        }
    }

    const char* ClusterLightingRouteName(EffectiveClusterLightingRoute route) {
        switch (route) {
            case EffectiveClusterLightingRoute::LegacyFixedArray:     return "LegacyFixedArray";
            case EffectiveClusterLightingRoute::ClusteredForwardPlus: return "ClusteredForwardPlus";
            default:                                                  return "Unknown";
        }
    }

    const char* MaterialBindingRouteName(EffectiveMaterialBindingRoute route) {
        switch (route) {
            case EffectiveMaterialBindingRoute::FixedSlotSpace1: return "FixedSlotSpace1";
            case EffectiveMaterialBindingRoute::BindlessSpace9:  return "BindlessSpace9";
            default:                                             return "Unknown";
        }
    }

    const char* EffectiveSkinningRouteName(EffectiveSkinningRoute route) {
        switch (route) {
            case EffectiveSkinningRoute::VertexShaderSpace6ForwardSharedDepth: return "VertexShaderSpace6ForwardSharedDepth";
            case EffectiveSkinningRoute::ComputeDeformedArenaVisBuffer:        return "ComputeDeformedArenaVisBuffer";
            default:                                                           return "Unknown";
        }
    }

    const char* RayTracingModeName(RayTracingIntegrationMode mode) {
        switch (mode) {
            case RayTracingIntegrationMode::OffRasterFallback:    return "OffRasterFallback";
            case RayTracingIntegrationMode::DeferredPendingM16RT: return "DeferredPendingM16RT";
            case RayTracingIntegrationMode::ActiveM16RT:          return "ActiveM16RT";
            default:                                              return "Unknown";
        }
    }

    const char* ProbeStorageModeName(EffectiveProbeStorageMode mode) {
        switch (mode) {
            case EffectiveProbeStorageMode::Cubemap:    return "Cubemap";
            case EffectiveProbeStorageMode::Octahedral: return "Octahedral";
            default:                                    return "Unknown";
        }
    }

    const char* DecalRouteName(EffectiveDecalRoute route) {
        switch (route) {
            case EffectiveDecalRoute::BypassedIdle:        return "BypassedIdle";
            case EffectiveDecalRoute::NativeDBuffer:       return "NativeDBuffer";
            case EffectiveDecalRoute::FallbackBaseSurface: return "FallbackBaseSurface";
            default:                                       return "Unknown";
        }
    }

    const char* ShadowRouteName(EffectiveShadowRoute route) {
        switch (route) {
            case EffectiveShadowRoute::M23CascadedAndLocal: return "M23CascadedAndLocal";
            case EffectiveShadowRoute::VirtualShadowMaps:   return "VirtualShadowMaps";
            default:                                        return "Unknown";
        }
    }

    std::string EffectiveViewRouteDecision::ToSummaryString() const {
        std::ostringstream ss;
        ss << "geometry=" << GeometryRouteName(GeometryRoute)
           << ", indirectCount=" << IndirectCountModeName(IndirectCountMode)
           << ", lighting=" << ClusterLightingRouteName(LightingRoute)
           << ", materials=" << MaterialBindingRouteName(MaterialRoute)
           << ", skinning=" << EffectiveSkinningRouteName(SkinningRoute)
           << ", rt=" << RayTracingModeName(RayTracingMode)
           << ", probes=" << ProbeStorageModeName(ProbeStorageMode)
           << ", decals=" << DecalRouteName(DecalRoute)
           << ", shadows=" << ShadowRouteName(ShadowRoute);
        return ss.str();
    }

    EffectiveViewRouteDecision ResolveEffectiveViewRoute(const RenderBackendPolicy& backendPolicy,
                                                         const SceneRenderSettings& authoredSettings,
                                                         const ViewRoutePolicyInput& input) {
        EffectiveViewRouteDecision out;
        const bool isNative = backendPolicy.GetPassCapabilities().NativeRHI;
        const bool supportsIndirect = backendPolicy.Supports(BackendFeature::IndexedIndirect);
        const bool supportsCount = backendPolicy.Supports(BackendFeature::DrawIndirectCount);
        const bool supportsVis = backendPolicy.Supports(BackendFeature::VisibilityBuffer);
        const bool supportsBindless = backendPolicy.Supports(BackendFeature::BindlessMaterials);
        const bool supportsMesh = backendPolicy.Supports(BackendFeature::MeshShaders);
        const bool supportsCluster = backendPolicy.Supports(BackendFeature::ClusteredForwardPlus);
        const bool supportsRT = backendPolicy.Supports(BackendFeature::RayTracing);

        const uint8_t samples = std::max<uint8_t>(1u, input.EffectiveMSAASamples);
        const bool viewEligibleForVis = !input.IsSubCapture && input.HasDepth && samples == 1u &&
            (input.ViewKind == RenderViewKind::Main || input.ViewKind == RenderViewKind::SecondaryCamera ||
             input.ViewKind == RenderViewKind::CameraPiP || input.ViewKind == RenderViewKind::AssetPreview);

        // 1. Geometry route
        if (!isNative || authoredSettings.GeometryRouteMode == GeometryVisibilityMode::CPUForward || !supportsIndirect) {
            out.GeometryRoute = EffectiveGeometryRoute::CPUForward;
            out.GeometryReason = !isNative ? "compatibility_or_none_backend"
                : (authoredSettings.GeometryRouteMode == GeometryVisibilityMode::CPUForward
                    ? "authored_cpu_forward"
                    : "indexed_indirect_unsupported");
            if (isNative && authoredSettings.GeometryRouteMode != GeometryVisibilityMode::Auto &&
                authoredSettings.GeometryRouteMode != GeometryVisibilityMode::CPUForward && !supportsIndirect) {
                out.Diagnostics.push_back("Requested GPU geometry route downgraded to CPUForward: indexed indirect unavailable");
            }
        } else if (authoredSettings.GeometryRouteMode == GeometryVisibilityMode::GPUIndirectLOD ||
                   !viewEligibleForVis || !supportsVis || !input.HasAdmittedMeshletProducts) {
            out.GeometryRoute = EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD;
            if (authoredSettings.GeometryRouteMode == GeometryVisibilityMode::GPUIndirectLOD) {
                out.GeometryReason = "authored_gpu_indirect_lod";
            } else if (!input.HasAdmittedMeshletProducts) {
                out.GeometryReason = "meshlet_products_absent_using_indirect_lod";
            } else if (samples > 1u) {
                out.GeometryReason = "msaa_multisample_requires_forward_indirect";
            } else if (input.IsSubCapture || !input.HasDepth) {
                out.GeometryReason = "subcapture_or_no_depth_uses_forward_indirect";
            } else if (!supportsVis) {
                out.GeometryReason = "visibility_buffer_unsupported";
            } else {
                out.GeometryReason = "view_kind_uses_forward_indirect";
            }
            if (authoredSettings.GeometryRouteMode == GeometryVisibilityMode::VisibilityIndexed ||
                authoredSettings.GeometryRouteMode == GeometryVisibilityMode::VisibilityMeshShader) {
                out.Diagnostics.push_back("Requested Visibility route downgraded to GPUCulledIndexedIndirectLOD: " + out.GeometryReason);
            }
        } else if (supportsMesh && (authoredSettings.GeometryRouteMode == GeometryVisibilityMode::Auto ||
                                    authoredSettings.GeometryRouteMode == GeometryVisibilityMode::VisibilityMeshShader)) {
            out.GeometryRoute = EffectiveGeometryRoute::VisibilityTaskMesh;
            out.GeometryReason = "task_mesh_cluster_visibility";
        } else {
            out.GeometryRoute = EffectiveGeometryRoute::VisibilityIndexedIndirect;
            out.GeometryReason = (authoredSettings.GeometryRouteMode == GeometryVisibilityMode::VisibilityMeshShader && !supportsMesh)
                ? "mesh_shaders_unavailable_using_indexed_visibility"
                : "indexed_indirect_cluster_visibility";
            if (authoredSettings.GeometryRouteMode == GeometryVisibilityMode::VisibilityMeshShader && !supportsMesh) {
                out.Diagnostics.push_back("Requested VisibilityMeshShader downgraded to VisibilityIndexedIndirect");
            }
        }

        out.VisibilityBufferActive =
            (out.GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect ||
             out.GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh);

        // 2. Indirect count mode
        if (out.GeometryRoute == EffectiveGeometryRoute::CPUForward) {
            out.IndirectCountMode = EffectiveIndirectCountMode::None;
            out.IndirectCountReason = "cpu_forward_direct_draws";
        } else if (supportsCount) {
            out.IndirectCountMode = EffectiveIndirectCountMode::HardwareCountBuffer;
            out.IndirectCountReason = "hardware_draw_indirect_count";
        } else {
            out.IndirectCountMode = EffectiveIndirectCountMode::FixedCount;
            out.IndirectCountReason = "bounded_fixed_count_fallback";
        }

        // 3. Clustered lighting
        const bool wantsClustered = authoredSettings.EnableClusteredLighting || input.RequestClusteredLighting;
        if (wantsClustered && supportsCluster) {
            out.LightingRoute = EffectiveClusterLightingRoute::ClusteredForwardPlus;
            out.LightingReason = "space3_clustered_forward_plus";
        } else {
            out.LightingRoute = EffectiveClusterLightingRoute::LegacyFixedArray;
            out.LightingReason = !wantsClustered ? "clustered_not_requested_legacy_lights" : "clustered_compute_unavailable";
            if (wantsClustered && !supportsCluster) {
                out.Diagnostics.push_back("Requested ClusteredForwardPlus downgraded to LegacyFixedArray");
            }
        }

        // 4. Material binding route
        const bool wantsBindless = out.VisibilityBufferActive || authoredSettings.EnableBindlessMaterials || input.RequestBindlessMaterials;
        if (wantsBindless && supportsBindless) {
            out.MaterialRoute = EffectiveMaterialBindingRoute::BindlessSpace9;
            out.MaterialReason = "tier2_bindless_space9_tables";
        } else {
            out.MaterialRoute = EffectiveMaterialBindingRoute::FixedSlotSpace1;
            out.MaterialReason = !wantsBindless ? "fixed_slot_space1_default" : "tier2_bindless_unavailable";
            if ((authoredSettings.EnableBindlessMaterials || input.RequestBindlessMaterials) && !supportsBindless) {
                out.Diagnostics.push_back("Requested BindlessSpace9 downgraded to FixedSlotSpace1");
            }
        }

        // 5. Skeletal routing policy
        const bool supportsSkeletalNanite = backendPolicy.Supports(BackendFeature::ComputeSkeletalNanite);
        if (supportsSkeletalNanite && input.HasDeformedVertexArena && out.VisibilityBufferActive) {
            out.SkinningRoute = EffectiveSkinningRoute::ComputeDeformedArenaVisBuffer;
            out.SkinningReason = "compute_deformed_arena_visbuffer";
        } else {
            out.SkinningRoute = EffectiveSkinningRoute::VertexShaderSpace6ForwardSharedDepth;
            out.SkinningReason = (!supportsSkeletalNanite && input.HasNaniteDeformationOptInSkins)
                ? "compute_skeletal_nanite_unsupported_space6_fallback"
                : "space6_vs_skinning_shared_depth";
        }
        out.SharedDepthForwardArbitrationRequired = out.VisibilityBufferActive && input.HasSkeletalMeshes;
        out.ReceiverSurfacePrepRequired = out.VisibilityBufferActive;

        // 6. Ray tracing integration gate
        const bool wantsRT = authoredSettings.EnableRayTracing || input.RequestRayTracing;
        if (authoredSettings.ForceRayTracingRasterFallback) {
            out.RayTracingMode = RayTracingIntegrationMode::OffRasterFallback;
            out.RayTracingReason = "rt_forced_raster_fallback";
            if (wantsRT) {
                out.Diagnostics.push_back("RayTracing forced to raster fallback via ForceRayTracingRasterFallback");
            }
        } else if (wantsRT && supportsRT) {
            out.RayTracingMode = RayTracingIntegrationMode::ActiveM16RT;
            out.RayTracingReason = "m47_rayquery_active";
        } else if (wantsRT) {
            out.RayTracingMode = RayTracingIntegrationMode::DeferredPendingM16RT;
            out.RayTracingReason = "rt_deferred_pending_m16_using_raster_fallback";
            out.Diagnostics.push_back("RayTracing requested but deferred pending M16 RT; raster fallback active");
        } else {
            out.RayTracingMode = RayTracingIntegrationMode::OffRasterFallback;
            out.RayTracingReason = "rt_off_raster_fallback";
        }

        // 7. Reflection probe storage mode
        const bool supportsOctahedral = backendPolicy.Supports(BackendFeature::OctahedralProbes);
        if (authoredSettings.ProbeStorageMode == ReflectionProbeStorageMode::Octahedral) {
            if (supportsOctahedral) {
                out.ProbeStorageMode = EffectiveProbeStorageMode::Octahedral;
                out.ProbeStorageReason = "authored_octahedral_probe_storage";
            } else {
                out.ProbeStorageMode = EffectiveProbeStorageMode::Cubemap;
                out.ProbeStorageReason = "octahedral_unavailable_using_cubemap";
                out.Diagnostics.push_back("Requested Octahedral probes downgraded to Cubemap: compute or storage unavailable");
            }
        } else if (authoredSettings.ProbeStorageMode == ReflectionProbeStorageMode::Cubemap) {
            out.ProbeStorageMode = EffectiveProbeStorageMode::Cubemap;
            out.ProbeStorageReason = "authored_cubemap_probe_storage";
        } else {
            out.ProbeStorageMode = EffectiveProbeStorageMode::Cubemap;
            out.ProbeStorageReason = supportsOctahedral
                ? "auto_probe_storage_baseline_cubemap"
                : "auto_probe_storage_cubemap_fallback";
        }

        // 8. Projected decals route (Tier >= 1 bindless required for DBuffer projection)
        const bool supportsDecals = backendPolicy.Supports(BackendFeature::ProjectedDecals);
        if (!authoredSettings.EnableDecals) {
            out.DecalRoute = EffectiveDecalRoute::BypassedIdle;
            out.DecalRouteReason = "decals_disabled_by_setting";
        } else if (input.ActiveDecalCount == 0u) {
            out.DecalRoute = EffectiveDecalRoute::BypassedIdle;
            out.DecalRouteReason = "zero_active_decals_bypassed";
        } else if (!isNative || !supportsDecals) {
            out.DecalRoute = EffectiveDecalRoute::FallbackBaseSurface;
            out.DecalRouteReason = "decal_backend_unavailable_base_surface";
            out.Diagnostics.push_back("Projected decals fell back to base surface: compute/storage backend unavailable");
        } else if (!supportsBindless || input.BindlessTier == 0u) {
            out.DecalRoute = EffectiveDecalRoute::FallbackBaseSurface;
            out.DecalRouteReason = "decal_requires_bindless_space9_tier1";
            out.Diagnostics.push_back("Projected decals fell back to base surface: BindlessTier == 0");
        } else if (samples > 1u || !input.HasDepth) {
            out.DecalRoute = EffectiveDecalRoute::FallbackBaseSurface;
            out.DecalRouteReason = !input.HasDepth
                ? "decal_dbuffer_requires_depth"
                : "decal_dbuffer_requires_single_sample";
            out.Diagnostics.push_back("Projected decals fell back to base surface: " + out.DecalRouteReason);
        } else {
            out.DecalRoute = EffectiveDecalRoute::NativeDBuffer;
            out.DecalRouteReason = "native_compute_tiled_dbuffer_space4";
        }

        // 9. Virtual Shadow Maps route & multi-view isolation
        const bool supportsVSM = backendPolicy.Supports(BackendFeature::VirtualShadowMaps);
        const bool viewEligibleForVSM = (input.ViewKind == RenderViewKind::Main) ||
                                        ((input.ViewKind == RenderViewKind::SecondaryCamera || input.ViewKind == RenderViewKind::AssetPreview) &&
                                         input.HasIsolatedVSMState);
        if (!authoredSettings.EnableShadows) {
            out.ShadowRoute = EffectiveShadowRoute::M23CascadedAndLocal;
            out.ShadowRouteReason = "shadows_disabled_m23_default";
        } else if (!authoredSettings.EnableVirtualShadowMaps || authoredSettings.ForceM23Shadows) {
            out.ShadowRoute = EffectiveShadowRoute::M23CascadedAndLocal;
            out.ShadowRouteReason = authoredSettings.ForceM23Shadows
                ? "forced_m23_cascaded_and_local"
                : "vsm_not_requested_m23_shadows";
        } else if (!isNative || !supportsVSM) {
            out.ShadowRoute = EffectiveShadowRoute::M23CascadedAndLocal;
            out.ShadowRouteReason = "vsm_backend_r32_atomics_unavailable";
            out.Diagnostics.push_back("Requested VirtualShadowMaps downgraded to M23CascadedAndLocal: R32_UINT storage atomics unavailable");
        } else if (input.IsSubCapture || !input.HasDepth || samples > 1u || !viewEligibleForVSM) {
            out.ShadowRoute = EffectiveShadowRoute::M23CascadedAndLocal;
            out.ShadowRouteReason = input.IsSubCapture
                ? "subcapture_uses_isolated_m23_shadows"
                : (samples > 1u ? "msaa_uses_m23_shadows"
                                : (!input.HasDepth ? "no_depth_uses_m23_shadows"
                                                   : "secondary_view_without_isolated_vsm_uses_m23"));
        } else {
            out.ShadowRoute = EffectiveShadowRoute::VirtualShadowMaps;
            out.ShadowRouteReason = "cluster_dag_virtual_shadow_maps";
        }
        out.ForwardDepthPrepassRequired =
            (out.ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps &&
             out.DecalRoute != EffectiveDecalRoute::NativeDBuffer);

        return out;
    }

    DecalRayTracingHitPolicy ResolveDecalRayTracingHitPolicy(const EffectiveViewRouteDecision& route,
                                                             DecalRayTracingRayKind rayKind) {
        DecalRayTracingHitPolicy policy{};
        policy.RayTracingActive = (route.RayTracingMode == RayTracingIntegrationMode::ActiveM16RT);
        policy.EvaluateHitGeometryOwnMaterial = true;

        if (rayKind == DecalRayTracingRayKind::SecondaryReflectionOrGI) {
            policy.UseCameraDBufferOnReceiver = false;
            policy.PolicyReason = policy.RayTracingActive
                ? "m16_rt_secondary_hit_uses_hit_material_directly"
                : "rt_off_secondary_bounce_uses_hit_material_directly";
            return policy;
        }

        if (route.DecalRoute == EffectiveDecalRoute::NativeDBuffer) {
            policy.UseCameraDBufferOnReceiver = true;
            policy.PolicyReason = policy.RayTracingActive
                ? "m16_rt_camera_receiver_uses_decal_dbuffer"
                : "rt_off_camera_receiver_uses_decal_dbuffer";
        } else {
            policy.UseCameraDBufferOnReceiver = false;
            policy.PolicyReason = "camera_receiver_base_surface_decal_inactive";
        }
        return policy;
    }

    EffectiveRouteReport BuildEffectiveRouteReport(const EffectiveViewRouteDecision& route,
                                                 std::string probeStorageSummary) {
        EffectiveRouteReport report{};
        report.EffectiveGeometryRoute = GeometryRouteName(route.GeometryRoute);
        report.EffectiveIndirectCountMode = IndirectCountModeName(route.IndirectCountMode);
        report.EffectiveLightingRoute = ClusterLightingRouteName(route.LightingRoute);
        report.EffectiveMaterialRoute = MaterialBindingRouteName(route.MaterialRoute);
        report.EffectiveSkinningRoute = EffectiveSkinningRouteName(route.SkinningRoute);
        report.EffectiveRayTracingMode = RayTracingModeName(route.RayTracingMode);
        report.EffectiveProbeStorageMode = ProbeStorageModeName(route.ProbeStorageMode);
        report.EffectiveDecalRoute = DecalRouteName(route.DecalRoute);
        report.EffectiveShadowRoute = ShadowRouteName(route.ShadowRoute);
        report.ProbeStorageSummary = probeStorageSummary.empty()
            ? std::string(ProbeStorageModeName(route.ProbeStorageMode))
            : std::move(probeStorageSummary);
        report.Summary = route.ToSummaryString();
        report.GeometryReason = route.GeometryReason;
        report.IndirectCountReason = route.IndirectCountReason;
        report.LightingReason = route.LightingReason;
        report.MaterialReason = route.MaterialReason;
        report.SkinningReason = route.SkinningReason;
        report.RayTracingReason = route.RayTracingReason;
        report.ProbeStorageReason = route.ProbeStorageReason;
        report.DecalRouteReason = route.DecalRouteReason;
        report.ShadowRouteReason = route.ShadowRouteReason;
        return report;
    }

    MaterialVisibilityEligibility ClassifyMaterialVisibilityEligibility(const EffectiveViewRouteDecision& route,
                                                                        SurfaceType surface,
                                                                        bool isSkeletal,
                                                                        bool isCustomHLSL,
                                                                        bool isMaterialGraph,
                                                                        bool isSupportedBindlessGraph,
                                                                        bool isSubsurface,
                                                                        bool isNaniteDeformationOptIn,
                                                                        bool allowDeformedCutout) {
        if (!route.VisibilityBufferActive) {
            return MaterialVisibilityEligibility::FallbackForwardViewKind;
        }
        if (isSkeletal && (!isNaniteDeformationOptIn ||
                           route.SkinningRoute != EffectiveSkinningRoute::ComputeDeformedArenaVisBuffer ||
                           (surface == SurfaceType::Cutout && !allowDeformedCutout))) {
            return MaterialVisibilityEligibility::FallbackForwardSkeletal;
        }
        if (surface == SurfaceType::Transparent || surface == SurfaceType::Additive) {
            return MaterialVisibilityEligibility::FallbackForwardTransparent;
        }
        if (isSubsurface) {
            return MaterialVisibilityEligibility::FallbackForwardSubsurface;
        }
        if (isCustomHLSL && !isMaterialGraph) {
            return MaterialVisibilityEligibility::FallbackForwardCustomHLSL;
        }
        if (surface == SurfaceType::Cutout) {
            if (isMaterialGraph) {
                return (isSupportedBindlessGraph && route.MaterialRoute == EffectiveMaterialBindingRoute::BindlessSpace9)
                    ? MaterialVisibilityEligibility::EligibleSupportedMaterialGraph
                    : MaterialVisibilityEligibility::FallbackForwardCutout;
            }
            return (route.MaterialRoute == EffectiveMaterialBindingRoute::BindlessSpace9)
                ? MaterialVisibilityEligibility::EligibleBuiltInCutout
                : MaterialVisibilityEligibility::FallbackForwardCutout;
        }
        if (isMaterialGraph) {
            return (isSupportedBindlessGraph && route.MaterialRoute == EffectiveMaterialBindingRoute::BindlessSpace9)
                ? MaterialVisibilityEligibility::EligibleSupportedMaterialGraph
                : MaterialVisibilityEligibility::FallbackForwardUnsupportedGraph;
        }
        return MaterialVisibilityEligibility::EligibleBuiltInOpaque;
    }
} // namespace Kite
