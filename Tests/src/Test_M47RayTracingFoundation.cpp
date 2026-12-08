#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectRenderSettingsSync.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RayTracingData.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderCapabilities.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <filesystem>
#include <Kite/RHI/RHIAccelerationStructure.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

    using namespace Kite;

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    bool ContainsSubstr(const std::vector<std::string>& items, std::string_view needle) {
        for (const auto& s : items) {
            if (s.find(needle) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    const char* kRayQueryComputeHLSL = R"(
RaytracingAccelerationStructure g_TLAS : register(t0, space0);
[[vk::image_format("rgba8")]]
RWTexture2D<unorm float4> g_Output : register(u0, space1);

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    uint width = 0, height = 0;
    g_Output.GetDimensions(width, height);
    if (tid.x >= width || tid.y >= height) return;

    float2 uv = (float2(tid.xy) + 0.5f) / float2(width, height);
    float3 origin = float3(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, 0.0f);

    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = float3(0.0f, 0.0f, 1.0f);
    ray.TMin = 0.01f;
    ray.TMax = 10.0f;

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(g_TLAS, RAY_FLAG_NONE, 0xFF, ray);
    q.Proceed();

    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        float2 bary = q.CommittedTriangleBarycentrics();
        float w = saturate(1.0f - bary.x - bary.y);
        g_Output[tid.xy] = float4(w, bary.x, bary.y, 1.0f);
    } else {
        g_Output[tid.xy] = float4(0.0f, 0.0f, 0.25f, 1.0f);
    }
}
)";

    const char* kRayTracingLibraryHLSL = R"(
RaytracingAccelerationStructure g_TLAS : register(t0, space0);
RWTexture2D<float4> g_Output : register(u0, space1);

struct Payload {
    float4 color;
};

[shader("raygeneration")]
void RayGenMain() {
    uint2 idx = DispatchRaysIndex().xy;
    RayDesc ray;
    ray.Origin = float3(0.0f, 0.0f, 0.0f);
    ray.Direction = float3(0.0f, 0.0f, 1.0f);
    ray.TMin = 0.01f;
    ray.TMax = 10.0f;
    Payload p;
    p.color = float4(0.0f, 0.0f, 0.0f, 1.0f);
    TraceRay(g_TLAS, RAY_FLAG_NONE, 0xFF, 0, 1, 0, ray, p);
    g_Output[idx] = p.color;
}

[shader("closesthit")]
void ClosestHitMain(inout Payload p, in BuiltInTriangleIntersectionAttributes attr) {
    p.color = float4(attr.barycentrics.x, attr.barycentrics.y, 1.0f, 1.0f);
}
)";

    bool HasReflectionResource(const RHI::RHIShaderReflection& refl,
                               RHI::RHIResourceType type,
                               uint32_t bindPoint,
                               uint32_t registerSpace) {
        for (const auto& res : refl.Resources) {
            if (res.Type == type && res.BindPoint == bindPoint && res.Space == registerSpace) {
                return true;
            }
        }
        return false;
    }

    RHI::RHIDeviceCapabilities MakeSyntheticBaseCaps(RHI::RHIType backend) {
        RHI::RHIDeviceCapabilities c{};
        c.ActiveBackend = backend;
        c.DedicatedVideoMemory = 8ull * 1024ull * 1024ull * 1024ull;
        c.SupportsComputeShaders = true;
        c.SupportsStorageTextures = true;
        c.SupportsTimestampQueries = true;
        c.SupportsDescriptorSets = true;
        c.SupportsHDRFormats = true;
        c.SupportsMSAATargets = true;
        c.SupportsDrawIndirectCount = true;
        c.SupportsVisibilityBufferFormats = true;
        c.IsBindlessSupported = true;
        c.BindlessTier = 2u;
        c.SupportsShaderModel66 = true;
        c.MaxTextureDimension2D = 16384u;
        return c;
    }

    bool RunCPUChecks() {
        using namespace Kite::RHI;
        bool ok = true;

        std::cout << "[STEP] Running M47 Foundation CPU contracts...\n";

        // 1. Policy / capability tier matrix
        {
            const auto tier0Caps = MakeSyntheticBaseCaps(RHIType::Direct3D12);
            const auto tier0Policy = RenderBackendPolicy::FromDevice(tier0Caps);
            ok &= Check(!tier0Policy.Supports(BackendFeature::RayTracing),
                        "Tier 0 without RT must not support BackendFeature::RayTracing");

            auto tier1Caps = MakeSyntheticBaseCaps(RHIType::Direct3D12);
            tier1Caps.IsRayTracingSupported = true;
            tier1Caps.RayTracingTier = 1u;
            tier1Caps.SupportsRayQuery = false;
            const auto tier1Policy = RenderBackendPolicy::FromDevice(tier1Caps);
            ok &= Check(!tier1Policy.Supports(BackendFeature::RayTracing),
                        "Tier 1 without RayQuery must keep BackendFeature::RayTracing in Fallback");

            auto tier2Caps = MakeSyntheticBaseCaps(RHIType::Vulkan);
            tier2Caps.IsRayTracingSupported = true;
            tier2Caps.RayTracingTier = 2u;
            tier2Caps.SupportsRayQuery = true;
            const auto tier2Policy = RenderBackendPolicy::FromDevice(tier2Caps);
            ok &= Check(tier2Policy.Supports(BackendFeature::RayTracing),
                        "Tier 2 Vulkan with SM 6.6 + RayQuery + bindless must promote RayTracing to Native");

            auto tier3Caps = MakeSyntheticBaseCaps(RHIType::Direct3D12);
            tier3Caps.IsRayTracingSupported = true;
            tier3Caps.RayTracingTier = 3u;
            tier3Caps.SupportsRayQuery = true;
            tier3Caps.SupportsRayTracingPipeline = true;
            tier3Caps.SupportsOpacityMicromap = true;
            const auto tier3Policy = RenderBackendPolicy::FromDevice(tier3Caps);
            const auto renCaps = QueryRendererCapabilities(tier3Caps, tier3Policy);
            ok &= Check(renCaps.SupportsRayTracing && renCaps.SupportsRayQuery &&
                        renCaps.SupportsRayTracingPipeline && renCaps.SupportsOpacityMicromap &&
                        renCaps.RayTracingTier == 3u,
                        "QueryRendererCapabilities must surface Tier/RayQuery/Pipeline/OMM fields");

            SceneRenderSettings req{};
            req.EnableRayTracing = true;
            req.ForceRayTracingRasterFallback = false;
            const auto resolvedActive = tier3Policy.ResolveSettings(req);
            ok &= Check(resolvedActive.EnableRayTracing,
                        "EnableRayTracing=true must survive ResolveSettings on Tier >= 2 RayQuery device");

            ViewRoutePolicyInput routeInput{};
            routeInput.RequestRayTracing = true;
            const auto routeActive = ResolveEffectiveViewRoute(tier3Policy, req, routeInput);
            ok &= Check(routeActive.RayTracingMode == RayTracingIntegrationMode::ActiveM16RT &&
                        routeActive.RayTracingReason == "m47_rayquery_active",
                        "GeometryVisibilityPolicy must select ActiveM16RT when EnableRayTracing=true on RayQuery device");

            const auto decalSec = ResolveDecalRayTracingHitPolicy(
                routeActive, DecalRayTracingRayKind::SecondaryReflectionOrGI);
            ok &= Check(decalSec.RayTracingActive,
                        "Secondary GI/Reflection decal policy must mark RayTracingActive=true");

            req.ForceRayTracingRasterFallback = true;
            const auto resolvedForced = tier3Policy.ResolveSettings(req);
            const auto fallbacksForced = tier3Policy.CollectFallbacks(req);
            const auto routeForced = ResolveEffectiveViewRoute(tier3Policy, req, ViewRoutePolicyInput{});
            ok &= Check(!resolvedForced.EnableRayTracing &&
                        ContainsSubstr(fallbacksForced, "ray_tracing_forced_raster_fallback") &&
                        routeForced.RayTracingMode == RayTracingIntegrationMode::OffRasterFallback &&
                        routeForced.RayTracingReason == "rt_forced_raster_fallback",
                        "ForceRayTracingRasterFallback must cleanly downgrade RT to OffRasterFallback");
        }

        // 2. RenderDiagnostics pass classification
        {
            ok &= Check(ClassifyRenderPassGroup("RayTracingTLASBuild") == "RayTracing",
                        "RayTracingTLASBuild pass group must classify as RayTracing");
            ok &= Check(ClassifyRenderPassGroup("RayTracedShadow") == "Shadow",
                        "RayTracedShadow pass group must classify as Shadow");
            ok &= Check(ClassifyRenderPassGroup("RayTracedReflection") == "Reflection",
                        "RayTracedReflection pass group must classify as Reflection");
            ok &= Check(ClassifyRenderPassGroup("RTDDGIUpdate") == "GI",
                        "RTDDGIUpdate pass group must classify as GI");
        }

        // 3. TopLevelInstance packing math (64-byte NRI struct & 3x4 row-major transform)
        {
            ok &= Check(sizeof(nri::TopLevelInstance) == 64u,
                        "nri::TopLevelInstance must be exactly 64 bytes");
            RHITopLevelInstanceDesc instDesc{};
            instDesc.Transform = glm::mat4(
                1.0f, 0.0f, 0.0f, 0.0f,
                0.0f, 1.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 1.0f, 0.0f,
                3.5f, -2.0f, 7.25f, 1.0f);
            instDesc.InstanceID = 0x12345u;
            instDesc.Mask = 0xABu;
            instDesc.SBTOffset = 3u;
            instDesc.BLASDeviceAddress = 0xCAFEBABE12345000ull;
            const nri::TopLevelInstance packed = PackTopLevelInstance(instDesc);
            ok &= Check(std::abs(packed.transform[0][3] - 3.5f) < 1e-5f &&
                        std::abs(packed.transform[1][3] + 2.0f) < 1e-5f &&
                        std::abs(packed.transform[2][3] - 7.25f) < 1e-5f &&
                        packed.instanceId == 0x12345u &&
                        packed.mask == 0xABu &&
                        packed.shaderBindingTableRecordOffset == 3u &&
                        packed.accelerationStructureHandle == 0xCAFEBABE12345000ull,
                        "PackTopLevelInstance must write row-major 3x4 translation and all bitfields accurately");
        }

        // 4. DXC SM 6.6 RayQuery compute & lib_6_6 compilation + DXIL/SPIR-V reflection parity
        {
            auto& compiler = RHIShaderCompiler::Get();
            const bool initHere = !compiler.IsInitialized();
            if (initHere && !Check(compiler.Init(), "RHIShaderCompiler::Init failed")) {
                return false;
            }
            struct CompilerGuard {
                bool ShouldShutdown = false;
                ~CompilerGuard() {
                    if (ShouldShutdown && RHIShaderCompiler::Get().IsInitialized()) {
                        RHIShaderCompiler::Get().Shutdown();
                    }
                }
            } guard{ initHere };

            for (RHIShaderFormat fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                const char* fmtName = (fmt == RHIShaderFormat::SPIRV) ? "SPIRV" : "DXIL";

                RHIShaderCompileDesc csDesc{};
                csDesc.Source = kRayQueryComputeHLSL;
                csDesc.SourcePath = "M47InlineRayQueryCS.hlsl";
                csDesc.EntryPoint = "main";
                csDesc.Stage = RHIShaderStage::Compute;
                csDesc.Format = fmt;
                csDesc.ShaderModel = "6_6";
                csDesc.HLSLVersion = "2021";
                csDesc.Optimization = true;
                csDesc.EnableVulkanDXLayout = true;
                csDesc.VulkanTargetEnv = "vulkan1.3";

                const auto csRes = compiler.Compile(csDesc);
                ok &= Check(csRes.Success && csRes.Bytecode.IsValid(),
                            std::string("RayQuery cs_6_6 compilation failed for ") + fmtName + ": " + csRes.ErrorMessage);
                if (csRes.Success) {
                    ok &= Check(HasReflectionResource(csRes.Reflection, RHIResourceType::AccelerationStructure, 0u, 0u),
                                std::string("RayQuery ") + fmtName + " reflection missing TLAS at t0 space0");
                    ok &= Check(HasReflectionResource(csRes.Reflection, RHIResourceType::StorageTexture, 0u, 1u),
                                std::string("RayQuery ") + fmtName + " reflection missing g_Output at u0 space1");
                }

                RHIShaderCompileDesc libDesc{};
                libDesc.Source = kRayTracingLibraryHLSL;
                libDesc.SourcePath = "M47RayTracingLib.hlsl";
                libDesc.EntryPoint = "RayGenMain";
                libDesc.Stage = RHIShaderStage::RayGen;
                libDesc.Format = fmt;
                libDesc.ShaderModel = "6_6";
                libDesc.HLSLVersion = "2021";
                libDesc.Optimization = true;
                libDesc.EnableVulkanDXLayout = true;
                libDesc.VulkanTargetEnv = "vulkan1.3";

                const auto libRes = compiler.Compile(libDesc);
                ok &= Check(libRes.Success && libRes.Bytecode.IsValid(),
                            std::string("lib_6_6 compilation failed for ") + fmtName + ": " + libRes.ErrorMessage);
                if (libRes.Success) {
                    ok &= Check(HasReflectionResource(libRes.Reflection, RHIResourceType::AccelerationStructure, 0u, 0u),
                                std::string("lib_6_6 ") + fmtName + " reflection missing TLAS at t0 space0");
                    ok &= Check(HasReflectionResource(libRes.Reflection, RHIResourceType::StorageTexture, 0u, 1u),
                                std::string("lib_6_6 ") + fmtName + " reflection missing g_Output at u0 space1");
                }
            }

            // 3b. RTDebugView.hlsl both permutations (SM 6.0 screen buffers + SM 6.6 RayQuery) on DXIL + SPIRV
            auto& shaderLib = RHIShaderLibrary::Get();
            const std::filesystem::path prevRoot = shaderLib.GetShaderRootDirectory();
            shaderLib.SetShaderRootDirectory(std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
            LoadedShaderSource rtDbgLoaded{};
            std::string rtDbgErr;
            const bool loadedDbg = shaderLib.LoadShader("RTDebugView.hlsl", rtDbgLoaded, &rtDbgErr);
            ok &= Check(loadedDbg, "Failed to load RTDebugView.hlsl: " + rtDbgErr);
            if (loadedDbg) {
                for (RHIShaderFormat fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                    const char* fmtName = (fmt == RHIShaderFormat::SPIRV) ? "SPIRV" : "DXIL";
                    for (int rqMode = 0; rqMode <= 1; ++rqMode) {
                        RHIShaderCompileDesc dDesc{};
                        dDesc.Source = rtDbgLoaded.Source;
                        dDesc.SourcePath = rtDbgLoaded.VirtualPath;
                        dDesc.IncludeDirs = rtDbgLoaded.IncludeDirs;
                        dDesc.EntryPoint = rqMode ? "CSDebugRayQuery" : "CSDebugScreenBuffers";
                        dDesc.Stage = RHIShaderStage::Compute;
                        dDesc.Format = fmt;
                        dDesc.ShaderModel = rqMode ? "6_6" : "6_0";
                        dDesc.HLSLVersion = "2021";
                        dDesc.Optimization = true;
                        dDesc.EnableVulkanDXLayout = true;
                        dDesc.VulkanTargetEnv = "vulkan1.3";
                        dDesc.Macros = { { "KITE_RT_DEBUG_RAYQUERY", rqMode ? "1" : "0" } };
                        const auto resDbg = compiler.Compile(dDesc);
                        ok &= Check(resDbg.Success && resDbg.Bytecode.IsValid(),
                                    std::string("RTDebugView.hlsl ") + dDesc.EntryPoint + " failed (" + fmtName + "): " + resDbg.ErrorMessage);
                    }
                }
            }
            shaderLib.SetShaderRootDirectory(prevRoot);
        }

        // 4. M47-D1.1 RT Quality Presets, ProjectSettings round-trip, and Entity RT flags YAML serialization
        {
            SceneRenderSettings rtPresetCfg{};
            ApplyRayTracingPreset(rtPresetCfg, RayTracingQualityPreset::Ultra);
            ok &= Check(rtPresetCfg.EnableRayTracing && rtPresetCfg.EnableRTShadows && rtPresetCfg.EnableRTReflections &&
                        rtPresetCfg.SSRBackend == SSRBackendMode::RTReflection && rtPresetCfg.RTShadowSamplesPerPixel == 4u &&
                        DetectRayTracingPreset(rtPresetCfg) == RayTracingQualityPreset::Ultra,
                        "ApplyRayTracingPreset(Ultra) must configure Ultra RT budgets and round-trip through DetectRayTracingPreset");

            ApplyRayTracingPreset(rtPresetCfg, RayTracingQualityPreset::Medium);
            ok &= Check(rtPresetCfg.EnableRayTracing && rtPresetCfg.EnableRTShadows && !rtPresetCfg.EnableRTReflections &&
                        rtPresetCfg.SSRBackend == SSRBackendMode::StochasticHiZ &&
                        DetectRayTracingPreset(rtPresetCfg) == RayTracingQualityPreset::Medium,
                        "ApplyRayTracingPreset(Medium) must enable RT Shadows only and round-trip through DetectRayTracingPreset");

            rtPresetCfg.RTShadowSamplesPerPixel = 6u;
            ok &= Check(DetectRayTracingPreset(rtPresetCfg) == RayTracingQualityPreset::Custom,
                        "Modifying RT samples must detect Custom RT preset");

            RayTracingQualityPreset parsedRT = RayTracingQualityPreset::Off;
            ok &= Check(ParseRayTracingPreset("high", parsedRT) && parsedRT == RayTracingQualityPreset::High,
                        "ParseRayTracingPreset('high') failed");

            std::error_code ec;
            const std::filesystem::path tmpProj = std::filesystem::temp_directory_path(ec) / "KiteM47_PresetRoundTrip.kiteproj";
            {
                auto pOut = std::make_shared<Project>();
                auto& rs = pOut->GetConfig().RenderSettings;
                rs.EnableRayTracing = true;
                rs.RTQualityPreset = static_cast<int>(RayTracingQualityPreset::High);
                rs.EnableRTShadows = true;
                rs.EnableRTReflections = true;
                rs.SSRBackend = static_cast<int>(SSRBackendMode::RTReflection);
                rs.RTShadowSamplesPerPixel = 2;
                rs.RayTracingMaxDistance = 310.0f;
                pOut->GetConfig().HasAuthoredRenderSettings = true;
                ProjectSerializer serOut(pOut);
                ok &= Check(serOut.Serialize(tmpProj), "ProjectSerializer::Serialize failed for M47 RT settings");
            }
            {
                auto pIn = std::make_shared<Project>();
                ProjectSerializer serIn(pIn);
                ok &= Check(serIn.Deserialize(tmpProj), "ProjectSerializer::Deserialize failed for M47 RT settings");
                const auto& rs = pIn->GetConfig().RenderSettings;
                ok &= Check(rs.EnableRayTracing && rs.RTQualityPreset == static_cast<int>(RayTracingQualityPreset::High) &&
                            rs.EnableRTShadows && rs.EnableRTReflections &&
                            rs.SSRBackend == static_cast<int>(SSRBackendMode::RTReflection) &&
                            rs.RTShadowSamplesPerPixel == 2 && std::abs(rs.RayTracingMaxDistance - 310.0f) < 0.01f,
                            "M47 ProjectRenderSettings must round-trip cleanly through ProjectSerializer");
                SceneRenderSettings dst{};
                RenderSettingsSync::ApplyToSceneSettings(rs, dst);
                ok &= Check(dst.EnableRayTracing && dst.RTQualityPreset == RayTracingQualityPreset::High &&
                            dst.SSRBackend == SSRBackendMode::RTReflection,
                            "RenderSettingsSync::ApplyToSceneSettings must propagate M47 RT fields");
            }
            std::filesystem::remove(tmpProj, ec);

            Scene srcScene;
            Entity eStatic = srcScene.CreateEntity("RTProxyTestMesh");
            auto& mc = eStatic.AddComponent<MeshInstance3D>();
            mc.AssetPath = "builtin://cube";
            mc.RTParticipation = RTParticipationMode::ForceInclude;
            mc.CastRTShadows = false;
            mc.VisibleInRTReflections = false;

            Entity eSkel = srcScene.CreateEntity("RTSkelExcluded");
            auto& skc = eSkel.AddComponent<SkeletalMeshComponent>();
            skc.RTParticipation = RTParticipationMode::ExcludeFromRT;
            skc.CastRTShadows = false;
            skc.VisibleInRTReflections = true;

            SceneSerializer sSerOut(&srcScene);
            const std::string yamlText = sSerOut.SerializeToString();

            Scene dstScene;
            SceneSerializer sSerIn(&dstScene);
            ok &= Check(sSerIn.DeserializeFromString(yamlText), "SceneSerializer round-trip failed for M47 entity RT flags");
            auto staticView = dstScene.GetRegistry().view<TagComponent, MeshInstance3D>();
            bool foundStatic = false, foundSkel = false;
            for (auto ent : staticView) {
                const auto& tc = staticView.get<TagComponent>(ent);
                const auto& m = staticView.get<MeshInstance3D>(ent);
                if (tc.Tag == "RTProxyTestMesh") {
                    foundStatic = true;
                    ok &= Check(m.RTParticipation == RTParticipationMode::ForceInclude &&
                                !m.CastRTShadows && !m.VisibleInRTReflections,
                                "MeshInstance3D RTParticipation/CastRTShadows/VisibleInRTReflections YAML round-trip mismatch");
                }
            }
            auto skelView = dstScene.GetRegistry().view<TagComponent, SkeletalMeshComponent>();
            for (auto ent : skelView) {
                const auto& tc = skelView.get<TagComponent>(ent);
                const auto& s = skelView.get<SkeletalMeshComponent>(ent);
                if (tc.Tag == "RTSkelExcluded") {
                    foundSkel = true;
                    ok &= Check(s.RTParticipation == RTParticipationMode::ExcludeFromRT &&
                                !s.CastRTShadows && s.VisibleInRTReflections,
                                "SkeletalMeshComponent RTParticipation YAML round-trip mismatch");
                }
            }
            ok &= Check(foundStatic && foundSkel, "Missing round-tripped entities with M47 RT flags");
        }

        if (ok) {
            std::cout << "[PASS] M47 Foundation CPU checks passed.\n";
        }
        return ok;
    }

    struct BackendImageResult {
        bool Executed = false;
        bool Passed = false;
        std::vector<uint32_t> Pixels;
    };

    bool ReadbackRGBA8(RHI::RHIDevice& device, RHI::RHITexture& tex, std::vector<uint32_t>& outPixels) {
        using namespace Kite::RHI;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t align = std::max(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + align - 1u) & ~(align - 1u);
        const uint64_t totalBytes = static_cast<uint64_t>(rowPitch) * h;

        RHIBuffer rb;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = totalBytes;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M47ReadbackRGBA8";
        if (!rb.Init(rbDesc)) return false;

        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::ShaderResourceStorage, RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = totalBytes;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResourceStorage);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* src = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        src + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    double ComputePSNRRGBA8(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double sumSq = 0.0;
        for (size_t i = 0; i < a.size(); ++i) {
            for (int c = 0; c < 4; ++c) {
                const int va = static_cast<int>((a[i] >> (c * 8)) & 0xFFu);
                const int vb = static_cast<int>((b[i] >> (c * 8)) & 0xFFu);
                const double d = static_cast<double>(va - vb);
                sumSq += d * d;
            }
        }
        const double mse = sumSq / (static_cast<double>(a.size()) * 4.0);
        if (mse <= 1e-12) return 120.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    BackendImageResult RunBackendFoundation(RHI::RHIType backend) {
        using namespace Kite::RHI;
        BackendImageResult result{};
        const char* backendName = (backend == RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        std::cout << "[STEP] Running M47 Foundation GPU verification on " << backendName
                  << " (EnableValidation=true)...\n";

        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << backendName << " init unavailable; skipping.\n";
            result.Passed = true;
            return result;
        }
        result.Executed = true;

        struct BackendGuard {
            ~BackendGuard() {
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) {
                    RHIShaderCompiler::Get().Shutdown();
                }
            }
        } bGuard;

        bool ok = true;
        const auto& caps = device.GetCapabilities();
        if (!caps.IsRayTracingSupported || !caps.SupportsRayQuery || !device.HasRayTracingInterface()) {
            std::cerr << "[WARN] " << backendName << " adapter has no Hardware RayQuery interface; skipping GPU AS test.\n";
            result.Passed = true;
            return result;
        }

        const uint64_t baseValidationErrors = GetRHIValidationErrorCount();
        ok &= Check(caps.RayTracingTier >= 2u && caps.SupportsShaderModel66,
                    std::string(backendName) + ": expected RayTracingTier >= 2 and SM 6.6");
        const auto policy = RenderBackendPolicy::FromDevice(caps);
        ok &= Check(policy.Supports(BackendFeature::RayTracing),
                    std::string(backendName) + ": RenderBackendPolicy must support RayTracing");

        // 1. Triangle vertex buffer + Raw BLAS creation
        const float triVerts[9] = {
            -0.6f, -0.6f, 1.0f,
             0.6f, -0.6f, 1.0f,
             0.0f,  0.7f, 1.0f
        };
        RHIBuffer vb;
        if (!Check(vb.Init(RHIBufferDesc::ASBuildInput(sizeof(triVerts), 0u, RHIMemoryLocation::Device, "M47TriVB"), triVerts),
                   "Triangle VB init failed")) {
            result.Passed = false;
            return result;
        }

        RHIBottomLevelGeometryDesc geom{};
        geom.Flags = RHIBottomLevelGeometryFlags::Opaque;
        geom.Type = nri::BottomLevelGeometryType::TRIANGLES;
        geom.Triangles.VertexBuffer = vb.GetNative();
        geom.Triangles.VertexOffset = 0ull;
        geom.Triangles.VertexCount = 3u;
        geom.Triangles.VertexStride = sizeof(float) * 3u;
        geom.Triangles.VertexFormat = nri::Format::RGB32_SFLOAT;

        const auto rawBlasDesc = RHIAccelerationStructureDesc::BottomLevel(
            { geom },
            RHIAccelerationStructureFlags::AllowUpdate |
            RHIAccelerationStructureFlags::AllowCompaction |
            RHIAccelerationStructureFlags::PreferFastTrace,
            "M47RawBLAS");
        RHIAccelerationStructure rawBLAS;
        if (!Check(rawBLAS.Init(rawBlasDesc) && rawBLAS.GetBuildScratchSize() > 0ull,
                   "Raw BLAS init failed")) {
            result.Passed = false;
            return result;
        }

        // 2. RenderGraph negative contract test with live AS handle (unbuilt AS read rejected)
        {
            RenderGraph negGraph;
            negGraph.AddPass("NegReadAS", {});
            ok &= Check(negGraph.DeclareAccelerationStructure("NegReadAS", rawBLAS.AcquireLease(),
                                                              RHIAccess::AccelerationStructureRead,
                                                              RenderGraph::Access::Read, false, "M47RawBLAS"),
                        "DeclareAccelerationStructure failed in negative test");
            ok &= Check(!negGraph.Compile(true, true) &&
                        negGraph.GetError().find("unbuilt acceleration structure read") != std::string::npos,
                        "RenderGraph must reject unbuilt AS read before write");
        }

        // 3. Build raw BLAS + query compacted size via QueryPool + compact & retire
        RHIAccelerationStructure compactedBLAS;
        RHIAccelerationStructureRetireQueue retireQueue;
        {
            const uint64_t scratchBytes = std::max<uint64_t>(4096ull, rawBLAS.GetBuildScratchSize());
            RHIBuffer blasScratch;
            if (!Check(blasScratch.Init(RHIBufferDesc::ScratchBuffer(scratchBytes, "M47BLASScratch")),
                       "BLAS scratch buffer init failed")) {
                result.Passed = false;
                return result;
            }

            const auto& core = device.GetNRICore();
            nri::QueryPool* compactionPool = nullptr;
            nri::QueryPoolDesc qpDesc{};
            qpDesc.queryType = nri::QueryType::ACCELERATION_STRUCTURE_COMPACTED_SIZE;
            qpDesc.capacity = 1u;
            RHIBuffer sizeReadback;
            RHIBufferDesc rbSizeDesc{};
            rbSizeDesc.Size = sizeof(uint64_t);
            rbSizeDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            rbSizeDesc.DebugName = "M47CompSizeRB";
            if (!Check(core.CreateQueryPool(*device.GetNRIDevice(), qpDesc, compactionPool) == nri::Result::SUCCESS &&
                       compactionPool != nullptr &&
                       sizeReadback.Init(rbSizeDesc),
                       "Compaction QueryPool or readback buffer init failed")) {
                if (compactionPool) core.DestroyQueryPool(compactionPool);
                result.Passed = false;
                return result;
            }

            RHICommandBuffer buildCmd;
            ok &= Check(buildCmd.Init(device.GetGraphicsQueue()) && buildCmd.Begin(),
                        "CommandBuffer init/begin for BLAS build failed");
            core.CmdResetQueries(*buildCmd.GetNative(), *compactionPool, 0u, 1u);
            ok &= Check(buildCmd.BuildBottomLevelAccelerationStructure(rawBLAS, rawBlasDesc.Geometries, blasScratch, 0ull),
                        "BuildBottomLevelAccelerationStructure failed");
            const RHIAccelerationStructure* blasPtr = &rawBLAS;
            ok &= Check(buildCmd.WriteAccelerationStructureSizes({ &blasPtr, 1u }, *compactionPool, 0u),
                        "WriteAccelerationStructureSizes failed");
            buildCmd.KeepAlive(sizeReadback.AcquireLease());
            core.CmdCopyQueries(*buildCmd.GetNative(), *compactionPool, 0u, 1u, *sizeReadback.GetNative(), 0ull);
            ok &= Check(buildCmd.End() && buildCmd.Submit() && device.WaitIdle(),
                        "BLAS build/query submit failed");

            uint64_t compactedSize = 0ull;
            if (const void* mapped = sizeReadback.Map()) {
                std::memcpy(&compactedSize, mapped, sizeof(uint64_t));
                sizeReadback.Unmap();
            }
            core.DestroyQueryPool(compactionPool);
            ok &= Check(compactedSize > 0ull, "Compacted BLAS size query returned 0");

            if (!Check(compactedBLAS.InitCompactedFrom(rawBLAS, compactedSize, "M47CompactedBLAS"),
                       "InitCompactedFrom failed")) {
                result.Passed = false;
                return result;
            }

            RHICommandBuffer compactCmd;
            RHICompletionToken compactToken{};
            ok &= Check(compactCmd.Init(device.GetGraphicsQueue()) && compactCmd.Begin(),
                        "CommandBuffer init/begin for BLAS compact failed");
            ok &= Check(compactCmd.CopyAccelerationStructure(compactedBLAS, rawBLAS, nri::CopyMode::COMPACT),
                        "CopyAccelerationStructure(COMPACT) failed");
            ok &= Check(compactCmd.End() && compactCmd.SubmitAsync(compactToken),
                        "BLAS compact async submit failed");

            retireQueue.Retire(std::move(rawBLAS), compactToken);
            retireQueue.Flush();
            ok &= Check(device.WaitIdle(), "WaitIdle after compaction failed");
            retireQueue.Flush();
            ok &= Check(compactedBLAS.GetDeviceAddress() != 0ull,
                        "Compacted BLAS must have valid device address");
        }

        // 4. TLAS instance buffer + RenderGraph (TLAS Build -> SM 6.6 RayQuery Dispatch)
        RHITopLevelInstanceDesc tlasInst{};
        tlasInst.Transform = glm::mat4(1.0f);
        tlasInst.InstanceID = 1u;
        tlasInst.Mask = 0xFFu;
        tlasInst.SBTOffset = 0u;
        tlasInst.Flags = nri::TopLevelInstanceBits::FORCE_OPAQUE;
        tlasInst.BLASDeviceAddress = compactedBLAS.GetDeviceAddress();
        const nri::TopLevelInstance packedInst = PackTopLevelInstance(tlasInst);

        RHIBuffer instanceBuf;
        if (!Check(instanceBuf.Init(RHIBufferDesc::ASBuildInput(sizeof(nri::TopLevelInstance), 0u,
                                                                RHIMemoryLocation::HostUpload, "M47TLASInstances"),
                                    &packedInst),
                   "TLAS instance buffer init failed")) {
            result.Passed = false;
            return result;
        }

        RHIAccelerationStructure tlas;
        const auto tlasDesc = RHIAccelerationStructureDesc::TopLevel(1u, RHIAccelerationStructureFlags::PreferFastTrace, "M47SceneTLAS");
        if (!Check(tlas.Init(tlasDesc), "TLAS init failed")) {
            result.Passed = false;
            return result;
        }
        const uint64_t tlasScratchBytes = std::max<uint64_t>(4096ull, tlas.GetBuildScratchSize());
        RHIBuffer tlasScratch;
        if (!Check(tlasScratch.Init(RHIBufferDesc::ScratchBuffer(tlasScratchBytes, "M47TLASScratch")),
                   "TLAS scratch buffer init failed")) {
            result.Passed = false;
            return result;
        }

        constexpr uint32_t kWidth = 64u;
        constexpr uint32_t kHeight = 64u;
        RHITexture outTex;
        RHITextureDesc texDesc{};
        texDesc.Width = kWidth;
        texDesc.Height = kHeight;
        texDesc.Format = RHITextureFormat::RGBA8_UNORM;
        texDesc.Usage = RHITextureUsage::Storage | RHITextureUsage::CopySource;
        texDesc.DebugName = "M47RayQueryOutput";
        if (!Check(outTex.Init(texDesc), "M47 output texture init failed")) {
            result.Passed = false;
            return result;
        }

        // Compile compute RayQuery shader for active backend
        RHIShaderCompileDesc csDesc{};
        csDesc.Source = kRayQueryComputeHLSL;
        csDesc.SourcePath = "M47InlineRayQueryCS.hlsl";
        csDesc.EntryPoint = "main";
        csDesc.Stage = RHIShaderStage::Compute;
        csDesc.Format = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
        csDesc.ShaderModel = "6_6";
        csDesc.HLSLVersion = "2021";
        csDesc.Optimization = true;
        csDesc.EnableVulkanDXLayout = true;
        csDesc.VulkanTargetEnv = "vulkan1.3";
        const auto csRes = RHIShaderCompiler::Get().Compile(csDesc);
        if (!Check(csRes.Success && csRes.Bytecode.IsValid(),
                   std::string(backendName) + " runtime RayQuery compile failed: " + csRes.ErrorMessage)) {
            result.Passed = false;
            return result;
        }

        const nri::StageBits csStage = nri::StageBits::COMPUTE_SHADER;
        nri::DescriptorRangeDesc s0Range{ 0u, 1u, nri::DescriptorType::ACCELERATION_STRUCTURE, csStage, nri::DescriptorRangeBits::NONE };
        nri::DescriptorRangeDesc s1Range{ 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, csStage, nri::DescriptorRangeBits::NONE };
        nri::DescriptorSetDesc setsDesc[2] = {
            { 0u, &s0Range, 1u, nri::DescriptorSetBits::NONE },
            { 1u, &s1Range, 1u, nri::DescriptorSetBits::NONE },
        };
        nri::PipelineLayoutDesc plDesc{};
        plDesc.rootRegisterSpace = 2u;
        plDesc.descriptorSets = setsDesc;
        plDesc.descriptorSetNum = 2u;
        plDesc.shaderStages = csStage;
        RHIPipelineLayout pipelineLayout;
        if (!Check(pipelineLayout.Init(plDesc), "RayQuery pipeline layout init failed")) {
            result.Passed = false;
            return result;
        }

        RHIComputePipelineDesc psoDesc{ &pipelineLayout, csRes.Bytecode };
        nri::Pipeline* pso = RHIPipelineCache::Get().GetOrCreateComputePipeline(psoDesc);
        if (!Check(pso != nullptr, "RayQuery compute PSO creation failed")) {
            result.Passed = false;
            return result;
        }

        RHIDescriptorPool descPool;
        RHIDescriptorPoolDesc poolDesc{};
        poolDesc.MaxDescriptorSets = 8u;
        poolDesc.MaxAccelerationStructures = 4u;
        poolDesc.MaxStorageTextures = 4u;
        poolDesc.DebugName = "M47FoundationDescPool";
        if (!Check(descPool.Init(poolDesc), "DescriptorPool init failed")) {
            result.Passed = false;
            return result;
        }
        nri::DescriptorSet* set0 = descPool.AllocateDescriptorSet(pipelineLayout, 0u);
        nri::DescriptorSet* set1 = descPool.AllocateDescriptorSet(pipelineLayout, 1u);
        if (!Check(set0 != nullptr && set1 != nullptr &&
                   descPool.UpdateAccelerationStructure(set0, 0u, 0u, tlas.GetSRV()) &&
                   descPool.UpdateStorageTexture(set1, 0u, 0u, outTex.GetUAV()),
                   "Descriptor set AS/UAV update failed")) {
            result.Passed = false;
            return result;
        }

        // Execute TLAS build + RayQuery trace via RenderGraph
        RenderGraph graph;
        const auto outRes = graph.Import("M47OutputTex", outTex.GetNative(), false);
        graph.AddPass("M47BuildTLAS", {});
        ok &= Check(graph.DeclareAccelerationStructure("M47BuildTLAS", tlas.AcquireLease(),
                                                       RHIAccess::AccelerationStructureWrite,
                                                       RenderGraph::Access::Write, false, "M47SceneTLAS") &&
                    graph.DeclareBuffer("M47BuildTLAS", tlasScratch.AcquireLease(),
                                        RHIAccess::Scratch, RenderGraph::Access::Write, false, "M47TLASScratch") &&
                    graph.DeclareBuffer("M47BuildTLAS", instanceBuf.AcquireLease(),
                                        RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "M47TLASInstances"),
                    "M47BuildTLAS declarations failed");

        graph.AddPass("M47RayQueryTrace", {
            { outRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None }
        });
        ok &= Check(graph.DeclareAccelerationStructure("M47RayQueryTrace", tlas.AcquireLease(),
                                                       RHIAccess::AccelerationStructureRead,
                                                       RenderGraph::Access::Read, false, "M47SceneTLAS"),
                    "M47RayQueryTrace AS read declaration failed");
        graph.MarkOutput(outRes);
        graph.MarkAccelerationStructureHandleOutput(tlas.GetHandle());
        const bool compiled = graph.Compile(true, true);
        if (!Check(compiled, std::string("RenderGraph::Compile failed: ") + graph.GetError())) {
            result.Passed = false;
            return result;
        }

        RHICommandBuffer cmd;
        ok &= Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(descPool.GetNative()),
                    "RenderGraph CommandBuffer init/begin failed");
        const bool beganBuild = graph.BeginPass("M47BuildTLAS", cmd);
        ok &= Check(beganBuild, std::string("BeginPass M47BuildTLAS failed: ") + graph.GetError());
        ok &= Check(cmd.BuildTopLevelAccelerationStructure(tlas, instanceBuf, 0ull, 1u, tlasScratch, 0ull),
                    "BuildTopLevelAccelerationStructure failed");

        const bool beganTrace = graph.BeginPass("M47RayQueryTrace", cmd);
        ok &= Check(beganTrace, std::string("BeginPass M47RayQueryTrace failed: ") + graph.GetError());
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, pipelineLayout);
        cmd.SetPipeline(pso);
        RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, set0, nri::BindPoint::COMPUTE);
        RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, set1, nri::BindPoint::COMPUTE);
        const bool declRead = graph.DeclareDescriptorRead(tlas.GetSRV(), cmd);
        ok &= Check(declRead, std::string("DeclareDescriptorRead(TLAS) failed: ") + graph.GetError());
        cmd.Dispatch(kWidth / 8u, kHeight / 8u, 1u);
        graph.EndRecording();

        ok &= Check(cmd.End() && cmd.Submit() && device.WaitIdle(),
                    "RenderGraph RayQuery submit/wait failed");

        if (!Check(ReadbackRGBA8(device, outTex, result.Pixels) && result.Pixels.size() == size_t(kWidth) * kHeight,
                   "ReadbackRGBA8 failed")) {
            result.Passed = false;
            return result;
        }

        const auto decodePixel = [&](uint32_t x, uint32_t y) {
            const uint32_t px = result.Pixels[static_cast<size_t>(y) * kWidth + x];
            return glm::uvec4(px & 0xFFu, (px >> 8u) & 0xFFu, (px >> 16u) & 0xFFu, (px >> 24u) & 0xFFu);
        };
        const glm::uvec4 centerPx = decodePixel(kWidth / 2u, kHeight / 2u);
        const glm::uvec4 cornerMiss = decodePixel(2u, 2u);
        const glm::uvec4 brMiss = decodePixel(kWidth - 3u, kHeight - 3u);
        ok &= Check(centerPx.w == 255u && (centerPx.x + centerPx.y + centerPx.z) >= 240u && centerPx.x > 40u && centerPx.y > 40u,
                    std::string(backendName) + ": center pixel must hit triangle (got RGBA=" +
                    std::to_string(centerPx.x) + "," + std::to_string(centerPx.y) + "," + std::to_string(centerPx.z) + ")");
        ok &= Check(cornerMiss.x == 0u && cornerMiss.y == 0u && cornerMiss.z >= 60u && cornerMiss.z <= 68u && cornerMiss.w == 255u &&
                    brMiss.x == 0u && brMiss.y == 0u && brMiss.z >= 60u && brMiss.z <= 68u,
                    std::string(backendName) + ": corner pixels must miss triangle");

        const uint64_t endValidationErrors = GetRHIValidationErrorCount();
        ok &= Check(endValidationErrors == baseValidationErrors,
                    std::string(backendName) + ": expected 0 new RHI/NRI validation errors (got " +
                    std::to_string(endValidationErrors - baseValidationErrors) + ")");

        result.Passed = ok;
        if (ok) {
            std::cout << "[PASS] M47 Foundation GPU verification passed on " << backendName << ".\n";
        }
        return result;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCPU = true;
    bool runGPU = true;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") {
            runGPU = false;
        } else if (arg == "--gpu") {
            runCPU = false;
        }
    }

    bool ok = true;
    if (runCPU) {
        ok &= RunCPUChecks();
    }
    if (runGPU) {
        const auto d3d = RunBackendFoundation(Kite::RHI::RHIType::Direct3D12);
        const auto vk = RunBackendFoundation(Kite::RHI::RHIType::Vulkan);
        ok &= d3d.Passed && vk.Passed;
        if (d3d.Executed && vk.Executed && d3d.Passed && vk.Passed) {
            const double psnr = ComputePSNRRGBA8(d3d.Pixels, vk.Pixels);
            std::cout << "[PARITY] D3D12_vs_Vulkan_RayQuery_Triangle: PSNR=" << psnr << " dB\n";
            ok &= Check(psnr >= 45.0, "Cross-backend D3D12 vs Vulkan RayQuery PSNR must be >= 45 dB");
        }
    }
    return ok ? 0 : 1;
}
