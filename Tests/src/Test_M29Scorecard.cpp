#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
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

    RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:         return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:   return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:          return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:              return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:         return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                  return RHIResourceLayout::Present;
            case nri::Layout::UNDEFINED:
            default:                                    return RHIResourceLayout::Undefined;
        }
    }

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device,
                              const RHI::RHITexture& tex,
                              RHI::RHIResourceLayout curLayout,
                              std::vector<uint32_t>& outPixels) {
        using namespace Kite::RHI;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t align = std::max<uint32_t>(
            256u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rawRowBytes = w * 4u;
        const uint32_t rowPitch = (rawRowBytes + align - 1u) & ~(align - 1u);
        const uint64_t byteSize = static_cast<uint64_t>(rowPitch) * h;

        RHIBuffer rb;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = byteSize;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M29ScorecardReadback";
        if (!rb.Init(rbDesc)) {
            return false;
        }
        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (curLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.offset = 0ull;
        dl.rowPitch = rowPitch;
        dl.slicePitch = static_cast<uint32_t>(byteSize);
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
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        mapped + static_cast<size_t>(y) * rowPitch,
                        rawRowBytes);
        }
        rb.Unmap();
        return true;
    }

    KiteMeshSource MakeWaveTerrainMesh(uint32_t gridN, const std::string& name) {
        KiteMeshSource src{};
        src.Name = name;
        const uint32_t stride = gridN + 1u;
        src.Vertices.resize(static_cast<size_t>(stride) * stride);
        src.Normals.resize(static_cast<size_t>(stride) * stride);
        src.UVs.resize(static_cast<size_t>(stride) * stride);

        constexpr float kExtent = 4.6f;
        for (uint32_t z = 0u; z <= gridN; ++z) {
            const float v = static_cast<float>(z) / static_cast<float>(gridN);
            const float wz = (v - 0.5f) * kExtent;
            for (uint32_t x = 0u; x <= gridN; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(gridN);
                const float wx = (u - 0.5f) * kExtent;
                const float wy = 0.42f * std::sin(wx * 1.4f) * std::cos(wz * 1.3f);
                const float dX = 0.42f * 1.4f * std::cos(wx * 1.4f) * std::cos(wz * 1.3f);
                const float dZ = -0.42f * 1.3f * std::sin(wx * 1.4f) * std::sin(wz * 1.3f);
                const size_t idx = static_cast<size_t>(z) * stride + x;
                src.Vertices[idx] = { wx, wy, wz };
                src.Normals[idx] = glm::normalize(glm::vec3(-dX, 1.0f, -dZ));
                src.UVs[idx] = { u * 4.0f, v * 4.0f };
            }
        }
        src.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6ull);
        for (uint32_t z = 0u; z < gridN; ++z) {
            for (uint32_t x = 0u; x < gridN; ++x) {
                const uint32_t i00 = z * stride + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + stride;
                const uint32_t i11 = i01 + 1u;
                src.Indices.insert(src.Indices.end(), { i00, i01, i10, i10, i01, i11 });
            }
        }
        src.BoundingSize = { kExtent, 1.0f, kExtent };
        src.HalfExtent = { kExtent * 0.5f, 0.5f, kExtent * 0.5f };
        return src;
    }

    KiteMeshSource MakeTorusMesh(uint32_t majorSegs, uint32_t minorSegs, float majorR, float minorR, const std::string& name) {
        KiteMeshSource src{};
        src.Name = name;
        const uint32_t rowStride = minorSegs + 1u;
        src.Vertices.reserve(static_cast<size_t>(majorSegs + 1u) * rowStride);
        src.Normals.reserve(static_cast<size_t>(majorSegs + 1u) * rowStride);
        src.UVs.reserve(static_cast<size_t>(majorSegs + 1u) * rowStride);

        constexpr float kTwoPi = 6.28318530718f;
        for (uint32_t i = 0u; i <= majorSegs; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(majorSegs);
            const float theta = u * kTwoPi;
            const float ct = std::cos(theta);
            const float st = std::sin(theta);
            for (uint32_t j = 0u; j <= minorSegs; ++j) {
                const float v = static_cast<float>(j) / static_cast<float>(minorSegs);
                const float phi = v * kTwoPi;
                const float cp = std::cos(phi);
                const float sp = std::sin(phi);
                const float r = majorR + minorR * cp;
                src.Vertices.push_back({ r * ct, minorR * sp, r * st });
                src.Normals.push_back(glm::normalize(glm::vec3(cp * ct, sp, cp * st)));
                src.UVs.push_back({ u * 4.0f, v * 2.0f });
            }
        }
        src.Indices.reserve(static_cast<size_t>(majorSegs) * minorSegs * 6ull);
        for (uint32_t i = 0u; i < majorSegs; ++i) {
            for (uint32_t j = 0u; j < minorSegs; ++j) {
                const uint32_t i00 = i * rowStride + j;
                const uint32_t i10 = (i + 1u) * rowStride + j;
                const uint32_t i01 = i00 + 1u;
                const uint32_t i11 = i10 + 1u;
                src.Indices.insert(src.Indices.end(), { i00, i10, i01, i01, i10, i11 });
            }
        }
        const float outer = majorR + minorR;
        src.BoundingSize = { outer * 2.0f, minorR * 2.0f, outer * 2.0f };
        src.HalfExtent = { outer, minorR, outer };
        return src;
    }

    KiteMeshSource MakeArchDomeMesh(uint32_t gridN, const std::string& name) {
        KiteMeshSource src{};
        src.Name = name;
        const uint32_t stride = gridN + 1u;
        src.Vertices.resize(static_cast<size_t>(stride) * stride);
        src.Normals.resize(static_cast<size_t>(stride) * stride);
        src.UVs.resize(static_cast<size_t>(stride) * stride);

        constexpr float kRadius = 2.2f;
        for (uint32_t z = 0u; z <= gridN; ++z) {
            const float v = static_cast<float>(z) / static_cast<float>(gridN);
            const float dz = (v - 0.5f) * 2.0f;
            for (uint32_t x = 0u; x <= gridN; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(gridN);
                const float dx = (u - 0.5f) * 2.0f;
                const float r2 = std::min(1.0f, dx * dx + dz * dz);
                const float y = (1.0f - r2) * 1.4f + 0.15f * std::cos(dx * 6.0f) * std::cos(dz * 6.0f);
                const size_t idx = static_cast<size_t>(z) * stride + x;
                src.Vertices[idx] = { dx * kRadius, y, dz * kRadius };
                src.Normals[idx] = glm::normalize(glm::vec3(2.8f * dx / kRadius, 1.0f, 2.8f * dz / kRadius));
                src.UVs[idx] = { u * 2.0f, v * 2.0f };
            }
        }
        src.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6ull);
        for (uint32_t z = 0u; z < gridN; ++z) {
            for (uint32_t x = 0u; x < gridN; ++x) {
                const uint32_t i00 = z * stride + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + stride;
                const uint32_t i11 = i01 + 1u;
                src.Indices.insert(src.Indices.end(), { i00, i01, i10, i10, i01, i11 });
            }
        }
        src.BoundingSize = { kRadius * 2.0f, 1.7f, kRadius * 2.0f };
        src.HalfExtent = { kRadius, 0.85f, kRadius };
        return src;
    }

    struct CookedStaticAsset {
        std::string Name;
        KiteMeshSource Source;
        StaticMeshLODChain LODChain;
        StaticMeshletData Meshlets;
        StaticClusterDAGData ClusterDAG;
        std::vector<uint8_t> CBVHBlob;
        uint32_t SourceTriangles = 0u;
    };

    bool BuildCookedStaticAssets(std::vector<CookedStaticAsset>& outAssets) {
        outAssets.clear();
        std::array<KiteMeshSource, 3> sources = {
            MakeWaveTerrainMesh(160u, "M29ScorecardTerrain160"),     // 51,200 tris
            MakeTorusMesh(128u, 64u, 1.9f, 0.72f, "M29ScorecardTorus"), // 16,384 tris
            MakeArchDomeMesh(96u, "M29ScorecardDome96")             // 18,432 tris
        };

        for (size_t i = 0; i < sources.size(); ++i) {
            CookedStaticAsset asset{};
            asset.Name = sources[i].Name;
            asset.Source = std::move(sources[i]);
            asset.SourceTriangles = static_cast<uint32_t>(asset.Source.Indices.size() / 3u);

            std::vector<uint8_t> kitebinBytes;
            if (!Check(AssetSerializer::SerializeKiteBinaryWithDerived(
                           asset.Source,
                           kitebinBytes,
                           SHA256Digest{},
                           StaticMeshLODProfile{}, true,
                           StaticMeshletProfile{}, true,
                           {},
                           &asset.LODChain,
                           &asset.Meshlets,
                           StaticClusterDAGProfile{}, true, &asset.ClusterDAG),
                       "SerializeKiteBinaryWithDerived failed for " + asset.Name)) {
                return false;
            }
            std::string err;
            if (!Check(StaticClusterDAGBuilder::PackGPUBVHBlob(asset.ClusterDAG, asset.CBVHBlob, &err, true),
                       "PackGPUBVHBlob failed for " + asset.Name + ": " + err)) {
                return false;
            }
            outAssets.push_back(std::move(asset));
        }
        return true;
    }

    struct ProceduralDeformedRig {
        SkeletalMeshData MeshData;
        SkeletalClusterData ClusterData;
        std::vector<uint8_t> PackedSCLUBlob;
        uint32_t SourceTriangles = 0u;
    };

    bool BuildProceduralSkeletalRig(uint32_t ringsY, uint32_t sectors, ProceduralDeformedRig& out) {
        out = {};
        auto skel = std::make_shared<Skeleton>("M29ScorecardSkel");
        Bone root{};
        root.ID = 0;
        root.Name = "Root";
        root.ParentID = -1;
        root.InverseBindMatrix = glm::mat4(1.0f);
        Bone upper{};
        upper.ID = 1;
        upper.Name = "Upper";
        upper.ParentID = 0;
        upper.InverseBindMatrix = glm::mat4(1.0f);
        skel->AddBone(root);
        skel->AddBone(upper);
        out.MeshData.Name = "M29ScorecardRig";
        out.MeshData.SkeletonRef = skel;

        for (uint32_t iy = 0u; iy <= ringsY; ++iy) {
            const float ty = static_cast<float>(iy) / static_cast<float>(ringsY);
            const float y = ty * 1.6f;
            const float w1 = glm::clamp((ty - 0.35f) / 0.30f, 0.0f, 1.0f);
            const float w0 = 1.0f - w1;
            for (uint32_t is = 0u; is <= sectors; ++is) {
                const float ts = static_cast<float>(is) / static_cast<float>(sectors);
                const float ang = ts * 6.28318530718f;
                const float nx = std::cos(ang);
                const float nz = std::sin(ang);
                SkeletalVertex v{};
                v.Position = glm::vec3(nx * 0.22f, y, nz * 0.22f);
                v.Normal = glm::vec3(nx, 0.0f, nz);
                v.Tangent = glm::vec4(-nz, 0.0f, nx, 1.0f);
                v.TexCoord = glm::vec2(ts, ty);
                v.Color = glm::vec4(1.0f);
                v.JointIndices = glm::uvec4(0u, (w1 > 0.0f) ? 1u : 0u, 0u, 0u);
                v.JointWeights = glm::vec4(w0, w1, 0.0f, 0.0f);
                out.MeshData.Vertices.push_back(v);
            }
        }
        const uint32_t stride = sectors + 1u;
        for (uint32_t iy = 0u; iy < ringsY; ++iy) {
            for (uint32_t is = 0u; is < sectors; ++is) {
                const uint32_t a = iy * stride + is;
                const uint32_t b = a + 1u;
                const uint32_t c = (iy + 1u) * stride + is;
                const uint32_t d = c + 1u;
                out.MeshData.Indices.insert(out.MeshData.Indices.end(), { a, c, b, b, c, d });
            }
        }
        SkeletalSubmesh sm{};
        sm.FirstIndex = 0u;
        sm.IndexCount = static_cast<uint32_t>(out.MeshData.Indices.size());
        sm.MaterialSlot = 0u;
        out.MeshData.Submeshes.push_back(sm);
        out.MeshData.MaterialSlots.push_back({ "body", "Body", "" });
        out.MeshData.BoundsMin = { -0.22f, 0.0f, -0.22f };
        out.MeshData.BoundsMax = {  0.22f, 1.6f,  0.22f };
        out.SourceTriangles = static_cast<uint32_t>(out.MeshData.Indices.size() / 3u);

        const auto clusterRes = SkeletalClusterBuilder::Build(out.MeshData);
        if (!clusterRes.Success || clusterRes.Data.Clusters.size() < 4u) {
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

    glm::mat4 BuildUpperPose(float angleDeg) {
        const glm::mat4 pivotTo = glm::translate(glm::mat4(1.0f), { 0.0f, 0.8f, 0.0f });
        const glm::mat4 pivotFrom = glm::translate(glm::mat4(1.0f), { 0.0f, -0.8f, 0.0f });
        const glm::mat4 rot = glm::rotate(glm::mat4(1.0f), glm::radians(angleDeg), { 0.0f, 0.0f, 1.0f });
        return pivotTo * rot * pivotFrom;
    }

    double Percentile(std::vector<double> values, double q) {
        if (values.empty()) return 0.0;
        std::sort(values.begin(), values.end());
        const double pos = q * static_cast<double>(values.size() - 1u);
        const size_t lo = static_cast<size_t>(std::floor(pos));
        const size_t hi = std::min(values.size() - 1u, lo + 1u);
        const double t = pos - static_cast<double>(lo);
        return values[lo] * (1.0 - t) + values[hi] * t;
    }

    struct ScorecardOptions {
        // Lean default for CTest; heavy Release soak uses --frames 1000 --no-validation.
        uint32_t SoakFrames = 12u;
        uint32_t MatrixFrames = 6u;
        bool MatrixFramesExplicit = false;
        bool RunD3D12 = true;
        bool RunVulkan = true;
        bool EnableValidation = true;
        std::filesystem::path ReportFile;
    };

    struct RouteConfig {
        std::string Name;
        GeometryVisibilityMode GeometryRoute = GeometryVisibilityMode::VisibilityMeshShader;
        bool UseVSM = true;
        bool ForceM23 = false;
        bool IsPrimarySoak = false;
    };

    struct ScorecardCellResult {
        std::string AdapterName;
        std::string Backend;
        std::string Resolution;
        std::string RouteName;
        uint32_t MeasuredFrames = 0u;
        double CpuP50Ms = 0.0;
        double CpuP95Ms = 0.0;
        double CpuP99Ms = 0.0;
        bool GpuValid = false;
        double GpuP50Ms = 0.0;
        double GpuP95Ms = 0.0;
        double VsmMarkGpuP50Ms = 0.0;
        double VsmDirtyGpuP50Ms = 0.0;
        double VsmCullGpuP50Ms = 0.0;
        double VsmRasterGpuP50Ms = 0.0;
        double VsmTotalGpuP50Ms = 0.0;
        double SkelSkinGpuP50Ms = 0.0;
        double VisGeomGpuP50Ms = 0.0;
        double VisResolveGpuP50Ms = 0.0;
        float MeanVsmCacheHitPct = 0.0f;
        uint32_t VsmPagesPeak = 0u;
        uint32_t VsmCapacityPages = 0u;
        double VsmPoolMB = 0.0;
        uint32_t VsmClipmaps = 0u;
        uint32_t VsmLocalViews = 0u;
        uint32_t ActiveDeformedSkins = 0u;
        uint64_t SkelArenaUsedBytes = 0ull;
        int64_t SteadyStateMemoryDeltaBytes = 0ll;
        uint32_t NonBlackPixels = 0u;
        uint64_t ValidationErrors = 0ull;
        bool Passed = false;
    };

    bool RunBackendScorecard(RHI::RHIType backend,
                             const std::vector<CookedStaticAsset>& staticAssets,
                             const ProceduralDeformedRig& skelRig,
                             const ScorecardOptions& opts,
                             std::vector<ScorecardCellResult>& outCells,
                             uint64_t& outTotalSourceTriangles,
                             std::string& outAdapterName) {
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";

#ifdef KITE_SOURCE_DIR
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            (std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders").string());
#else
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory("Engine/Resources/Shaders");
#endif

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = opts.EnableValidation;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping M29 scorecard backend.\n";
            return true;
        }

        const auto& caps = device.GetCapabilities();
        outAdapterName = caps.AdapterName;
        const bool canVSM = caps.SupportsR32UIntStorageAtomics && caps.SupportsMeshShaderInterface;

        struct DeviceCleanupGuard {
            ~DeviceCleanupGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard;

        bool ok = true;
        const uint64_t valErrorsStart = RHI::GetRHIValidationErrorCount();

        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            return false;
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev = nullptr;
            RHISceneRenderer* Renderer = nullptr;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (Renderer) Renderer->Shutdown();
            }
        } rendererGuard{ &device, &renderer };

        // Upload static fallback LOD meshes & admit CDAG v2 CBVH into UnifiedGeometryArena.
        std::vector<std::shared_ptr<RHI::RHIMesh>> rhiMeshes;
        std::vector<std::shared_ptr<const RHI::RHIMeshView>> rhiViews;
        for (size_t aIdx = 0; aIdx < staticAssets.size(); ++aIdx) {
            const auto& asset = staticAssets[aIdx];
            std::vector<RHI::RHIRawMeshLODInput> lodInputs;
            lodInputs.reserve(asset.LODChain.Levels.size());
            for (const auto& lvl : asset.LODChain.Levels) {
                RHI::RHIRawMeshLODInput raw{};
                raw.Positions = lvl.Positions;
                raw.Normals = lvl.Normals;
                raw.UVs = lvl.UVs;
                raw.Indices = lvl.Indices;
                raw.RelativeError = lvl.RelativeError;
                raw.ObjectSpaceError = lvl.ObjectSpaceError;
                lodInputs.push_back(std::move(raw));
            }
            auto mesh = RHI::RHIMesh::CreateFromRawWithLODs(lodInputs, glm::vec4(1.0f), asset.Name, 45.0f);
            if (!Check(mesh && mesh->IsValid(), std::string(tag) + ": CreateFromRawWithLODs failed for " + asset.Name)) {
                return false;
            }
            auto view = mesh->CaptureView();
            AssetGeometryAdmissionRequest req{};
            req.AssetKey = 98001ull + aIdx;
            req.AssetName = asset.Name;
            req.FallbackMeshView = view;
            req.OptionalMeshlets = &asset.Meshlets;
            req.OptionalHierarchyData = asset.CBVHBlob.data();
            req.OptionalHierarchyBytes = asset.CBVHBlob.size();
            AssetAdmissionReport admRep{};
            const ArenaGeometryHandle h = renderer.GetGeometryArena()->AdmitAssetGeneration(req, nullptr, &admRep);
            ok &= Check(h.Valid &&
                        admRep.Status == GeometryAdmissionStatus::AdmittedFallbackAndMeshlets &&
                        admRep.HierarchyResident,
                        std::string(tag) + ": AdmitAssetGeneration failed for " + asset.Name + ": " + admRep.Reason);
            rhiMeshes.push_back(std::move(mesh));
            rhiViews.push_back(std::move(view));
        }

        // Upload procedural skeletal mesh + SCLU cluster metadata.
        std::shared_ptr<RHI::RHISkinnedMesh> rhiSkinnedMesh;
        std::shared_ptr<const RHI::RHISkinnedMeshView> rhiSkinnedView;
        {
            std::vector<RHI::RHISkinnedVertex3D> rhiVerts(skelRig.MeshData.Vertices.size());
            for (size_t i = 0u; i < skelRig.MeshData.Vertices.size(); ++i) {
                const auto& sv = skelRig.MeshData.Vertices[i];
                rhiVerts[i].Position = sv.Position;
                rhiVerts[i].Normal = sv.Normal;
                rhiVerts[i].Tangent = sv.Tangent;
                rhiVerts[i].TexCoord = sv.TexCoord;
                rhiVerts[i].Color = sv.Color;
                rhiVerts[i].JointIndices = sv.JointIndices;
                rhiVerts[i].JointWeights = sv.JointWeights;
            }
            std::vector<RHI::RHISkinnedSubmesh> rhiSubs(1);
            rhiSubs[0].Name = "Body";
            rhiSubs[0].MaterialSlotIndex = 0u;
            rhiSubs[0].IndexOffset = 0u;
            rhiSubs[0].IndexCount = static_cast<uint32_t>(skelRig.MeshData.Indices.size());
            rhiSubs[0].VertexOffset = 0u;
            rhiSubs[0].VertexCount = static_cast<uint32_t>(rhiVerts.size());
            rhiSubs[0].BoundingMin = skelRig.MeshData.BoundsMin;
            rhiSubs[0].BoundingMax = skelRig.MeshData.BoundsMax;

            rhiSkinnedMesh = std::make_shared<RHI::RHISkinnedMesh>();
            if (!Check(rhiSkinnedMesh->Init(rhiVerts, skelRig.MeshData.Indices, rhiSubs, "M29ScorecardSkel") &&
                       rhiSkinnedMesh->InitClusterMetadata(
                           skelRig.PackedSCLUBlob, static_cast<uint32_t>(skelRig.ClusterData.Clusters.size())),
                       std::string(tag) + ": Failed uploading RHISkinnedMesh + SCLU")) {
                return false;
            }
            rhiSkinnedView = rhiSkinnedMesh->CaptureView();
            if (!Check(rhiSkinnedView && rhiSkinnedView->IsValid() && rhiSkinnedView->HasClusterMetadata(),
                       std::string(tag) + ": RHISkinnedMeshView missing cluster metadata")) {
                return false;
            }
        }

        // Build 8 varied PBR materials.
        std::vector<std::shared_ptr<RHI::RHIMaterial>> materials;
        for (uint32_t m = 0u; m < 8u; ++m) {
            RHI::RHIMaterialDesc md{};
            md.Name = "M29ScorecardMat_" + std::to_string(m);
            md.ShadingModel = RHI::RHIShadingModel::SolidColor;
            md.BaseColor = {
                0.28f + 0.08f * static_cast<float>(m),
                0.76f - 0.06f * static_cast<float>(m),
                0.35f + 0.07f * static_cast<float>((m * 3u) % 8u),
                1.0f
            };
            md.Roughness = 0.25f + 0.08f * static_cast<float>(m);
            md.Metallic = (m % 2u == 0u) ? 0.12f : 0.78f;
            materials.push_back(std::make_shared<RHI::RHIMaterial>(md));
        }

        // Build 10.61M+ source triangle RenderWorld:
        // 160 * 51,200 + 80 * 16,384 + 60 * 18,432 + 5 * 896 = 10,613,120 tris.
        RenderWorld world{};
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.42f, 0.86f, 0.30f));
            sun.Color = { 1.0f, 0.96f, 0.90f };
            sun.Intensity = 3.2f;
            sun.AmbientIntensity = 0.22f;
            sun.CastsShadows = true;
            sun.MaxShadowDistance = 120.0f;
            world.DirectionalLight = sun;

            // 3 shadow-casting foreground spot lights
            for (uint32_t s = 0u; s < 3u; ++s) {
                RenderSpotLight spot{};
                spot.EntityID = 4000u + s;
                const float x = (static_cast<float>(s) - 1.0f) * 6.0f;
                spot.Position = { x, 8.5f, -10.0f - static_cast<float>(s % 2u) * 6.0f };
                spot.Direction = glm::normalize(glm::vec3(0.0f, -1.0f, -0.25f));
                spot.Color = { 1.0f, 0.92f, 0.80f };
                spot.Intensity = 12.0f;
                spot.Range = 18.0f;
                spot.InnerAngle = 18.0f;
                spot.OuterAngle = 32.0f;
                spot.Shadows.CastShadows = true;
                world.SpotLights.push_back(spot);
            }

            // 1 shadow-casting local point light (6 cube faces = 9 local VSM views total) + 17 non-shadowed fill point lights
            for (uint32_t l = 0u; l < 18u; ++l) {
                RenderPointLight pt{};
                pt.EntityID = 5000u + l;
                const uint32_t gx = l % 6u;
                const uint32_t gz = l / 6u;
                pt.Position = {
                    (static_cast<float>(gx) - 2.5f) * 9.0f,
                    5.5f,
                    -6.0f - static_cast<float>(gz) * 14.0f
                };
                pt.Color = {
                    0.5f + 0.5f * std::sin(static_cast<float>(l) * 0.7f),
                    0.5f + 0.5f * std::cos(static_cast<float>(l) * 1.1f),
                    0.6f + 0.4f * std::sin(static_cast<float>(l) * 1.9f)
                };
                pt.Intensity = (l == 0u) ? 8.0f : 4.0f;
                pt.Radius = (l == 0u) ? 14.0f : 18.0f;
                pt.Shadows.CastShadows = (l == 0u);
                world.PointLights.push_back(pt);
            }

            uint64_t totalTris = 0ull;
            uint32_t entID = 100u;
            const std::array<uint32_t, 3> counts = { 160u, 80u, 60u };
            uint32_t globalIdx = 0u;
            for (size_t aIdx = 0; aIdx < counts.size(); ++aIdx) {
                for (uint32_t k = 0u; k < counts[aIdx]; ++k) {
                    const uint32_t colIdx = globalIdx % 15u;
                    const uint32_t rowIdx = globalIdx / 15u;
                    const float depthFrac = static_cast<float>(rowIdx) / 19.0f;
                    const float z = -4.0f - depthFrac * 68.0f;
                    const float xSpread = 5.2f + depthFrac * 18.0f;
                    const float x = (static_cast<float>(colIdx) - 7.0f) * (xSpread * 0.18f);
                    const float y = (aIdx == 1u) ? 2.4f : ((aIdx == 2u) ? 4.4f : 0.0f);
                    const float sc = (aIdx == 0u) ? 0.95f : 0.75f;

                    glm::mat4 xf = glm::translate(glm::mat4(1.0f), { x, y, z });
                    xf = glm::scale(xf, glm::vec3(sc));

                    RenderMeshInstance inst{};
                    inst.EntityID = entID;
                    inst.StableUUID = static_cast<uint64_t>(entID);
                    inst.NativeMesh = rhiMeshes[aIdx];
                    inst.NativeView = rhiViews[aIdx];
                    inst.WorldTransform = xf;
                    inst.PrevWorldTransform = xf;
                    const auto& mat = materials[globalIdx % materials.size()];
                    inst.Material.RHIMaterialAsset = mat;
                    inst.Material.MaterialUUID = 70000ull + (globalIdx % materials.size());
                    inst.Material.AlbedoColor = mat->GetDesc().BaseColor;
                    inst.Material.Roughness = mat->GetDesc().Roughness;
                    inst.Material.Metallic = mat->GetDesc().Metallic;
                    inst.CastsShadows = true;
                    world.Meshes.push_back(std::move(inst));

                    totalTris += staticAssets[aIdx].SourceTriangles;
                    ++entID;
                    ++globalIdx;
                }
            }

            // 4 opt-in Compute Skeletal Nanite rigs + 1 standard space6 rig in foreground
            const auto& rigMat = materials[1];
            RenderMaterialData rigMatData{};
            rigMatData.RHIMaterialAsset = rigMat;
            rigMatData.MaterialUUID = 70001ull;
            rigMatData.AlbedoColor = rigMat->GetDesc().BaseColor;
            rigMatData.Roughness = rigMat->GetDesc().Roughness;
            rigMatData.Metallic = rigMat->GetDesc().Metallic;

            const glm::mat4 idBone(1.0f);
            for (uint32_t si = 0u; si < 5u; ++si) {
                const bool isOptIn = (si < 4u);
                const float sx = (static_cast<float>(si) - 2.0f) * 1.4f;
                const float sz = -6.0f - static_cast<float>(si % 2u) * 2.0f;
                RenderSkinInstance skin{};
                skin.EntityID = 900u + si;
                skin.StableUUID = 0xBEEF0001ull + si;
                skin.Visible = true;
                skin.CastsShadows = true;
                skin.EnableNaniteDeformation = isOptIn;
                skin.NativeMesh = rhiSkinnedMesh;
                skin.NativeView = rhiSkinnedView;
                skin.ActiveBoneCount = 2u;
                skin.WorldTransform = glm::translate(glm::mat4(1.0f), { sx, 0.5f, sz });
                skin.PrevWorldTransform = skin.WorldTransform;
                skin.HasMotionHistory = true;
                skin.BoneMatrices = { idBone, idBone };
                skin.CurrPalette = { PackMat3x4(idBone), PackMat3x4(idBone) };
                skin.PrevPalette = { PackMat3x4(idBone), PackMat3x4(idBone) };
                skin.SubmeshMaterials = { rigMatData };
                world.Skins.push_back(std::move(skin));
                totalTris += skelRig.SourceTriangles;
            }

            outTotalSourceTriangles = totalTris;
            ok &= Check(totalTris >= 10'000'000ull,
                        std::string(tag) + ": Scene must contain >= 10M source triangles (got " +
                        std::to_string(totalTris) + ")");
        }

        const std::vector<RouteConfig> routes = {
            { "Full_M26_M29_VSM_Skeletal", GeometryVisibilityMode::VisibilityMeshShader, true,  false, true  },
            { "M26_M23_CSM_Local",         GeometryVisibilityMode::VisibilityMeshShader, false, true,  false },
            { "CPUForward_Compat",         GeometryVisibilityMode::CPUForward,           false, false, false }
        };

        struct ResDesc {
            const char* Label;
            uint32_t W;
            uint32_t H;
        };
        const std::array<ResDesc, 2> resolutions = { {
            { "1080p", 1920u, 1080u },
            { "1440p", 2560u, 1440u }
        } };

        for (const auto& res : resolutions) {
            device.WaitIdle();
            RHI::RHITexture col, dep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(
                res.W, res.H, RHI::RHITextureFormat::RGBA8_UNORM, std::string("M29ScoreCol_") + res.Label);
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            if (!Check(col.Init(colDesc) &&
                       dep.Init(RHI::RHITextureDesc::DepthStencil2D(res.W, res.H, RHI::RHITextureFormat::D32_FLOAT,
                                                                    std::string("M29ScoreDep_") + res.Label)),
                       std::string(tag) + ": Failed allocating " + res.Label + " targets")) {
                return false;
            }

            PerspectiveCamera cam;
            cam.SetPerspective(55.0f, static_cast<float>(res.W) / static_cast<float>(res.H), 0.25f, 250.0f);

            for (const auto& route : routes) {
                if (route.UseVSM && !canVSM) {
                    continue;
                }

                const bool isPrimarySoak = route.IsPrimarySoak && std::string_view(res.Label) == "1080p";
                const uint32_t measuredCount = isPrimarySoak ? opts.SoakFrames : opts.MatrixFrames;
                const uint32_t warmupCount = route.UseVSM ? 8u : 4u;
                const uint32_t steadyCheckFrame = std::min(measuredCount - 1u, std::max(2u, measuredCount / 4u));

                SceneRenderSettings settings{};
                settings.GeometryRouteMode = route.GeometryRoute;
                settings.NaniteSWThresholdPx = (route.GeometryRoute == GeometryVisibilityMode::VisibilityMeshShader) ? 4.0f : 0.0f;
                settings.EnableClusteredLighting = true;
                settings.EnableBindlessMaterials = (route.GeometryRoute != GeometryVisibilityMode::CPUForward);
                settings.EnableShadows = true;
                settings.EnableVirtualShadowMaps = route.UseVSM;
                settings.ForceM23Shadows = route.ForceM23;
                settings.VSMDirectionalClipmapCount = 4u;
                settings.VSMClipmap0WorldExtent = 32.0f;
                settings.VSMPhysicalPoolBudgetMB = 64u;
                settings.SkeletalDeformedArenaBudgetMB = 32u;
                settings.VSMFilter = VSMFilterMode::SoftPCF;
                settings.EnableMeshLOD = true;
                settings.EnableShadowLOD = true;
                settings.EnableSkybox = false;
                settings.EnableTAA = false;
                settings.EnableToneMapping = false;

                auto updateAnimatedPoses = [&](uint32_t globalFrameIdx) {
                    for (uint32_t si = 0u; si < 4u; ++si) {
                        const float angPrev = (globalFrameIdx > 0u)
                            ? std::sin(static_cast<float>(globalFrameIdx - 1u) * 0.02f + static_cast<float>(si)) * 10.0f
                            : 0.0f;
                        const float angCurr =
                            std::sin(static_cast<float>(globalFrameIdx) * 0.02f + static_cast<float>(si)) * 10.0f;
                        const glm::mat4 mPrev = BuildUpperPose(angPrev);
                        const glm::mat4 mCurr = BuildUpperPose(angCurr);
                        const glm::mat4 idBone(1.0f);
                        world.Skins[si].BoneMatrices = { idBone, mCurr };
                        world.Skins[si].CurrPalette = { PackMat3x4(idBone), PackMat3x4(mCurr) };
                        world.Skins[si].PrevPalette = { PackMat3x4(idBone), PackMat3x4(mPrev) };
                    }
                };

                for (uint32_t wIdx = 0u; wIdx < warmupCount; ++wIdx) {
                    const glm::vec3 eye{ 0.0f, 9.5f, 12.0f };
                    cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f, 1.5f, -24.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);
                    updateAnimatedPoses(wIdx);
                    renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, wIdx == 0u);
                }

                std::vector<double> cpuSamples;
                std::vector<double> gpuSamples;
                std::map<std::string, std::vector<double>> passSamples;
                cpuSamples.reserve(measuredCount);
                gpuSamples.reserve(measuredCount);

                double sumCacheHit = 0.0;
                uint32_t cacheSamples = 0u;
                uint32_t peakVsmPages = 0u;
                uint32_t capVsmPages = 0u;
                double peakVsmPoolMB = 0.0;
                uint32_t clipmapsSeen = 0u;
                uint32_t localViewsSeen = 0u;
                uint32_t activeDeformedSkins = 0u;
                uint64_t peakSkelArenaBytes = 0ull;
                uint64_t steadyBaseBytes = 0ull;
                uint64_t finalBytes = 0ull;
                uint32_t nonBlackPixels = 0u;
                bool cellOk = true;
                const uint64_t cellValStart = RHI::GetRHIValidationErrorCount();

                for (uint32_t f = 0u; f < measuredCount; ++f) {
                    // Subtle camera drift tests toroidal clipmap scrolling while sustaining high cache reuse.
                    const float t = static_cast<float>(f);
                    const glm::vec3 eye{ std::sin(t * 0.015f) * 1.4f, 9.5f, 12.0f + std::cos(t * 0.01f) * 0.6f };
                    cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f, 1.5f, -24.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);
                    updateAnimatedPoses(warmupCount + f);

                    const auto t0 = std::chrono::steady_clock::now();
                    renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
                    const auto t1 = std::chrono::steady_clock::now();
                    const double wallMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

                    cellOk &= Check(renderer.WasLastRenderSuccessful(),
                                    std::string(tag) + " " + res.Label + " " + route.Name +
                                    ": RenderWorldView failed at frame " + std::to_string(f));
                    cpuSamples.push_back(wallMs);

                    const auto& fDiag = renderer.GetDiagnostics().GetFrame();
                    const auto& vsm = fDiag.VSMTelemetry;
                    const auto& skel = fDiag.SkeletalNaniteTelemetry;
                    const auto& nt = fDiag.NaniteTelemetry;

                    if (route.UseVSM) {
                        cellOk &= Check(vsm.Active && vsm.EffectiveShadowRoute == "VirtualShadowMaps",
                                        std::string(tag) + " " + res.Label + ": Expected active VSM shadow route");
                        cellOk &= Check(vsm.PhysicalPoolBytes <= 64ull * 1024ull * 1024ull &&
                                        vsm.PhysicalPagesAllocated <= vsm.PhysicalPoolCapacityPages,
                                        std::string(tag) + " " + res.Label + ": VSM physical pool exceeded 64 MB budget");
                        if (f >= 1u && vsm.RequestedPages > 0u) {
                            sumCacheHit += static_cast<double>(vsm.CacheHitRate);
                            ++cacheSamples;
                        }
                        peakVsmPages = std::max(peakVsmPages, vsm.PhysicalPagesAllocated);
                        capVsmPages = std::max(capVsmPages, vsm.PhysicalPoolCapacityPages);
                        peakVsmPoolMB = std::max(peakVsmPoolMB, static_cast<double>(vsm.PhysicalPoolBytes) / (1024.0 * 1024.0));
                        clipmapsSeen = std::max(clipmapsSeen, vsm.ActiveDirectionalClipmaps);
                        localViewsSeen = std::max(localViewsSeen, vsm.ActiveLocalVSMViews);

                        cellOk &= Check(skel.Active && skel.ActiveSkinCount == 4u && skel.FallbackToSpace6Count == 0u &&
                                        skel.DeformedArenaUsedBytes > 0ull &&
                                        skel.DeformedArenaUsedBytes <= 32ull * 1024ull * 1024ull,
                                        std::string(tag) + " " + res.Label + ": Expected 4 active deformed Skeletal Nanite skins within 32 MB");
                        activeDeformedSkins = std::max(activeDeformedSkins, skel.ActiveSkinCount);
                        peakSkelArenaBytes = std::max(peakSkelArenaBytes, skel.DeformedArenaUsedBytes);
                    } else if (route.ForceM23) {
                        cellOk &= Check(!vsm.Active && vsm.EffectiveShadowRoute == "M23CascadedAndLocal" && nt.Active,
                                        std::string(tag) + " " + res.Label + " M26_M23_CSM_Local route mismatch");
                    } else {
                        cellOk &= Check(!vsm.Active && !nt.Active && nt.FallbackForwardDrawCount > 0u,
                                        std::string(tag) + " " + res.Label + " CPUForward_Compat route mismatch");
                    }

                    if (renderer.IsLastGPUTimestampValid()) {
                        const auto& gpuFrame = renderer.GetLastGPUTimingFrame();
                        if (gpuFrame.Milliseconds > 0.0) {
                            gpuSamples.push_back(gpuFrame.Milliseconds);
                        }
                        for (const auto& gp : gpuFrame.Passes) {
                            if (gp.Validity == DiagnosticValidity::Valid) {
                                passSamples[gp.Name].push_back(gp.Milliseconds);
                            }
                        }
                    }

                    if (f == 0u) {
                        std::vector<uint32_t> pixels;
                        const auto lease = device.GetResources().AcquireNative(col.GetNative());
                        const auto state = lease
                            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
                            : std::nullopt;
                        const auto curLayout = state.has_value()
                            ? FromNRILayout(state->layout)
                            : RHI::RHIResourceLayout::ShaderResource;
                        cellOk &= Check(ReadbackRGBA8Texture(device, col, curLayout, pixels),
                                        std::string(tag) + " " + res.Label + " " + route.Name + ": Color readback failed");
                        for (uint32_t px : pixels) {
                            if ((px & 0x00FFFFFFu) != 0u) ++nonBlackPixels;
                        }
                        cellOk &= Check(nonBlackPixels >= (res.W * res.H) / 20u,
                                        std::string(tag) + " " + res.Label + " " + route.Name +
                                        ": Expected >= 5% non-black pixels (got " + std::to_string(nonBlackPixels) + ")");
                    }

                    const uint64_t memBytes = MemoryTelemetryRegistry::Get().GetSnapshot().TotalPhysicalBytes;
                    if (f == steadyCheckFrame) {
                        steadyBaseBytes = memBytes;
                    }
                    if (f + 1u == measuredCount) {
                        finalBytes = memBytes;
                    }

                    if (isPrimarySoak && ((f + 1u) % 100u == 0u || f + 1u == measuredCount)) {
                        std::cout << "[PROGRESS] " << tag << " " << res.Label << " " << route.Name
                                  << " frame " << (f + 1u) << "/" << measuredCount
                                  << " (vsmHit=" << std::fixed << std::setprecision(1) << (vsm.CacheHitRate * 100.0f) << "%"
                                  << ", vsmPages=" << vsm.PhysicalPagesAllocated << "/" << vsm.PhysicalPoolCapacityPages
                                  << ", skelKB=" << (skel.DeformedArenaUsedBytes / 1024ull) << ")\n" << std::flush;
                    }
                }

                device.WaitIdle();
                const uint64_t cellValErrors = RHI::GetRHIValidationErrorCount() - cellValStart;
                if (opts.EnableValidation) {
                    cellOk &= Check(cellValErrors == 0ull,
                                    std::string(tag) + " " + res.Label + " " + route.Name +
                                    ": RHI validation error count = " + std::to_string(cellValErrors));
                }

                auto passP50 = [&](std::initializer_list<const char*> names) -> double {
                    double total = 0.0;
                    for (const char* nm : names) {
                        auto it = passSamples.find(nm);
                        if (it != passSamples.end() && !it->second.empty()) {
                            total += Percentile(it->second, 0.50);
                        }
                    }
                    return total;
                };

                ScorecardCellResult cell{};
                cell.AdapterName = outAdapterName;
                cell.Backend = tag;
                cell.Resolution = res.Label;
                cell.RouteName = route.Name;
                cell.MeasuredFrames = measuredCount;
                cell.CpuP50Ms = Percentile(cpuSamples, 0.50);
                cell.CpuP95Ms = Percentile(cpuSamples, 0.95);
                cell.CpuP99Ms = Percentile(cpuSamples, 0.99);
                cell.GpuValid = !gpuSamples.empty();
                cell.GpuP50Ms = Percentile(gpuSamples, 0.50);
                cell.GpuP95Ms = Percentile(gpuSamples, 0.95);
                cell.VsmMarkGpuP50Ms = passP50({ "VSMMarkPages" });
                cell.VsmDirtyGpuP50Ms = passP50({ "VSMDirtyPyramid" });
                cell.VsmCullGpuP50Ms = passP50({ "VSMClusterCull" });
                cell.VsmRasterGpuP50Ms = passP50({ "VSMShadowRaster" });
                cell.VsmTotalGpuP50Ms = cell.VsmMarkGpuP50Ms + cell.VsmDirtyGpuP50Ms + cell.VsmCullGpuP50Ms + cell.VsmRasterGpuP50Ms;
                cell.SkelSkinGpuP50Ms = passP50({ "ComputeSkinningArena" });
                cell.VisGeomGpuP50Ms = passP50({
                    "VisBufferDAGSelect", "VisBufferPhase1Cull", "VisBufferHiZMax", "VisBufferPhase2Retest",
                    "VisBufferRaster", "VisBufferPhase2Raster", "VisBufferSWRaster", "VisBufferDepthExport"
                });
                cell.VisResolveGpuP50Ms = passP50({ "VisMaterialEvaluate", "VisDeferredLighting" });
                cell.MeanVsmCacheHitPct = (cacheSamples > 0u)
                    ? static_cast<float>((sumCacheHit / static_cast<double>(cacheSamples)) * 100.0)
                    : 0.0f;
                cell.VsmPagesPeak = peakVsmPages;
                cell.VsmCapacityPages = capVsmPages;
                cell.VsmPoolMB = peakVsmPoolMB;
                cell.VsmClipmaps = clipmapsSeen;
                cell.VsmLocalViews = localViewsSeen;
                cell.ActiveDeformedSkins = activeDeformedSkins;
                cell.SkelArenaUsedBytes = peakSkelArenaBytes;
                cell.SteadyStateMemoryDeltaBytes = static_cast<int64_t>(finalBytes) - static_cast<int64_t>(steadyBaseBytes);
                cell.NonBlackPixels = nonBlackPixels;
                cell.ValidationErrors = cellValErrors;

                if (route.UseVSM) {
                    cellOk &= Check(clipmapsSeen == 4u && localViewsSeen >= 4u,
                                    std::string(tag) + " " + res.Label + ": Expected 4 directional clipmaps and >= 4 local VSM views (got clipmaps=" +
                                    std::to_string(clipmapsSeen) + ", local=" + std::to_string(localViewsSeen) + ")");
                    const float minHit = isPrimarySoak ? 90.0f : 75.0f;
                    cellOk &= Check(cell.MeanVsmCacheHitPct >= minHit,
                                    std::string(tag) + " " + res.Label + ": Mean VSM CacheHitPct (" +
                                    std::to_string(cell.MeanVsmCacheHitPct) + "%) below threshold (" + std::to_string(minHit) + "%)");
                    if (isPrimarySoak) {
                        cellOk &= Check(cell.SteadyStateMemoryDeltaBytes <= 0ll,
                                        std::string(tag) + ": Primary soak steady-state memory delta must be <= 0 bytes (got " +
                                        std::to_string(cell.SteadyStateMemoryDeltaBytes) + ")");
                    }
                }

                cell.Passed = cellOk;
                ok &= cellOk;
                std::cout << "[SCORECARD] " << cell.Backend << " | " << cell.Resolution << " | " << cell.RouteName
                          << " | frames=" << cell.MeasuredFrames
                          << " | CPU p50=" << std::fixed << std::setprecision(2) << cell.CpuP50Ms << " ms"
                          << " | GPU p50=" << (cell.GpuValid ? std::to_string(cell.GpuP50Ms) : "N/A") << " ms"
                          << " | VSM p50=" << cell.VsmTotalGpuP50Ms << " ms"
                          << " | CacheHit=" << std::setprecision(1) << cell.MeanVsmCacheHitPct << "%"
                          << " | MemDelta=" << cell.SteadyStateMemoryDeltaBytes << " B"
                          << " | " << (cell.Passed ? "PASS" : "FAIL") << "\n" << std::flush;
                outCells.push_back(std::move(cell));
            }
        }

        const uint64_t valErrorsTotal = RHI::GetRHIValidationErrorCount() - valErrorsStart;
        if (opts.EnableValidation) {
            ok &= Check(!device.GetFirstError().has_value() && valErrorsTotal == 0ull,
                        std::string(tag) + ": RHIDevice reported validation errors during M29 scorecard");
        } else {
            ok &= Check(!device.GetFirstError().has_value(),
                        std::string(tag) + ": RHIDevice reported GPU error during M29 scorecard");
        }
        return ok;
    }

    std::string Fmt3(double v) {
        std::ostringstream s;
        s << std::fixed << std::setprecision(3) << v;
        return s.str();
    }

    std::string FormatMarkdownScorecard(uint64_t totalSourceTriangles,
                                        const ScorecardOptions& opts,
                                        const std::vector<ScorecardCellResult>& cells) {
        std::ostringstream out;
        out << "# Milestone 29 — Cluster-DAG VSM & Compute Skeletal Nanite Scorecard\n\n";
        out << "- **Source Geometry + Skeletal Working Set:** " << totalSourceTriangles << " source triangles (>= 10M gate)\n";
        out << "- **Static Meshes:** 160 wave terrains (51,200 tris) + 80 tori (16,384 tris) + 60 arch domes (18,432 tris) = 300 Nanite CDAG v2 instances\n";
        out << "- **Skeletal Rigs:** 4 opt-in Compute Skeletal Nanite rigs (`EnableNaniteDeformation = true`, 896 tris each) + 1 standard `space6` coexisting rig\n";
        out << "- **Lights:** 1 shadow-casting Directional Sun (4 toroidal `16K` VSM clipmaps) + 3 shadow-casting Spot Lights + 1 shadow-casting Point Light (9 local VSM views) + 17 clustered fill Point Lights\n";
        out << "- **Budgets:** VSM Physical Pool = `64 MB` (`4K x 4K` `R32_UINT`, 1,024 pages); Compute Skeletal Deformed Arena = `32 MB` (3-slot ring)\n";
        out << "- **Validation Layer in Run:** " << (opts.EnableValidation ? "Enabled" : "Disabled (`--no-validation` timing run)") << "\n";
        if (!cells.empty() && !cells.front().AdapterName.empty()) {
            out << "- **GPU Adapter:** `" << cells.front().AdapterName << "`\n";
        }
        out << "\n## 1. Frame Timing, Memory & VSM Cache Reuse Matrix\n\n";
        out << "| Backend | Res | Route | Frames | CPU p50 (ms) | CPU p95 (ms) | GPU p50 (ms) | GPU p95 (ms) | VSM Cache Hit (%) | VSM Pages Peak | Skel Arena (KB) | Steady Mem Delta (B) | Status |\n";
        out << "|---|---|---|---:|---:|---:|---:|---:|---:|---|---:|---:|---|\n";
        for (const auto& c : cells) {
            out << "| " << c.Backend
                << " | " << c.Resolution
                << " | " << c.RouteName
                << " | " << c.MeasuredFrames
                << " | " << Fmt3(c.CpuP50Ms)
                << " | " << Fmt3(c.CpuP95Ms)
                << " | " << (c.GpuValid ? Fmt3(c.GpuP50Ms) : "N/A")
                << " | " << (c.GpuValid ? Fmt3(c.GpuP95Ms) : "N/A")
                << " | " << (c.RouteName == "Full_M26_M29_VSM_Skeletal" ? (Fmt3(c.MeanVsmCacheHitPct) + "%") : "N/A")
                << " | " << (c.RouteName == "Full_M26_M29_VSM_Skeletal"
                             ? (std::to_string(c.VsmPagesPeak) + "/" + std::to_string(c.VsmCapacityPages) + " (" + Fmt3(c.VsmPoolMB) + " MB)")
                             : "0")
                << " | " << (c.SkelArenaUsedBytes / 1024ull)
                << " | " << c.SteadyStateMemoryDeltaBytes
                << " | " << (c.Passed ? "PASS" : "FAIL") << " |\n";
        }

        out << "\n## 2. M29 VSM & Compute Skeletal Pass Breakdown (GPU p50 ms)\n\n";
        out << "| Backend | Res | Route | ComputeSkinning (ms) | VSMMark (ms) | VSMDirtyPyr (ms) | VSMCull (ms) | VSMRaster (ms) | VSM Total (ms) | VisGeom (ms) | VisResolve+Light (ms) |\n";
        out << "|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|\n";
        for (const auto& c : cells) {
            out << "| " << c.Backend
                << " | " << c.Resolution
                << " | " << c.RouteName
                << " | " << Fmt3(c.SkelSkinGpuP50Ms)
                << " | " << Fmt3(c.VsmMarkGpuP50Ms)
                << " | " << Fmt3(c.VsmDirtyGpuP50Ms)
                << " | " << Fmt3(c.VsmCullGpuP50Ms)
                << " | " << Fmt3(c.VsmRasterGpuP50Ms)
                << " | " << Fmt3(c.VsmTotalGpuP50Ms)
                << " | " << Fmt3(c.VisGeomGpuP50Ms)
                << " | " << Fmt3(c.VisResolveGpuP50Ms) << " |\n";
        }
        return out.str();
    }

} // namespace

int main(int argc, char** argv) {
    ScorecardOptions opts{};
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--frames" && i + 1 < argc) {
            opts.SoakFrames = std::max<uint32_t>(4u, static_cast<uint32_t>(std::stoul(argv[++i])));
            if (!opts.MatrixFramesExplicit) {
                opts.MatrixFrames = std::clamp(opts.SoakFrames / 50u, 8u, 20u);
            }
        } else if (arg == "--matrix-frames" && i + 1 < argc) {
            opts.MatrixFrames = std::max<uint32_t>(4u, static_cast<uint32_t>(std::stoul(argv[++i])));
            opts.MatrixFramesExplicit = true;
        } else if (arg == "--no-validation") {
            opts.EnableValidation = false;
        } else if (arg == "--report-file" && i + 1 < argc) {
            opts.ReportFile = argv[++i];
        } else if (arg == "--backend" && i + 1 < argc) {
            const std::string_view b = argv[++i];
            if (b == "dx12") { opts.RunD3D12 = true; opts.RunVulkan = false; }
            else if (b == "vulkan") { opts.RunD3D12 = false; opts.RunVulkan = true; }
            else { opts.RunD3D12 = true; opts.RunVulkan = true; }
        }
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }

    std::vector<CookedStaticAsset> staticAssets;
    ProceduralDeformedRig skelRig{};
    if (!BuildCookedStaticAssets(staticAssets) || !BuildProceduralSkeletalRig(28u, 16u, skelRig)) {
        std::cerr << "[FAIL] Failed building M29 scorecard cooked assets.\n";
        subsystems.ShutdownAll();
        return 1;
    }

    std::vector<ScorecardCellResult> cells;
    uint64_t sourceTris = 0ull;
    std::string adapterName;
    bool ok = true;
    if (opts.RunD3D12) {
        ok &= RunBackendScorecard(RHI::RHIType::Direct3D12, staticAssets, skelRig, opts, cells, sourceTris, adapterName);
    }
    if (opts.RunVulkan) {
        ok &= RunBackendScorecard(RHI::RHIType::Vulkan, staticAssets, skelRig, opts, cells, sourceTris, adapterName);
    }

    const std::string md = FormatMarkdownScorecard(sourceTris, opts, cells);
    std::cout << "\n" << md << "\n";
    if (!opts.ReportFile.empty()) {
        std::error_code ec;
        if (!opts.ReportFile.parent_path().empty()) {
            std::filesystem::create_directories(opts.ReportFile.parent_path(), ec);
        }
        std::ofstream fout(opts.ReportFile, std::ios::trunc);
        if (fout.is_open()) {
            fout << md;
        } else {
            std::cerr << "[FAIL] Unable to write report file: " << opts.ReportFile << "\n";
            ok = false;
        }
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM29ScorecardTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM29ScorecardTests PASSED\n";
    return 0;
}
