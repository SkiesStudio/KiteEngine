#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/RHI/RHIShaderCache.hpp>
#include <Kite/Path.hpp>
#include <algorithm>
#include <map>
#include <set>
#include <mutex>

namespace Kite {
namespace Detail {
    ShaderPrewarmResult PrewarmImpl(const ShaderPrewarmRequest& request, bool openWorldOnly);

    bool IsOpenWorldShader(std::string_view file) {
        return file == "GPUFrustumLODCull.hlsl" || file == "GPUClusterCull.hlsl" ||
            file == "BVHTraverseLevel.hlsl" || file == "CascadedShadowDepth.hlsl" ||
            file == "ForwardPBR.hlsl" || file.starts_with("VSM") ||
            file.starts_with("VisBuffer") || file == "VisMaterialEvaluate.hlsl";
    }
}

bool ShaderPrewarmer::AuditM50OpenWorldShaders(const std::filesystem::path& directory,
                                              std::vector<M37ShaderAuditIssue>& issues,
                                              const std::unordered_set<std::string>* shipped) {
    // Use production descriptors (including macro families and backend-specific caps).
    // Do not silently inherit optional prewarm fallbacks in the release audit.
    static std::mutex lock;
    std::scoped_lock guard(lock);
    issues.clear();
    ShaderPrewarmRequest request;
    request.ShaderDirectory = directory;
    request.StrictEngineInventory = true;
    if (directory.empty() || !std::filesystem::is_directory(directory)) {
        issues.push_back({PathToUtf8(directory),"","missing_shader","Set the engine shader directory"});
        return false;
    }
    auto result = Detail::PrewarmImpl(request,true);
    if (!result.Success) {
        issues.push_back({PathToUtf8(directory),"","prewarm_compile_failed",result.ErrorMessage});
        return false;
    }
    std::map<std::pair<std::string,std::string>,unsigned> compiled;
    std::map<std::pair<std::string,std::string>,unsigned> required{
        {{"GPUFrustumLODCull.hlsl","EvaluateAndBlockScanCS"},3},
        {{"BVHTraverseLevel.hlsl","CSSeedRootQueue"},25},
        {{"BVHTraverseLevel.hlsl","ClusterDAGInstancePreCullCS"},25}
    };
    std::set<std::string> seen;
    for (const auto& file : result.Artifacts) {
        if (!seen.insert(file.VirtualPath).second) continue;
        RHI::CookedShaderMetadata meta;
        RHI::RHIShaderBytecode bytes;
        RHI::RHIShaderReflection reflection;
        std::string why;
        if (!RHI::CookedShaderCodec::Deserialize(file.Bytes,meta,bytes,reflection,&why) ||
            !bytes.IsValid() || meta.ContentKey != file.ContentKey ||
            meta.Format != (file.BackendTag=="dx12" ? RHI::RHIShaderFormat::DXIL : RHI::RHIShaderFormat::SPIRV)) {
            issues.push_back({file.Label,"","format_mismatch","Recook shader bytecode and reflection. " + why});
            continue;
        }
        const auto key = std::make_pair(meta.SourcePath,meta.EntryPoint);
        compiled[key] |= file.BackendTag == "dx12" ? 1u : 2u;
        if (shipped && !shipped->contains(file.VirtualPath))
            issues.push_back({meta.SourcePath,meta.EntryPoint,"prewarm_artifact_missing","Package " + file.VirtualPath});
        if (file.BackendTag == "dx12") {
            uint32_t cost = EstimateD3D12RootSignatureDwords(reflection);
            if (cost > 64) issues.push_back({meta.SourcePath,meta.EntryPoint,"root_signature_overflow",
                                            "Reduce the root signature to 64 DWORDs",cost});
        }
        if (required.contains(key)) {
            auto* binding = reflection.FindResource("g_CullMeta");
            if (!binding || binding->BindPoint != required.at(key) || binding->Space != 8 ||
                binding->BindCount != 1 || binding->Type != RHI::RHIResourceType::StructuredBuffer)
                issues.push_back({meta.SourcePath,meta.EntryPoint,"invalid_binding",
                    "Restore g_CullMeta at t" + std::to_string(required.at(key)) + " space8 for " + file.BackendTag});
        }
    }
    for (auto& [key,slot] : required) compiled.try_emplace(key);
    for (auto key : {std::pair{"BVHTraverseLevel.hlsl","CSInstancePrefix"},
                     {"BVHTraverseLevel.hlsl","CSInstanceScatter"},
                     {"BVHTraverseLevel.hlsl","CSSeedPhase2Queue"},
                     {"BVHTraverseLevel.hlsl","CSBVHTraverseLevel"},
                     {"BVHTraverseLevel.hlsl","CSPrepareIndirectArgs"},
                     {"VSMClusterCull.hlsl","CSTraverseBVHLevel"},
                     {"VSMClusterRasterHW.hlsl","VSFallbackMain"},
                     {"VisBufferRaster.hlsl","VSIndirectMain"},
                     {"VisBufferMeshShader.hlsl","MSMain"},
                     {"VisMaterialEvaluate.hlsl","CSMain"},
                     {"ForwardPBR.hlsl","VSMainIndirectArena"}})
        compiled.try_emplace(key);
    for (auto& [key,mask] : compiled)
        if (mask != 3) issues.push_back({key.first,key.second,"missing_variant","Prewarm this stage for both DXIL and SPIR-V"});
    return issues.empty() && !result.Artifacts.empty();
}
}
