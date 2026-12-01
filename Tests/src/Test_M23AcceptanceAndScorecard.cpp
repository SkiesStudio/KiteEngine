#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Framebuffer.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Package.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PrimitiveMesh.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderCommand.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/SceneScheduler.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/Window.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>

#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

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

#define ACC_CHECK(cond, msg)                                                                   \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;
    using Clock = std::chrono::steady_clock;

    double ElapsedMs(Clock::time_point t0, Clock::time_point t1) {
        return std::chrono::duration<double, std::milli>(t1 - t0).count();
    }

    struct MetricStats {
        double Min = 0.0;
        double P50 = 0.0;
        double P95 = 0.0;
        double P99 = 0.0;
        double Max = 0.0;
        double Mean = 0.0;
    };

    double Percentile(const std::vector<double>& sorted, double frac) {
        if (sorted.empty()) return 0.0;
        if (sorted.size() == 1u) return sorted.front();
        const double pos = std::clamp(frac, 0.0, 1.0) * static_cast<double>(sorted.size() - 1u);
        const size_t lo = static_cast<size_t>(std::floor(pos));
        const size_t hi = std::min(lo + 1u, sorted.size() - 1u);
        const double t = pos - static_cast<double>(lo);
        return sorted[lo] * (1.0 - t) + sorted[hi] * t;
    }

    MetricStats ComputeStats(std::vector<double> values) {
        MetricStats s{};
        if (values.empty()) return s;
        std::sort(values.begin(), values.end());
        double sum = 0.0;
        for (double v : values) sum += v;
        s.Min = values.front();
        s.Max = values.back();
        s.Mean = sum / static_cast<double>(values.size());
        s.P50 = Percentile(values, 0.50);
        s.P95 = Percentile(values, 0.95);
        s.P99 = Percentile(values, 0.99);
        return s;
    }

    uint64_t QueryProcessPrivateBytes() {
#if defined(_WIN32)
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
            return static_cast<uint64_t>(pmc.PrivateUsage);
        }
#endif
        return 0ull;
    }

    std::shared_ptr<KiteMeshSource> BuildSubdividedGridSource(const std::string& name,
                                                              uint32_t segX,
                                                              uint32_t segZ,
                                                              float width,
                                                              float depth,
                                                              float waveAmp) {
        auto src = std::make_shared<KiteMeshSource>();
        src->Name = name;
        const uint32_t cols = segX + 1u;
        const uint32_t rows = segZ + 1u;
        src->Vertices.reserve(static_cast<size_t>(cols) * rows);
        src->Normals.reserve(static_cast<size_t>(cols) * rows);
        src->UVs.reserve(static_cast<size_t>(cols) * rows);
        for (uint32_t z = 0u; z < rows; ++z) {
            const float v = static_cast<float>(z) / static_cast<float>(segZ);
            for (uint32_t x = 0u; x < cols; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(segX);
                const float px = (u - 0.5f) * width;
                const float pz = (v - 0.5f) * depth;
                const float py = waveAmp * std::sin(u * 11.0f) * std::cos(v * 9.0f);
                src->Vertices.emplace_back(px, py, pz);
                src->Normals.emplace_back(0.0f, 1.0f, 0.0f);
                src->UVs.emplace_back(u * 2.0f, v * 2.0f);
            }
        }
        src->Indices.reserve(static_cast<size_t>(segX) * segZ * 6u);
        for (uint32_t z = 0u; z < segZ; ++z) {
            for (uint32_t x = 0u; x < segX; ++x) {
                const uint32_t i0 = z * cols + x;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = i0 + cols;
                const uint32_t i3 = i2 + 1u;
                src->Indices.insert(src->Indices.end(), { i0, i2, i1, i1, i2, i3 });
            }
        }
        src->HalfExtent = { width * 0.5f, std::max(0.25f, waveAmp), depth * 0.5f };
        src->BoundingSize = src->HalfExtent * 2.0f;
        return src;
    }

    bool VerifyNonBlackRGBA8Target(RHITexture* tex) {
        if (!tex || !tex->IsValid()) return false;
        auto& device = RHIDevice::Get();
        const uint32_t w = tex->GetWidth();
        const uint32_t h = tex->GetHeight();
        const uint32_t align = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t bpp = (tex->GetFormat() == RHITextureFormat::RGBA16_FLOAT) ? 8u : 4u;
        const uint32_t rowPitch = (w * bpp + align - 1u) & ~(align - 1u);
        RHIBufferDesc d{};
        d.Size = static_cast<uint64_t>(rowPitch) * h;
        d.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(d) || !cmd.Init() || !cmd.Begin()) return false;
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc ld{};
        ld.rowPitch = rowPitch;
        ld.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        nri::TextureRegionDesc rg{};
        rg.width = static_cast<nri::Dim_t>(w);
        rg.height = static_cast<nri::Dim_t>(h);
        rg.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), ld, *tex->GetNative(), rg);
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
        const uint8_t* ptr = static_cast<const uint8_t*>(rb.Map());
        if (!ptr) return false;
        uint32_t nonZeroBytes = 0u;
        for (uint32_t y = 0u; y < h; y += 8u) {
            const uint8_t* row = ptr + static_cast<size_t>(y) * rowPitch;
            for (uint32_t x = 0u; x < w * bpp; ++x) {
                if (row[x] != 0u) ++nonZeroBytes;
            }
        }
        rb.Unmap();
        return nonZeroBytes > 64u;
    }

    struct CookDerivedStats {
        double CookMs = 0.0;
        double LoadMs = 0.0;
        size_t BaseOnlyBytes = 0u;
        size_t FullDerivedBytes = 0u;
        size_t PackageV2Bytes = 0u;
    };

    bool RunCPUMatrixAndSerializationChecks(CookDerivedStats& outCookStats) {
        // 1. Complete M23 capability downgrade & view-policy immutability matrix (`C23-11.3`)
        {
            RHIDeviceCapabilities fullCaps{};
            fullCaps.ActiveBackend = RHIType::Direct3D12;
            fullCaps.SupportsComputeShaders = true;
            fullCaps.SupportsStorageTextures = true;
            fullCaps.SupportsDrawIndirectCount = true;
            fullCaps.MaxDrawIndirectCount = 65536u;
            fullCaps.IsBindlessSupported = true;
            fullCaps.BindlessTier = 2u;
            fullCaps.SupportsDescriptorSets = true;
            fullCaps.SupportsVisibilityBufferFormats = true;
            fullCaps.SupportsHDRFormats = true;
            fullCaps.SupportsMSAATargets = true;
            fullCaps.IsMeshShaderSupported = true;
            fullCaps.SupportsMeshShaderInterface = true;
            fullCaps.MaxTaskWorkGroupInvocations = 128u;
            fullCaps.MaxMeshWorkGroupInvocations = 128u;
            fullCaps.MaxMeshOutputVertices = 256u;
            fullCaps.MaxMeshOutputPrimitives = 256u;
            fullCaps.MaxTaskPayloadSize = 16384u;

            SceneRenderSettings reqMeshClustered{};
            reqMeshClustered.GeometryRouteMode = GeometryVisibilityMode::VisibilityMeshShader;
            reqMeshClustered.EnableClusteredLighting = true;
            reqMeshClustered.EnableBindlessMaterials = true;

            ViewRoutePolicyInput mainIn{};
            mainIn.ViewKind = RenderViewKind::Main;
            mainIn.EffectiveMSAASamples = 1u;
            mainIn.HasDepth = true;
            mainIn.HasAdmittedMeshletProducts = true;
            mainIn.RequestClusteredLighting = true;
            mainIn.RequestBindlessMaterials = true;

            // Forced M23 Off -> CPUForward + LegacyFixedArray + FixedSlotSpace1, authored preserved
            {
                SceneRenderSettings offAuth = reqMeshClustered;
                offAuth.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                offAuth.EnableClusteredLighting = false;
                offAuth.EnableBindlessMaterials = false;
                ViewRoutePolicyInput offIn = mainIn;
                offIn.RequestClusteredLighting = false;
                offIn.RequestBindlessMaterials = false;
                const auto polFull = RenderBackendPolicy::FromDevice(fullCaps);
                const auto dec = ResolveEffectiveViewRoute(polFull, offAuth, offIn);
                ACC_CHECK(dec.GeometryRoute == EffectiveGeometryRoute::CPUForward &&
                          dec.LightingRoute == EffectiveClusterLightingRoute::LegacyFixedArray &&
                          dec.MaterialRoute == EffectiveMaterialBindingRoute::FixedSlotSpace1 &&
                          !dec.VisibilityBufferActive,
                          "Forced M23 Off must resolve cleanly to CPUForward + LegacyFixedArray, got: " + dec.ToSummaryString());
            }

            // Missing MeshShaderInterface -> VisibilityIndexedIndirect
            {
                RHIDeviceCapabilities c = fullCaps;
                c.SupportsMeshShaderInterface = false;
                const auto dec = ResolveEffectiveViewRoute(RenderBackendPolicy::FromDevice(c), reqMeshClustered, mainIn);
                ACC_CHECK(dec.GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect &&
                          dec.VisibilityBufferActive && !dec.Diagnostics.empty(),
                          "Missing MeshShaderInterface must downgrade to VisibilityIndexedIndirect");
            }

            // Missing VisibilityBuffer formats -> GPUCulledIndexedIndirectLOD
            {
                RHIDeviceCapabilities c = fullCaps;
                c.SupportsVisibilityBufferFormats = false;
                const auto dec = ResolveEffectiveViewRoute(RenderBackendPolicy::FromDevice(c), reqMeshClustered, mainIn);
                ACC_CHECK(dec.GeometryRoute == EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD &&
                          !dec.VisibilityBufferActive && !dec.Diagnostics.empty(),
                          "Missing Visibility formats must downgrade to GPUCulledIndexedIndirectLOD");
            }

            // Missing DrawIndirectCount with MaxDrawIndirectCount > 0 -> FixedCount indirect mode
            {
                RHIDeviceCapabilities c = fullCaps;
                c.SupportsDrawIndirectCount = false;
                const auto dec = ResolveEffectiveViewRoute(RenderBackendPolicy::FromDevice(c), reqMeshClustered, mainIn);
                ACC_CHECK(dec.IndirectCountMode == EffectiveIndirectCountMode::FixedCount &&
                          dec.IndirectCountReason == "bounded_fixed_count_fallback",
                          "Missing DrawIndirectCount must select FixedCount indirect mode, got: " + dec.ToSummaryString());
            }

            // Missing MaxDrawIndirectCount -> CPUForward
            {
                RHIDeviceCapabilities c = fullCaps;
                c.MaxDrawIndirectCount = 0u;
                c.SupportsDrawIndirectCount = false;
                const auto dec = ResolveEffectiveViewRoute(RenderBackendPolicy::FromDevice(c), reqMeshClustered, mainIn);
                ACC_CHECK(dec.GeometryRoute == EffectiveGeometryRoute::CPUForward && !dec.VisibilityBufferActive,
                          "Missing MaxDrawIndirectCount must downgrade to CPUForward");
            }

            // Missing ComputeShaders -> CPUForward + LegacyFixedArray
            {
                RHIDeviceCapabilities c = fullCaps;
                c.SupportsComputeShaders = false;
                c.SupportsStorageTextures = false;
                const auto dec = ResolveEffectiveViewRoute(RenderBackendPolicy::FromDevice(c), reqMeshClustered, mainIn);
                ACC_CHECK(dec.GeometryRoute == EffectiveGeometryRoute::CPUForward &&
                          dec.LightingRoute == EffectiveClusterLightingRoute::LegacyFixedArray,
                          "Missing compute shaders must downgrade both geometry & clustered lighting");
            }

            // Bindless Tier-0 -> FixedSlotSpace1 while retaining GPU visibility/indirect capability
            {
                RHIDeviceCapabilities c = fullCaps;
                c.IsBindlessSupported = false;
                c.BindlessTier = 0u;
                const auto pol = RenderBackendPolicy::FromDevice(c);
                const auto dec = ResolveEffectiveViewRoute(pol, reqMeshClustered, mainIn);
                const auto resSettings = pol.ResolveSettings(reqMeshClustered);
                ACC_CHECK(dec.MaterialRoute == EffectiveMaterialBindingRoute::FixedSlotSpace1 &&
                          !resSettings.EnableBindlessMaterials && !dec.Diagnostics.empty(),
                          "Bindless Tier-0 must downgrade MaterialRoute to FixedSlotSpace1 and disable bindless settings");
            }

            // MSAA > 1 or sub-capture views must fall back safely from VisibilityBuffer
            for (const auto vk : { RenderViewKind::AssetPreview, RenderViewKind::SecondaryCamera, RenderViewKind::Thumbnail }) {
                ViewRoutePolicyInput subIn = mainIn;
                subIn.ViewKind = vk;
                subIn.IsSubCapture = (vk == RenderViewKind::SecondaryCamera || vk == RenderViewKind::Thumbnail);
                const auto dec = ResolveEffectiveViewRoute(RenderBackendPolicy::FromDevice(fullCaps), reqMeshClustered, subIn);
                ACC_CHECK(!subIn.IsSubCapture || !dec.VisibilityBufferActive,
                          "Subcapture views must stay off VisibilityBuffer");
            }
            {
                ViewRoutePolicyInput msaaIn = mainIn;
                msaaIn.EffectiveMSAASamples = 4u;
                const auto dec = ResolveEffectiveViewRoute(RenderBackendPolicy::FromDevice(fullCaps), reqMeshClustered, msaaIn);
                ACC_CHECK(!dec.VisibilityBufferActive &&
                          dec.GeometryRoute == EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD,
                          "MSAA 4x view must safely fall back to GPUCulledIndexedIndirectLOD Forward");
            }

            // Root signatures across all M23 families < 64 DWORDs
            for (const auto fam : { M23PipelineFamily::ForwardPlusOpaque,
                                    M23PipelineFamily::ComputeCulling,
                                    M23PipelineFamily::VisibilityRasterIndexed,
                                    M23PipelineFamily::VisibilityRasterMeshShader,
                                    M23PipelineFamily::VisibilityResolveCompute,
                                    M23PipelineFamily::ClusterLightCullingCompute }) {
                const auto res = ValidateM23PipelineRootSignature(BuildReferenceM23PipelineLayout(fam), fam);
                ACC_CHECK(res.Valid && res.RootDwords < 64u, "Root signature exceeded 64 DWORDs");
            }
        }

        // 2. Derived KTDC v3 + KTPK v2 roundtrip, cold cook/load timings, package growth & corrupt fallback recovery
        {
            const auto denseSrc = BuildSubdividedGridSource("ScorecardDense64", 64u, 64u, 12.0f, 12.0f, 0.45f);
            GeometryCookRequest req{};
            req.ClusterDAGProfile.BaseMeshletProfile.MaxVertices = 64u;
            req.ClusterDAGProfile.BaseMeshletProfile.MaxTriangles = 126u;
            req.ClusterDAGProfile.TargetClustersPerGroup = 4u;
            req.ClusterDAGProfile.SimplifyTargetRatio = 0.5f;

            std::vector<uint8_t> baseBytes, fullBytes;
            std::string cookErr;
            StaticMeshLODChain lodChain;
            StaticMeshletData meshlets;
            StaticClusterDAGData cdag;
            ACC_CHECK(AssetSerializer::SerializeKiteBinaryWithDerived(
                          *denseSrc, baseBytes, {}, {}, false, {}, false, {}, nullptr, nullptr, {}, false, nullptr),
                      "SerializeKiteBinaryWithDerived base-only failed");

            const auto tCook0 = Clock::now();
            ACC_CHECK(GeometryCooker::CookStaticMeshBinary(
                          *denseSrc, {}, req, true, fullBytes, cookErr, &lodChain, true, &meshlets, true, &cdag),
                      "GeometryCooker::CookStaticMeshBinary full failed: " + cookErr);
            const auto tCook1 = Clock::now();
            outCookStats.CookMs = ElapsedMs(tCook0, tCook1);
            outCookStats.BaseOnlyBytes = baseBytes.size();
            outCookStats.FullDerivedBytes = fullBytes.size();
            ACC_CHECK(fullBytes.size() > baseBytes.size() && !lodChain.Levels.empty() && !meshlets.Meshlets.empty() &&
                      !cdag.Nodes.empty(),
                      "Full derived KTDC payload incomplete");

            // Package into KTPK v2, reopen, verify integrity, deserialize
            const auto tmpRoot = std::filesystem::temp_directory_path() / "kite_m23_acc_pkg";
            std::error_code ec;
            std::filesystem::remove_all(tmpRoot, ec);
            std::filesystem::create_directories(tmpRoot, ec);
            struct Cleanup {
                std::filesystem::path P;
                ~Cleanup() { std::error_code e; std::filesystem::remove_all(P, e); }
            } cleanup{ tmpRoot };

            const auto pakPath = tmpRoot / "m23_dense.kitepak";
            {
                PackageWriter pw;
                ACC_CHECK(pw.Begin(pakPath) &&
                          pw.AddData("meshes/dense64.kitebin", fullBytes.data(), fullBytes.size(), UUID(7701ull), 1u) &&
                          pw.Finish(),
                          "PackageWriter KTPK v2 creation failed: " + pw.GetLastError());
            }
            outCookStats.PackageV2Bytes = static_cast<size_t>(std::filesystem::file_size(pakPath));

            Package pkg;
            std::string pkgErr;
            ACC_CHECK(pkg.Open(pakPath, &pkgErr) && pkg.VerifyIntegrity(&pkgErr),
                      "Package KTPK v2 open/integrity check failed: " + pkgErr);
            std::vector<uint8_t> extracted;
            ACC_CHECK(pkg.TryReadEntry("meshes/dense64.kitebin", extracted, &pkgErr),
                      "Package TryReadEntry failed: " + pkgErr);

            KiteMeshSource loaded;
            KiteBinaryLoadDiagnostics diag{};
            const auto tLoad0 = Clock::now();
            ACC_CHECK(AssetSerializer::DeserializeKiteBinaryFromMemory(extracted, loaded, &diag),
                      "DeserializeKiteBinaryFromMemory failed");
            const auto tLoad1 = Clock::now();
            outCookStats.LoadMs = ElapsedMs(tLoad0, tLoad1);
            ACC_CHECK(diag.HasDerivedLODs && diag.HasDerivedMeshlets && diag.HasDerivedClusterDAG &&
                      loaded.Vertices.size() == denseSrc->Vertices.size(),
                      "Extracted KTPK derived sections mismatch");

            // Corrupt optional tail bytes (beyond header/LOD0) -> must recover cleanly to LOD0 fallback!
            std::vector<uint8_t> corrupt = fullBytes;
            const size_t corruptOff = corrupt.size() - 32u;
            for (size_t i = corruptOff; i < corrupt.size(); ++i) corrupt[i] ^= 0xA5u;
            KiteMeshSource recMesh;
            KiteBinaryLoadDiagnostics recDiag{};
            ACC_CHECK(AssetSerializer::DeserializeKiteBinaryFromMemory(corrupt, recMesh, &recDiag) &&
                      recMesh.Vertices.size() == denseSrc->Vertices.size() &&
                      (recDiag.UsedOptionalFallback || recDiag.ClusterDAGFallbackToDiscreteLOD || recDiag.MeshletFallbackToDiscreteLOD),
                      "Corrupted optional derived payload must recover cleanly to discrete LOD0 fallback");
        }

        std::cout << "[M23Acceptance] CPU Policy & Derived Cook/KTPK Checks PASS (cook="
                  << outCookStats.CookMs << "ms, load=" << outCookStats.LoadMs
                  << "ms, base=" << outCookStats.BaseOnlyBytes
                  << "B, derived=" << outCookStats.FullDerivedBytes
                  << "B, ktpk=" << outCookStats.PackageV2Bytes << "B)\n";
        return true;
    }

    struct RouteScorecardRow {
        std::string Workload;
        std::string RouteName;
        std::string EffectiveRouteStr;
        uint32_t WarmupFrames = 0u;
        uint32_t MeasuredFrames = 0u;
        uint32_t DrawCalls = 0u;
        uint32_t RenderedEntities = 0u;
        uint32_t CameraIndirectBatches = 0u;
        uint32_t CameraIndirectCandidates = 0u;
        double ColdFrame0CPUMs = 0.0;
        double ColdFrame0GPUMs = 0.0;
        MetricStats CPUMs{};
        MetricStats GPUMs{};
        MetricStats M22SimCPUMs{};
        uint64_t VRAMWarmupBytes = 0ull;
        uint64_t VRAMPeakBytes = 0ull;
        int64_t ProcessPrivateDeltaBytes = 0ll;
        std::map<std::string, double> AvgPassGPUMs;
    };

    bool RunGPUScorecardAndLifecycleTests(RHIType backend, const std::string& jsonOutPath, uint32_t measuredFramesOverride = 0u) {
        CookDerivedStats cookStats{};
        ACC_CHECK(RunCPUMatrixAndSerializationChecks(cookStats), "Pre-GPU cook stats prep failed");

        JobSystem::Init(4);
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableNRIValidation = true;
        devDesc.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(backend);

        auto& device = RHIDevice::Get();
        ACC_CHECK(device.Init(devDesc) && device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                  "Strict physical GPU device init failed");
        ACC_CHECK(RHIMeshRegistry::Get().Init(), "RHIMeshRegistry init failed");

        struct Cleanup {
            ~Cleanup() {
                RHIDevice::Get().WaitIdle();
                RHIMeshRegistry::Get().Shutdown();
                RHIMaterial::ReleaseDefaultTextures();
                ScriptHotReloadManager::Get().Shutdown();
                RHIDevice::Get().Shutdown();
                JobSystem::Shutdown();
            }
        } cleanup;

        const uint32_t initialErrCount = GetRHIValidationErrorCount();
        const auto& caps = device.GetCapabilities();
        const std::string backendName = (backend == RHIType::Vulkan) ? "vulkan" : "dx12";

        // Prepare cooked subdivided mesh templates with LODS + MSHL + CDAG
        auto buildCookedTemplate = [&](const std::string& name, uint32_t segs, float extent) -> std::pair<std::shared_ptr<KiteMeshSource>, std::shared_ptr<RHIMesh>> {
            auto src = BuildSubdividedGridSource(name, segs, segs, extent, extent, 0.25f);
            GeometryCookRequest req{};
            req.ClusterDAGProfile.BaseMeshletProfile.MaxVertices = 64u;
            req.ClusterDAGProfile.BaseMeshletProfile.MaxTriangles = 126u;
            req.ClusterDAGProfile.TargetClustersPerGroup = 4u;
            std::vector<uint8_t> cookedBytes;
            std::string err;
            GeometryCooker::CookStaticMeshBinary(
                *src, {}, req, true, cookedBytes, err,
                &src->DerivedLODs, true, &src->DerivedMeshlets, true, &src->DerivedClusterDAG);
            auto rhi = CreateRHIMeshFromSource(*src, name);
            return { src, rhi };
        };

        // Workload A mesh: 16x16 = 512 tris/instance, 320 layered instances -> 163,840 source tris + 52 lights
        auto [srcLayer, meshLayer] = buildCookedTemplate("ScoreLayer16", 16u, 3.2f);
        // Workload B mesh: 40x40 = 3,200 tris/instance, 128 close-to-far instances -> 409,600 source tris
        auto [srcGeo, meshGeo] = buildCookedTemplate("ScoreGeo40", 40u, 3.6f);
        ACC_CHECK(meshLayer && meshLayer->IsValid() && meshGeo && meshGeo->IsValid(),
                  "Cooked scorecard RHIMesh templates failed");
        auto viewLayer = meshLayer->CaptureView();
        auto viewGeo = meshGeo->CaptureView();

        auto buildSceneAndWorld = [&](bool denseGeoWorkload, uint32_t lightCount,
                                      std::shared_ptr<Scene>& outScene,
                                      PerspectiveCamera& outCam,
                                      RenderWorld& outWorld) {
            outScene = std::make_shared<Scene>();
            // Populate active M22 simulation actors (near/far/dormant) alongside rendered geometry
            constexpr uint32_t kM22SimActors = 500u;
            for (uint32_t i = 0u; i < kM22SimActors; ++i) {
                auto ae = outScene->CreateEntity("M22SimActor_" + std::to_string(i));
                const float dist = (i < 30u) ? (6.0f + float(i)) : (250.0f + float(i % 40u) * 5.0f);
                outScene->SetLocalTransform(ae, { std::cos(float(i)) * dist, 0.5f, std::sin(float(i)) * dist },
                                            glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                auto& pol = ae.AddComponent<SimulationPolicyComponent>();
                pol.OptIn = true;
                pol.AllowThrottle = true;
                pol.AllowDormancy = true;
                outScene->GetScheduler().Register({ UUID(900000ull + i), UUID(950000ull + i), "sim" }, 2, 4, 0,
                    [](uint64_t) {});
            }
            outScene->OnRuntimeStart(nullptr);

            outWorld = {};
            outWorld.SceneRevision = 1u;
            outWorld.DirectionalLight = RenderDirectionalLight{};
            outWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.4f, 0.8f, 0.5f));
            outWorld.DirectionalLight->Intensity = 1.6f;
            outWorld.DirectionalLight->AmbientIntensity = 0.28f;
            outWorld.DirectionalLight->CastsShadows = true;
            outWorld.DirectionalLight->MaxShadowDistance = 120.0f;

            if (!denseGeoWorkload) {
                // Workload A: 320 layered opaque instances (8 depth layers x 40 instances -> high overdraw & draw submission)
                constexpr uint32_t kCols = 8u;
                constexpr uint32_t kRows = 5u;
                constexpr uint32_t kLayers = 8u;
                uint32_t id = 1u;
                for (uint32_t l = 0u; l < kLayers; ++l) {
                    const float z = -5.0f - float(l) * 3.0f;
                    for (uint32_t r = 0u; r < kRows; ++r) {
                        for (uint32_t c = 0u; c < kCols; ++c) {
                            RenderMeshInstance m{};
                            m.EntityID = id;
                            m.StableUUID = id++;
                            m.Source = srcLayer;
                            m.NativeMesh = meshLayer;
                            m.NativeView = viewLayer;
                            const glm::vec3 pos((float(c) - 3.5f) * 2.2f, (float(r) - 2.0f) * 1.9f, z);
                            const glm::mat4 xf = glm::rotate(glm::translate(glm::mat4(1.0f), pos),
                                                             glm::radians(90.0f), { 1.0f, 0.0f, 0.0f });
                            m.WorldTransform = xf;
                            m.PrevWorldTransform = xf;
                            m.Material.PatternMode = ((l + c + r) % 3 == 0) ? 0 : 3;
                            m.Material.AlbedoColor = { 0.25f + 0.08f * float(c), 0.25f + 0.12f * float(r), 0.35f + 0.07f * float(l), 1.0f };
                            m.Material.SecondaryColor = { 0.7f, 0.7f, 0.7f, 1.0f };
                            m.Material.Roughness = 0.35f;
                            m.Material.Metallic = (l & 1u) ? 0.65f : 0.1f;
                            m.CastsShadows = (l < 3u);
                            outWorld.Meshes.push_back(std::move(m));
                        }
                    }
                }
            } else {
                // Workload B: 128 high-poly instances across close-to-far [3m .. 135m] generating dense subpixel triangles
                uint32_t id = 1u;
                for (uint32_t l = 0u; l < 16u; ++l) {
                    const float z = -3.0f - float(l) * 8.0f;
                    for (uint32_t c = 0u; c < 8u; ++c) {
                        RenderMeshInstance m{};
                        m.EntityID = id;
                        m.StableUUID = id++;
                        m.Source = srcGeo;
                        m.NativeMesh = meshGeo;
                        m.NativeView = viewGeo;
                        const glm::vec3 pos((float(c) - 3.5f) * (2.5f + float(l) * 0.4f), -1.0f + float((c + l) % 3) * 0.8f, z);
                        const glm::mat4 xf = glm::rotate(glm::translate(glm::mat4(1.0f), pos),
                                                         glm::radians(75.0f), { 1.0f, 0.0f, 0.0f });
                        m.WorldTransform = xf;
                        m.PrevWorldTransform = xf;
                        m.Material.PatternMode = 3;
                        m.Material.AlbedoColor = { 0.78f - 0.03f * float(l), 0.42f + 0.05f * float(c), 0.35f, 1.0f };
                        m.Material.Roughness = 0.4f;
                        m.CastsShadows = (l < 4u);
                        outWorld.Meshes.push_back(std::move(m));
                    }
                }
            }

            for (uint32_t i = 0u; i < lightCount; ++i) {
                RenderPointLight pl{};
                pl.EntityID = 50000u + i;
                const float angle = float(i) * 0.618034f * 6.283185f;
                pl.Position = { std::cos(angle) * 8.0f, 1.0f + float(i % 4u) * 1.4f, -4.0f - float(i % 6u) * 3.5f };
                pl.Color = { 0.85f, 0.65f + 0.05f * float(i % 5u), 0.45f + 0.05f * float(i % 7u) };
                pl.Intensity = 3.5f;
                pl.Radius = 11.0f;
                outWorld.PointLights.push_back(pl);
            }

            outCam = PerspectiveCamera(55.0f, 1920.0f / 1080.0f, 0.25f, 220.0f);
            outCam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 1.5f, 6.0f),
                                               glm::vec3(0.0f, 0.0f, -15.0f),
                                               glm::vec3(0.0f, 1.0f, 0.0f)),
                                 glm::vec3(0.0f, 1.5f, 6.0f));
        };

        constexpr uint32_t kW = 1920u;
        constexpr uint32_t kH = 1080u;
        const uint32_t kWarmupFrames = (measuredFramesOverride > 0u && measuredFramesOverride < 120u) ? 4u : 120u;
        const uint32_t kMeasuredFrames = (measuredFramesOverride > 0u) ? measuredFramesOverride : 1000u;

        std::vector<RouteScorecardRow> scorecardRows;
        {
            RHISceneRenderer renderer;
            ACC_CHECK(renderer.Init(device, false), "RHISceneRenderer init failed");
            struct RGuard { RHISceneRenderer& r; ~RGuard() { r.Shutdown(); } } rGuard{ renderer };

            struct RouteSpec {
                const char* Name = nullptr;
                GeometryVisibilityMode GeoMode = GeometryVisibilityMode::Auto;
                bool EnableClustered = false;
                bool Bindless = false;
            };
            std::vector<RouteSpec> routes = {
                RouteSpec{ "M23_Off",              GeometryVisibilityMode::CPUForward,         false, false },
                RouteSpec{ "GPUIndirectLOD",       GeometryVisibilityMode::GPUIndirectLOD,     true,  true  },
                RouteSpec{ "VisibilityIndexed",    GeometryVisibilityMode::VisibilityIndexed,  true,  true  },
            };
            if (caps.SupportsMeshShaderInterface) {
                routes.push_back(RouteSpec{ "VisibilityMeshShader", GeometryVisibilityMode::VisibilityMeshShader, true, true });
            }

            for (int workloadIdx = 0; workloadIdx < 2; ++workloadIdx) {
                const bool denseGeo = (workloadIdx == 1);
                const std::string workloadName = denseGeo ? "CloseToFarSubpixel" : "LayeredOverdraw48Lights";
                std::shared_ptr<Scene> scene;
                PerspectiveCamera cam;
                RenderWorld world;
                buildSceneAndWorld(denseGeo, 48u, scene, cam, world);

                for (const auto& rt : routes) {
                    SceneRenderSettings authored{};
                    authored.GeometryRouteMode = rt.GeoMode;
                    authored.EnableClusteredLighting = rt.EnableClustered;
                    authored.EnableBindlessMaterials = rt.Bindless;
                    authored.EnableShadows = true;
                    authored.EnableGTAO = false;
                    authored.EnableSSR = false;
                    authored.EnableBloom = true;
                    authored.EnableToneMapping = true;
                    authored.EnableFXAA = true;
                    authored.EnableSkybox = false;
                    authored.EnableParticles = false;

                    const auto policy = RenderBackendPolicy::FromDevice(caps);
                    const auto polRes = policy.ResolveSettings(authored);
                    const SceneRenderSettings effective = ViewTargetContract::ResolveEffectiveSettings(polRes, false, true, nullptr);

                    ViewTargetContract::ViewTargetPolicyInput vtIn{};
                    vtIn.Width = kW;
                    vtIn.Height = kH;
                    vtIn.EnableDepth = true;
                    vtIn.OwnPrimary = true;
                    vtIn.RenderAuxiliary = true;
                    auto targets = std::make_shared<RHIViewTargets>();
                    ACC_CHECK(targets->Configure(ViewTargetContract::BuildViewTargetDesc(effective, vtIn),
                                                 nullptr, nullptr, FroxelHistoryPolicy::AllowStaticFog) &&
                              targets->Validate(),
                              "Scorecard ViewTargets Configure failed");
                    auto* colorTarget = targets->Get(RHIViewTarget::Color);
                    auto* depthTarget = targets->Get(RHIViewTarget::Depth);
                    ACC_CHECK(colorTarget && depthTarget, "Missing scorecard color/depth target");

                    RouteScorecardRow row{};
                    row.Workload = workloadName;
                    row.RouteName = rt.Name;
                    row.WarmupFrames = kWarmupFrames;
                    row.MeasuredFrames = kMeasuredFrames;

                    // Frame 0 cold check
                    const auto f0t0 = Clock::now();
                    renderer.RenderWorldView(world, cam, colorTarget, depthTarget, effective, nullptr, targets, true, RenderViewKind::Main, 1.0f / 60.0f);
                    const auto f0t1 = Clock::now();
                    ACC_CHECK(renderer.WasLastRenderSuccessful(), std::string("Frame 0 failed for ") + rt.Name);
                    ACC_CHECK(device.WaitForCompletion(renderer.GetLastCompletion()), "Wait frame 0 failed");
                    ACC_CHECK(VerifyNonBlackRGBA8Target(colorTarget), std::string("Non-black verification failed for ") + rt.Name);

                    row.ColdFrame0CPUMs = ElapsedMs(f0t0, f0t1);
                    row.EffectiveRouteStr = GeometryRouteName(renderer.GetLastEffectiveViewRoute().GeometryRoute);
                    row.DrawCalls = renderer.GetDrawCallCount();
                    row.RenderedEntities = renderer.GetRenderedEntityCount();
                    row.CameraIndirectBatches = renderer.GetLastCameraGPUIndirectBatchCount();
                    row.CameraIndirectCandidates = renderer.GetLastCameraGPUIndirectCandidateCount();

                    RHICompletionToken prevToken = renderer.GetLastCompletion();
                    RHICompletionToken frame0Token = prevToken;
                    for (uint32_t w = 1u; w < kWarmupFrames; ++w) {
                        ACC_CHECK(device.WaitForCompletion(prevToken), "Warmup wait failed");
                        scene->ExecuteFixedTick(1.0f / 60.0f, nullptr);
                        renderer.RenderWorldView(world, cam, colorTarget, depthTarget, effective, nullptr, targets, false, RenderViewKind::Main, 1.0f / 60.0f);
                        ACC_CHECK(renderer.WasLastRenderSuccessful(), "Warmup render failed");
                        if (w == 1u) {
                            const auto& gf = renderer.GetLastGPUTimingFrame();
                            if (gf.Completion == frame0Token && gf.Validity == DiagnosticValidity::Valid) {
                                row.ColdFrame0GPUMs = gf.Milliseconds;
                            }
                        }
                        prevToken = renderer.GetLastCompletion();
                    }

                    row.VRAMWarmupBytes = RHIMemoryManager::QueryVRAMInfo(RHIMemoryLocation::Device).UsageBytes;
                    uint64_t vramPeak = row.VRAMWarmupBytes;
                    const uint64_t memStart = QueryProcessPrivateBytes();

                    std::vector<double> cpuSamples, gpuSamples, simSamples;
                    cpuSamples.reserve(kMeasuredFrames);
                    gpuSamples.reserve(kMeasuredFrames);
                    simSamples.reserve(kMeasuredFrames);
                    std::map<std::string, std::vector<double>> passSamples;

                    auto ingestGpu = [&](RHICompletionToken tok) {
                        const auto& gf = renderer.GetLastGPUTimingFrame();
                        if (gf.Completion != tok || gf.Validity != DiagnosticValidity::Valid) return;
                        gpuSamples.push_back(gf.Milliseconds);
                        for (const auto& p : gf.Passes) {
                            if (p.Validity == DiagnosticValidity::Valid) {
                                passSamples[p.Name].push_back(p.Milliseconds);
                            }
                        }
                    };

                    for (uint32_t f = 0u; f < kMeasuredFrames; ++f) {
                        ACC_CHECK(device.WaitForCompletion(prevToken), "Measured wait failed");
                        const auto st0 = Clock::now();
                        scene->ExecuteFixedTick(1.0f / 60.0f, nullptr);
                        const auto st1 = Clock::now();
                        simSamples.push_back(ElapsedMs(st0, st1));

                        const auto rt0 = Clock::now();
                        renderer.RenderWorldView(world, cam, colorTarget, depthTarget, effective, nullptr, targets, false, RenderViewKind::Main, 1.0f / 60.0f);
                        const auto rt1 = Clock::now();
                        ACC_CHECK(renderer.WasLastRenderSuccessful(), "Measured render failed");
                        cpuSamples.push_back(ElapsedMs(rt0, rt1));

                        if (f > 0u) ingestGpu(prevToken);
                        prevToken = renderer.GetLastCompletion();

                        if ((f + 1u) % 250u == 0u) {
                            vramPeak = std::max(vramPeak, RHIMemoryManager::QueryVRAMInfo(RHIMemoryLocation::Device).UsageBytes);
                            std::cout << "  [M23Scorecard " << backendName << "] " << workloadName << " / " << rt.Name
                                      << ": " << (f + 1u) << "/" << kMeasuredFrames << "\n" << std::flush;
                        }
                    }
                    ACC_CHECK(device.WaitForCompletion(prevToken), "Flush wait failed");
                    renderer.RenderWorldView(world, cam, colorTarget, depthTarget, effective, nullptr, targets, false, RenderViewKind::Main, 1.0f / 60.0f);
                    ACC_CHECK(renderer.WasLastRenderSuccessful(), "Flush render failed");
                    ingestGpu(prevToken);
                    ACC_CHECK(device.WaitForCompletion(renderer.GetLastCompletion()), "Final drain failed");

                    const uint64_t memEnd = QueryProcessPrivateBytes();
                    row.VRAMPeakBytes = vramPeak;
                    row.ProcessPrivateDeltaBytes = static_cast<int64_t>(memEnd) - static_cast<int64_t>(memStart);
                    row.CPUMs = ComputeStats(std::move(cpuSamples));
                    row.GPUMs = ComputeStats(std::move(gpuSamples));
                    row.M22SimCPUMs = ComputeStats(std::move(simSamples));
                    for (const auto& [pname, pv] : passSamples) {
                        double sum = 0.0;
                        for (double v : pv) sum += v;
                        row.AvgPassGPUMs[pname] = pv.empty() ? 0.0 : (sum / static_cast<double>(pv.size()));
                    }
                    // Leak/growth bound check over 1,000 steady-state frames (< 32 MiB process delta)
                    ACC_CHECK(row.ProcessPrivateDeltaBytes < 32ll * 1024ll * 1024ll,
                              "Unbounded process memory growth over 1000 frames: " + std::to_string(row.ProcessPrivateDeltaBytes));

                    std::cout << "[M23Scorecard " << backendName << "] SUMMARY " << row.Workload << " / " << row.RouteName
                              << " (" << row.EffectiveRouteStr << ") draws=" << row.DrawCalls
                              << " ents=" << row.RenderedEntities
                              << " camInd=" << row.CameraIndirectBatches << "/" << row.CameraIndirectCandidates
                              << " CPU_p50=" << std::fixed << std::setprecision(3) << row.CPUMs.P50 << "ms"
                              << " GPU_p50=" << row.GPUMs.P50 << "ms GPU_p95=" << row.GPUMs.P95 << "ms"
                              << " M22_p50=" << row.M22SimCPUMs.P50 << "ms"
                              << " memDelta=" << row.ProcessPrivateDeltaBytes << "B\n";
                    if (!row.AvgPassGPUMs.empty()) {
                        std::cout << "  [Passes]";
                        for (const auto& [pname, pms] : row.AvgPassGPUMs) {
                            std::cout << " " << pname << "=" << std::fixed << std::setprecision(3) << pms << "ms";
                        }
                        std::cout << "\n";
                    }

                    scorecardRows.push_back(std::move(row));
                    targets.reset();
                }
            }

            // Lifecycle & Recovery checks on physical GPU (`C23-11.3`, `C23-12.2`):
            // Odd/rapid resize + clustered overflow + Bindless disabled fallback
            {
                std::shared_ptr<Scene> scene;
                PerspectiveCamera cam;
                RenderWorld overflowWorld;
                buildSceneAndWorld(false, 128u, scene, cam, overflowWorld); // 128 point lights -> capacity stress

                const std::array<std::pair<uint32_t, uint32_t>, 3> resSeq = {
                    std::pair<uint32_t, uint32_t>{ 1279u, 719u },
                    std::pair<uint32_t, uint32_t>{ 641u, 483u },
                    std::pair<uint32_t, uint32_t>{ 1280u, 720u }
                };
                for (size_t i = 0u; i < resSeq.size(); ++i) {
                    const auto [rw, rh] = resSeq[i];
                    RHITexture cTex, dTex;
                    ACC_CHECK(cTex.Init(RHITextureDesc::RenderTarget2D(rw, rh, RHITextureFormat::RGBA8_UNORM, "AccOddC")) &&
                              dTex.Init(RHITextureDesc::DepthStencil2D(rw, rh, RHITextureFormat::D32_FLOAT, "AccOddD")),
                              "Odd resize targets failed");
                    SceneRenderSettings s{};
                    s.GeometryRouteMode = (i % 2 == 0) ? GeometryVisibilityMode::VisibilityIndexed : GeometryVisibilityMode::GPUIndirectLOD;
                    s.EnableClusteredLighting = true;
                    s.EnableBindlessMaterials = (i != 1u); // Force non-bindless downgrade on middle step
                    s.EnableSkybox = false;
                    renderer.RenderWorldView(overflowWorld, cam, &cTex, &dTex, s);
                    ACC_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() && VerifyNonBlackRGBA8Target(&cTex),
                              "Odd resize / bindless downgrade / 128-light overflow frame failed");
                    if (i == 1u) {
                        ACC_CHECK(!renderer.GetLastEffectiveViewRoute().VisibilityBufferActive &&
                                  renderer.GetLastEffectiveViewRoute().GeometryRoute == EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD,
                                  "Disabling bindless materials must downgrade cleanly to GPUCulledIndexedIndirectLOD");
                    }
                }
            }
        }

        // Write JSON scorecard report
        if (!jsonOutPath.empty()) {
            std::filesystem::path jp(jsonOutPath);
            if (jp.has_parent_path()) {
                std::error_code ec;
                std::filesystem::create_directories(jp.parent_path(), ec);
            }
            std::ofstream jf(jp, std::ios::trunc);
            ACC_CHECK(jf.is_open(), "Failed opening JSON output: " + jsonOutPath);
            jf << "{\n  \"backend\": \"" << backendName << "\",\n"
               << "  \"adapter\": \"" << caps.AdapterName << "\",\n"
               << "  \"resolution\": \"1920x1080\",\n"
               << "  \"cook\": {\"cookMs\": " << cookStats.CookMs << ", \"loadMs\": " << cookStats.LoadMs
               << ", \"baseBytes\": " << cookStats.BaseOnlyBytes << ", \"derivedBytes\": " << cookStats.FullDerivedBytes
               << ", \"ktpkBytes\": " << cookStats.PackageV2Bytes << "},\n"
               << "  \"rows\": [\n";
            for (size_t i = 0u; i < scorecardRows.size(); ++i) {
                const auto& r = scorecardRows[i];
                jf << "    {\"workload\": \"" << r.Workload << "\", \"route\": \"" << r.RouteName
                   << "\", \"effective\": \"" << r.EffectiveRouteStr << "\""
                   << ", \"draws\": " << r.DrawCalls << ", \"entities\": " << r.RenderedEntities
                   << ", \"camIndBatches\": " << r.CameraIndirectBatches << ", \"camIndCands\": " << r.CameraIndirectCandidates
                   << ", \"coldCpuMs\": " << r.ColdFrame0CPUMs << ", \"coldGpuMs\": " << r.ColdFrame0GPUMs
                   << ", \"cpuP50\": " << r.CPUMs.P50 << ", \"cpuP95\": " << r.CPUMs.P95 << ", \"cpuMax\": " << r.CPUMs.Max
                   << ", \"gpuP50\": " << r.GPUMs.P50 << ", \"gpuP95\": " << r.GPUMs.P95 << ", \"gpuP99\": " << r.GPUMs.P99 << ", \"gpuMax\": " << r.GPUMs.Max
                   << ", \"m22SimP50\": " << r.M22SimCPUMs.P50
                   << ", \"vramWarmup\": " << r.VRAMWarmupBytes << ", \"vramPeak\": " << r.VRAMPeakBytes
                   << ", \"memDeltaBytes\": " << r.ProcessPrivateDeltaBytes
                   << ", \"passesAvgMs\": {";
                bool firstPass = true;
                for (const auto& [pname, pms] : r.AvgPassGPUMs) {
                    if (!firstPass) jf << ", ";
                    jf << "\"" << pname << "\": " << pms;
                    firstPass = false;
                }
                jf << "}}";
                jf << (i + 1u < scorecardRows.size() ? ",\n" : "\n");
            }
            jf << "  ]\n}\n";
        }

        const uint32_t finalErrCount = GetRHIValidationErrorCount();
        ACC_CHECK(finalErrCount == initialErrCount,
                  "RHI validation errors observed during acceptance/scorecard: " +
                  std::to_string(finalErrCount - initialErrCount));

        std::cout << "[M23Acceptance] GPU Scorecard & Lifecycle PASS on " << backendName << " (0 validation errors)\n";
        return true;
    }

    bool RunOpenGLForwardMatrix() {
        WindowProps props{};
        props.Width = 256;
        props.Height = 256;
        props.Maximized = false;
        props.GraphicsBackend = GraphicsAPI::OpenGL;
        Window window(props);
        ACC_CHECK(RenderCommand::Init(reinterpret_cast<GLProcAddressFn>(glfwGetProcAddress)),
                  "OpenGL 4.5 RenderCommand::Init failed");

        struct GLGuard {
            ~GLGuard() { RenderService::Get().Shutdown(); }
        } glGuard;

        auto& rs = RenderService::Get();
        ACC_CHECK(rs.Init(), "OpenGL RenderService::Init failed");
        auto fbo = Framebuffer::Create({ 256u, 256u, 1u, false });
        ACC_CHECK(fbo != nullptr, "OpenGL Framebuffer creation failed");

        auto cube = PrimitiveMesh::CreateCube();
        ACC_CHECK(cube != nullptr, "OpenGL PrimitiveMesh::CreateCube failed");

        RenderWorld world{};
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.4f, 0.8f, 0.5f));
        world.DirectionalLight->Intensity = 1.8f;
        world.DirectionalLight->AmbientIntensity = 0.35f;
        world.DirectionalLight->CastsShadows = false;

        for (uint32_t i = 0u; i < 6u; ++i) {
            RenderMeshInstance inst{};
            inst.EntityID = i + 1u;
            inst.GLMesh = cube;
            inst.WorldTransform = glm::translate(glm::mat4(1.0f), { -2.5f + float(i) * 1.0f, 0.0f, -5.0f });
            inst.Material.AlbedoColor = { 0.8f - 0.1f * float(i), 0.3f + 0.1f * float(i), 0.4f, 1.0f };
            inst.Material.PatternMode = (i & 1u) ? 0 : 3;
            inst.CastsShadows = false;
            world.Meshes.push_back(std::move(inst));
        }
        // Authored multi-light workload > 16 lights -> verify graceful OpenGL Forward fallback
        for (uint32_t l = 0u; l < 24u; ++l) {
            RenderPointLight pl{};
            pl.EntityID = 100u + l;
            pl.Position = { -3.0f + float(l % 8u) * 0.9f, 1.2f, -4.0f };
            pl.Color = { 0.9f, 0.7f, 0.5f };
            pl.Intensity = 2.0f;
            pl.Radius = 8.0f;
            world.PointLights.push_back(pl);
        }

        ViewRequest req{};
        req.Width = 256u;
        req.Height = 256u;
        req.GLTargetFBO = fbo;
        req.Camera.SetPerspective(55.0f, 1.0f, 0.1f, 50.0f);
        req.Camera.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.5f, 1.5f),
                                               glm::vec3(0.0f, 0.0f, -5.0f),
                                               glm::vec3(0.0f, 1.0f, 0.0f)),
                                 glm::vec3(0.0f, 0.5f, 1.5f));
        req.Settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityMeshShader;
        req.Settings.EnableClusteredLighting = true;
        req.Settings.EnableBindlessMaterials = true;
        req.Settings.EnableSkybox = false;
        req.Settings.EnableParticles = false;

        const RenderResult res = rs.RenderView(world, req);
        ACC_CHECK(res.Success && res.DrawCallCount >= 6u, "OpenGL 4.5 Forward fallback failed under M23 settings");
        ACC_CHECK(req.Settings.GeometryRouteMode == GeometryVisibilityMode::VisibilityMeshShader &&
                  req.Settings.EnableClusteredLighting == true &&
                  req.Settings.EnableBindlessMaterials == true,
                  "OpenGL fallback must never mutate authored SceneRenderSettings");

        fbo->Bind();
        std::vector<uint8_t> px(256u * 256u * 4u, 0u);
        glReadPixels(0, 0, 256, 256, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        fbo->Unbind();
        ACC_CHECK(glGetError() == GL_NO_ERROR, "OpenGL route reported GL error");

        uint32_t nonBlack = 0u;
        for (size_t i = 0u; i < 256u * 256u; ++i) {
            if (px[i * 4u + 0u] > 4u || px[i * 4u + 1u] > 4u || px[i * 4u + 2u] > 4u) ++nonBlack;
        }
        ACC_CHECK(nonBlack > 1000u, "OpenGL 4.5 Forward fallback rendered empty image");

        std::cout << "[M23Acceptance] OpenGL 4.5 Forward Compatibility PASS (draws=" << res.DrawCallCount
                  << ", nonBlack=" << nonBlack << ", GL_NO_ERROR)\n";
        return true;
    }
} // namespace

int main(int argc, char** argv) {
    Log::Init();
    const std::string mode = (argc > 1) ? argv[1] : "cpu";
    std::string jsonOut;
    uint32_t framesOverride = 0u;
    for (int i = 2; i + 1 < argc; ++i) {
        if (std::string_view(argv[i]) == "--json") {
            jsonOut = argv[i + 1];
        } else if (std::string_view(argv[i]) == "--frames") {
            framesOverride = static_cast<uint32_t>(std::strtoul(argv[i + 1], nullptr, 10));
        }
    }
    if (jsonOut.empty() && (mode == "dx12" || mode == "vulkan")) {
        jsonOut = std::string(KITE_TEST_WORKSPACE_DIR) + "/m23_scorecard_" + mode + ".json";
    }

    if (mode == "cpu") {
        CookDerivedStats stats{};
        return RunCPUMatrixAndSerializationChecks(stats) ? 0 : 1;
    }
    if (mode == "dx12") {
        return RunGPUScorecardAndLifecycleTests(RHI::RHIType::Direct3D12, jsonOut, framesOverride) ? 0 : 1;
    }
    if (mode == "vulkan") {
        return RunGPUScorecardAndLifecycleTests(RHI::RHIType::Vulkan, jsonOut, framesOverride) ? 0 : 1;
    }
    if (mode == "gl" || mode == "opengl") {
        return RunOpenGLForwardMatrix() ? 0 : 1;
    }
    std::cerr << "Unknown mode '" << mode << "'. Expected cpu, dx12, vulkan, or gl.\n";
    return 1;
}
