#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/FixedSlotPagePool.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Package.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include "Test_MinimalRenderSettings.hpp"
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/VirtualGeometryPage.hpp>
#include <Kite/VirtualGeometryStreamer.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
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
#include <thread>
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

    struct ScopedStrictPackageGuard {
        ~ScopedStrictPackageGuard() {
            FileSystem::SetStrictPackageMode(false);
            FileSystem::UnmountPackage();
        }
    };

    Kite::RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using Kite::RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:        return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT:return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:  return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:         return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE: return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:             return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:        return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                 return RHIResourceLayout::Present;
            case nri::Layout::UNDEFINED:
            default:                                   return RHIResourceLayout::Undefined;
        }
    }

    bool ReadbackRGBA8Texture(Kite::RHI::RHIDevice& device,
                              const Kite::RHI::RHITexture& tex,
                              Kite::RHI::RHIResourceLayout curLayout,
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
        rbDesc.DebugName = "ScorecardReadback";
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

    struct CookedScorecardAsset {
        std::string Name;
        std::string VirtualKitebinPath;
        KiteMeshSource Source;
        StaticMeshLODChain LODChain;
        StaticMeshletData Meshlets;
        StaticClusterDAGData ClusterDAG;
        VirtualGeometryPageData VPAG;
        std::vector<uint8_t> CBVHBlob;
        std::vector<uint8_t> KitebinBytes;
        uint32_t SourceTriangles = 0u;
    };

    bool BuildCookedScorecardAssets(const std::filesystem::path& workDir,
                                    const std::filesystem::path& pkgPath,
                                    std::vector<CookedScorecardAsset>& outAssets) {
        outAssets.clear();
        std::error_code ec;
        std::filesystem::remove_all(workDir, ec);
        std::filesystem::create_directories(workDir, ec);

        std::array<KiteMeshSource, 3> sources = {
            MakeWaveTerrainMesh(160u, "ScorecardTerrain160"), // 51,200 tris
            MakeTorusMesh(128u, 64u, 1.9f, 0.72f, "ScorecardTorus"), // 16,384 tris
            MakeArchDomeMesh(96u, "ScorecardDome96") // 18,432 tris
        };

        PackageWriter pkgWriter;
        pkgWriter.SetCompressionEnabled(true);
        if (!Check(pkgWriter.Begin(pkgPath), "Begin scorecard KTPK v2 archive")) {
            return false;
        }

        VirtualGeometryPageProfile vpagProf{};
        vpagProf.TargetPageBytes = 65536u;
        vpagProf.MaxPageBytes = 131072u;
        vpagProf.CompressStreamingPages = true;

        for (size_t i = 0; i < sources.size(); ++i) {
            CookedScorecardAsset asset{};
            asset.Name = sources[i].Name;
            asset.VirtualKitebinPath = "assets/meshes/scorecard_" + std::to_string(i) + ".kitebin";
            asset.Source = std::move(sources[i]);
            asset.SourceTriangles = static_cast<uint32_t>(asset.Source.Indices.size() / 3u);

            if (!Check(AssetSerializer::SerializeKiteBinaryWithDerived(
                           asset.Source,
                           asset.KitebinBytes,
                           SHA256Digest{},
                           StaticMeshLODProfile{}, true,
                           StaticMeshletProfile{}, true,
                           {},
                           &asset.LODChain,
                           &asset.Meshlets,
                           StaticClusterDAGProfile{}, true, &asset.ClusterDAG,
                           vpagProf, true, &asset.VPAG),
                       "SerializeKiteBinaryWithDerived failed for " + asset.Name)) {
                return false;
            }
            std::string err;
            if (!Check(StaticClusterDAGBuilder::PackGPUBVHBlob(asset.ClusterDAG, asset.CBVHBlob, &err, true),
                       "PackGPUBVHBlob failed for " + asset.Name + ": " + err)) {
                return false;
            }
            if (!Check(!asset.VPAG.Empty() && asset.VPAG.Directory.PageCount() >= 1u,
                       asset.Name + " must produce VPAG streaming pages")) {
                return false;
            }
            // Store-only entry inside KTPK v2 for O(1) VPAG byte-range streaming.
            if (!Check(pkgWriter.AddData(asset.VirtualKitebinPath,
                                         asset.KitebinBytes.data(),
                                         asset.KitebinBytes.size(),
                                         UUID(88001ull + i),
                                         2u,
                                         false),
                       "PackageWriter::AddData failed for " + asset.VirtualKitebinPath)) {
                return false;
            }
            outAssets.push_back(std::move(asset));
        }

        if (!Check(pkgWriter.Finish(), "PackageWriter::Finish failed: " + pkgWriter.GetLastError())) {
            return false;
        }
        return true;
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

    struct ScorecardCellResult {
        std::string Backend;
        std::string Resolution;
        std::string RouteName;
        uint32_t MeasuredFrames = 0u;
        double CpuP50Ms = 0.0;
        double CpuP95Ms = 0.0;
        double CpuP99Ms = 0.0;
        double GpuP50Ms = 0.0;
        double GpuP95Ms = 0.0;
        bool GpuValid = false;
        double DagSelectGpuP50Ms = 0.0;
        double CullGpuP50Ms = 0.0;
        double RasterGpuP50Ms = 0.0;
        double SWRasterGpuP50Ms = 0.0;
        double DepthExportGpuP50Ms = 0.0;
        double Stage1GpuP50Ms = 0.0;
        double BinClassifyGpuP50Ms = 0.0;
        double MatEvalGpuP50Ms = 0.0;
        double LightingGpuP50Ms = 0.0;
        double ResolveCombinedGpuP50Ms = 0.0;
        uint64_t PagePoolPeakBytes = 0ull;
        uint64_t PagePoolBudgetBytes = 0ull;
        uint32_t ResidentPagesPeak = 0u;
        uint64_t TotalPagesActivated = 0ull;
        int64_t SteadyStateMemoryDeltaBytes = 0ll;
        uint32_t NonBlackPixels = 0u;
        bool Passed = false;
    };

    struct RouteCaseConfig {
        std::string Name;
        GeometryVisibilityMode RouteMode = GeometryVisibilityMode::VisibilityMeshShader;
        float SWThresholdPx = 4.0f;
        bool ForceBufferFallback = false;
        bool ExpectNaniteActive = true;
        bool ExpectMeshShader = true;
        bool ExpectSWRaster = true;
        bool IsSoak = false;
    };

    struct ScorecardOptions {
        uint32_t SoakFrames =
#ifdef NDEBUG
            1000u;
#else
            30u;
#endif
        uint32_t MatrixFrames =
#ifdef NDEBUG
            40u;
#else
            10u;
#endif
        bool RunD3D12 = true;
        bool RunVulkan = true;
        bool EnableValidation = true;
        std::filesystem::path ReportFile;
    };

    bool RunBackendScorecard(RHI::RHIType backend,
                             const std::vector<CookedScorecardAsset>& assets,
                             const std::filesystem::path& pkgPath,
                             const ScorecardOptions& opts,
                             std::vector<ScorecardCellResult>& outCells,
                             uint64_t& outSourceTriangles) {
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
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping scorecard backend.\n";
            return true;
        }
        if (!JobSystem::IsInitialized()) {
            JobSystem::Init();
        }

        struct DeviceCleanupGuard {
            ~DeviceCleanupGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
                MemoryTelemetryRegistry::Get().Shutdown();
            }
        } devGuard;

        bool ok = true;
        const auto& caps = device.GetCapabilities();
        const bool canMeshShader = caps.SupportsMeshShaderInterface && caps.SupportsVisibilityBufferFormats;
        const bool canImg64 = caps.SupportsInt64ImageAtomics && caps.SupportsR64UIntStorageTexture && caps.SupportsShaderModel66;
        const bool canBuf64 = caps.SupportsInt64BufferAtomics && caps.SupportsShaderModel66;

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

        // Upload fallback LOD RHIMeshes & admit CDAG v2 CBVH into UnifiedGeometryArena
        std::vector<std::shared_ptr<RHI::RHIMesh>> rhiMeshes;
        std::vector<std::shared_ptr<const RHI::RHIMeshView>> rhiViews;
        for (size_t aIdx = 0; aIdx < assets.size(); ++aIdx) {
            const auto& asset = assets[aIdx];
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
            req.AssetKey = 95001ull + aIdx;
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

        // Initialize VirtualGeometryStreamer before enabling strict package mode so its compute shaders load from disk,
        // while keeping ScopedStrictPackageGuard declared before StreamerGuard so streamer shuts down before unmount.
        ScopedStrictPackageGuard pkgGuard;
        ok &= Check(FileSystem::MountPackage(pkgPath), std::string(tag) + ": MountPackage failed");

        constexpr uint64_t kPoolBudgetBytes = 64ull * 1024ull * 1024ull;
        VirtualGeometryStreamer streamer;
        {
            VirtualGeometryStreamerDesc sDesc{};
            sDesc.PoolDesc.PoolBudgetBytes = kPoolBudgetBytes;
            sDesc.MaxInFlightIOJobs = 12u;
            sDesc.MaxPageUploadsPerFrame = 16u;
            ok &= Check(streamer.Init(sDesc),
                        std::string(tag) + ": VirtualGeometryStreamer::Init failed: " + streamer.GetDiagnostic());
        }
        struct StreamerGuard {
            RHI::RHIDevice* Dev = nullptr;
            VirtualGeometryStreamer* S = nullptr;
            ~StreamerGuard() {
                if (Dev) Dev->WaitIdle();
                if (S) S->Shutdown();
            }
        } streamerGuard{ &device, &streamer };

        FileSystem::SetStrictPackageMode(true);

        std::vector<uint32_t> streamAssetIDs(assets.size(), 0u);
        for (size_t i = 0; i < assets.size(); ++i) {
            std::string regErr;
            ok &= Check(streamer.RegisterStreamingAsset(assets[i].VirtualKitebinPath, streamAssetIDs[i], &regErr),
                        std::string(tag) + ": RegisterStreamingAsset failed for " + assets[i].VirtualKitebinPath + ": " + regErr);
        }

        // Build 8 varied PBR materials
        std::vector<std::shared_ptr<RHI::RHIMaterial>> materials;
        for (uint32_t m = 0u; m < 8u; ++m) {
            RHI::RHIMaterialDesc md{};
            md.Name = "ScorecardMat_" + std::to_string(m);
            md.ShadingModel = RHI::RHIShadingModel::SolidColor;
            md.BaseColor = {
                0.28f + 0.08f * static_cast<float>(m),
                0.76f - 0.06f * static_cast<float>(m),
                0.35f + 0.07f * static_cast<float>((m * 3u) % 8u),
                1.0f
            };
            md.Roughness = 0.22f + 0.09f * static_cast<float>(m);
            md.Metallic = (m % 2u == 0u) ? 0.15f : 0.85f;
            md.ClearcoatStrength = (m == 2u) ? 0.8f : 0.0f;
            md.AnisotropyStrength = (m == 3u) ? 0.6f : 0.0f;
            materials.push_back(std::make_shared<RHI::RHIMaterial>(md));
        }

        // Build 10M+ source triangle RenderWorld:
        // 160 * 51,200 (8,192,000) + 80 * 16,384 (1,310,720) + 60 * 18,432 (1,105,920) = 10,608,640 tris!
        RenderWorld world{};
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.45f, 0.85f, 0.35f));
            sun.Color = { 1.0f, 0.96f, 0.90f };
            sun.Intensity = 3.2f;
            sun.AmbientIntensity = 0.28f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;

            for (uint32_t l = 0u; l < 48u; ++l) {
                RenderPointLight pt{};
                pt.EntityID = 5000u + l;
                const uint32_t gx = l % 8u;
                const uint32_t gz = l / 8u;
                pt.Position = {
                    (static_cast<float>(gx) - 3.5f) * 11.0f,
                    5.0f,
                    -6.0f - static_cast<float>(gz) * 10.5f
                };
                pt.Color = {
                    0.5f + 0.5f * std::sin(static_cast<float>(l) * 0.7f),
                    0.5f + 0.5f * std::cos(static_cast<float>(l) * 1.1f),
                    0.6f + 0.4f * std::sin(static_cast<float>(l) * 1.9f)
                };
                pt.Intensity = 4.0f;
                pt.Radius = 18.0f;
                world.PointLights.push_back(pt);
            }

            uint64_t totalTris = 0ull;
            uint32_t entID = 100u;
            const std::array<uint32_t, 3> counts = { 160u, 80u, 60u };
            uint32_t globalIdx = 0u;
            for (size_t aIdx = 0; aIdx < counts.size(); ++aIdx) {
                for (uint32_t k = 0u; k < counts[aIdx]; ++k) {
                    const uint32_t colIdx = globalIdx % 15u;
                    const uint32_t rowIdx = globalIdx / 15u; // 0..19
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
                    inst.WorldTransform = xf;
                    inst.PrevWorldTransform = xf;
                    const auto& mat = materials[globalIdx % materials.size()];
                    RenderMeshRecord meshRec{};
                    meshRec.NativeMesh = rhiMeshes[aIdx];
                    meshRec.NativeView = rhiViews[aIdx];
                    RenderMaterialRecord matRec{};
                    matRec.RHIMaterialAsset = mat;
                    matRec.MaterialUUID = 70000ull + (globalIdx % materials.size());
                    matRec.AlbedoColor = mat->GetDesc().BaseColor;
                    matRec.Roughness = mat->GetDesc().Roughness;
                    matRec.Metallic = mat->GetDesc().Metallic;
                    inst.CastsShadows = false;
                    world.EmplaceMeshInstance(inst, meshRec, matRec);

                    totalTris += assets[aIdx].SourceTriangles;
                    ++entID;
                    ++globalIdx;
                }
            }
            outSourceTriangles = totalTris;
            ok &= Check(totalTris >= 10'000'000ull,
                        std::string(tag) + ": Scene must contain >= 10M source triangles (got " +
                        std::to_string(totalTris) + ")");
        }

        const std::vector<RouteCaseConfig> routes = {
            { "FullNanite_R64", GeometryVisibilityMode::VisibilityMeshShader, 4.0f, false, canMeshShader, canMeshShader, canImg64, true },
            { "FullNanite_Buf64", GeometryVisibilityMode::VisibilityMeshShader, 4.0f, true, canMeshShader, canMeshShader, canBuf64, false },
            { "HW_MeshOnly", GeometryVisibilityMode::VisibilityMeshShader, 0.0f, false, canMeshShader, canMeshShader, false, false },
            { "IndexedVisibility", GeometryVisibilityMode::VisibilityIndexed, 0.0f, false, true, false, false, false },
            { "GPUIndirectLOD", GeometryVisibilityMode::GPUIndirectLOD, 0.0f, false, false, false, false, false },
            { "CPUForward", GeometryVisibilityMode::CPUForward, 0.0f, false, false, false, false, false }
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
                res.W, res.H, RHI::RHITextureFormat::RGBA8_UNORM, std::string("ScoreCol_") + res.Label);
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            if (!Check(col.Init(colDesc) &&
                       dep.Init(RHI::RHITextureDesc::DepthStencil2D(res.W, res.H, RHI::RHITextureFormat::D32_FLOAT,
                                                                    std::string("ScoreDep_") + res.Label)),
                       std::string(tag) + ": Failed allocating " + res.Label + " targets")) {
                return false;
            }

            PerspectiveCamera cam;
            cam.SetPerspective(55.0f, static_cast<float>(res.W) / static_cast<float>(res.H), 0.25f, 250.0f);

            for (const auto& route : routes) {
                if (route.Name == "FullNanite_R64" && !canImg64) continue;
                if (route.Name == "FullNanite_Buf64" && !canBuf64) continue;
                if ((route.Name == "HW_MeshOnly" || route.Name.rfind("FullNanite", 0) == 0) && !canMeshShader) {
                    continue;
                }

                const bool isPrimarySoak = route.IsSoak && std::string_view(res.Label) == "1080p";
                const uint32_t measuredCount = isPrimarySoak ? opts.SoakFrames : opts.MatrixFrames;
                const uint32_t warmupCount = isPrimarySoak ? 8u : 4u;
                const uint32_t steadyCheckFrame = isPrimarySoak ? std::min(100u, measuredCount / 4u) : (measuredCount / 2u);

                SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
                settings.GeometryRouteMode = route.RouteMode;
                settings.NaniteSWThresholdPx = route.SWThresholdPx;
                settings.ForceNaniteSWBufferFallback = route.ForceBufferFallback;
                settings.EnableClusteredLighting = true;
                settings.EnableBindlessMaterials = (route.RouteMode != GeometryVisibilityMode::CPUForward);
                settings.EnableShadows = false;
                settings.EnableSkybox = false;
                settings.EnableGTAO = false;
                settings.EnableSSR = false;
                settings.EnableBloom = false;
                settings.EnableTAA = false;
                settings.EnableFXAA = false;
                settings.EnableToneMapping = false;

                std::vector<double> cpuSamples;
                std::vector<double> gpuSamples;
                std::map<std::string, std::vector<double>> passSamples;
                cpuSamples.reserve(measuredCount);
                gpuSamples.reserve(measuredCount);

                MemoryTelemetrySnapshot steadySnap{};
                MemoryTelemetrySnapshot finalSnap{};
                uint64_t steadyBaseBytes = 0ull;
                uint64_t finalBytes = 0ull;
                uint64_t poolPeakBytes = 0ull;
                uint32_t residentPeak = 0u;
                uint32_t nonBlackPixels = 0u;
                bool cellOk = true;

                auto driveStreaming = [&](uint32_t frameIdx) {
                    if (!route.ExpectNaniteActive) return;
                    std::vector<GPUPageRequestRecord> batch;
                    for (size_t a = 0; a < assets.size(); ++a) {
                        const uint32_t totalP = assets[a].VPAG.Directory.PageCount();
                        const uint32_t rootP = assets[a].VPAG.Directory.RootPageCount;
                        for (uint32_t p = rootP; p < totalP; ++p) {
                            if (!streamer.IsPageResident(streamAssetIDs[a], p)) {
                                batch.push_back({ streamAssetIDs[a], p, 2000u + (totalP - p), frameIdx + 1u });
                            }
                        }
                    }
                    if (!batch.empty()) {
                        streamer.SubmitManualPageRequests(batch);
                    }
                    streamer.PollAndDispatchPageLoads();
                    RHI::RHICommandBuffer cmd;
                    if (cmd.Init(device.GetGraphicsQueue()) && cmd.Begin()) {
                        streamer.RecordClearPageRequests(cmd, frameIdx);
                        streamer.RecordCompactAndReadbackPageRequests(cmd, frameIdx);
                        streamer.RecordPendingPageUploads(cmd);
                        if (cmd.End() && cmd.Submit()) {
                            streamer.StampFrameCompletion(device.GetLastSubmittedToken());
                        }
                    }
                };

                for (uint32_t wIdx = 0u; wIdx < warmupCount; ++wIdx) {
                    const glm::vec3 eye{ 0.0f, 11.5f, 16.0f };
                    cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f, 1.5f, -26.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);
                    driveStreaming(wIdx);
                    renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, wIdx == 0u);
                    cellOk &= renderer.WasLastRenderSuccessful();
                }

                for (uint32_t f = 0u; f < measuredCount; ++f) {
                    const float angle = 0.28f * std::sin(static_cast<float>(f) * 0.02f);
                    const glm::vec3 eye{ std::sin(angle) * 6.0f, 11.5f, 16.0f };
                    cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f, 1.5f, -26.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);

                    const auto t0 = std::chrono::steady_clock::now();
                    driveStreaming(warmupCount + f);
                    renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
                    const auto t1 = std::chrono::steady_clock::now();
                    const double wallMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

                    cellOk &= Check(renderer.WasLastRenderSuccessful(),
                                    std::string(tag) + " " + res.Label + " " + route.Name + ": RenderWorldView failed at frame " + std::to_string(f));
                    cpuSamples.push_back(wallMs);

                    const auto& fDiag = renderer.GetDiagnostics().GetFrame();
                    const auto& nt = fDiag.NaniteTelemetry;
                    if (route.ExpectNaniteActive) {
                        cellOk &= Check(nt.Active && nt.TwoStageResolveActive && nt.EligibleVisDrawCount > 0u,
                                        std::string(tag) + " " + res.Label + " " + route.Name + ": Expected Active Nanite VisBuffer");
                        cellOk &= Check(nt.MeshShaderRouteActive == route.ExpectMeshShader,
                                        std::string(tag) + " " + res.Label + " " + route.Name + ": Unexpected MeshShaderRouteActive state");
                        cellOk &= Check(nt.SWRasterActive == route.ExpectSWRaster,
                                        std::string(tag) + " " + res.Label + " " + route.Name + ": Unexpected SWRasterActive state");
                        if (route.ExpectSWRaster) {
                            cellOk &= Check(nt.SWUsesBufferFallback == route.ForceBufferFallback,
                                            std::string(tag) + " " + res.Label + " " + route.Name + ": Unexpected SWUsesBufferFallback state");
                        }
                    } else if (route.RouteMode == GeometryVisibilityMode::CPUForward) {
                        cellOk &= Check(!nt.Active && nt.FallbackForwardDrawCount > 0u,
                                        std::string(tag) + " " + res.Label + " CPUForward: Expected !Active and Forward draws > 0");
                    }

                    const auto st = streamer.GetStats();
                    poolPeakBytes = std::max(poolPeakBytes, st.PoolStats.UsedBytes);
                    residentPeak = std::max(residentPeak, st.ResidentPageCount);
                    cellOk &= Check(st.PoolStats.UsedBytes <= kPoolBudgetBytes,
                                    std::string(tag) + ": FixedSlotPagePool UsedBytes exceeded 64 MB budget");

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
                        const uint32_t minPixels = (res.W * res.H) / 20u; // > 5% coverage
                        cellOk &= Check(nonBlackPixels >= minPixels,
                                        std::string(tag) + " " + res.Label + " " + route.Name +
                                        ": Expected >= 5% non-black pixels (got " + std::to_string(nonBlackPixels) + ")");
                    }

                    const auto snap = MemoryTelemetryRegistry::Get().GetSnapshot();
                    const uint64_t memBytes = snap.TotalPhysicalBytes;
                    if (f == steadyCheckFrame) {
                        steadySnap = snap;
                        steadyBaseBytes = memBytes;
                    }
                    if (f + 1u == measuredCount) {
                        finalSnap = snap;
                        finalBytes = memBytes;
                    }

                    if (isPrimarySoak && ((f + 1u) % 200u == 0u || f + 1u == measuredCount)) {
                        std::cout << "[PROGRESS] " << tag << " " << res.Label << " " << route.Name
                                  << " frame " << (f + 1u) << "/" << measuredCount
                                  << " (residentPages=" << st.ResidentPageCount
                                  << ", poolMB=" << std::fixed << std::setprecision(2)
                                  << (static_cast<double>(st.PoolStats.UsedBytes) / (1024.0 * 1024.0)) << ")\n"
                                  << std::flush;
                    }
                }

                // WaitIdle + flush 1 extra query drain so last GPU timestamps resolve cleanly
                device.WaitIdle();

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

                const auto finalSt = streamer.GetStats();
                ScorecardCellResult cell{};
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
                cell.DagSelectGpuP50Ms = passP50({ "VisBufferDAGSelect" });
                cell.CullGpuP50Ms = passP50({ "VisBufferPhase1Cull", "VisBufferHiZMax", "VisBufferPhase2Retest" });
                cell.RasterGpuP50Ms = passP50({ "VisBufferRaster", "VisBufferPhase2Raster" });
                cell.SWRasterGpuP50Ms = passP50({ "VisBufferSWRaster" });
                cell.DepthExportGpuP50Ms = passP50({ "VisBufferDepthExport" });
                cell.Stage1GpuP50Ms = passP50({ "VisBufferStage1Extract" });
                cell.BinClassifyGpuP50Ms = passP50({ "VisBinClassify" });
                cell.MatEvalGpuP50Ms = passP50({ "VisMaterialEvaluate" });
                cell.LightingGpuP50Ms = passP50({ "VisDeferredLighting" });
                cell.ResolveCombinedGpuP50Ms = cell.MatEvalGpuP50Ms + cell.LightingGpuP50Ms;
                cell.PagePoolPeakBytes = poolPeakBytes;
                cell.PagePoolBudgetBytes = kPoolBudgetBytes;
                cell.ResidentPagesPeak = residentPeak;
                cell.TotalPagesActivated = finalSt.TotalPagesActivated;
                cell.SteadyStateMemoryDeltaBytes = static_cast<int64_t>(finalBytes) - static_cast<int64_t>(steadyBaseBytes);
                cell.NonBlackPixels = nonBlackPixels;

                if (isPrimarySoak) {
                    cellOk &= Check(residentPeak >= 3u && finalSt.TotalPagesActivated > 0ull,
                                    std::string(tag) + ": Primary soak must converge VPAG streaming pages from KTPK v2");
                    if (cell.GpuValid && cell.ResolveCombinedGpuP50Ms > 0.0) {
                        cellOk &= Check(cell.ResolveCombinedGpuP50Ms < 19.6,
                                        std::string(tag) + ": Combined VisMaterialEvaluate+VisDeferredLighting (" +
                                        std::to_string(cell.ResolveCombinedGpuP50Ms) + " ms) must beat M23 v1 19.6 ms baseline");
                    }
                    // Steady-state PhysicalBacking bytes delta must be bounded (allow 0 growth aside from small page table telemetry if any)
                    std::string domainDeltas;
                    if (cell.SteadyStateMemoryDeltaBytes > static_cast<int64_t>(kVirtualGeometryPhysicalSlotBytes)) {
                        for (size_t di = 0; di < steadySnap.Domains.size(); ++di) {
                            const int64_t d = static_cast<int64_t>(finalSnap.Domains[di].CurrentBytes) -
                                              static_cast<int64_t>(steadySnap.Domains[di].CurrentBytes);
                            if (d != 0) {
                                domainDeltas += " " + finalSnap.Domains[di].Name + "=" + std::to_string(d);
                            }
                        }
                    }
                    cellOk &= Check(cell.SteadyStateMemoryDeltaBytes <= static_cast<int64_t>(kVirtualGeometryPhysicalSlotBytes),
                                    std::string(tag) + ": Steady-state memory growth detected: " +
                                    std::to_string(cell.SteadyStateMemoryDeltaBytes) + " bytes" + domainDeltas);
                }

                cell.Passed = cellOk;
                ok &= cellOk;
                std::cout << "[SCORECARD] " << cell.Backend << " | " << cell.Resolution << " | " << cell.RouteName
                          << " | frames=" << cell.MeasuredFrames
                          << " | CPU p50=" << std::fixed << std::setprecision(2) << cell.CpuP50Ms << " ms"
                          << " | GPU p50=" << (cell.GpuValid ? std::to_string(cell.GpuP50Ms) : "N/A") << " ms"
                          << " | Resolve=" << cell.ResolveCombinedGpuP50Ms << " ms"
                          << " | PoolPeak=" << (static_cast<double>(cell.PagePoolPeakBytes) / (1024.0 * 1024.0)) << " MB"
                          << " | NonBlack=" << cell.NonBlackPixels
                          << " | " << (cell.Passed ? "PASS" : "FAIL") << "\n" << std::flush;
                outCells.push_back(std::move(cell));
            }
        }

        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(tag) + ": RHIDevice reported GPU validation error during M26 scorecard");
        return ok;
    }

    std::string FormatMarkdownScorecard(uint64_t totalSourceTriangles,
                                        const std::vector<ScorecardCellResult>& cells) {
        std::ostringstream out;
        out << "## `KiteM26NaniteScorecardTests` Observed Run (" << totalSourceTriangles << " source triangles)\n\n";
        out << "| Backend | Res | Route | Frames | CPU p50 (ms) | CPU p95 (ms) | GPU p50 (ms) | DAG+Cull (ms) | HW+SW Rast (ms) | MatEval+Light (ms) | Pool Peak (MB) | Steady Mem Delta (B) | Status |\n";
        out << "|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|\n";
        for (const auto& c : cells) {
            out << "| " << c.Backend
                << " | " << c.Resolution
                << " | " << c.RouteName
                << " | " << c.MeasuredFrames
                << " | " << std::fixed << std::setprecision(3) << c.CpuP50Ms
                << " | " << c.CpuP95Ms
                << " | " << (c.GpuValid ? [&]() { std::ostringstream g; g << std::fixed << std::setprecision(3) << c.GpuP50Ms; return g.str(); }() : "N/A")
                << " | " << (c.DagSelectGpuP50Ms + c.CullGpuP50Ms)
                << " | " << (c.RasterGpuP50Ms + c.SWRasterGpuP50Ms + c.DepthExportGpuP50Ms)
                << " | " << c.ResolveCombinedGpuP50Ms
                << " | " << std::setprecision(2) << (static_cast<double>(c.PagePoolPeakBytes) / (1024.0 * 1024.0))
                << " | " << c.SteadyStateMemoryDeltaBytes
                << " | " << (c.Passed ? "PASS" : "FAIL") << " |\n";
        }
        return out.str();
    }

} // namespace

int main(int argc, char** argv) {
    ScorecardOptions opts{};
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--frames" && i + 1 < argc) {
            opts.SoakFrames = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else if (arg == "--matrix-frames" && i + 1 < argc) {
            opts.MatrixFrames = static_cast<uint32_t>(std::stoul(argv[++i]));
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

    const std::filesystem::path workDir =
        std::filesystem::path(KITE_SOURCE_DIR) / "build" / "agent-runs" / "m26-scorecard-tmp";
    const std::filesystem::path pkgPath = workDir / "scorecard.ktpk";

    std::vector<CookedScorecardAsset> assets;
    if (!BuildCookedScorecardAssets(workDir, pkgPath, assets)) {
        std::cerr << "[FAIL] BuildCookedScorecardAssets failed.\n";
        return 1;
    }

    std::vector<ScorecardCellResult> cells;
    uint64_t sourceTris = 0ull;
    bool ok = true;
    if (opts.RunD3D12) {
        ok &= RunBackendScorecard(RHI::RHIType::Direct3D12, assets, pkgPath, opts, cells, sourceTris);
    }
    if (opts.RunVulkan) {
        ok &= RunBackendScorecard(RHI::RHIType::Vulkan, assets, pkgPath, opts, cells, sourceTris);
    }

    const std::string md = FormatMarkdownScorecard(sourceTris, cells);
    std::cout << "\n" << md << "\n";
    if (!opts.ReportFile.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(opts.ReportFile.parent_path(), ec);
        std::ofstream fout(opts.ReportFile, std::ios::trunc);
        if (fout.is_open()) {
            fout << md;
        }
    }

    std::error_code ec;
    std::filesystem::remove_all(workDir, ec);
    Kite::Log::Shutdown();

    if (!ok) {
        std::cerr << "[FAIL] KiteM26NaniteScorecardTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM26NaniteScorecardTests checks passed.\n";
    return 0;
}
