#include <Kite/AssetSerializer.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RayTracingASManager.hpp>
#include <Kite/RayTracingData.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/VertexPacking.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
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

    std::string GetShaderIncludeDir() {
#ifdef KITE_SOURCE_DIR
        return (std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders").string();
#else
        return "Engine/Resources/Shaders";
#endif
    }

    const char* kM47SceneProbeHLSL = R"(
#include "RayTracingCommon.hlsli"

RaytracingAccelerationStructure      g_TLAS             : register(t0, space0);
StructuredBuffer<KiteRTInstanceMeta> g_InstanceMeta     : register(t1, space0);
StructuredBuffer<KiteRTVertexAttr>   g_GeoVertices      : register(t2, space0);
StructuredBuffer<uint>               g_GeoIndices       : register(t3, space0);
Texture2D<float4>                    g_SkyViewLUT       : register(t4, space0);
Texture2D<float4>                    g_TransmittanceLUT : register(t5, space0);
SamplerState                         g_LinearClamp      : register(s0, space0);

#if defined(__spirv__)
[[vk::image_format("rgba8")]]
#endif
RWTexture2D<unorm float4> g_Output : register(u0, space1);

float3 LinearToSRGB(float3 c) {
    float3 x = saturate(c);
    return pow(x, 1.0 / 2.2);
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    uint w = 0u, h = 0u;
    g_Output.GetDimensions(w, h);
    if (dtid.x >= w || dtid.y >= h) return;

    const float3 sunDir = normalize(float3(0.35, 0.82, 0.45));
    const float3 sunCol = float3(1.0, 0.96, 0.90);

    float4 outRGBA = float4(0.0, 0.0, 0.0, 1.0);

    if (dtid.x < 32u && dtid.y < 32u) {
        // Quadrant 0 (Top-Left): Opaque M44 DerivedRTFallbackProxy ("RTPR") mesh
        float2 q = (float2(dtid.xy) + 0.5) / 32.0;
        float3 ro = float3(-4.0 + (q.x - 0.5) * 2.0, 3.0 + (0.5 - q.y) * 2.0, 0.0);
        KiteRTHitSurface surf = KiteTraceClosestHitSurface(
            g_TLAS, g_InstanceMeta, g_GeoVertices, g_GeoIndices,
            ro, float3(0.0, 0.0, 1.0), 0.01, 40.0, 0xFFu, 0.0, false);
        if (surf.Hit && surf.UsedRTPRProxy) {
            outRGBA = float4(saturate(surf.Albedo.rgb), 1.0);
        } else if (surf.Hit) {
            outRGBA = float4(0.5, 0.5, 0.0, 1.0);
        }
    } else if (dtid.x >= 32u && dtid.y < 32u) {
        // Quadrant 1 (Top-Right): Cutout alpha-tested quad (hole -> blue backdrop, border -> green cutout)
        float2 q = (float2(dtid.x - 32u, dtid.y) + 0.5) / 32.0;
        float3 ro = float3(4.0 + (q.x - 0.5) * 3.6, 3.0 + (0.5 - q.y) * 3.6, 0.0);
        bool clearVis = KiteTraceVisibilityRay(
            g_TLAS, g_InstanceMeta, g_GeoVertices, g_GeoIndices,
            ro, float3(0.0, 0.0, 1.0), 0.01, 8.0, 0xFFu, 0.0);
        KiteRTHitSurface surf = KiteTraceClosestHitSurface(
            g_TLAS, g_InstanceMeta, g_GeoVertices, g_GeoIndices,
            ro, float3(0.0, 0.0, 1.0), 0.01, 40.0, 0xFFu, 0.0, false);
        if (surf.Hit) {
            float visScale = clearVis ? 1.0 : 0.85;
            outRGBA = float4(saturate(surf.Albedo.rgb) * visScale, clearVis ? 1.0 : 0.5);
        }
    } else if (dtid.x < 32u && dtid.y >= 32u) {
        // Quadrant 2 (Bottom-Left): M38 Skeletal deformed BLAS probe (-4.0 vs +4.0 sub-halves)
        bool probeShiftedPose = (dtid.x >= 16u);
        float2 q = (float2(probeShiftedPose ? (dtid.x - 16u) : dtid.x, dtid.y - 32u) + 0.5) / float2(16.0, 32.0);
        float centerX = probeShiftedPose ? 4.0 : -4.0;
        float3 ro = float3(centerX + (q.x - 0.5) * 0.6, -2.2 + (0.5 - q.y) * 0.6, 0.0);
        KiteRTHitSurface surf = KiteTraceClosestHitSurface(
            g_TLAS, g_InstanceMeta, g_GeoVertices, g_GeoIndices,
            ro, float3(0.0, 0.0, 1.0), 0.01, 40.0, 0xFFu, 0.0, false);
        if (surf.Hit) {
            outRGBA = float4(saturate(surf.Albedo.rgb), 1.0);
        } else {
            outRGBA = float4(0.02, 0.02, 0.08, 1.0);
        }
    } else {
        // Quadrant 3 (Bottom-Right): M46 SkyViewLUT + TransmittanceLUT miss radiance
        float2 q = (float2(dtid.x - 32u, dtid.y - 32u) + 0.5) / 32.0;
        float3 dir = normalize(float3((q.x - 0.5) * 0.4, 0.30 + (0.5 - q.y) * 0.2, 0.90));
        KiteRTHitSurface surf = KiteTraceClosestHitSurface(
            g_TLAS, g_InstanceMeta, g_GeoVertices, g_GeoIndices,
            float3(0.0, 20.0, 0.0), dir, 0.01, 400.0, 0xFFu, 0.0, false);
        if (!surf.Hit) {
            float3 sky = KiteSampleSkyMissRadiance(
                g_SkyViewLUT, g_TransmittanceLUT, g_LinearClamp,
                dir, sunDir, sunCol, 0.01, 6360.0, 6460.0, 1.0, 1.0, 0.00465);
            float3 mapped = sky / (sky + 1.0);
            outRGBA = float4(LinearToSRGB(mapped), 1.0);
        }
    }

    g_Output[dtid.xy] = outRGBA;
}
)";

    bool HasReflectionResource(const RHI::RHIShaderReflection& refl,
                               RHI::RHIResourceType type,
                               uint32_t bindPoint,
                               uint32_t space) {
        for (const auto& res : refl.Resources) {
            if (res.Type == type && res.BindPoint == bindPoint && res.Space == space) {
                return true;
            }
        }
        return false;
    }

    KiteMeshSource MakeBoxMeshSource(float halfExtent, const std::string& name) {
        KiteMeshSource src{};
        src.Name = name;
        auto pushFace = [&](glm::vec3 n, glm::vec3 p0, glm::vec3 p1, glm::vec3 p2, glm::vec3 p3) {
            const uint32_t base = static_cast<uint32_t>(src.Vertices.size());
            src.Vertices.insert(src.Vertices.end(), { p0, p1, p2, p3 });
            src.Normals.insert(src.Normals.end(), { n, n, n, n });
            src.UVs.insert(src.UVs.end(), { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } });
            src.Indices.insert(src.Indices.end(), { base + 0, base + 1, base + 2, base + 0, base + 2, base + 3 });
        };
        const float h = halfExtent;
        pushFace({ 0, 0, -1 }, { -h, -h, -h }, {  h, -h, -h }, {  h,  h, -h }, { -h,  h, -h });
        pushFace({ 0, 0,  1 }, {  h, -h,  h }, { -h, -h,  h }, { -h,  h,  h }, {  h,  h,  h });
        pushFace({ 0, 1,  0 }, { -h,  h,  h }, {  h,  h,  h }, {  h,  h, -h }, { -h,  h, -h });
        pushFace({ 0,-1,  0 }, { -h, -h, -h }, {  h, -h, -h }, {  h, -h,  h }, { -h, -h,  h });
        pushFace({ 1, 0,  0 }, {  h, -h, -h }, {  h, -h,  h }, {  h,  h,  h }, {  h,  h, -h });
        pushFace({-1, 0,  0 }, { -h, -h,  h }, { -h, -h, -h }, { -h,  h, -h }, { -h,  h,  h });
        src.BoundingSize = { halfExtent * 2.0f, halfExtent * 2.0f, halfExtent * 2.0f };
        src.HalfExtent = { halfExtent, halfExtent, halfExtent };
        return src;
    }

    KiteMeshSource MakeQuadMeshSource(float halfW, float halfH, const std::string& name) {
        KiteMeshSource src{};
        src.Name = name;
        src.Vertices = {
            { -halfW, -halfH, 0.0f },
            {  halfW, -halfH, 0.0f },
            {  halfW,  halfH, 0.0f },
            { -halfW,  halfH, 0.0f }
        };
        src.Normals = { { 0, 0, -1 }, { 0, 0, -1 }, { 0, 0, -1 }, { 0, 0, -1 } };
        src.UVs = { { 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 } };
        src.Indices = { 0u, 1u, 2u, 0u, 2u, 3u };
        src.BoundingSize = { halfW * 2.0f, halfH * 2.0f, 0.05f };
        src.HalfExtent = { halfW, halfH, 0.025f };
        return src;
    }

    std::shared_ptr<RHI::RHIMesh> UploadStaticMesh(const KiteMeshSource& src) {
        RHI::RHIRawMeshLODInput raw{};
        raw.Positions = src.Vertices;
        raw.Normals = src.Normals;
        raw.UVs = src.UVs;
        raw.Indices = src.Indices;
        raw.RelativeError = 0.0f;
        raw.ObjectSpaceError = 0.0f;
        return RHI::RHIMesh::CreateFromRawWithLODs({ raw }, glm::vec4(1.0f), src.Name, 45.0f);
    }

    struct ProceduralRig {
        SkeletalMeshData MeshData;
        SkeletalClusterData ClusterData;
        std::vector<uint8_t> PackedSCLUBlob;
    };

    bool BuildSkinnedBlockRig(float halfExtent, ProceduralRig& out) {
        out.MeshData = {};
        out.ClusterData = {};
        out.PackedSCLUBlob.clear();

        auto skel = std::make_shared<Skeleton>("M47SkinnedBlock");
        Bone root{};
        root.ID = 0;
        root.Name = "Root";
        root.ParentID = -1;
        root.InverseBindMatrix = glm::mat4(1.0f);
        Bone child{};
        child.ID = 1;
        child.Name = "Tip";
        child.ParentID = 0;
        child.InverseBindMatrix = glm::mat4(1.0f);
        skel->AddBone(root);
        skel->AddBone(child);

        out.MeshData.Name = "M47SkinnedBox";
        out.MeshData.SkeletonRef = skel;
        constexpr uint32_t kSeg = 6u;
        for (uint32_t iy = 0u; iy <= kSeg; ++iy) {
            const float ty = static_cast<float>(iy) / static_cast<float>(kSeg);
            const float py = (ty - 0.5f) * 2.0f * halfExtent;
            for (uint32_t ix = 0u; ix <= kSeg; ++ix) {
                const float tx = static_cast<float>(ix) / static_cast<float>(kSeg);
                const float px = (tx - 0.5f) * 2.0f * halfExtent;
                SkeletalVertex v{};
                v.Position = { px, py, 0.0f };
                v.SetNormal({ 0.0f, 0.0f, -1.0f });
                v.SetTangent({ 1.0f, 0.0f, 0.0f, 1.0f });
                v.SetTexCoord({ tx, ty });
                v.SetColor(glm::vec4(1.0f));
                v.SetJointIndices({ 0u, 1u, 0u, 0u });
                v.SetJointWeights({ 0.5f, 0.5f, 0.0f, 0.0f });
                out.MeshData.Vertices.push_back(v);
            }
        }
        const uint32_t stride = kSeg + 1u;
        for (uint32_t iy = 0u; iy < kSeg; ++iy) {
            for (uint32_t ix = 0u; ix < kSeg; ++ix) {
                const uint32_t a = iy * stride + ix;
                const uint32_t b = a + 1u;
                const uint32_t c = (iy + 1u) * stride + ix;
                const uint32_t d = c + 1u;
                out.MeshData.Indices.insert(out.MeshData.Indices.end(), { a, b, c, b, d, c });
            }
        }
        SkeletalSubmesh sm{};
        sm.FirstIndex = 0u;
        sm.IndexCount = static_cast<uint32_t>(out.MeshData.Indices.size());
        sm.MaterialSlot = 0u;
        out.MeshData.Submeshes.push_back(sm);
        out.MeshData.MaterialSlots.push_back({ "body", "Body", "" });
        out.MeshData.BoundsMin = glm::vec3(-halfExtent);
        out.MeshData.BoundsMax = glm::vec3(halfExtent);

        const auto clusterRes = SkeletalClusterBuilder::Build(out.MeshData);
        if (!clusterRes.Success || clusterRes.Data.Clusters.empty()) {
            return false;
        }
        out.ClusterData = clusterRes.Data;
        std::string err;
        return SkeletalClusterBuilder::PackGPUBlob(out.ClusterData, out.PackedSCLUBlob, &err);
    }

    RenderPackedBoneMatrix3x4 PackMat3x4(const glm::mat4& m) {
        RenderPackedBoneMatrix3x4 out{};
        out.Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
        out.Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
        out.Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
        return out;
    }

    bool ReadbackRGBA8(RHI::RHIDevice& device,
                       RHI::RHITexture& tex,
                       RHI::RHIResourceLayout curLayout,
                       std::vector<uint32_t>& outPixels) {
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
        rbDesc.DebugName = "M47SceneProbeRB";
        if (!rb.Init(rbDesc)) {
            return false;
        }

        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) {
            return false;
        }
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (curLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.offset = 0ull;
        dl.rowPitch = rowPitch;
        dl.slicePitch = static_cast<uint32_t>(totalBytes);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (curLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, curLayout);
        }
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            return false;
        }

        const uint8_t* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) {
            return false;
        }
        outPixels.resize(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        mapped + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    double ComputeRGBA8PSNR(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double sse = 0.0;
        for (size_t i = 0; i < a.size(); ++i) {
            for (int c = 0; c < 3; ++c) {
                const int va = static_cast<int>((a[i] >> (c * 8)) & 0xFFu);
                const int vb = static_cast<int>((b[i] >> (c * 8)) & 0xFFu);
                const double d = static_cast<double>(va - vb);
                sse += d * d;
            }
        }
        const double mse = sse / (static_cast<double>(a.size()) * 3.0);
        if (mse <= 1e-12) return 120.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    std::array<uint8_t, 4> UnpackPX(uint32_t px) {
        return {
            static_cast<uint8_t>((px >> 0u) & 0xFFu),
            static_cast<uint8_t>((px >> 8u) & 0xFFu),
            static_cast<uint8_t>((px >> 16u) & 0xFFu),
            static_cast<uint8_t>((px >> 24u) & 0xFFu)
        };
    }

    bool RunCPUChecks() {
        bool ok = true;

        // 1. Byte-locked GPU contracts & OctNormal pack/unpack parity
        ok &= Check(sizeof(GPURayTracingInstanceMeta) == 32u &&
                    sizeof(GPURayTracingVertexAttr) == 16u,
                    "RT GPU structs must be byte-locked to 32B and 16B");
        {
            const glm::vec3 n = glm::normalize(glm::vec3(0.35f, -0.75f, 0.56f));
            int16_t oct[2]{};
            VertexPacking::PackOctahedralSnorm16(n, oct);
            const glm::vec3 decoded = VertexPacking::UnpackOctahedralSnorm16(oct);
            ok &= Check(glm::length(decoded - n) < 1e-3f, "PackOctahedralSnorm16 round-trip error exceeded 1e-3");
        }

        // 2. LWC ViewOriginD transform precision at (100000, 0, 50000)
        {
            const glm::dvec3 originD(100000.0, 0.0, 50000.0);
            const glm::mat4 worldMat = glm::translate(glm::mat4(1.0f), { 100003.5f, 2.0f, 50007.25f });
            const glm::mat4 relMat = RayTracingASManager::ComputeLWCRelativeTransform(worldMat, originD);
            ok &= Check(std::abs(relMat[3].x - 3.5f) < 1e-2f &&
                        std::abs(relMat[3].y - 2.0f) < 1e-2f &&
                        std::abs(relMat[3].z - 7.25f) < 1e-2f,
                        "LWC relative TLAS transform must preserve sub-meter precision around (100000,0,50000)");
        }

        // 3. M44 DerivedRTFallbackProxy generation + static BLAS key discrimination
        {
            KiteMeshSource src = MakeBoxMeshSource(1.0f, "M47CPUProxyBox");
            StaticRTFallbackProxyProfile profile{};
            profile.TargetTriangleRatio = 0.5f;
            profile.MinTriangleCount = 4u;
            const auto res = StaticRTFallbackProxyBuilder::Build(src, profile);
            ok &= Check(res.Success && res.Data.IsValid(), "StaticRTFallbackProxyBuilder::Build produced invalid proxy");

            RenderMeshRecord rec{};
            rec.MeshSourceUUID = 4747ull;
            rec.MeshURI = "proxy_box";
            const uint64_t kOpaqueRTPR = RayTracingASManager::ComputeStaticBLASKey(rec, false, true);
            const uint64_t kOpaqueBase = RayTracingASManager::ComputeStaticBLASKey(rec, false, false);
            const uint64_t kCutoutBase = RayTracingASManager::ComputeStaticBLASKey(rec, true, false);
            ok &= Check(kOpaqueRTPR != kOpaqueBase && kOpaqueBase != kCutoutBase,
                        "Static BLAS cache keys must isolate (isCutout, preferRTPR)");
        }

        // 4. DecalRayTracingHitPolicy: secondary rays never consume camera screen-space DBuffer
        {
            RHI::RHIDeviceCapabilities caps{};
            caps.ActiveBackend = RHI::RHIType::Direct3D12;
            caps.SupportsComputeShaders = true;
            caps.SupportsDescriptorSets = true;
            caps.IsBindlessSupported = true;
            caps.BindlessTier = 2u;
            caps.IsRayTracingSupported = true;
            caps.SupportsRayQuery = true;
            caps.SupportsShaderModel66 = true;
            caps.RayTracingTier = 2u;
            const auto policy = RenderBackendPolicy::FromDevice(caps);

            SceneRenderSettings settings{};
            settings.EnableRayTracing = true;
            ViewRoutePolicyInput in{};
            in.RequestRayTracing = true;
            in.RequestBindlessMaterials = true;
            in.BindlessTier = 2u;

            const auto route = ResolveEffectiveViewRoute(policy, settings, in);
            const auto secPolicy = ResolveDecalRayTracingHitPolicy(route, DecalRayTracingRayKind::SecondaryReflectionOrGI);
            ok &= Check(secPolicy.RayTracingActive && !secPolicy.UseCameraDBufferOnReceiver &&
                        secPolicy.EvaluateHitGeometryOwnMaterial,
                        "Secondary RT rays must evaluate hit geometry's own material directly without camera DBuffer");
        }

        // 5. Compile kM47SceneProbeHLSL (#include "RayTracingCommon.hlsli") for BOTH DXIL & SPIRV SM 6.6
        {
            auto& compiler = RHI::RHIShaderCompiler::Get();
            const bool initHere = !compiler.IsInitialized();
            if (initHere && !Check(compiler.Init(), "RHIShaderCompiler::Init failed")) {
                return false;
            }
            struct Guard {
                bool ShouldShutdown = false;
                ~Guard() {
                    if (ShouldShutdown && RHI::RHIShaderCompiler::Get().IsInitialized()) {
                        RHI::RHIShaderCompiler::Get().Shutdown();
                    }
                }
            } guard{ initHere };

            for (RHI::RHIShaderFormat fmt : { RHI::RHIShaderFormat::DXIL, RHI::RHIShaderFormat::SPIRV }) {
                const char* fmtName = (fmt == RHI::RHIShaderFormat::SPIRV) ? "SPIRV" : "DXIL";
                RHI::RHIShaderCompileDesc desc{};
                desc.Source = kM47SceneProbeHLSL;
                desc.SourcePath = "M47SceneProbeCS.hlsl";
                desc.EntryPoint = "main";
                desc.Stage = RHI::RHIShaderStage::Compute;
                desc.Format = fmt;
                desc.ShaderModel = "6_6";
                desc.HLSLVersion = "2021";
                desc.Optimization = true;
                desc.EnableVulkanDXLayout = true;
                desc.VulkanTargetEnv = "vulkan1.3";
                desc.IncludeDirs.push_back(GetShaderIncludeDir());

                const auto res = compiler.Compile(desc);
                ok &= Check(res.Success && res.Bytecode.IsValid(),
                            std::string("RayTracingCommon scene probe compile failed for ") + fmtName + ": " + res.ErrorMessage);
                if (res.Success) {
                    ok &= Check(HasReflectionResource(res.Reflection, RHI::RHIResourceType::AccelerationStructure, 0u, 0u) &&
                                HasReflectionResource(res.Reflection, RHI::RHIResourceType::StructuredBuffer, 1u, 0u) &&
                                HasReflectionResource(res.Reflection, RHI::RHIResourceType::Texture, 4u, 0u) &&
                                HasReflectionResource(res.Reflection, RHI::RHIResourceType::StorageTexture, 0u, 1u) &&
                                HasReflectionResource(res.Reflection, RHI::RHIResourceType::StructuredBuffer, 0u, 9u),
                                std::string("RayTracingCommon probe ") + fmtName + " reflection missing expected bindings");
                }
            }
        }

        if (ok) {
            std::cout << "[PASS] M47 Scene TLAS & Material CPU checks passed.\n";
        }
        return ok;
    }

    struct BackendProbeResult {
        bool Executed = false;
        bool Passed = false;
        std::vector<uint32_t> Frame0Pixels;
    };

    BackendProbeResult RunBackendGPUCheck(RHI::RHIType backend, const ProceduralRig& rig) {
        using namespace Kite::RHI;
        BackendProbeResult out{};
        const char* tag = (backend == RHIType::Vulkan) ? "Vulkan" : "Direct3D12";

        RHIShaderLibrary::Get().SetShaderRootDirectory(GetShaderIncludeDir());

        RHIDevice& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping backend.\n";
            out.Passed = true;
            return out;
        }

        const auto& caps = device.GetCapabilities();
        if (!caps.IsRayTracingSupported || !caps.SupportsRayQuery || caps.RayTracingTier < 2u || !caps.SupportsShaderModel66) {
            std::cout << "[WARN] " << tag << " adapter (" << caps.AdapterName << ") lacks RayQuery Tier >= 2; skipping.\n";
            device.Shutdown();
            out.Passed = true;
            return out;
        }
        out.Executed = true;

        struct CleanupGuard {
            ~CleanupGuard() {
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) {
                    RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard;

        bool ok = true;
        const uint64_t valStart = GetRHIValidationErrorCount();

        if (!Check(RHIBindlessRegistry::Get().Init(1024u),
                   std::string(tag) + ": RHIBindlessRegistry init failed")) {
            out.Passed = false;
            return out;
        }

        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            out.Passed = false;
            return out;
        }
        struct RendererGuard {
            RHIDevice* Dev = nullptr;
            RHISceneRenderer* Ren = nullptr;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (Ren) Ren->Shutdown();
            }
        } rendererGuard{ &device, &renderer };

        // 1. Build Cutout RGBA8 texture (green opaque border + alpha=0 center hole)
        auto cutoutTex = std::make_shared<RHITexture>();
        {
            RHITextureDesc td{};
            td.Width = 16u;
            td.Height = 16u;
            td.Format = RHITextureFormat::RGBA8_UNORM;
            td.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
            td.DebugName = "M47CutoutCheckerTex";
            if (!Check(cutoutTex->Init(td), std::string(tag) + ": Cutout texture init failed")) {
                out.Passed = false;
                return out;
            }
            std::vector<uint32_t> texels(16u * 16u);
            for (uint32_t y = 0u; y < 16u; ++y) {
                for (uint32_t x = 0u; x < 16u; ++x) {
                    const bool hole = (x >= 4u && x < 12u && y >= 4u && y < 12u);
                    texels[y * 16u + x] = hole ? 0x00000000u : 0xFF32EB1Eu;
                }
            }
            RHICompletionToken upTok{};
            ok &= Check(cutoutTex->UploadMipSubresourceAsync(0u, texels.data(), texels.size() * 4u, 16u * 4u, upTok) &&
                        device.WaitIdle(),
                        std::string(tag) + ": Cutout texture upload failed");
        }

        // 2. Static meshes (Opaque RTPR box, Cutout quad, Blue backdrop, Foliage blade)
        KiteMeshSource rtprSrc = MakeBoxMeshSource(1.5f, "M47RTPRBox");
        StaticRTFallbackProxyProfile profile{};
        profile.TargetTriangleRatio = 0.5f;
        profile.MinTriangleCount = 4u;
        const auto proxyRes = StaticRTFallbackProxyBuilder::Build(rtprSrc, profile);
        ok &= Check(proxyRes.Success && proxyRes.Data.IsValid(), std::string(tag) + ": BuildRTFallbackProxy failed");
        rtprSrc.DerivedRTFallbackProxy = proxyRes.Data;
        auto rtprSrcPtr = std::make_shared<const KiteMeshSource>(std::move(rtprSrc));
        auto rtprMesh = UploadStaticMesh(*rtprSrcPtr);
        auto rtprView = rtprMesh ? rtprMesh->CaptureView() : nullptr;

        KiteMeshSource quadSrc = MakeQuadMeshSource(1.8f, 1.8f, "M47CutoutQuad");
        auto quadSrcPtr = std::make_shared<const KiteMeshSource>(quadSrc);
        auto cutoutMesh = UploadStaticMesh(*quadSrcPtr);
        auto cutoutView = cutoutMesh ? cutoutMesh->CaptureView() : nullptr;

        KiteMeshSource backdropSrc = MakeQuadMeshSource(3.0f, 3.0f, "M47BlueBackdrop");
        auto backdropSrcPtr = std::make_shared<const KiteMeshSource>(backdropSrc);
        auto backdropMesh = UploadStaticMesh(*backdropSrcPtr);
        auto backdropView = backdropMesh ? backdropMesh->CaptureView() : nullptr;

        // 3. Skeletal M38 SCLU mesh
        std::vector<RHISkinnedVertex3D> skelVerts(rig.MeshData.Vertices.size());
        std::memcpy(skelVerts.data(), rig.MeshData.Vertices.data(), skelVerts.size() * sizeof(RHISkinnedVertex3D));
        RHISkinnedSubmesh skelSub{};
        skelSub.Name = "Body";
        skelSub.MaterialSlotIndex = 0u;
        skelSub.IndexOffset = 0u;
        skelSub.IndexCount = static_cast<uint32_t>(rig.MeshData.Indices.size());
        skelSub.VertexOffset = 0u;
        skelSub.VertexCount = static_cast<uint32_t>(skelVerts.size());
        skelSub.BoundingMin = rig.MeshData.BoundsMin;
        skelSub.BoundingMax = rig.MeshData.BoundsMax;
        auto skelMesh = std::make_shared<RHISkinnedMesh>();
        if (!Check(skelMesh->Init(skelVerts, rig.MeshData.Indices, { &skelSub, 1 }, "M47SkelBlock") &&
                   skelMesh->InitClusterMetadata(rig.PackedSCLUBlob, static_cast<uint32_t>(rig.ClusterData.Clusters.size())),
                   std::string(tag) + ": SkinnedMesh/SCLU upload failed")) {
            out.Passed = false;
            return out;
        }
        auto skelView = skelMesh->CaptureView();

        // 4. Materials
        RHIMaterialDesc redDesc{};
        redDesc.Name = "M47RedMat";
        redDesc.ShadingModel = RHIShadingModel::SolidColor;
        redDesc.BaseColor = { 0.90f, 0.15f, 0.15f, 1.0f };
        auto redMat = std::make_shared<RHIMaterial>(redDesc);

        RHIMaterialDesc cutoutDesc{};
        cutoutDesc.Name = "M47CutoutMat";
        cutoutDesc.SurfaceType = SurfaceType::Cutout;
        cutoutDesc.AlphaCutoff = 0.5f;
        cutoutDesc.CullMode = CullMode::None;
        cutoutDesc.ShadingModel = RHIShadingModel::TexturedPBR;
        cutoutDesc.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        auto cutoutMat = std::make_shared<RHIMaterial>(cutoutDesc);
        cutoutMat->SetAlbedoTexture(cutoutTex);

        RHIMaterialDesc blueDesc{};
        blueDesc.Name = "M47BlueMat";
        blueDesc.ShadingModel = RHIShadingModel::SolidColor;
        blueDesc.BaseColor = { 0.12f, 0.35f, 0.92f, 1.0f };
        auto blueMat = std::make_shared<RHIMaterial>(blueDesc);

        RHIMaterialDesc goldDesc{};
        goldDesc.Name = "M47GoldSkelMat";
        goldDesc.ShadingModel = RHIShadingModel::SolidColor;
        goldDesc.BaseColor = { 0.95f, 0.72f, 0.12f, 1.0f };
        auto goldMat = std::make_shared<RHIMaterial>(goldDesc);

        // 5. RenderWorld with LWC origin (100000, 0, 50000)
        const glm::dvec3 viewOriginD(100000.0, 0.0, 50000.0);
        const glm::vec3 originF(viewOriginD);

        RenderWorld world{};
        world.ViewOriginD = viewOriginD;
        world.HasViewOrigin = false;
        if (world.DirectionalLight) {
            world.DirectionalLight->SolarAngularRadius = 0.00462512f;
        }
        world.Skybox.Authored = true;
        world.Skybox.Enabled = true;
        world.Skybox.EnvironmentLighting = true;
        world.Skybox.SyncWithSun = true;
        world.Skybox.Type = static_cast<int>(SkyboxType::PhysicalAtmosphere);
        world.Skybox.Intensity = 1.0f;
        world.Skybox.Exposure = 1.0f;
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.35f, 0.82f, 0.45f));
        sun.Color = { 1.0f, 0.96f, 0.90f };
        sun.Intensity = 3.0f;
        sun.CastsShadows = true;
        world.DirectionalLight = sun;

        auto addStaticInst = [&](uint32_t entityId,
                                 const glm::vec3& relPos,
                                 const std::shared_ptr<RHIMesh>& mesh,
                                 const std::shared_ptr<const RHIMeshView>& view,
                                 const std::shared_ptr<const KiteMeshSource>& srcPtr,
                                 const std::shared_ptr<RHIMaterial>& mat,
                                 uint64_t matUUID,
                                 const std::string& uri) {
            RenderMeshInstance inst{};
            inst.EntityID = entityId;
            inst.StableUUID = entityId;
            inst.WorldTransform = glm::translate(glm::mat4(1.0f), originF + relPos);
            inst.PrevWorldTransform = inst.WorldTransform;
            RenderMeshRecord mrec{};
            mrec.NativeMesh = mesh;
            mrec.NativeView = view;
            mrec.Source = srcPtr;
            mrec.MeshURI = uri;
            mrec.MeshSourceUUID = entityId;
            RenderMaterialRecord matRec{};
            matRec.RHIMaterialAsset = mat;
            matRec.MaterialUUID = matUUID;
            matRec.AlbedoColor = mat->GetDesc().BaseColor;
            world.EmplaceMeshInstance(inst, mrec, matRec);
        };

        addStaticInst(101u, { -4.0f, 3.0f,  8.0f }, rtprMesh,     rtprView,     rtprSrcPtr,     redMat,    9101ull, "m47://rtpr_box");
        addStaticInst(102u, {  4.0f, 3.0f,  6.0f }, cutoutMesh,   cutoutView,   quadSrcPtr,     cutoutMat, 9102ull, "m47://cutout_quad");
        addStaticInst(103u, {  4.0f, 3.0f, 10.0f }, backdropMesh, backdropView, backdropSrcPtr, blueMat,   9103ull, "m47://blue_backdrop");

        // M45 Foliage batch (1 near within 40m, 1 far at 180m beyond CullDistance)
        {
            auto nearFoliage = std::make_shared<std::vector<RenderFoliageInstancePOD>>();
            auto makeFolRow = [&](const glm::vec3& p) {
                RenderFoliageInstancePOD row{};
                const glm::vec3 wp = originF + p;
                row.TransformRow0[3] = wp.x;
                row.TransformRow1[3] = wp.y;
                row.TransformRow2[3] = wp.z;
                return row;
            };
            nearFoliage->push_back(makeFolRow({ 0.0f, -6.0f, 12.0f }));
            nearFoliage->push_back(makeFolRow({ 0.0f,  0.0f, 180.0f }));
            RenderInstancedBatch batch{};
            batch.BatchId = 777ull;
            batch.Visible = true;
            batch.CullDistance = 40.0f;
            batch.ShadowPolicy = RenderFoliageShadowPolicy::Full;
            batch.NativeMesh = rtprMesh;
            batch.NativeView = rtprView;
            batch.LODNativeViews[0] = rtprView;
            batch.MeshPaths[0] = "m47://foliage_blade";
            batch.Material.RHIMaterialAsset = redMat;
            batch.Material.MaterialUUID = 9101ull;
            batch.Instances = std::move(nearFoliage);
            batch.VisibilityBitmask = { 0x3u };
            world.InstancedBatches.push_back(std::move(batch));
        }

        // M38 Dynamic skinned rig at LWC rel (-4.0, -2.2, 6.0)
        {
            const glm::mat4 idBone(1.0f);
            RenderMaterialData skelMat{};
            skelMat.RHIMaterialAsset = goldMat;
            skelMat.MaterialUUID = 9104ull;
            skelMat.AlbedoColor = goldMat->GetDesc().BaseColor;

            RenderSkinInstance skin{};
            skin.EntityID = 501u;
            skin.StableUUID = 501ull;
            skin.Visible = true;
            skin.CastsShadows = true;
            skin.EnableNaniteDeformation = true;
            skin.NativeMesh = skelMesh;
            skin.NativeView = skelView;
            skin.ActiveBoneCount = 2u;
            skin.WorldTransform = glm::translate(glm::mat4(1.0f), originF + glm::vec3(-4.0f, -2.2f, 6.0f));
            skin.PrevWorldTransform = skin.WorldTransform;
            skin.HasMotionHistory = true;
            skin.BoneMatrices = { idBone, idBone };
            skin.CurrPalette = { PackMat3x4(idBone), PackMat3x4(idBone) };
            skin.PrevPalette = skin.CurrPalette;
            skin.SubmeshMaterials = { skelMat };
            world.Skins.push_back(std::move(skin));
        }

        PerspectiveCamera cam(90.0f, 1.0f, 0.1f, 500.0f);
        cam.SetPositionD(viewOriginD);
        cam.SetRotation({ 0.0f, 180.0f, 0.0f }); // Look along +Z in LWC scene space

        RHITexture sceneColor;
        RHITexture sceneDepth;
        RHITextureDesc cDesc = RHITextureDesc::RenderTarget2D(128u, 128u, RHITextureFormat::RGBA8_UNORM, "M47SceneColor");
        cDesc.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        RHITextureDesc dDesc = RHITextureDesc::DepthStencil2D(128u, 128u, RHITextureFormat::D32_FLOAT, "M47SceneDepth");
        dDesc.Usage = RHITextureUsage::DepthStencil | RHITextureUsage::ShaderResource;
        if (!Check(sceneColor.Init(cDesc) && sceneDepth.Init(dDesc), std::string(tag) + ": Scene color/depth init failed")) {
            out.Passed = false;
            return out;
        }

        SceneRenderSettings settings{};
        settings.EnablePhysicalAtmosphere = true;
        settings.EnableRayTracing = true;
        settings.RayTracingPreferProxy = true;
        settings.RayTracingMaxInstances = 8192u;
        settings.RayTracingMaxDistance = 250.0f;
        settings.RayTracingFoliageCullDistance = 40.0f;

        RHIShaderCompileDesc csDesc{};
        csDesc.Source = kM47SceneProbeHLSL;
        csDesc.SourcePath = "M47SceneProbeCS.hlsl";
        csDesc.EntryPoint = "main";
        csDesc.Stage = RHIShaderStage::Compute;
        csDesc.Format = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
        csDesc.ShaderModel = "6_6";
        csDesc.HLSLVersion = "2021";
        csDesc.Optimization = true;
        csDesc.EnableVulkanDXLayout = true;
        csDesc.VulkanTargetEnv = "vulkan1.3";
        csDesc.IncludeDirs.push_back(GetShaderIncludeDir());
        const auto csRes = RHIShaderCompiler::Get().Compile(csDesc);
        if (!Check(csRes.Success && csRes.Bytecode.IsValid(),
                   std::string(tag) + ": M47SceneProbeCS compile failed: " + csRes.ErrorMessage)) {
            out.Passed = false;
            return out;
        }

        const nri::StageBits csStage = nri::StageBits::COMPUTE_SHADER;
        nri::DescriptorRangeDesc s0Ranges[4] = {
            { 0u, 1u, nri::DescriptorType::ACCELERATION_STRUCTURE, csStage, nri::DescriptorRangeBits::NONE },
            { 1u, 3u, nri::DescriptorType::STRUCTURED_BUFFER,      csStage, nri::DescriptorRangeBits::NONE },
            { 4u, 2u, nri::DescriptorType::TEXTURE,                csStage, nri::DescriptorRangeBits::NONE },
            { 0u, 1u, nri::DescriptorType::SAMPLER,                csStage, nri::DescriptorRangeBits::NONE }
        };
        nri::DescriptorRangeDesc s1Range{ 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, csStage, nri::DescriptorRangeBits::NONE };
        std::array<nri::DescriptorRangeDesc, kBindlessSpace9RangeCount> s9Ranges{};
        const auto budget = RHIBindlessRegistry::Get().GetTierBudget();
        RHIBindlessRegistry::FillSpace9DescriptorRanges(budget, s9Ranges, csStage);

        nri::DescriptorSetDesc sets[3] = {
            { 0u, s0Ranges, 4u, nri::DescriptorSetBits::NONE },
            { 1u, &s1Range, 1u, nri::DescriptorSetBits::NONE },
            { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()), nri::DescriptorSetBits::NONE }
        };
        nri::PipelineLayoutDesc plDesc{};
        plDesc.rootRegisterSpace = 2u;
        plDesc.descriptorSets = sets;
        plDesc.descriptorSetNum = 3u;
        plDesc.shaderStages = csStage;
        RHIPipelineLayout probeLayout;
        if (!Check(probeLayout.Init(plDesc), std::string(tag) + ": probe PipelineLayout init failed")) {
            out.Passed = false;
            return out;
        }
        RHIComputePipelineDesc psoDesc{ &probeLayout, csRes.Bytecode };
        nri::Pipeline* probePSO = RHIPipelineCache::Get().GetOrCreateComputePipeline(psoDesc);
        if (!Check(probePSO != nullptr, std::string(tag) + ": probe PSO creation failed")) {
            out.Passed = false;
            return out;
        }

        RHITexture probeTex;
        RHITextureDesc probeTexDesc = RHITextureDesc::StorageTexture2D(64u, 64u, RHITextureFormat::RGBA8_UNORM, "M47ProbeOut");
        probeTexDesc.Usage = RHITextureUsage::Storage | RHITextureUsage::CopySource;
        RHISampler linearSampler;
        RHIDescriptorPool descPool;
        RHIDescriptorPoolDesc poolDesc{};
        poolDesc.MaxDescriptorSets = 12u;
        poolDesc.MaxAccelerationStructures = 4u;
        poolDesc.MaxStructuredBuffers = 16u;
        poolDesc.MaxStorageTextures = 4u;
        poolDesc.MaxTextures = ComputeSpace9TextureDescriptorCount(budget) + 16u;
        poolDesc.MaxSamplers = budget.MaxSamplers + 16u;
        poolDesc.DebugName = "M47SceneProbePool";
        if (!Check(probeTex.Init(probeTexDesc) &&
                   linearSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge)) &&
                   descPool.Init(poolDesc),
                   std::string(tag) + ": probe resources init failed")) {
            out.Passed = false;
            return out;
        }

        auto runProbeDispatch = [&](std::vector<uint32_t>& outPixels) -> bool {
            const auto* asMgr = renderer.GetRayTracingASManager();
            const auto* skyView = renderer.GetAtmosphereSkyViewLUT();
            const auto* transLUT = renderer.GetAtmosphereTransmittanceLUT();
            if (!Check(asMgr && asMgr->HasValidTLAS() && skyView && skyView->IsValid() && transLUT && transLUT->IsValid(),
                       std::string(tag) + ": Missing valid TLAS or M46 Atmosphere LUTs")) {
                return false;
            }
            descPool.Reset();
            nri::DescriptorSet* set0 = descPool.AllocateDescriptorSet(probeLayout, 0u);
            nri::DescriptorSet* set1 = descPool.AllocateDescriptorSet(probeLayout, 1u);
            nri::DescriptorSet* set9 = descPool.AllocateDescriptorSet(probeLayout, 2u);
            if (!Check(set0 && set1 && set9, std::string(tag) + ": AllocateDescriptorSet failed")) return false;

            std::array<nri::Descriptor*, 3> bufSRVs = {
                asMgr->GetInstanceMetaBuffer().GetSRV(),
                asMgr->GetGeoVertexBuffer().GetSRV(),
                asMgr->GetGeoIndexBuffer().GetSRV()
            };
            std::array<nri::Descriptor*, 2> lutSRVs = { skyView->GetSRV(), transLUT->GetSRV() };
            if (!Check(bufSRVs[0] && bufSRVs[1] && bufSRVs[2] && lutSRVs[0] && lutSRVs[1] && asMgr->GetTLASSRV() && probeTex.GetUAV(),
                       std::string(tag) + ": One or more probe SRVs/UAVs are null")) return false;

            if (!Check(descPool.UpdateAccelerationStructure(set0, 0u, 0u, asMgr->GetTLASSRV()), std::string(tag) + ": UpdateAS failed") ||
                !Check(descPool.UpdateBufferRange(set0, 1u, 0u, bufSRVs), std::string(tag) + ": UpdateBufferRange failed") ||
                !Check(descPool.UpdateTextureRange(set0, 2u, 0u, lutSRVs), std::string(tag) + ": UpdateTextureRange failed") ||
                !Check(descPool.UpdateSampler(set0, 3u, 0u, linearSampler.GetNative()), std::string(tag) + ": UpdateSampler failed") ||
                !Check(descPool.UpdateStorageTexture(set1, 0u, 0u, probeTex.GetUAV()), std::string(tag) + ": UpdateStorageTex failed") ||
                !Check(RHIBindlessRegistry::Get().PopulateSpace9DescriptorSet(descPool, set9), std::string(tag) + ": PopulateSpace9 failed")) {
                return false;
            }

            RHICommandBuffer cmd;
            if (!Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(descPool.GetNative()), std::string(tag) + ": cmd.Begin failed")) {
                return false;
            }
            cmd.TransitionTexture(probeTex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResourceStorage);
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, probeLayout);
            cmd.SetPipeline(probePSO);
            cmd.SetDescriptorSet(nri::BindPoint::COMPUTE, 0u, set0);
            cmd.SetDescriptorSet(nri::BindPoint::COMPUTE, 1u, set1);
            cmd.SetDescriptorSet(nri::BindPoint::COMPUTE, 2u, set9);
            cmd.Dispatch(8u, 8u, 1u);
            cmd.TransitionTexture(probeTex.GetNative(), RHIResourceLayout::ShaderResourceStorage, RHIResourceLayout::CopySource);
            if (!Check(cmd.End() && cmd.Submit() && device.WaitIdle(), std::string(tag) + ": cmd.Submit/WaitIdle failed")) {
                return false;
            }
            return Check(ReadbackRGBA8(device, probeTex, RHIResourceLayout::CopySource, outPixels),
                         std::string(tag) + ": ReadbackRGBA8 failed");
        };

        // Frame 0: render scene & inspect TLAS telemetry + 4-quadrant RayQuery results
        renderer.RenderWorldView(world, cam, &sceneColor, &sceneDepth, settings);
        ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": Frame 0 RenderWorldView failed");
        ok &= Check(device.WaitIdle(), std::string(tag) + ": WaitIdle Frame 0 failed");

        {
            const auto* asMgr = renderer.GetRayTracingASManager();
            const auto& diagFrame = renderer.GetDiagnostics().GetFrame();
            ok &= Check(asMgr != nullptr && asMgr->HasValidTLAS(), std::string(tag) + ": TLAS not built in Frame 0");
            if (asMgr) {
                const auto& t = asMgr->GetTelemetry();
                ok &= Check(t.Active && t.TLASBuilt && t.UsedRTPRProxyCount >= 1u &&
                            t.ActiveDynamicBLASRefits >= 1u && t.FoliageInstanceCount == 1u &&
                            t.CulledInstanceCount >= 1u,
                            std::string(tag) + ": Unexpected RT AS telemetry counts in Frame 0");
            }
            ok &= Check(diagFrame.RayTracingTelemetry.Active && diagFrame.RayTracingTelemetry.TLASInstanceCount >= 3u &&
                        diagFrame.RayTracingTelemetry.HardwareTier >= 2u && diagFrame.RayTracingTelemetry.RayQuerySupported,
                        std::string(tag) + ": RenderDiagnostics RayTracingTelemetry incomplete");
        }

        std::vector<uint32_t> frame0Pixels;
        ok &= Check(runProbeDispatch(frame0Pixels), std::string(tag) + ": Frame 0 probe dispatch failed");
        if (ok && frame0Pixels.size() == 64u * 64u) {
            out.Frame0Pixels = frame0Pixels;
            const auto rtprPx   = UnpackPX(frame0Pixels[16u * 64u + 16u]); // Quadrant 0: Red RTPR proxy
            const auto holePx   = UnpackPX(frame0Pixels[16u * 64u + 48u]); // Quadrant 1 center: Cutout hole -> Blue
            const auto borderPx = UnpackPX(frame0Pixels[2u  * 64u + 34u]); // Quadrant 1 border: Green cutout
            const auto skel0Px  = UnpackPX(frame0Pixels[48u * 64u +  8u]); // Quadrant 2 left (-4.0): Gold skeletal hit
            const auto empty0Px = UnpackPX(frame0Pixels[48u * 64u + 24u]); // Quadrant 2 right (+4.0): Empty in Frame 0
            const auto skyPx    = UnpackPX(frame0Pixels[48u * 64u + 48u]); // Quadrant 3: Sky miss radiance

            auto pxStr = [](const std::array<uint8_t, 4>& p) {
                return "[" + std::to_string(p[0]) + "," + std::to_string(p[1]) + "," +
                       std::to_string(p[2]) + "," + std::to_string(p[3]) + "]";
            };
            ok &= Check(rtprPx[0] > 140 && rtprPx[2] < 80,
                        std::string(tag) + ": Q0 RTPR box did not render red proxy hit " + pxStr(rtprPx));
            ok &= Check(holePx[2] > 140 && holePx[0] < 80,
                        std::string(tag) + ": Q1 Cutout hole did not pass through to blue backdrop " + pxStr(holePx));
            ok &= Check(borderPx[1] > 140 && borderPx[0] < 80,
                        std::string(tag) + ": Q1 Cutout border did not hit green cutout " + pxStr(borderPx));
            ok &= Check(skel0Px[0] > 140 && skel0Px[1] > 100 && skel0Px[2] < 80,
                        std::string(tag) + ": Q2 Frame 0 skeletal BLAS did not hit at initial pose " + pxStr(skel0Px));
            ok &= Check(empty0Px[2] < 40 && empty0Px[0] < 40,
                        std::string(tag) + ": Q2 Frame 0 shifted probe (+4.0) should miss before bone animation " + pxStr(empty0Px));
            ok &= Check((static_cast<uint32_t>(skyPx[0]) + skyPx[1] + skyPx[2]) > 20u,
                        std::string(tag) + ": Q3 M46 SkyViewLUT miss returned black " + pxStr(skyPx));
        }

        // Frame 1: shift skeletal bones +8.0 along +X without changing skin.WorldTransform (verifies ComputeSkinningArena refit!)
        {
            const glm::mat4 movedBone = glm::translate(glm::mat4(1.0f), { 8.0f, 0.0f, 0.0f });
            world.Skins[0].PrevPalette = world.Skins[0].CurrPalette;
            world.Skins[0].BoneMatrices = { movedBone, movedBone };
            world.Skins[0].CurrPalette = { PackMat3x4(movedBone), PackMat3x4(movedBone) };

            renderer.RenderWorldView(world, cam, &sceneColor, &sceneDepth, settings);
            ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": Frame 1 RenderWorldView failed");
            ok &= Check(device.WaitIdle(), std::string(tag) + ": WaitIdle Frame 1 failed");

            std::vector<uint32_t> frame1Pixels;
            ok &= Check(runProbeDispatch(frame1Pixels), std::string(tag) + ": Frame 1 probe dispatch failed");
            if (ok && frame1Pixels.size() == 64u * 64u) {
                const auto oldPosePx = UnpackPX(frame1Pixels[48u * 64u +  8u]); // (-4.0): should miss after bone +8 shift
                const auto newPosePx = UnpackPX(frame1Pixels[48u * 64u + 24u]); // (+4.0): should hit refitted deformed mesh!
                ok &= Check(oldPosePx[0] < 40 && oldPosePx[1] < 40,
                            std::string(tag) + ": Frame 1 old skeletal pose (-4.0) must miss after bone deformation refit");
                ok &= Check(newPosePx[0] > 140 && newPosePx[1] > 100,
                            std::string(tag) + ": Frame 1 deformed skeletal BLAS (+4.0) must hit refitted triangle geometry");
            }
        }

        const uint64_t valDelta = GetRHIValidationErrorCount() - valStart;
        ok &= Check(valDelta == 0ull,
                    std::string(tag) + ": Expected 0 RHI validation errors, got " + std::to_string(valDelta));

        if (ok) {
            std::cout << "[PASS] M47 Scene TLAS & Material GPU checks passed on " << tag << ".\n";
        }
        out.Passed = ok;
        return out;
    }

    bool RunGPUChecks() {
        ProceduralRig rig{};
        if (!Check(BuildSkinnedBlockRig(1.2f, rig), "BuildSkinnedBlockRig failed")) {
            return false;
        }

        const BackendProbeResult d3d = RunBackendGPUCheck(RHI::RHIType::Direct3D12, rig);
        const BackendProbeResult vk  = RunBackendGPUCheck(RHI::RHIType::Vulkan, rig);
        bool ok = d3d.Passed && vk.Passed;

        if (d3d.Executed && vk.Executed &&
            d3d.Frame0Pixels.size() == vk.Frame0Pixels.size() && !d3d.Frame0Pixels.empty()) {
            const double psnr = ComputeRGBA8PSNR(d3d.Frame0Pixels, vk.Frame0Pixels);
            std::cout << "[INFO] M47 Scene TLAS & Material D3D12 vs Vulkan PSNR = " << psnr << " dB\n";
            ok &= Check(psnr >= 45.0, "Cross-backend D3D12 vs Vulkan PSNR must be >= 45.0 dB");
        }
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool cpuOnly = false;
    bool gpuOnly = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") cpuOnly = true;
        else if (arg == "--gpu") gpuOnly = true;
    }

    if (cpuOnly && gpuOnly) {
        std::cerr << "[FAIL] Specify either --cpu-only or --gpu.\n";
        return 1;
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }

    bool ok = true;
    if (!gpuOnly) {
        ok &= RunCPUChecks();
    }
    if (!cpuOnly) {
        ok &= RunGPUChecks();
    }

    subsystems.ShutdownAll();
    return ok ? 0 : 1;
}
