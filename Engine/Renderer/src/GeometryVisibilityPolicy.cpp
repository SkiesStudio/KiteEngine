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
                AddRange(s4, nri::DescriptorType::TEXTURE, 0, 16, nri::StageBits::FRAGMENT_SHADER);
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
                AddRange(s4, nri::DescriptorType::TEXTURE, 0, 16, nri::StageBits::COMPUTE_SHADER);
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
        if (wantsRT && supportsRT) {
            out.RayTracingMode = RayTracingIntegrationMode::ActiveM16RT;
            out.RayTracingReason = "m16_rt_active";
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
                                        (input.ViewKind == RenderViewKind::SecondaryCamera && input.HasIsolatedVSMState);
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

    namespace M23GraphContract {
        const char* RoleName(M23GraphResourceRole role) {
            switch (role) {
                case M23GraphResourceRole::VisibilityAttachment:     return "VisibilityAttachment";
                case M23GraphResourceRole::SceneDepth:               return "SceneDepth";
                case M23GraphResourceRole::ConservativeHiZ:          return "ConservativeHiZ";
                case M23GraphResourceRole::InstanceStream:           return "InstanceStream";
                case M23GraphResourceRole::UnifiedGeometryArena:     return "UnifiedGeometryArena";
                case M23GraphResourceRole::ClusterGridOffsetsCounts: return "ClusterGridOffsetsCounts";
                case M23GraphResourceRole::ClusterLightIndices:      return "ClusterLightIndices";
                case M23GraphResourceRole::IndirectArgumentBuffer:   return "IndirectArgumentBuffer";
                case M23GraphResourceRole::IndirectCountBuffer:      return "IndirectCountBuffer";
                case M23GraphResourceRole::BindlessMaterialTable:    return "BindlessMaterialTable";
                case M23GraphResourceRole::DiagnosticReadback:       return "DiagnosticReadback";
                default:                                             return "UnknownM23Resource";
            }
        }

        std::vector<BackendFeature> RequiredFeaturesForPass(M23PassKind kind) {
            switch (kind) {
                case M23PassKind::ClusterLightCulling:
                    return { BackendFeature::ClusteredForwardPlus };
                case M23PassKind::ClusterCutAndPhase1Cull:
                case M23PassKind::Phase2RetestDeferred:
                    return { BackendFeature::Compute, BackendFeature::IndexedIndirect };
                case M23PassKind::Phase1VisibilityRaster:
                case M23PassKind::Phase2VisibilityRaster:
                case M23PassKind::VisibilityDepthExport:
                    return { BackendFeature::IndexedIndirect, BackendFeature::VisibilityBuffer };
                case M23PassKind::SoftwareVisibilityRaster:
                    return { BackendFeature::Compute, BackendFeature::SoftwareRasterizer64, BackendFeature::VisibilityBuffer };
                case M23PassKind::BuildConservativeHiZ:
                    return { BackendFeature::Compute, BackendFeature::StorageTextures };
                case M23PassKind::ReceiverSurfacePrep:
                case M23PassKind::VisibilityResolve:
                    return { BackendFeature::VisibilityBuffer, BackendFeature::Compute, BackendFeature::StorageTextures };
                case M23PassKind::GatedM16RTTrace:
                    return { BackendFeature::RayTracing };
                default:
                    return {};
            }
        }

        bool ValidateVisibilityTextureDesc(const RHI::RHITextureDesc& desc, std::string* outError) {
            auto fail = [&](std::string msg) {
                if (outError) *outError = std::move(msg);
                return false;
            };
            if (desc.SampleCount != 1u) {
                return fail("Visibility attachment requires single-sample (SampleCount == 1) target");
            }
            if (desc.Format != RHI::RHITextureFormat::R32_UINT && desc.Format != RHI::RHITextureFormat::RG32_UINT) {
                return fail("Visibility attachment requires R32_UINT or RG32_UINT integer format");
            }
            if (!(desc.Usage & RHI::RHITextureUsage::ColorAttachment) || !(desc.Usage & RHI::RHITextureUsage::ShaderResource)) {
                return fail("Visibility attachment must support ColorAttachment and ShaderResource usages");
            }
            return true;
        }

        RenderGraph::Resource ImportVisibilityAttachment(RenderGraph& graph,
                                                         std::string name,
                                                         const RHI::RHITexture& texture,
                                                         bool contentsDefined,
                                                         std::string* outError) {
            if (!texture.IsValid() || !texture.GetNative()) {
                if (outError) *outError = "Visibility texture is invalid or uninitialized";
                return UINT32_MAX;
            }
            if (!ValidateVisibilityTextureDesc(texture.GetDesc(), outError)) {
                return UINT32_MAX;
            }
            return graph.Import(std::move(name), texture.GetNative(), contentsDefined);
        }

        bool ValidateBufferRoleAccess(M23GraphResourceRole role,
                                      RHI::RHIAccess access,
                                      RenderGraph::Access mode,
                                      std::string* outError) {
            auto fail = [&](std::string msg) {
                if (outError) *outError = std::move(msg);
                return false;
            };
            if (access == RHI::RHIAccess::None) {
                return fail("Buffer role access cannot be None");
            }
            const bool isReadOnly = (mode == RenderGraph::Access::Read);
            switch (role) {
                case M23GraphResourceRole::UnifiedGeometryArena: {
                    const auto allowed = RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer |
                                         RHI::RHIAccess::ShaderResourceRead | RHI::RHIAccess::CopyDest;
                    if ((access & ~allowed) != RHI::RHIAccess::None) {
                        return fail("UnifiedGeometryArena cannot be mutated as ShaderResourceStorage UAV during pass execution");
                    }
                    if (!isReadOnly && (access & RHI::RHIAccess::CopyDest) == RHI::RHIAccess::None) {
                        return fail("UnifiedGeometryArena write requires CopyDest admission");
                    }
                    return true;
                }
                case M23GraphResourceRole::IndirectArgumentBuffer:
                case M23GraphResourceRole::IndirectCountBuffer: {
                    if (isReadOnly) {
                        const auto allowed = RHI::RHIAccess::ArgumentBuffer | RHI::RHIAccess::ShaderResourceRead | RHI::RHIAccess::CopySource;
                        if ((access & ~allowed) != RHI::RHIAccess::None) {
                            return fail("Read of indirect buffer role requires ArgumentBuffer, ShaderResourceRead, or CopySource");
                        }
                    } else {
                        const auto allowed = RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopyDest;
                        if ((access & ~allowed) != RHI::RHIAccess::None) {
                            return fail("Write to indirect buffer role requires ShaderResourceStorage or CopyDest");
                        }
                    }
                    return true;
                }
                case M23GraphResourceRole::ClusterGridOffsetsCounts:
                case M23GraphResourceRole::ClusterLightIndices:
                case M23GraphResourceRole::InstanceStream:
                case M23GraphResourceRole::BindlessMaterialTable: {
                    if (isReadOnly && (access & (RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopyDest)) != RHI::RHIAccess::None) {
                        return fail("Read-only buffer role access cannot include Storage/CopyDest");
                    }
                    if (!isReadOnly && (access & (RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopyDest)) == RHI::RHIAccess::None) {
                        return fail("Writable buffer role requires ShaderResourceStorage or CopyDest");
                    }
                    return true;
                }
                case M23GraphResourceRole::DiagnosticReadback: {
                    if (mode == RenderGraph::Access::Read) {
                        const auto allowed = RHI::RHIAccess::HostRead | RHI::RHIAccess::CopySource;
                        if ((access & ~allowed) != RHI::RHIAccess::None) {
                            return fail("Read of DiagnosticReadback requires HostRead or CopySource");
                        }
                    } else if ((access & (RHI::RHIAccess::CopyDest | RHI::RHIAccess::ShaderResourceStorage)) == RHI::RHIAccess::None) {
                        return fail("Write to DiagnosticReadback requires CopyDest or ShaderResourceStorage");
                    }
                    return true;
                }
                default:
                    return fail("Texture-backed M23 resource role cannot be declared as a buffer");
            }
        }

        bool DeclareBufferRole(RenderGraph& graph,
                               std::string_view pass,
                               M23GraphResourceRole role,
                               RHI::RHIResourceLease lease,
                               RHI::RHIAccess access,
                               RenderGraph::Access mode,
                               bool contentsDefined,
                               std::string* outError) {
            if (!ValidateBufferRoleAccess(role, access, mode, outError)) {
                return false;
            }
            const bool ok = graph.DeclareBuffer(pass, std::move(lease), access, mode, contentsDefined, RoleName(role));
            if (!ok && outError) {
                *outError = graph.GetError();
            }
            return ok;
        }

        bool ValidateHybridPassOrder(const std::vector<M23PassKind>& order,
                                     const EffectiveViewRouteDecision& route,
                                     std::string& outError) {
            outError.clear();
            auto indexOf = [&](M23PassKind kind) -> int {
                for (size_t i = 0; i < order.size(); ++i) {
                    if (order[i] == kind) return static_cast<int>(i);
                }
                return -1;
            };
            const int uploadIdx = indexOf(M23PassKind::InstanceUploadAndAdmission);
            const int clusterIdx = indexOf(M23PassKind::ClusterLightCulling);
            const int cull1Idx = indexOf(M23PassKind::ClusterCutAndPhase1Cull);
            const int vis1Idx = indexOf(M23PassKind::Phase1VisibilityRaster);
            const int hizIdx = indexOf(M23PassKind::BuildConservativeHiZ);
            const int cull2Idx = indexOf(M23PassKind::Phase2RetestDeferred);
            const int vis2Idx = indexOf(M23PassKind::Phase2VisibilityRaster);
            const int swVisIdx = indexOf(M23PassKind::SoftwareVisibilityRaster);
            const int depthExportIdx = indexOf(M23PassKind::VisibilityDepthExport);
            const int fwdCovIdx = indexOf(M23PassKind::ForwardFallbackAndSkeletalCoverage);
            const int prepIdx = indexOf(M23PassKind::ReceiverSurfacePrep);
            const int rtIdx = indexOf(M23PassKind::GatedM16RTTrace);
            const int resolveIdx = indexOf(M23PassKind::VisibilityResolve);
            const int specIdx = indexOf(M23PassKind::SharedIndirectSpecularResolve);
            const int transIdx = indexOf(M23PassKind::TransparentForward);
            const int postIdx = indexOf(M23PassKind::PostProcess);

            if (rtIdx >= 0 && route.RayTracingMode != RayTracingIntegrationMode::ActiveM16RT) {
                outError = "GatedM16RTTrace cannot execute while RayTracingMode is Off or DeferredPendingM16RT";
                return false;
            }
            if (route.VisibilityBufferActive) {
                if (uploadIdx < 0 || resolveIdx < 0) {
                    outError = "Visibility route requires InstanceUploadAndAdmission and VisibilityResolve passes";
                    return false;
                }
                if (vis1Idx < 0 && vis2Idx < 0) {
                    outError = "Visibility route requires at least one visibility raster phase";
                    return false;
                }
                if (route.ReceiverSurfacePrepRequired && prepIdx < 0) {
                    outError = "Visibility route requires mandatory ReceiverSurfacePrep before resolve";
                    return false;
                }
                if (route.SharedDepthForwardArbitrationRequired && fwdCovIdx < 0) {
                    outError = "Skeletal space6 shared-depth view requires ForwardFallbackAndSkeletalCoverage pass";
                    return false;
                }
            }
            auto requireBefore = [&](int first, int second, const char* msg) -> bool {
                if (first >= 0 && second >= 0 && first >= second) {
                    outError = msg;
                    return false;
                }
                return true;
            };
            if (!requireBefore(uploadIdx, cull1Idx, "InstanceUploadAndAdmission must precede ClusterCutAndPhase1Cull") ||
                !requireBefore(cull1Idx, vis1Idx, "ClusterCutAndPhase1Cull must precede Phase1VisibilityRaster") ||
                !requireBefore(vis1Idx, hizIdx, "Phase1VisibilityRaster must precede BuildConservativeHiZ") ||
                !requireBefore(hizIdx, cull2Idx, "BuildConservativeHiZ must precede Phase2RetestDeferred") ||
                !requireBefore(cull2Idx, vis2Idx, "Phase2RetestDeferred must precede Phase2VisibilityRaster") ||
                !requireBefore(vis1Idx, prepIdx, "Visibility raster must precede ReceiverSurfacePrep") ||
                !requireBefore(vis2Idx, prepIdx, "Phase2VisibilityRaster must precede ReceiverSurfacePrep") ||
                !requireBefore(vis2Idx, swVisIdx, "Phase2VisibilityRaster must precede SoftwareVisibilityRaster") ||
                !requireBefore(swVisIdx, depthExportIdx, "SoftwareVisibilityRaster must precede VisibilityDepthExport") ||
                !requireBefore(depthExportIdx, fwdCovIdx, "VisibilityDepthExport must precede ForwardFallbackAndSkeletalCoverage") ||
                !requireBefore(depthExportIdx, prepIdx, "VisibilityDepthExport must precede ReceiverSurfacePrep") ||
                !requireBefore(depthExportIdx, resolveIdx, "VisibilityDepthExport must precede VisibilityResolve") ||
                !requireBefore(fwdCovIdx, prepIdx, "ForwardFallbackAndSkeletalCoverage must precede ReceiverSurfacePrep") ||
                !requireBefore(prepIdx, rtIdx, "ReceiverSurfacePrep must precede GatedM16RTTrace") ||
                !requireBefore(prepIdx, resolveIdx, "ReceiverSurfacePrep must precede VisibilityResolve") ||
                !requireBefore(clusterIdx, resolveIdx, "ClusterLightCulling must precede VisibilityResolve") ||
                !requireBefore(clusterIdx, transIdx, "ClusterLightCulling must precede TransparentForward") ||
                !requireBefore(rtIdx, resolveIdx, "GatedM16RTTrace must precede VisibilityResolve/shading") ||
                !requireBefore(resolveIdx, specIdx, "VisibilityResolve must precede SharedIndirectSpecularResolve") ||
                !requireBefore(specIdx, transIdx, "SharedIndirectSpecularResolve must precede TransparentForward") ||
                !requireBefore(resolveIdx, transIdx, "VisibilityResolve must precede TransparentForward") ||
                !requireBefore(transIdx, postIdx, "TransparentForward must precede PostProcess")) {
                return false;
            }
            if (route.LightingRoute == EffectiveClusterLightingRoute::ClusteredForwardPlus &&
                (resolveIdx >= 0 || transIdx >= 0) && clusterIdx < 0) {
                outError = "ClusteredForwardPlus route requires ClusterLightCulling producer before consumers";
                return false;
            }
            return true;
        }

        bool ValidateM28PassOrder(const std::vector<M28PassKind>& order,
                                  const EffectiveViewRouteDecision& route,
                                  std::string& outError) {
            outError.clear();
            auto indexOf = [&](M28PassKind kind) -> int {
                for (size_t i = 0; i < order.size(); ++i) {
                    if (order[i] == kind) return static_cast<int>(i);
                }
                return -1;
            };
            const int depthExportIdx = indexOf(M28PassKind::VisibilityDepthExport);
            const int stage1VisIdx = indexOf(M28PassKind::Stage1VisExtract);
            const int preIdx = indexOf(M28PassKind::PreOpaqueReceiverPrep);
            const int gtaoIdx = indexOf(M28PassKind::GTAO);
            const int tileCullIdx = indexOf(M28PassKind::DecalTileCull);
            const int decalProjIdx = indexOf(M28PassKind::DecalProject);
            const int fwdIdx = indexOf(M28PassKind::ForwardOpaque);
            const int visMatIdx = indexOf(M28PassKind::VisMaterialEvaluate);
            const int visLightIdx = indexOf(M28PassKind::VisDeferredLighting);
            const int resolveIdx = indexOf(M28PassKind::VisibilityResolve);
            const int velIdx = indexOf(M28PassKind::MotionVectors);
            const int mvCompIdx = indexOf(M28PassKind::MotionVectorsVisComposite);
            const int transIdx = indexOf(M28PassKind::TransparentAndRefraction);
            const int postIdx = indexOf(M28PassKind::PostProcess);

            auto requireBefore = [&](int first, int second, const char* msg) -> bool {
                if (first >= 0 && second >= 0 && first >= second) {
                    outError = msg;
                    return false;
                }
                return true;
            };

            if (route.DecalRoute == EffectiveDecalRoute::NativeDBuffer) {
                if (preIdx < 0 || tileCullIdx < 0 || decalProjIdx < 0) {
                    outError = "NativeDBuffer decal route requires PreOpaqueReceiverPrep, DecalTileCull, and DecalProject";
                    return false;
                }
                if (route.VisibilityBufferActive && stage1VisIdx < 0) {
                    outError = "NativeDBuffer visibility route requires Stage1VisExtract";
                    return false;
                }
            } else if (stage1VisIdx >= 0 || tileCullIdx >= 0 || decalProjIdx >= 0) {
                outError = "Stage1VisExtract, DecalTileCull, and DecalProject must be bypassed when DecalRoute != NativeDBuffer";
                return false;
            }

            if (visMatIdx >= 0 || visLightIdx >= 0 || resolveIdx >= 0 || fwdIdx >= 0 ||
                gtaoIdx >= 0 || tileCullIdx >= 0 || decalProjIdx >= 0) {
                if (preIdx < 0 && route.VisibilityBufferActive && route.DecalRoute == EffectiveDecalRoute::NativeDBuffer) {
                    outError = "Visibility decal route requires PreOpaqueReceiverPrep before resolve or screen-space passes";
                    return false;
                }
            }

            if (!requireBefore(depthExportIdx, stage1VisIdx, "VisibilityDepthExport must precede Stage1VisExtract") ||
                !requireBefore(depthExportIdx, preIdx, "VisibilityDepthExport must precede PreOpaqueReceiverPrep (post-M28 ordering)") ||
                !requireBefore(depthExportIdx, gtaoIdx, "VisibilityDepthExport must precede GTAO") ||
                !requireBefore(depthExportIdx, tileCullIdx, "VisibilityDepthExport must precede DecalTileCull") ||
                !requireBefore(depthExportIdx, decalProjIdx, "VisibilityDepthExport must precede DecalProject") ||
                !requireBefore(depthExportIdx, fwdIdx, "VisibilityDepthExport must precede ForwardOpaque") ||
                !requireBefore(depthExportIdx, visMatIdx, "VisibilityDepthExport must precede VisMaterialEvaluate") ||
                !requireBefore(depthExportIdx, resolveIdx, "VisibilityDepthExport must precede VisibilityResolve") ||
                !requireBefore(stage1VisIdx, gtaoIdx, "Stage1VisExtract must precede GTAO") ||
                !requireBefore(stage1VisIdx, tileCullIdx, "Stage1VisExtract must precede DecalTileCull") ||
                !requireBefore(stage1VisIdx, decalProjIdx, "Stage1VisExtract must precede DecalProject") ||
                !requireBefore(preIdx, gtaoIdx, "PreOpaqueReceiverPrep must precede GTAO") ||
                !requireBefore(preIdx, tileCullIdx, "PreOpaqueReceiverPrep must precede DecalTileCull") ||
                !requireBefore(preIdx, decalProjIdx, "PreOpaqueReceiverPrep must precede DecalProject") ||
                !requireBefore(preIdx, visMatIdx, "PreOpaqueReceiverPrep must precede VisMaterialEvaluate") ||
                !requireBefore(preIdx, resolveIdx, "PreOpaqueReceiverPrep must precede VisibilityResolve") ||
                !requireBefore(preIdx, fwdIdx, "PreOpaqueReceiverPrep must precede ForwardOpaque") ||
                !requireBefore(gtaoIdx, visMatIdx, "GTAO must precede VisMaterialEvaluate") ||
                !requireBefore(gtaoIdx, resolveIdx, "GTAO must precede VisibilityResolve") ||
                !requireBefore(gtaoIdx, fwdIdx, "GTAO must precede ForwardOpaque") ||
                !requireBefore(tileCullIdx, decalProjIdx, "DecalTileCull must precede DecalProject") ||
                !requireBefore(decalProjIdx, fwdIdx, "DecalProject must precede ForwardOpaque") ||
                !requireBefore(decalProjIdx, visMatIdx, "DecalProject must precede VisMaterialEvaluate") ||
                !requireBefore(decalProjIdx, resolveIdx, "DecalProject must precede VisibilityResolve") ||
                !requireBefore(decalProjIdx, velIdx, "DecalProject must precede MotionVectors") ||
                !requireBefore(visMatIdx, visLightIdx, "VisMaterialEvaluate must precede VisDeferredLighting") ||
                !requireBefore(visLightIdx, velIdx, "VisDeferredLighting must precede MotionVectors") ||
                !requireBefore(visLightIdx, mvCompIdx, "VisDeferredLighting must precede MotionVectorsVisComposite") ||
                !requireBefore(visLightIdx, transIdx, "VisDeferredLighting must precede TransparentAndRefraction") ||
                !requireBefore(resolveIdx, velIdx, "VisibilityResolve must precede MotionVectors") ||
                !requireBefore(fwdIdx, velIdx, "ForwardOpaque must precede MotionVectors") ||
                !requireBefore(velIdx, mvCompIdx, "MotionVectors must precede MotionVectorsVisComposite") ||
                !requireBefore(resolveIdx, transIdx, "VisibilityResolve must precede TransparentAndRefraction") ||
                !requireBefore(fwdIdx, transIdx, "ForwardOpaque must precede TransparentAndRefraction") ||
                !requireBefore(velIdx, postIdx, "MotionVectors must precede PostProcess") ||
                !requireBefore(mvCompIdx, postIdx, "MotionVectorsVisComposite must precede PostProcess") ||
                !requireBefore(transIdx, postIdx, "TransparentAndRefraction must precede PostProcess")) {
                return false;
            }
            return true;
        }

        bool ValidateM29PassOrder(const std::vector<M29PassKind>& order,
                                  const EffectiveViewRouteDecision& route,
                                  std::string& outError) {
            outError.clear();
            auto indexOf = [&](M29PassKind kind) -> int {
                for (size_t i = 0; i < order.size(); ++i) {
                    if (order[i] == kind) return static_cast<int>(i);
                }
                return -1;
            };
            const int depthExportIdx = indexOf(M29PassKind::VisibilityDepthExport);
            const int stage1VisIdx = indexOf(M29PassKind::Stage1VisExtract);
            const int preIdx = indexOf(M29PassKind::PreOpaqueReceiverPrep);
            const int fwdPreIdx = indexOf(M29PassKind::ForwardDepthPrepass);
            const int vsmMarkIdx = indexOf(M29PassKind::VSMMarkPages);
            const int vsmPyrIdx = indexOf(M29PassKind::VSMDirtyPyramid);
            const int vsmCullIdx = indexOf(M29PassKind::VSMClusterCull);
            const int vsmRastIdx = indexOf(M29PassKind::VSMShadowRaster);
            const int fwdIdx = indexOf(M29PassKind::ForwardOpaque);
            const int visMatIdx = indexOf(M29PassKind::VisMaterialEvaluate);
            const int visLightIdx = indexOf(M29PassKind::VisDeferredLighting);
            const int postIdx = indexOf(M29PassKind::PostProcess);

            auto requireBefore = [&](int first, int second, const char* msg) -> bool {
                if (first >= 0 && second >= 0 && first >= second) {
                    outError = msg;
                    return false;
                }
                return true;
            };

            if (route.ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps) {
                if (vsmMarkIdx < 0) {
                    outError = "VirtualShadowMaps route requires VSMMarkPages";
                    return false;
                }
                if (route.DecalRoute == EffectiveDecalRoute::NativeDBuffer) {
                    if (fwdPreIdx >= 0) {
                        outError = "ForwardDepthPrepass must be disabled when NativeDBuffer PreOpaqueReceiverPrep runs";
                        return false;
                    }
                    if (preIdx < 0) {
                        outError = "NativeDBuffer VSM route requires PreOpaqueReceiverPrep before VSMMarkPages";
                        return false;
                    }
                } else if (fwdPreIdx < 0) {
                    outError = "Non-decal VSM route requires decoupled ForwardDepthPrepass before VSMMarkPages";
                    return false;
                }
                if (!requireBefore(depthExportIdx, fwdPreIdx, "VisibilityDepthExport must precede ForwardDepthPrepass") ||
                    !requireBefore(depthExportIdx, preIdx, "VisibilityDepthExport must precede PreOpaqueReceiverPrep") ||
                    !requireBefore(depthExportIdx, vsmMarkIdx, "VisibilityDepthExport must precede VSMMarkPages") ||
                    !requireBefore(stage1VisIdx, vsmMarkIdx, "Stage1VisExtract must precede VSMMarkPages") ||
                    !requireBefore(preIdx, vsmMarkIdx, "PreOpaqueReceiverPrep must precede VSMMarkPages") ||
                    !requireBefore(fwdPreIdx, vsmMarkIdx, "ForwardDepthPrepass must precede VSMMarkPages") ||
                    !requireBefore(vsmMarkIdx, vsmPyrIdx, "VSMMarkPages must precede VSMDirtyPyramid") ||
                    !requireBefore(vsmPyrIdx, vsmCullIdx, "VSMDirtyPyramid must precede VSMClusterCull") ||
                    !requireBefore(vsmCullIdx, vsmRastIdx, "VSMClusterCull must precede VSMShadowRaster") ||
                    !requireBefore(vsmMarkIdx, fwdIdx, "VSMMarkPages must precede ForwardOpaque") ||
                    !requireBefore(vsmRastIdx, fwdIdx, "VSMShadowRaster must precede ForwardOpaque") ||
                    !requireBefore(vsmMarkIdx, visLightIdx, "VSMMarkPages must precede VisDeferredLighting") ||
                    !requireBefore(vsmRastIdx, visLightIdx, "VSMShadowRaster must precede VisDeferredLighting") ||
                    !requireBefore(visMatIdx, visLightIdx, "VisMaterialEvaluate must precede VisDeferredLighting") ||
                    !requireBefore(visLightIdx, postIdx, "VisDeferredLighting must precede PostProcess") ||
                    !requireBefore(fwdIdx, postIdx, "ForwardOpaque must precede PostProcess")) {
                    return false;
                }
            } else if (fwdPreIdx >= 0 || vsmMarkIdx >= 0 || vsmPyrIdx >= 0 || vsmCullIdx >= 0 || vsmRastIdx >= 0) {
                outError = "VSM passes and ForwardDepthPrepass must be bypassed when ShadowRoute != VirtualShadowMaps";
                return false;
            }
            return true;
        }
    } // namespace M23GraphContract

} // namespace Kite
