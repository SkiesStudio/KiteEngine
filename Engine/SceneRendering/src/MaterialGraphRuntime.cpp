#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace Kite {
namespace {
    bool Fail(MaterialGraphDiagnostic* error, const char* code, std::string message, std::string field = {}, std::string stage = {}) {
        if(error)*error={code,std::move(message),{},0,std::move(field),std::move(stage)};
        return false;
    }
    bool SameSchema(const auto& a, const auto& b) {
        if(a.size()!=b.size())return false;
        for(const auto& parameter:a) {
            const auto found=std::find_if(b.begin(),b.end(),[&](const auto& p){return p.Name==parameter.Name;});
            if(found==b.end() || found->Default!=parameter.Default)return false;
        }
        return true;
    }
    CullMode Cull(const std::string& mode) {return mode=="Back"?CullMode::Back:mode=="Front"?CullMode::Front:CullMode::None;}
    SurfaceType Surface(std::string_view mode) {
        if (mode == "Transparent") return SurfaceType::Transparent;
        if (mode == "Additive") return SurfaceType::Additive;
        if (mode == "Cutout" || mode == "AlphaCutout") return SurfaceType::Cutout;
        return SurfaceType::Opaque;
    }
}

std::string MaterialGraphRuntime::BuildPipelineKey(const CompiledMaterialGraphProgram& program, const MaterialGraphTarget& target) {
    // Length prefixes make even adversarial registered source unambiguous.
    auto field=[](std::string_view s){return std::to_string(s.size())+":"+std::string(s);};
    return "MaterialGraphPipeline:2"+field(program.ShaderKey)+field(program.LayoutKey)+field(program.CullMode)+
        field(std::to_string(program.DepthWrite))+field(std::to_string(static_cast<unsigned>(target.Color)))+
        field(std::to_string(static_cast<unsigned>(target.Depth)))+field(std::to_string(target.Samples))+
        field(std::to_string(static_cast<unsigned>(target.Backend)));
}

bool MaterialGraphRuntime::FinalizeNativeGeneration(const MaterialGraphDocument& document,
                                                  MaterialGraphReadyGeneration& candidate,
                                                  const MaterialGraphReadyGeneration* previousReady,
                                                  bool resolveCpuResources,
                                                  MaterialGraphDiagnostic* error,
                                                  uint64_t* layoutBuilds) {
    auto& device=RHI::RHIDevice::Get();
    const auto backend=device.GetBackend();
    if(!device.CanCreateResources() || (backend!=RHI::RHIType::Direct3D12 && backend!=RHI::RHIType::Vulkan) ||
        (candidate.Target.Backend!=RHI::RHIType::None && candidate.Target.Backend!=backend) ||
        (backend==RHI::RHIType::Vulkan)!=(candidate.Target.Format==RHI::RHIShaderFormat::SPIRV))
        return Fail(error,"MG_RELOAD_DEVICE","Native material target requires the matching active backend",{},"Route");
    candidate.DeviceEpoch=device.GetEpoch();
    auto native=std::make_shared<CustomReadyGeneration>();
    native->GenerationID=candidate.ID;
    native->BindingPlan=candidate.Program.BindingPlan;native->Reflection=candidate.Program.Reflection;
    native->VSBytecode=candidate.Program.Vertex;native->PSBytecode=candidate.Program.Fragment;
    native->NormalPSBytecode=candidate.Program.NormalFragment;native->HasNormalPass=candidate.Program.NormalFragment.IsValid();
    native->ReflectionPSBytecode=candidate.Program.ReflectionFragment;native->HasReflectionTerms=candidate.Program.ReflectionFragment.IsValid();
    native->SSSPSBytecode=candidate.Program.SSSFragment;native->ReflectionSSSPSBytecode=candidate.Program.ReflectionSSSFragment;
    native->HasSSSTerms=candidate.Program.SSSFragment.IsValid() && candidate.Program.ReflectionSSSFragment.IsValid();
    uint32_t rootSpace=0;for(const auto& r:candidate.Program.Reflection.Resources)rootSpace=std::max(rootSpace,r.Space+1);
    native->LayoutDescription=candidate.Program.Reflection.BuildPipelineLayoutDesc(rootSpace);
    if(!native->LayoutDescription.RootConstants.empty())return Fail(error,"MG_RELOAD_LAYOUT","Graph cbuffers must use descriptors",{},"Layout");
    if(previousReady && previousReady->DeviceEpoch==candidate.DeviceEpoch && previousReady->Program.LayoutKey==candidate.Program.LayoutKey &&
       previousReady->Native && previousReady->Native->PipelineLayout->IsValid())native->PipelineLayout=previousReady->Native->PipelineLayout;
    else {
        native->PipelineLayout=std::make_shared<RHI::RHIPipelineLayout>();
        if(layoutBuilds)++(*layoutBuilds);
        if(!native->PipelineLayout->Init(native->LayoutDescription))return Fail(error,"MG_RELOAD_LAYOUT","Native graph layout creation failed",{},"Layout");
    }
    candidate.Native=native;
    if(candidate.Program.SkinnedVertex.IsValid()) {
        native->SkinnedVSBytecode=candidate.Program.SkinnedVertex;
        native->HasSkinnedPass=true;
        uint32_t skinnedRootSpace=0;for(const auto& r:candidate.Program.SkinnedReflection.Resources)skinnedRootSpace=std::max(skinnedRootSpace,r.Space+1);
        native->SkinnedLayoutDescription=candidate.Program.SkinnedReflection.BuildPipelineLayoutDesc(skinnedRootSpace);
        if(!native->SkinnedLayoutDescription.RootConstants.empty())return Fail(error,"MG_RELOAD_LAYOUT","Skinned graph cbuffers must use descriptors",{},"Layout");
        if(previousReady && previousReady->DeviceEpoch==candidate.DeviceEpoch && previousReady->Program.LayoutKey==candidate.Program.LayoutKey &&
           previousReady->Native && previousReady->Native->SkinnedPipelineLayout && previousReady->Native->SkinnedPipelineLayout->IsValid())
            native->SkinnedPipelineLayout=previousReady->Native->SkinnedPipelineLayout;
        else {
            native->SkinnedPipelineLayout=std::make_shared<RHI::RHIPipelineLayout>();
            if(!native->SkinnedPipelineLayout->Init(native->SkinnedLayoutDescription))return Fail(error,"MG_RELOAD_LAYOUT","Native skinned graph layout creation failed",{},"Layout");
        }
    }
    if(!GetPipeline(candidate))return Fail(error,"MG_RELOAD_PIPELINE","Native graph pipeline validation failed",{},"NativePipeline");
    if(native->HasSkinnedPass && !CreateCustomMaterialPipeline(*native,candidate.Target.Color,candidate.Target.Depth,candidate.Target.Samples,
        Surface(candidate.Program.SurfaceType),Cull(candidate.Program.CullMode),candidate.Program.DepthWrite,
        false,false,false,false,true))
        return Fail(error,"MG_RELOAD_PIPELINE","Native skinned graph pipeline validation failed",{},"NativePipeline");
    if (candidate.Program.BindlessEligibility.Eligible && candidate.Program.BindlessFragment.IsValid()) {
        native->BindlessVSBytecode = candidate.Program.BindlessVertex;
        native->BindlessIndirectVSBytecode = candidate.Program.BindlessIndirectVertex;
        native->HasBindlessIndirectVS = native->BindlessIndirectVSBytecode.IsValid();
        native->BindlessPSBytecode = candidate.Program.BindlessFragment;
        native->BindlessNormalPSBytecode = candidate.Program.BindlessNormalFragment;
        native->BindlessReflectionPSBytecode = candidate.Program.BindlessReflectionFragment;
        native->BindlessSSSPSBytecode = candidate.Program.BindlessSSSFragment;
        native->BindlessReflectionSSSPSBytecode = candidate.Program.BindlessReflectionSSSFragment;
        native->HasBindlessNormalPass = native->BindlessNormalPSBytecode.IsValid();
        native->HasBindlessReflectionTerms = native->BindlessReflectionPSBytecode.IsValid();
        native->HasBindlessSSSTerms = native->BindlessSSSPSBytecode.IsValid() && native->BindlessReflectionSSSPSBytecode.IsValid();
        native->HasBindlessReflectionSSSTerms = native->BindlessReflectionSSSPSBytecode.IsValid();
        native->BindlessReflection = candidate.Program.BindlessReflection;
        native->BindlessTextureCount = candidate.Program.BindlessEligibility.TextureCount;
        native->BindlessMinRequiredTier = candidate.Program.BindlessEligibility.MinRequiredTier;
        native->BindlessParamPayloadBytes = candidate.Program.BindlessGraph.ComputeParamPayloadBytes;
        native->BindlessParamLayout = candidate.Program.BindlessGraph.ComputeParamLayout;

        auto computeBindlessRootSpace = [](const RHI::RHIShaderReflection& refl) {
            uint32_t maxNonPushSpace = 0u;
            bool hasPush = false;
            for (const auto& r : refl.Resources) {
                if (r.Type == RHI::RHIResourceType::ConstantBuffer && r.Name == "BindlessGraphPushConstants") {
                    hasPush = true;
                    continue;
                }
                maxNonPushSpace = std::max(maxNonPushSpace, r.Space + 1u);
            }
            return hasPush ? std::max(10u, maxNonPushSpace) : maxNonPushSpace;
        };
        const uint32_t bindlessRootSpace = computeBindlessRootSpace(candidate.Program.BindlessReflection);
        native->BindlessLayoutDescription = candidate.Program.BindlessReflection.BuildPipelineLayoutDesc(bindlessRootSpace);
        auto& bindlessReg = RHI::RHIBindlessRegistry::Get();
        const RHI::BindlessTierBudget budget = bindlessReg.IsInitialized()
            ? bindlessReg.GetTierBudget()
            : RHI::RHIBindlessRegistry::EvaluateTierBudget(device.GetCapabilities());
        native->BindlessInitGeneration = bindlessReg.IsInitialized() ? bindlessReg.GetInitGeneration() : 0ull;

        if (budget.Supported) {
            for (auto& set : native->BindlessLayoutDescription.DescriptorSets) {
                if (set.RegisterSpace == 9u) {
                    std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
                    RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(
                        budget, s9Ranges, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER);
                    set.Ranges.assign(s9Ranges.begin(), s9Ranges.end());
                }
            }
            if (ComputeAutoPipelineLayoutRootDwords(native->BindlessLayoutDescription) <= 64u &&
                native->BindlessLayoutDescription.DescriptorSets.size() <= 7u) {
                if (previousReady && previousReady->DeviceEpoch == candidate.DeviceEpoch &&
                    previousReady->Program.BindlessLayoutKey == candidate.Program.BindlessLayoutKey &&
                    previousReady->Native && previousReady->Native->HasBindlessPass &&
                    previousReady->Native->BindlessInitGeneration == native->BindlessInitGeneration &&
                    previousReady->Native->BindlessPipelineLayout &&
                    previousReady->Native->BindlessPipelineLayout->IsValid()) {
                    native->BindlessPipelineLayout = previousReady->Native->BindlessPipelineLayout;
                } else {
                    auto blLayout = std::make_shared<RHI::RHIPipelineLayout>();
                    if (blLayout->Init(native->BindlessLayoutDescription)) {
                        native->BindlessPipelineLayout = std::move(blLayout);
                    }
                }
                if (native->BindlessPipelineLayout && native->BindlessPipelineLayout->IsValid()) {
                    native->HasBindlessPass = true;
                    if (!CreateCustomMaterialPipeline(*native, candidate.Target.Color, candidate.Target.Depth,
                            candidate.Target.Samples, Surface(candidate.Program.SurfaceType),
                            Cull(candidate.Program.CullMode), candidate.Program.DepthWrite,
                            false, false, false, false, false, true)) {
                        native->HasBindlessPass = false;
                        native->BindlessPipelineLayout.reset();
                    }
                }
            }
        }
    }
    if (candidate.Program.ReceiverPrepFragment.IsValid() &&
        !candidate.Program.ReceiverPrepReflection.Resources.empty()) {
        native->ReceiverPrepPSBytecode = candidate.Program.ReceiverPrepFragment;
        native->ReceiverPrepReflection = candidate.Program.ReceiverPrepReflection;
        uint32_t prepRootSpace = 0u;
        for (const auto& r : native->ReceiverPrepReflection.Resources) {
            prepRootSpace = std::max(prepRootSpace, r.Space + 1u);
        }
        native->ReceiverPrepLayoutDescription = native->ReceiverPrepReflection.BuildPipelineLayoutDesc(prepRootSpace);
        if (native->ReceiverPrepLayoutDescription.RootConstants.empty()) {
            auto prepLayout = std::make_shared<RHI::RHIPipelineLayout>();
            if (prepLayout->Init(native->ReceiverPrepLayoutDescription)) {
                native->ReceiverPrepPipelineLayout = std::move(prepLayout);
                native->HasReceiverPrepPass = true;
            }
        }
        if (native->HasReceiverPrepPass && native->HasSkinnedPass &&
            !candidate.Program.SkinnedReceiverPrepReflection.Resources.empty()) {
            uint32_t skinPrepSpace = 0u;
            for (const auto& r : candidate.Program.SkinnedReceiverPrepReflection.Resources) {
                skinPrepSpace = std::max(skinPrepSpace, r.Space + 1u);
            }
            native->SkinnedReceiverPrepLayoutDescription =
                candidate.Program.SkinnedReceiverPrepReflection.BuildPipelineLayoutDesc(skinPrepSpace);
            auto skinPrepLayout = std::make_shared<RHI::RHIPipelineLayout>();
            if (skinPrepLayout->Init(native->SkinnedReceiverPrepLayoutDescription)) {
                native->SkinnedReceiverPrepPipelineLayout = std::move(skinPrepLayout);
            } else {
                native->HasReceiverPrepPass = false;
            }
        }
        if (native->HasBindlessPass && candidate.Program.BindlessReceiverPrepFragment.IsValid() &&
            !candidate.Program.BindlessReceiverPrepReflection.Resources.empty()) {
            native->BindlessReceiverPrepPSBytecode = candidate.Program.BindlessReceiverPrepFragment;
            native->BindlessReceiverPrepReflection = candidate.Program.BindlessReceiverPrepReflection;
            uint32_t maxNonPushSpace = 0u;
            bool hasPush = false;
            for (const auto& r : native->BindlessReceiverPrepReflection.Resources) {
                if (r.Type == RHI::RHIResourceType::ConstantBuffer && r.Name == "BindlessGraphPushConstants") {
                    hasPush = true;
                    continue;
                }
                maxNonPushSpace = std::max(maxNonPushSpace, r.Space + 1u);
            }
            const uint32_t blPrepSpace = hasPush ? std::max(10u, maxNonPushSpace) : maxNonPushSpace;
            native->BindlessReceiverPrepLayoutDescription =
                native->BindlessReceiverPrepReflection.BuildPipelineLayoutDesc(blPrepSpace);
            auto& bindlessReg = RHI::RHIBindlessRegistry::Get();
            const RHI::BindlessTierBudget prepBudget = bindlessReg.IsInitialized()
                ? bindlessReg.GetTierBudget()
                : RHI::RHIBindlessRegistry::EvaluateTierBudget(device.GetCapabilities());
            if (prepBudget.Supported) {
                for (auto& set : native->BindlessReceiverPrepLayoutDescription.DescriptorSets) {
                    if (set.RegisterSpace == 9u) {
                        std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
                        RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(
                            prepBudget, s9Ranges, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER);
                        set.Ranges.assign(s9Ranges.begin(), s9Ranges.end());
                    }
                }
                if (ComputeAutoPipelineLayoutRootDwords(native->BindlessReceiverPrepLayoutDescription) <= 64u &&
                    native->BindlessReceiverPrepLayoutDescription.DescriptorSets.size() <= 7u) {
                    auto blPrepLayout = std::make_shared<RHI::RHIPipelineLayout>();
                    if (blPrepLayout->Init(native->BindlessReceiverPrepLayoutDescription)) {
                        native->BindlessReceiverPrepPipelineLayout = std::move(blPrepLayout);
                        native->HasBindlessReceiverPrepPass = true;
                    }
                }
            }
        }
    }
    if (candidate.Program.DepthOnlyFragment.IsValid() &&
        !candidate.Program.DepthOnlyReflection.Resources.empty()) {
        native->DepthOnlyPSBytecode = candidate.Program.DepthOnlyFragment;
        native->DepthOnlyReflection = candidate.Program.DepthOnlyReflection;
        uint32_t depthRootSpace = 0u;
        for (const auto& r : native->DepthOnlyReflection.Resources) {
            depthRootSpace = std::max(depthRootSpace, r.Space + 1u);
        }
        native->DepthOnlyLayoutDescription = native->DepthOnlyReflection.BuildPipelineLayoutDesc(depthRootSpace);
        if (native->DepthOnlyLayoutDescription.RootConstants.empty()) {
            auto depthLayout = std::make_shared<RHI::RHIPipelineLayout>();
            if (depthLayout->Init(native->DepthOnlyLayoutDescription)) {
                native->DepthOnlyPipelineLayout = std::move(depthLayout);
                native->HasDepthOnlyPass = true;
            }
        }
        if (native->HasDepthOnlyPass && native->HasSkinnedPass &&
            !candidate.Program.SkinnedDepthOnlyReflection.Resources.empty()) {
            uint32_t skinDepthSpace = 0u;
            for (const auto& r : candidate.Program.SkinnedDepthOnlyReflection.Resources) {
                skinDepthSpace = std::max(skinDepthSpace, r.Space + 1u);
            }
            native->SkinnedDepthOnlyLayoutDescription =
                candidate.Program.SkinnedDepthOnlyReflection.BuildPipelineLayoutDesc(skinDepthSpace);
            auto skinDepthLayout = std::make_shared<RHI::RHIPipelineLayout>();
            if (skinDepthLayout->Init(native->SkinnedDepthOnlyLayoutDescription)) {
                native->SkinnedDepthOnlyPipelineLayout = std::move(skinDepthLayout);
            } else {
                native->HasDepthOnlyPass = false;
            }
        }
        if (native->HasBindlessPass && candidate.Program.BindlessDepthOnlyFragment.IsValid() &&
            !candidate.Program.BindlessDepthOnlyReflection.Resources.empty()) {
            native->BindlessDepthOnlyPSBytecode = candidate.Program.BindlessDepthOnlyFragment;
            native->BindlessDepthOnlyReflection = candidate.Program.BindlessDepthOnlyReflection;
            uint32_t maxNonPushSpace = 0u;
            bool hasPush = false;
            for (const auto& r : native->BindlessDepthOnlyReflection.Resources) {
                if (r.Type == RHI::RHIResourceType::ConstantBuffer && r.Name == "BindlessGraphPushConstants") {
                    hasPush = true;
                    continue;
                }
                maxNonPushSpace = std::max(maxNonPushSpace, r.Space + 1u);
            }
            const uint32_t blDepthSpace = hasPush ? std::max(10u, maxNonPushSpace) : maxNonPushSpace;
            native->BindlessDepthOnlyLayoutDescription =
                native->BindlessDepthOnlyReflection.BuildPipelineLayoutDesc(blDepthSpace);
            auto& bindlessReg = RHI::RHIBindlessRegistry::Get();
            const RHI::BindlessTierBudget depthBudget = bindlessReg.IsInitialized()
                ? bindlessReg.GetTierBudget()
                : RHI::RHIBindlessRegistry::EvaluateTierBudget(device.GetCapabilities());
            if (depthBudget.Supported) {
                for (auto& set : native->BindlessDepthOnlyLayoutDescription.DescriptorSets) {
                    if (set.RegisterSpace == 9u) {
                        std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
                        RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(
                            depthBudget, s9Ranges, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER);
                        set.Ranges.assign(s9Ranges.begin(), s9Ranges.end());
                    }
                }
                if (ComputeAutoPipelineLayoutRootDwords(native->BindlessDepthOnlyLayoutDescription) <= 64u &&
                    native->BindlessDepthOnlyLayoutDescription.DescriptorSets.size() <= 7u) {
                    auto blDepthLayout = std::make_shared<RHI::RHIPipelineLayout>();
                    if (blDepthLayout->Init(native->BindlessDepthOnlyLayoutDescription)) {
                        native->BindlessDepthOnlyPipelineLayout = std::move(blDepthLayout);
                        native->HasBindlessDepthOnlyPass = true;
                    }
                }
            }
        }
    }
    if(candidate.Program.ParticleBillboardVertex.IsValid() && candidate.Program.ParticleFragment.IsValid()) {
        native->ParticleBillboardVSBytecode=candidate.Program.ParticleBillboardVertex;
        native->ParticleRibbonVSBytecode=candidate.Program.ParticleRibbonVertex;
        native->ParticleMeshVSBytecode=candidate.Program.ParticleMeshVertex;
        native->ParticlePSBytecode=candidate.Program.ParticleFragment;
        native->ParticleReactivePSBytecode=candidate.Program.ParticleReactiveFragment;
        native->ParticleNormalPSBytecode=candidate.Program.ParticleNormalFragment;
        native->ParticleBillboardReflection=candidate.Program.ParticleBillboardReflection;
        native->ParticleRibbonReflection=candidate.Program.ParticleRibbonReflection;
        native->ParticleMeshReflection=candidate.Program.ParticleMeshReflection;
        native->HasParticleBillboardPass=true;
        native->HasParticleRibbonPass=candidate.Program.ParticleRibbonVertex.IsValid();
        native->HasParticleMeshPass=candidate.Program.ParticleMeshVertex.IsValid();
        native->HasParticleNormalPass=candidate.Program.ParticleNormalFragment.IsValid();
        auto sameParticleLayout=[&](const RHI::RHIShaderReflection& a,const RHI::RHIShaderReflection& b) {
            if(a.Resources.size()!=b.Resources.size()) return false;
            for(size_t i=0;i<a.Resources.size();++i) {
                const auto& ra=a.Resources[i]; const auto& rb=b.Resources[i];
                if(ra.Type!=rb.Type || ra.Space!=rb.Space || ra.BindPoint!=rb.BindPoint || ra.BindCount!=rb.BindCount ||
                   (RHI::RHIShaderCompiler::StageToNRI(ra.Stage)|ra.AdditionalStages)!=(RHI::RHIShaderCompiler::StageToNRI(rb.Stage)|rb.AdditionalStages))
                    return false;
            }
            return true;
        };
        auto buildParticleLayout=[&](const RHI::RHIShaderReflection& refl,
                                     const RHI::RHIShaderReflection* prevRefl,
                                     const std::shared_ptr<RHI::RHIPipelineLayout>& prevLayout,
                                     RHI::RHIAutoPipelineLayout& outAutoDesc,
                                     std::shared_ptr<RHI::RHIPipelineLayout>& outLayout) -> bool {
            uint32_t rootSpace=0;
            for(const auto& r:refl.Resources) rootSpace=std::max(rootSpace,r.Space+1);
            outAutoDesc=refl.BuildPipelineLayoutDesc(rootSpace);
            if(!outAutoDesc.RootConstants.empty())
                return Fail(error,"MG_RELOAD_LAYOUT","Particle graph cbuffers must use descriptors",{},"Layout");
            if(outAutoDesc.DescriptorSets.size()>7u)
                return Fail(error,"MG_RELOAD_LAYOUT","Particle graph descriptor set count exceeds Vulkan/D3D12 budget (7)",{},"Layout");
            if(ComputeAutoPipelineLayoutRootDwords(outAutoDesc)>64u)
                return Fail(error,"MG_RELOAD_LAYOUT","Particle graph root signature exceeds 64 DWORD budget",{},"Layout");
            if(previousReady && previousReady->DeviceEpoch==candidate.DeviceEpoch && prevRefl && prevLayout &&
               prevLayout->IsValid() && sameParticleLayout(*prevRefl, refl)) {
                outLayout=prevLayout;
            } else {
                outLayout=std::make_shared<RHI::RHIPipelineLayout>();
                if(!outLayout->Init(outAutoDesc))
                    return Fail(error,"MG_RELOAD_LAYOUT","Native particle graph layout creation failed",{},"Layout");
            }
            return true;
        };
        const auto* prevNative = (previousReady && previousReady->Native) ? previousReady->Native.get() : nullptr;
        if(!buildParticleLayout(candidate.Program.ParticleBillboardReflection,
                prevNative ? &previousReady->Program.ParticleBillboardReflection : nullptr,
                prevNative ? prevNative->ParticleBillboardPipelineLayout : nullptr,
                native->ParticleBillboardLayoutDescription, native->ParticleBillboardPipelineLayout))
            return false;
        if(!CreateCustomMaterialParticlePipeline(*native, VFXBlendMode::AlphaBlend,
                candidate.Target.Color, candidate.Target.Depth, candidate.Target.Samples, false, VFXGeometryMode::Billboard))
            return Fail(error,"MG_RELOAD_PIPELINE","Native particle billboard pipeline validation failed",{},"NativePipeline");
        if(native->HasParticleRibbonPass) {
            if(!buildParticleLayout(candidate.Program.ParticleRibbonReflection,
                    prevNative ? &previousReady->Program.ParticleRibbonReflection : nullptr,
                    prevNative ? prevNative->ParticleRibbonPipelineLayout : nullptr,
                    native->ParticleRibbonLayoutDescription, native->ParticleRibbonPipelineLayout))
                return false;
            if(!CreateCustomMaterialParticlePipeline(*native, VFXBlendMode::AlphaBlend,
                    candidate.Target.Color, candidate.Target.Depth, candidate.Target.Samples, false, VFXGeometryMode::Ribbon))
                return Fail(error,"MG_RELOAD_PIPELINE","Native particle ribbon pipeline validation failed",{},"NativePipeline");
        }
        if(native->HasParticleMeshPass) {
            if(!buildParticleLayout(candidate.Program.ParticleMeshReflection,
                    prevNative ? &previousReady->Program.ParticleMeshReflection : nullptr,
                    prevNative ? prevNative->ParticleMeshPipelineLayout : nullptr,
                    native->ParticleMeshLayoutDescription, native->ParticleMeshPipelineLayout))
                return false;
            if(!CreateCustomMaterialParticlePipeline(*native, VFXBlendMode::AlphaBlend,
                    candidate.Target.Color, candidate.Target.Depth, candidate.Target.Samples, false, VFXGeometryMode::Mesh))
                return Fail(error,"MG_RELOAD_PIPELINE","Native particle mesh pipeline validation failed",{},"NativePipeline");
        }
    }
    native->UsesDisplacement = candidate.Program.Graph.UsesDisplacement;
    native->DisplacementMagnitudeHint = candidate.Program.Graph.DisplacementMagnitudeHint;
    native->DisplacementCenterHint = candidate.Program.Graph.DisplacementCenterHint;
    // Compute shading runs after visibility has selected a winner. Conservative
    // depth needs the forward raster pass so a recessed surface can reveal geometry.
    if (!candidate.Program.Graph.WritesPixelDepthOffset &&
        candidate.Program.VisMaterialEvalEligibility.Eligible &&
        candidate.Program.VisMaterialEvalCS.IsValid() &&
        candidate.Program.VisMaterialEvalLayoutHash32 != 0u) {
        native->VisMaterialEvalCSBytecode = candidate.Program.VisMaterialEvalCS;
        native->VisMaterialEvalLayoutHash = candidate.Program.VisMaterialEvalLayoutHash;
        native->VisMaterialEvalLayoutHash32 = candidate.Program.VisMaterialEvalLayoutHash32;
        native->VisMaterialEvalParamPayloadBytes = candidate.Program.VisMaterialEvalGraph.ComputeParamPayloadBytes;
        native->VisMaterialEvalParamLayout = candidate.Program.VisMaterialEvalGraph.ComputeParamLayout;
        native->HasVisMaterialEvalPass = true;
        if (candidate.Program.HasVisWPO && candidate.Program.VisWPORasterVS.IsValid()) {
            native->VisWPORasterVSBytecode = candidate.Program.VisWPORasterVS;
            native->VisWPOMeshMSBytecode = candidate.Program.VisWPOMeshMS;
            native->VisStage1ExtractWPOCSBytecode = candidate.Program.VisStage1ExtractWPOCS;
            native->VSMWPORasterVSBytecode = candidate.Program.VSMWPORasterVS;
            native->VSMWPOMeshMSBytecode = candidate.Program.VSMWPOMeshMS;
            native->HasVisWPOPass = true;
        }
        if (candidate.Program.HasVisCutout && candidate.Program.VisCutoutGraphPS.IsValid()) {
            native->VisCutoutGraphPSBytecode = candidate.Program.VisCutoutGraphPS;
            native->VisCutoutMeshGraphPSBytecode = candidate.Program.VisCutoutMeshGraphPS;
            native->HasVisCutoutPass = true;
        }
    }
    if(resolveCpuResources) {
        std::vector<std::string> symbols;
        for(const auto& texture:candidate.Program.BindingPlan.Textures)symbols.push_back(texture.ResourceName);
        const std::span<const std::string> live(symbols);
        if(!MaterialGraphResources::Resolve(document,candidate.Program.Graph,candidate.Resources,error,&live))return false;
    }
    return UploadNativeResources(document,candidate,previousReady,error);
}

MaterialGraphRuntime::MaterialGraphRuntime(uint64_t identity, MaterialGraphTarget target, size_t shaderCapacity)
    : m_Identity(identity),m_Target(target),m_ShaderCapacity(shaderCapacity) {}

bool MaterialGraphRuntime::Reload(std::string_view source, const MaterialNodeRegistry& definitions, const MaterialHLSLRegistry& lowerings) {
    MaterialGraphDocument document;
    if(!MaterialGraph::Parse(source,document,&m_Diagnostic,definitions))return false;
    return Reload(document,definitions,lowerings);
}

bool MaterialGraphRuntime::Reload(const MaterialGraphDocument& document, const MaterialNodeRegistry& definitions,
                                 const MaterialHLSLRegistry& lowerings) {
    m_Diagnostic={};
    if(!m_Identity || document.Identity!=m_Identity)return Fail(&m_Diagnostic,"MG_RELOAD_IDENTITY","Document identity differs from this material runtime");
    try {
        auto candidate=std::make_shared<MaterialGraphReadyGeneration>();
        candidate->Target=m_Target;
        auto& program=candidate->Program;
        if(!MaterialGraphProgram::Prepare(document,m_Target.Format,program,&m_Diagnostic,definitions,lowerings,m_Target.Compiler,m_Target.Backend))return false;
        const auto code=m_Shaders.find(program.ShaderKey);
        if(code!=m_Shaders.end()) {
            ++m_Stats.ShaderCacheHits;
            program.Vertex=code->second.Vertex;program.SkinnedVertex=code->second.SkinnedVertex;
            program.ParticleBillboardVertex=code->second.ParticleBillboardVertex;
            program.ParticleRibbonVertex=code->second.ParticleRibbonVertex;
            program.ParticleMeshVertex=code->second.ParticleMeshVertex;
            program.Fragment=code->second.Fragment;program.NormalFragment=code->second.NormalFragment;
            program.ReflectionFragment=code->second.ReflectionFragment;program.SSSFragment=code->second.SSSFragment;
            program.ReflectionSSSFragment=code->second.ReflectionSSSFragment;
            program.ReceiverPrepFragment=code->second.ReceiverPrepFragment;
            program.ParticleFragment=code->second.ParticleFragment;
            program.ParticleReactiveFragment=code->second.ParticleReactiveFragment;
            program.ParticleNormalFragment=code->second.ParticleNormalFragment;
            program.BindlessVertex=code->second.BindlessVertex;
            program.BindlessIndirectVertex=code->second.BindlessIndirectVertex;
            program.BindlessFragment=code->second.BindlessFragment;
            program.BindlessNormalFragment=code->second.BindlessNormalFragment;
            program.BindlessReflectionFragment=code->second.BindlessReflectionFragment;
            program.BindlessSSSFragment=code->second.BindlessSSSFragment;
            program.BindlessReflectionSSSFragment=code->second.BindlessReflectionSSSFragment;
            program.BindlessReceiverPrepFragment=code->second.BindlessReceiverPrepFragment;
            program.BindlessDepthOnlyFragment=code->second.BindlessDepthOnlyFragment;
            program.VisMaterialEvalCS=code->second.VisMaterialEvalCS;
            program.VisWPORasterVS=code->second.VisWPORasterVS;
            program.VisWPOMeshMS=code->second.VisWPOMeshMS;
            program.VisStage1ExtractWPOCS=code->second.VisStage1ExtractWPOCS;
            program.VisCutoutGraphPS=code->second.VisCutoutGraphPS;
            program.VisCutoutMeshGraphPS=code->second.VisCutoutMeshGraphPS;
            program.VSMWPORasterVS=code->second.VSMWPORasterVS;
            program.VSMWPOMeshMS=code->second.VSMWPOMeshMS;
            program.HasVisWPO=code->second.HasVisWPO;
            program.HasVisCutout=code->second.HasVisCutout;
            program.Reflection=code->second.Reflection;program.SkinnedReflection=code->second.SkinnedReflection;
            program.ReceiverPrepReflection=code->second.ReceiverPrepReflection;
            program.SkinnedReceiverPrepReflection=code->second.SkinnedReceiverPrepReflection;
            program.ParticleBillboardReflection=code->second.ParticleBillboardReflection;
            program.ParticleRibbonReflection=code->second.ParticleRibbonReflection;
            program.ParticleMeshReflection=code->second.ParticleMeshReflection;
            program.BindlessReflection=code->second.BindlessReflection;
            program.BindlessReceiverPrepReflection=code->second.BindlessReceiverPrepReflection;
            program.BindlessDepthOnlyReflection=code->second.BindlessDepthOnlyReflection;
            program.VisMaterialEvalReflection=code->second.VisMaterialEvalReflection;
        } else {
            ++m_Stats.ShaderCompiles;
            if(!MaterialGraphProgram::CompilePrepared(document,program,&m_Diagnostic))return false;
        }
        if(!MaterialGraphProgram::Finalize(program,&m_Diagnostic))return false;
        candidate->PipelineKey=BuildPipelineKey(program,m_Target);
        candidate->ID=CustomProgramCache::AllocateGenerationID();
        if(m_Target.Native) {
            if(!FinalizeNativeGeneration(document,*candidate,m_Ready.get(),true,&m_Diagnostic,&m_Stats.LayoutBuilds))return false;
        }
        // Cache only successful complete candidates; stale value/resource metadata is
        // never reused from the code cache. A zero capacity explicitly disables it.
        if(code==m_Shaders.end() && m_ShaderCapacity) {
            while(m_Shaders.size()>=m_ShaderCapacity){m_Shaders.erase(m_ShaderOrder.front());m_ShaderOrder.pop_front();}
            m_ShaderOrder.push_back(program.ShaderKey);
            m_Shaders.emplace(program.ShaderKey,ShaderCode{
                program.Vertex,program.SkinnedVertex,program.ParticleBillboardVertex,
                program.ParticleRibbonVertex,program.ParticleMeshVertex,
                program.Fragment,program.NormalFragment,program.ReflectionFragment,program.SSSFragment,
                program.ReflectionSSSFragment,program.ReceiverPrepFragment,
                program.ParticleFragment,program.ParticleReactiveFragment,program.ParticleNormalFragment,
                program.BindlessVertex,program.BindlessIndirectVertex,program.BindlessFragment,program.BindlessNormalFragment,
                program.BindlessReflectionFragment,program.BindlessSSSFragment,program.BindlessReflectionSSSFragment,
                program.BindlessReceiverPrepFragment,program.BindlessDepthOnlyFragment,
                program.VisMaterialEvalCS,program.VisWPORasterVS,program.VisWPOMeshMS,program.VisStage1ExtractWPOCS,
                program.VisCutoutGraphPS,program.VisCutoutMeshGraphPS,program.VSMWPORasterVS,program.VSMWPOMeshMS,
                program.HasVisWPO,program.HasVisCutout,
                program.Reflection,program.SkinnedReflection,program.ReceiverPrepReflection,program.SkinnedReceiverPrepReflection,
                program.ParticleBillboardReflection,program.ParticleRibbonReflection,program.ParticleMeshReflection,
                program.BindlessReflection,program.BindlessReceiverPrepReflection,program.BindlessDepthOnlyReflection,
                program.VisMaterialEvalReflection});
        }
        if(m_Ready && m_Ready->PipelineKey==candidate->PipelineKey && m_Ready->DeviceEpoch==candidate->DeviceEpoch &&
           m_Ready->Resources.Key==candidate->Resources.Key &&
           (!candidate->Native || !m_Ready->Native || m_Ready->Native->BindlessInitGeneration==candidate->Native->BindlessInitGeneration) &&
           m_Ready->Program.Graph.SemanticKey==program.Graph.SemanticKey && SameSchema(m_Ready->Program.ParameterSchema,program.ParameterSchema))return true;
        // No candidate is mutable through the published interface.
        m_Ready=std::move(candidate);return true;
    } catch(const std::exception& failure) {
        return Fail(&m_Diagnostic,"MG_RELOAD",failure.what());
    }
}

bool MaterialGraphRuntime::CompileProgramForAsync(const MaterialGraphDocument& document,
                                                  const MaterialGraphTarget& target,
                                                  CompiledMaterialGraphProgram& outProgram,
                                                  MaterialGraphDiagnostic* outDiagnostic,
                                                  const MaterialNodeRegistry& definitions,
                                                  const MaterialHLSLRegistry& lowerings) {
    try {
        outProgram = {};
        if (!MaterialGraphProgram::Prepare(
                document, target.Format, outProgram, outDiagnostic,
                definitions, lowerings, target.Compiler, target.Backend)) {
            return false;
        }
        if (!MaterialGraphProgram::CompilePrepared(document, outProgram, outDiagnostic)) {
            return false;
        }
        return MaterialGraphProgram::Finalize(outProgram, outDiagnostic);
    } catch (const std::exception& failure) {
        return Fail(outDiagnostic, "MG_ASYNC_COMPILE", failure.what());
    }
}

bool MaterialGraphRuntime::CommitAsyncProgram(const MaterialGraphDocument& document,
                                              CompiledMaterialGraphProgram&& compiledProgram) {
    m_Diagnostic = {};
    if (!m_Identity || document.Identity != m_Identity) {
        return Fail(&m_Diagnostic, "MG_RELOAD_IDENTITY", "Document identity differs from this material runtime");
    }
    try {
        auto candidate = std::make_shared<MaterialGraphReadyGeneration>();
        candidate->Target = m_Target;
        candidate->Program = std::move(compiledProgram);
        auto& program = candidate->Program;
        ++m_Stats.ShaderCompiles;
        candidate->PipelineKey = BuildPipelineKey(program, m_Target);
        candidate->ID = CustomProgramCache::AllocateGenerationID();
        if (m_Target.Native) {
            if (!FinalizeNativeGeneration(document, *candidate, m_Ready.get(), true, &m_Diagnostic, &m_Stats.LayoutBuilds)) {
                return false;
            }
        }
        if (m_ShaderCapacity && m_Shaders.find(program.ShaderKey) == m_Shaders.end()) {
            while (m_Shaders.size() >= m_ShaderCapacity) {
                m_Shaders.erase(m_ShaderOrder.front());
                m_ShaderOrder.pop_front();
            }
            m_ShaderOrder.push_back(program.ShaderKey);
            m_Shaders.emplace(program.ShaderKey, ShaderCode{
                program.Vertex, program.SkinnedVertex, program.ParticleBillboardVertex,
                program.ParticleRibbonVertex, program.ParticleMeshVertex,
                program.Fragment, program.NormalFragment, program.ReflectionFragment, program.SSSFragment,
                program.ReflectionSSSFragment, program.ReceiverPrepFragment,
                program.ParticleFragment, program.ParticleReactiveFragment, program.ParticleNormalFragment,
                program.BindlessVertex, program.BindlessIndirectVertex, program.BindlessFragment, program.BindlessNormalFragment,
                program.BindlessReflectionFragment, program.BindlessSSSFragment, program.BindlessReflectionSSSFragment,
                program.BindlessReceiverPrepFragment, program.BindlessDepthOnlyFragment,
                program.VisMaterialEvalCS, program.VisWPORasterVS, program.VisWPOMeshMS, program.VisStage1ExtractWPOCS,
                program.VisCutoutGraphPS, program.VisCutoutMeshGraphPS, program.VSMWPORasterVS, program.VSMWPOMeshMS,
                program.HasVisWPO, program.HasVisCutout,
                program.Reflection, program.SkinnedReflection, program.ReceiverPrepReflection, program.SkinnedReceiverPrepReflection,
                program.ParticleBillboardReflection, program.ParticleRibbonReflection, program.ParticleMeshReflection,
                program.BindlessReflection, program.BindlessReceiverPrepReflection, program.BindlessDepthOnlyReflection,
                program.VisMaterialEvalReflection});
        }
        if (m_Ready && m_Ready->PipelineKey == candidate->PipelineKey && m_Ready->DeviceEpoch == candidate->DeviceEpoch &&
            m_Ready->Resources.Key == candidate->Resources.Key &&
            (!candidate->Native || !m_Ready->Native || m_Ready->Native->BindlessInitGeneration == candidate->Native->BindlessInitGeneration) &&
            m_Ready->Program.Graph.SemanticKey == program.Graph.SemanticKey &&
            SameSchema(m_Ready->Program.ParameterSchema, program.ParameterSchema)) {
            return true;
        }
        m_Ready = std::move(candidate);
        return true;
    } catch (const std::exception& failure) {
        return Fail(&m_Diagnostic, "MG_COMMIT_ASYNC", failure.what());
    }
}

ShaderSurfaceResult MaterialGraphRuntime::ResolveSurface(const MaterialGraphReadyGeneration& generation,
    const ResolvedSurface& baseSurface,
    const MaterialGraphInstance& instance, const EngineMaterialValues& view,
    std::span<const RenderProceduralTextureOverride> textureOverrides,
    std::span<const RenderGraphTextureOverride> instanceTextureOverrides) {
    if (!generation.ID || generation.Program.ShaderKey.empty())
        return MaterialBindingError{"GraphSurfaceGeneration", {}, {}, "Graph surface requires a published program generation"};
    if (generation.Target.Native && (!generation.Native || !RHI::RHIDevice::Get().CanSubmit() ||
        generation.DeviceEpoch != RHI::RHIDevice::Get().GetEpoch()))
        return MaterialBindingError{"GraphSurfaceEpoch", {}, {}, "Graph surface belongs to an unavailable native device epoch"};
    std::vector<ShaderPropertyInstance> properties;
    MaterialGraphDiagnostic error;
    if (!instance.Resolve(generation.Program, properties, &error))
        return MaterialBindingError{error.Code, {}, error.Field, error.Message};

    ResolvedSurface base = baseSurface;
    base.Surface = Surface(generation.Program.SurfaceType);
    base.Cull = Cull(generation.Program.CullMode);
    base.DepthWrite = generation.Program.DepthWrite;
    base.Evaluation = SurfaceEvaluation::BuiltIn;
    if (!base.Generation) base.Generation = 1;

    auto result = ResolveShaderSurface(base,
        SurfaceEvaluation::MaterialGraph, generation.ID, generation.Program.BindingPlan, view, properties);
    if (auto* surface = std::get_if<ResolvedShaderSurface>(&result)) {
        surface->Surface.EnablePOMPixelDepthOffset = generation.Program.Graph.WritesPixelDepthOffset;
        surface->Surface.RefractionEnabled = generation.Program.Graph.UsesRefraction;
        surface->Surface.SubsurfaceEnabled = generation.Program.Graph.UsesSubsurface;
        surface->Surface.AbsorptionEnabled = generation.Program.Graph.UsesAbsorptionOrDispersion;
        if (!generation.Program.Graph.Warnings.empty()) {
            for (const auto& warning : generation.Program.Graph.Warnings) {
                if (warning.Code == "MG_UNSUPPORTED_OPAQUE_ABSORPTION") {
                    surface->Surface.UnsupportedFeatures |= static_cast<uint32_t>(SurfaceFeature::Absorption);
                } else if (warning.Code == "MG_UNSUPPORTED_OPAQUE_DISPERSION") {
                    surface->Surface.UnsupportedFeatures |= static_cast<uint32_t>(SurfaceFeature::Dispersion);
                } else if (warning.Code == "MG_UNSUPPORTED_OPAQUE_REFRACTION") {
                    surface->Surface.UnsupportedFeatures |= static_cast<uint32_t>(SurfaceFeature::Refraction);
                }
            }
            surface->Surface.Fallback = true;
            if (surface->Surface.Diagnostic.empty()) {
                surface->Surface.Diagnostic = generation.Program.Graph.Warnings.front().Code + ": " +
                    generation.Program.Graph.Warnings.front().Message;
            }
        }
        std::array<uint64_t, 16> overriddenNodeIDs{};
        size_t overriddenNodeCount = 0u;
        std::vector<uint64_t> overflowOverriddenNodeIDs;
        auto containsOverridden = [&](uint64_t nodeID) -> bool {
            for (size_t idx = 0u; idx < overriddenNodeCount; ++idx) {
                if (overriddenNodeIDs[idx] == nodeID) return true;
            }
            return std::find(overflowOverriddenNodeIDs.begin(), overflowOverriddenNodeIDs.end(), nodeID) != overflowOverriddenNodeIDs.end();
        };
        auto insertOverridden = [&](uint64_t nodeID) {
            if (containsOverridden(nodeID)) return;
            if (overriddenNodeCount < overriddenNodeIDs.size()) {
                overriddenNodeIDs[overriddenNodeCount++] = nodeID;
            } else {
                overflowOverriddenNodeIDs.push_back(nodeID);
            }
        };
        std::array<std::shared_ptr<const RHI::RHITexture>, 16> inlineTextures{};
        std::vector<std::shared_ptr<const RHI::RHITexture>> overflowTextures;
        for (auto& texture : surface->Textures) {
            for (const auto& native : generation.Textures) {
                if (texture.Address == native.Address) {
                    texture.IsTextureArray = texture.IsTextureArray || native.IsTextureArray;
                    if (texture.SlotName.empty()) {
                        texture.SlotName = native.SlotName;
                    }
                    texture.FallbackNative = native.Texture;
                    texture.Native = native.Texture;

                    std::string hlslParamName;
                    uint64_t hlslNodeId = 0ull;
                    for (const auto& graphTex : generation.Program.Graph.Textures) {
                        if (graphTex.TextureSymbol == native.Symbol ||
                            (!texture.SlotName.empty() && graphTex.SlotName == texture.SlotName)) {
                            hlslParamName = graphTex.ParameterName;
                            hlslNodeId = graphTex.NodeID;
                            break;
                        }
                    }

                    // Keep the authored parameter through binding. Generated texture
                    // symbols alone cannot identify HeightMap for dicing or shadows.
                    if (texture.SlotName.empty()) texture.SlotName = hlslParamName;
                    for (const auto& iov : instanceTextureOverrides) {
                        if (!iov.ParameterName.empty() && !iov.TexturePath.empty() &&
                            (iov.ParameterName == texture.SlotName ||
                             iov.ParameterName == native.Symbol ||
                             (!hlslParamName.empty() && iov.ParameterName == hlslParamName))) {
                            texture.ResolvedPath = iov.TexturePath;
                            texture.Native.reset();
                            if (hlslNodeId != 0ull) {
                                insertOverridden(hlslNodeId);
                            }
                            uint64_t pathHash = 14695981039346656037ull;
                            for (unsigned char c : iov.TexturePath) {
                                pathHash = (pathHash ^ c) * 1099511628211ull;
                            }
                            surface->Surface.Generation =
                                (surface->Surface.Generation ^ (pathHash + iov.ContentRevision + 0x9e3779b97f4a7c15ull)) * 1099511628211ull;
                            if (!surface->Surface.Generation) surface->Surface.Generation = 1;
                            break;
                        }
                    }

                    for (const auto& ov : textureOverrides) {
                        if (ov.Texture && ov.Texture->IsValid() && !ov.SlotName.empty() &&
                            (ov.SlotName == texture.SlotName || ov.SlotName == native.Symbol)) {
                            texture.Native = ov.Texture;
                            if (hlslNodeId != 0ull) {
                                insertOverridden(hlslNodeId);
                            }
                            surface->Surface.Generation =
                                (surface->Surface.Generation ^ (ov.ContentRevision + 0x9e3779b97f4a7c15ull)) * 1099511628211ull;
                            if (!surface->Surface.Generation) {
                                surface->Surface.Generation = 1;
                            }
                            break;
                        }
                    }
                    break;
                }
            }
        }
        for (const auto& warning : generation.Resources.Warnings) {
            if (warning.Code == "MG_TEXTURE_FALLBACK" &&
                warning.NodeID != 0ull &&
                containsOverridden(warning.NodeID)) {
                continue;
            }
            surface->Surface.Fallback = true;
            if (surface->Surface.Diagnostic.empty()) {
                surface->Surface.Diagnostic = warning.Code + ": " + warning.Message;
            }
            break;
        }
        if (generation.Target.Native) {
            const bool allBound = std::all_of(surface->Textures.begin(), surface->Textures.end(),
                [](const TextureRequest& t) { return t.Native && t.Native->IsValid(); });
            if (allBound) {
                std::span<std::shared_ptr<const RHI::RHITexture>> texSpan;
                if (surface->Textures.size() <= inlineTextures.size()) {
                    for (size_t i = 0; i < surface->Textures.size(); ++i) inlineTextures[i] = surface->Textures[i].Native;
                    texSpan = std::span<std::shared_ptr<const RHI::RHITexture>>(inlineTextures.data(), surface->Textures.size());
                } else {
                    overflowTextures.reserve(surface->Textures.size());
                    for (const auto& t : surface->Textures) overflowTextures.push_back(t.Native);
                    texSpan = overflowTextures;
                }
                if (!FinalizeSurfaceTextureBindings(surface->Surface, texSpan, surface->Textures, surface->Surface.TextureFlags))
                    return MaterialBindingError{"GraphSurfaceTexture", {}, {}, surface->Surface.Diagnostic};
            }
        }
    }
    return result;
}

ShaderSurfaceResult MaterialGraphRuntime::ResolveSurface(const MaterialGraphReadyGeneration& generation,
    const MaterialGraphInstance& instance, const EngineMaterialValues& view) {
    RHI::RHIMaterialDesc desc;
    desc.SurfaceType = Surface(generation.Program.SurfaceType);
    desc.CullMode = Cull(generation.Program.CullMode);
    desc.DepthWrite = generation.Program.DepthWrite;
    return ResolveSurface(generation, MaterialResolver::Resolve(RHI::RHIMaterial(desc)), instance, view);
}

nri::Pipeline* MaterialGraphRuntime::GetPipeline(const MaterialGraphReadyGeneration& generation) {
    const auto& device=RHI::RHIDevice::Get();
    if(!generation.Native || !device.CanSubmit() || generation.DeviceEpoch!=device.GetEpoch())return nullptr;
    return CreateCustomMaterialPipeline(*generation.Native,generation.Target.Color,generation.Target.Depth,generation.Target.Samples,
        Surface(generation.Program.SurfaceType),Cull(generation.Program.CullMode),generation.Program.DepthWrite);
}

void MaterialGraphRuntime::Clear() {m_Ready.reset();m_Shaders.clear();m_ShaderOrder.clear();m_Diagnostic={};}
}
