#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/GPUClusterCuller.hpp>
#include <Kite/GPUClusterDAGSelector.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderTransientFrame.hpp>
#include <Kite/RenderTransientGraph.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VisBufferSWRasterizer.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/VisibilityBufferPass.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

    using namespace Kite;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << std::endl;
            return false;
        }
        return true;
    }

    KiteMeshSource MakeDenseWaveGridMesh(uint32_t gridN) {
        KiteMeshSource src{};
        src.Name = "M26C21WaveGrid";
        const uint32_t stride = gridN + 1u;
        const size_t vCount = static_cast<size_t>(stride) * stride;
        src.Vertices.resize(vCount);
        src.Normals.resize(vCount);
        src.UVs.resize(vCount);

        constexpr float kExtent = 8.0f;
        for (uint32_t z = 0u; z <= gridN; ++z) {
            const float v = static_cast<float>(z) / static_cast<float>(gridN);
            const float wz = (v - 0.5f) * kExtent;
            for (uint32_t x = 0u; x <= gridN; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(gridN);
                const float wx = (u - 0.5f) * kExtent;
                const float wy = 0.45f * std::sin(wx * 1.25f) * std::cos(wz * 1.15f);
                const float dYdx = 0.45f * 1.25f * std::cos(wx * 1.25f) * std::cos(wz * 1.15f);
                const float dYdz = -0.45f * 1.15f * std::sin(wx * 1.25f) * std::sin(wz * 1.15f);
                const glm::vec3 n = glm::normalize(glm::vec3(-dYdx, 1.0f, -dYdz));

                const size_t idx = static_cast<size_t>(z) * stride + x;
                src.Vertices[idx] = glm::vec3(wx, wy, wz);
                src.Normals[idx] = n;
                src.UVs[idx] = glm::vec2(u * 4.0f, v * 4.0f);
            }
        }

        src.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6ull);
        for (uint32_t z = 0u; z < gridN; ++z) {
            for (uint32_t x = 0u; x < gridN; ++x) {
                const uint32_t i00 = z * stride + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + stride;
                const uint32_t i11 = i01 + 1u;
                src.Indices.push_back(i00);
                src.Indices.push_back(i01);
                src.Indices.push_back(i10);
                src.Indices.push_back(i10);
                src.Indices.push_back(i01);
                src.Indices.push_back(i11);
            }
        }
        return src;
    }

    KiteMeshSource MakeClosedUVSphereMesh(uint32_t segU = 48u, uint32_t segV = 24u, float radius = 2.5f) {
        KiteMeshSource src{};
        src.Name = "M26C22ClosedUVSphere";
        constexpr float kPi = 3.14159265358979323846f;
        const uint32_t stride = segU + 1u;
        src.Vertices.reserve(static_cast<size_t>(segV + 1u) * stride);
        src.Normals.reserve(static_cast<size_t>(segV + 1u) * stride);
        src.UVs.reserve(static_cast<size_t>(segV + 1u) * stride);

        for (uint32_t v = 0u; v <= segV; ++v) {
            const float tv = static_cast<float>(v) / static_cast<float>(segV);
            const float phi = tv * kPi;
            const float sp = std::sin(phi);
            const float cp = std::cos(phi);
            for (uint32_t u = 0u; u <= segU; ++u) {
                const float tu = static_cast<float>(u) / static_cast<float>(segU);
                const float theta = tu * 2.0f * kPi;
                const glm::vec3 n = glm::normalize(glm::vec3(sp * std::cos(theta), cp, sp * std::sin(theta)));
                src.Vertices.push_back(n * radius);
                src.Normals.push_back(n);
                src.UVs.emplace_back(tu, tv);
            }
        }

        for (uint32_t v = 0u; v < segV; ++v) {
            for (uint32_t u = 0u; u < segU; ++u) {
                const uint32_t i00 = v * stride + u;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + stride;
                const uint32_t i11 = i01 + 1u;
                auto pushTriCCWOutward = [&](uint32_t a, uint32_t b, uint32_t c) {
                    const glm::vec3 pa = src.Vertices[a];
                    const glm::vec3 pb = src.Vertices[b];
                    const glm::vec3 pc = src.Vertices[c];
                    const glm::vec3 faceN = glm::cross(pb - pa, pc - pa);
                    const glm::vec3 avgP = (pa + pb + pc) / 3.0f;
                    if (glm::dot(faceN, avgP) < 0.0f) {
                        std::swap(b, c);
                    }
                    src.Indices.push_back(a);
                    src.Indices.push_back(b);
                    src.Indices.push_back(c);
                };
                if (v > 0u) {
                    pushTriCCWOutward(i00, i10, i11);
                }
                if (v + 1u < segV) {
                    pushTriCCWOutward(i00, i11, i01);
                }
            }
        }
        return src;
    }

    struct CookedTestAssets {
        StaticClusterDAGData Dag8k;
        std::vector<RHI::RHIVertex3D> Vertices8k;
        std::vector<uint8_t> Cbv8kExpanded;
        std::vector<uint8_t> Cdag8kLegacy;
        StaticClusterDAGData Dag1M;
        std::vector<uint8_t> Cbv1M;
        StaticClusterDAGData DagSphere;
        std::vector<uint8_t> CbvSphere;
        glm::vec3 BoundsMin8k{ -4.0f, -0.45f, -4.0f };
        glm::vec3 BoundsMax8k{ 4.0f, 0.45f, 4.0f };
        glm::vec3 BoundsMin1M{ -4.0f, -0.45f, -4.0f };
        glm::vec3 BoundsMax1M{ 4.0f, 0.45f, 4.0f };
        glm::vec3 BoundsMinSphere{ -2.5f, -2.5f, -2.5f };
        glm::vec3 BoundsMaxSphere{ 2.5f, 2.5f, 2.5f };
    };

    void ComputeMeshBounds(std::span<const glm::vec3> vertices, glm::vec3& outMin, glm::vec3& outMax) {
        outMin = glm::vec3(0.0f);
        outMax = glm::vec3(0.0f);
        if (vertices.empty()) return;
        outMin = vertices[0];
        outMax = vertices[0];
        for (const glm::vec3& p : vertices) {
            outMin = glm::min(outMin, p);
            outMax = glm::max(outMax, p);
        }
    }

    bool BuildCookedAssets(CookedTestAssets& out) {
        std::string err;

        // 8,192 triangles (64x64 quads)
        {
            const KiteMeshSource src8k = MakeDenseWaveGridMesh(64u);
            out.Vertices8k.resize(src8k.Vertices.size());
            for (size_t vi = 0u; vi < src8k.Vertices.size(); ++vi) {
                out.Vertices8k[vi].Position = src8k.Vertices[vi];
                out.Vertices8k[vi].Normal = (vi < src8k.Normals.size()) ? src8k.Normals[vi] : glm::vec3(0.0f, 1.0f, 0.0f);
                out.Vertices8k[vi].TexCoord = (vi < src8k.UVs.size()) ? src8k.UVs[vi] : glm::vec2(0.0f);
            }
            const uint32_t halfIdx = static_cast<uint32_t>(src8k.Indices.size() / 2u);
            std::vector<StaticMeshMaterialRange> ranges = {
                { 0u, 0u, halfIdx },
                { 1u, halfIdx, static_cast<uint32_t>(src8k.Indices.size()) - halfIdx }
            };
            const auto build = StaticClusterDAGBuilder::Build(src8k, {}, ranges);
            if (!Check(build.Success, "8k ClusterDAG build failed: " + build.ErrorMessage)) {
                return false;
            }
            out.Dag8k = build.Data;
            ComputeMeshBounds(src8k.Vertices, out.BoundsMin8k, out.BoundsMax8k);

            if (!Check(StaticClusterDAGBuilder::PackGPUBVHBlob(out.Dag8k, out.Cbv8kExpanded, &err, true),
                       "PackGPUBVHBlob(8k, includeExpandedIndices=true) failed: " + err) ||
                !Check(StaticClusterDAGBuilder::PackGPUHierarchyBlob(out.Dag8k, out.Cdag8kLegacy, &err),
                       "PackGPUHierarchyBlob(8k) failed: " + err)) {
                return false;
            }
        }

        // 1,051,250 triangles (725x725 quads)
        {
            const KiteMeshSource src1M = MakeDenseWaveGridMesh(725u);
            const uint32_t halfIdx = static_cast<uint32_t>(src1M.Indices.size() / 2u);
            std::vector<StaticMeshMaterialRange> ranges = {
                { 0u, 0u, halfIdx },
                { 1u, halfIdx, static_cast<uint32_t>(src1M.Indices.size()) - halfIdx }
            };
            StaticClusterDAGProfile prof{};
            prof.MaxLevels = 16u;
            const auto build1M = StaticClusterDAGBuilder::Build(src1M, prof, ranges);
            if (!Check(build1M.Success, "1M+ ClusterDAG build failed: " + build1M.ErrorMessage)) {
                return false;
            }
            out.Dag1M = build1M.Data;
            ComputeMeshBounds(src1M.Vertices, out.BoundsMin1M, out.BoundsMax1M);

            if (!Check(StaticClusterDAGBuilder::PackGPUBVHBlob(out.Dag1M, out.Cbv1M, &err, false),
                       "PackGPUBVHBlob(1M+) failed: " + err)) {
                return false;
            }
        }

        // Closed UV sphere (48x24) for normal-cone culling tests
        {
            const KiteMeshSource srcSphere = MakeClosedUVSphereMesh(48u, 24u, 2.5f);
            std::vector<StaticMeshMaterialRange> ranges = {
                { 0u, 0u, static_cast<uint32_t>(srcSphere.Indices.size()) }
            };
            const auto buildSphere = StaticClusterDAGBuilder::Build(srcSphere, {}, ranges);
            if (!Check(buildSphere.Success, "Sphere ClusterDAG build failed: " + buildSphere.ErrorMessage)) {
                return false;
            }
            out.DagSphere = buildSphere.Data;
            ComputeMeshBounds(srcSphere.Vertices, out.BoundsMinSphere, out.BoundsMaxSphere);
            if (!Check(StaticClusterDAGBuilder::PackGPUBVHBlob(out.DagSphere, out.CbvSphere, &err, false),
                       "PackGPUBVHBlob(Sphere) failed: " + err)) {
                return false;
            }
        }

        return true;
    }

    GPUInstanceData MakeInstance(uint64_t hierOffset,
                                 uint32_t hierSize,
                                 const glm::vec3& localMin,
                                 const glm::vec3& localMax,
                                 const glm::vec3& translation,
                                 float maxWPOExtent = 0.0f,
                                 uint32_t instanceID = 1u) {
        GPUInstanceData inst{};
        inst.WorldCol0 = { 1.0f, 0.0f, 0.0f, 0.0f };
        inst.WorldCol1 = { 0.0f, 1.0f, 0.0f, 0.0f };
        inst.WorldCol2 = { 0.0f, 0.0f, 1.0f, 0.0f };
        inst.WorldCol3 = { translation.x, translation.y, translation.z, 1.0f };

        const glm::vec3 center = 0.5f * (localMin + localMax) + translation;
        const float radius = 0.5f * glm::length(localMax - localMin);
        inst.WorldBoundsSphere = glm::vec4(center, radius);
        inst.LocalBoundsMinAndScale = glm::vec4(localMin, 1.0f);
        inst.LocalBoundsMaxAndPad = glm::vec4(localMax, maxWPOExtent);
        inst.ArenaOffsets = { 64ull, 0ull, 0ull, 0ull }; // BaseVertex = 1, LOD slice table invalid
        inst.MaterialAndFlags = { 0u, 1u, kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident | kGPUInstanceFlagHasClusterDAG, 0u };
        inst.IdentityAndGeneration = { instanceID, instanceID, 0u, 1u };
        inst.ClusterAndReserved = {
            0u,
            static_cast<uint32_t>(hierOffset),
            hierSize,
            0u
        };
        return inst;
    }

    bool UploadDepthMapAndBuildMaxHiZ(GPUClusterCuller& culler,
                                         ConservativeHiZPyramid& pyramid,
                                         uint32_t width,
                                         uint32_t height,
                                         const std::vector<float>& depthPixels) {
        using namespace RHI;
        auto& device = RHIDevice::Get();
        if (depthPixels.size() != static_cast<size_t>(width) * height) return false;

        auto texDesc = RHITextureDesc::StorageTexture2D(width, height, RHITextureFormat::R32_FLOAT, "M26C22SyntheticDepth");
        texDesc.Usage = texDesc.Usage | RHITextureUsage::HostTransfer;
        RHITexture depthTex;
        if (!depthTex.Init(texDesc)) return false;

        const uint32_t rowAlign = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (width * static_cast<uint32_t>(sizeof(float)) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t uploadSize = static_cast<uint64_t>(rowPitch) * height;

        RHIBuffer uploadBuf;
        RHIBufferDesc bufDesc{};
        bufDesc.Size = uploadSize;
        bufDesc.MemoryLocation = RHIMemoryLocation::HostUpload;
        bufDesc.Usage = RHIBufferUsage::ShaderResource;
        bufDesc.DebugName = "M26C22SyntheticDepthUpload";
        std::vector<uint8_t> staged(static_cast<size_t>(uploadSize), 0u);
        for (uint32_t y = 0u; y < height; ++y) {
            std::memcpy(staged.data() + static_cast<size_t>(y) * rowPitch,
                        depthPixels.data() + static_cast<size_t>(y) * width,
                        static_cast<size_t>(width) * sizeof(float));
        }
        if (!uploadBuf.Init(bufDesc, staged.data())) return false;

        {
            RHICommandBuffer upCmd;
            if (!upCmd.Init(device.GetGraphicsQueue()) || !upCmd.Begin()) return false;
            nri::TextureRegionDesc region{};
            region.width = static_cast<nri::Dim_t>(width);
            region.height = static_cast<nri::Dim_t>(height);
            region.depth = 1u;
            nri::TextureDataLayoutDesc dl{};
            dl.rowPitch = rowPitch;
            dl.slicePitch = static_cast<uint32_t>(uploadSize);
            upCmd.KeepAlive(depthTex.AcquireLease());
            upCmd.KeepAlive(uploadBuf.AcquireLease());
            upCmd.UploadBufferToTexture(*depthTex.GetNative(), region, *uploadBuf.GetNative(), dl);
            upCmd.TransitionTexture(depthTex.GetNative(), RHIResourceLayout::CopyDest, RHIResourceLayout::ShaderResource);
            if (!upCmd.End() || !upCmd.Submit() || !device.WaitIdle()) return false;
        }

        RenderGraph graph;
        const auto depthRes = graph.Import("M26C22SynDepth", depthTex.GetNative(), true);
        std::vector<RenderGraph::Resource> hizRes;
        auto curPtrs = pyramid.GetCurrentLevelPtrs();
        hizRes.reserve(curPtrs.size());
        for (size_t i = 0u; i < curPtrs.size(); ++i) {
            hizRes.push_back(graph.Import("CurHiZ_" + std::to_string(i), curPtrs[i]->GetNative(), false));
        }
        if (!culler.DeclareCurrentMaxHiZPasses(graph, depthRes, hizRes, "M26C22HiZMax") ||
            !graph.Compile(true, true)) {
            return false;
        }

        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        uint32_t dispCount = 0u;
        const bool recOk = culler.RecordCurrentMaxHiZ(cmd, graph, &depthTex, pyramid, dispCount, "M26C22HiZMax", nullptr);
        graph.EndRecording();
        if (!recOk || !cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            culler.StampCompletion({});
            return false;
        }
        culler.StampCompletion({});
        return true;
    }

    bool RunSelectorDispatch(GPUClusterDAGSelector& selector,
                             const DAGCutConstants& constants,
                             std::span<const DAGInstanceInput> inputs,
                             const RHI::RHIBuffer& arenaBuf,
                             const RHI::RHIBuffer& instBuf,
                             DAGCutTelemetry& outTelemetry,
                             std::vector<GPUSelectedCluster>& outClusters,
                             std::vector<VisDrawRecord>& outVisRecords,
                             std::vector<nri::DrawIndexedDesc>& outArgs,
                             const ConservativeHiZPyramid* hiZPyramid = nullptr,
                             bool runPhase2 = false,
                             DAGQueueRoutingTelemetry* outQueueTelemetry = nullptr,
                             std::vector<uint32_t>* outSWQueue = nullptr,
                             std::vector<uint32_t>* outHWQueue = nullptr,
                             std::vector<uint32_t>* outProgQueue = nullptr,
                             std::vector<GPUBVHDispatchArg>* outDispatchArgs = nullptr) {
        auto& device = RHI::RHIDevice::Get();
        if (!Check(selector.Prepare(constants, inputs, arenaBuf, instBuf, hiZPyramid),
                   "GPUClusterDAGSelector::Prepare failed: " + selector.GetDiagnostic())) {
            return false;
        }

        RHI::RHICommandBuffer cmd;
        if (!Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(),
                   "CommandBuffer Init/Begin failed for GPUClusterDAGSelector")) {
            selector.StampCompletion({});
            return false;
        }
        if (!Check(selector.RecordSelect(cmd),
                   "GPUClusterDAGSelector::RecordSelect failed: " + selector.GetDiagnostic())) {
            cmd.End();
            selector.StampCompletion({});
            return false;
        }
        if (runPhase2 && !Check(selector.RecordSelectPhase2(cmd),
                               "GPUClusterDAGSelector::RecordSelectPhase2 failed: " + selector.GetDiagnostic())) {
            cmd.End();
            selector.StampCompletion({});
            return false;
        }
        if (!Check(cmd.End() && cmd.Submit() && device.WaitIdle(),
                   "GPUClusterDAGSelector command submit/wait failed")) {
            selector.StampCompletion({});
            return false;
        }
        selector.StampCompletion({});

        if (!Check(selector.ReadbackSelection(outTelemetry, outClusters, outVisRecords, outArgs),
                   "GPUClusterDAGSelector::ReadbackSelection failed: " + selector.GetDiagnostic())) {
            return false;
        }
        if (outQueueTelemetry) {
            std::vector<uint32_t> tmpSW, tmpHW, tmpProg;
            if (!Check(selector.ReadbackQueueRouting(
                           *outQueueTelemetry,
                           outSWQueue ? *outSWQueue : tmpSW,
                           outHWQueue ? *outHWQueue : tmpHW,
                           outProgQueue ? *outProgQueue : tmpProg,
                           outDispatchArgs),
                       "GPUClusterDAGSelector::ReadbackQueueRouting failed")) {
                return false;
            }
        }
        return true;
    }

    bool RunBackendTests(RHI::RHIType backend, const CookedTestAssets& assets) {
        using namespace RHI;
        const char* backendName = (backend == RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        std::cout << "[STEP] Running M26-C2.1 GPUClusterDAGSelector BVH tests on " << backendName
                  << " (EnableValidation=true)..." << std::endl;

        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << backendName << " init with validation unavailable; skipping." << std::endl;
            return true;
        }

        struct BackendGuard {
            ~BackendGuard() {
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) {
                    RHIShaderCompiler::Get().Shutdown();
                }
            }
        } bGuard;

#ifdef KITE_SOURCE_DIR
        RHIShaderLibrary::Get().SetShaderRootDirectory(
            (std::filesystem::path(KITE_SOURCE_DIR) / "Engine" / "Resources" / "Shaders").string());
#else
        RHIShaderLibrary::Get().SetShaderRootDirectory("Engine/Resources/Shaders");
#endif

        if (!RHIShaderCompiler::Get().IsInitialized() && !Check(RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed")) {
            return false;
        }

        // Upload cbvh8k, cdag8k, and cbvh1M into UnifiedGeometryArena once per backend.
        UnifiedGeometryArena arena;
        UnifiedGeometryArenaDesc arenaDesc{};
        arenaDesc.InitialCapacityBytes = 32ull * 1024ull * 1024ull;
        arenaDesc.MaxCapacityBytes = 64ull * 1024ull * 1024ull;
        arenaDesc.DebugName = "M26C21TestArena";
        if (!Check(arena.Init(arenaDesc) && arena.GetBuffer() != nullptr, "UnifiedGeometryArena::Init failed")) {
            return false;
        }

        uint64_t offCbvh8k = 0ull;
        uint64_t offCdag8k = 0ull;
        uint64_t offCbvh1M = 0ull;
        uint64_t offCbvhSphere = 0ull;
        if (!Check(arena.SuballocateAndUploadRaw(assets.Cbv8kExpanded.data(), assets.Cbv8kExpanded.size(), offCbvh8k),
                   "Arena upload cbvh8k failed") ||
            !Check(arena.SuballocateAndUploadRaw(assets.Cdag8kLegacy.data(), assets.Cdag8kLegacy.size(), offCdag8k),
                   "Arena upload cdag8k failed") ||
            !Check(arena.SuballocateAndUploadRaw(assets.Cbv1M.data(), assets.Cbv1M.size(), offCbvh1M),
                   "Arena upload cbvh1M failed") ||
            !Check(arena.SuballocateAndUploadRaw(assets.CbvSphere.data(), assets.CbvSphere.size(), offCbvhSphere),
                   "Arena upload cbvhSphere failed")) {
            return false;
        }

        // Keep an exact contiguous snapshot of arena bytes matching the uploaded region for CPU legacy CDAG parity check.
        const uint64_t usedArenaBytes = std::max({
            offCbvh8k + assets.Cbv8kExpanded.size(),
            offCdag8k + assets.Cdag8kLegacy.size(),
            offCbvh1M + assets.Cbv1M.size(),
            offCbvhSphere + assets.CbvSphere.size()
        });
        std::vector<uint8_t> arenaSnapshot(static_cast<size_t>(usedArenaBytes), 0u);
        std::memcpy(arenaSnapshot.data() + offCbvh8k, assets.Cbv8kExpanded.data(), assets.Cbv8kExpanded.size());
        std::memcpy(arenaSnapshot.data() + offCdag8k, assets.Cdag8kLegacy.data(), assets.Cdag8kLegacy.size());
        std::memcpy(arenaSnapshot.data() + offCbvh1M, assets.Cbv1M.data(), assets.Cbv1M.size());

        bool ok = true;

        // ---------------------------------------------------------------------
        // Sub-tests 1..4 on primary selector (supports > 4096 clusters for 1M+ mesh)
        // ---------------------------------------------------------------------
        {
            GPUClusterDAGSelector selector;
            GPUClusterDAGSelectorDesc selDesc{};
            selDesc.MaxInstances = 16u;
            selDesc.MaxOutputClusters = 32768u;
            selDesc.MaxQueueNodes = 131072u;
            selDesc.RequestedCountMode = RHIIndirectCountMode::Auto;
            selDesc.FrameSlotCount = 2u;
            selDesc.DebugName = "M26C21PrimarySelector";
            if (!Check(selector.Init(selDesc),
                       "GPUClusterDAGSelector::Init (primary) failed: " + selector.GetDiagnostic())) {
                return false;
            }

            RHIBuffer instBuf;
            if (!Check(instBuf.Init(RHIBufferDesc::Structured(
                           16u, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "M26C21InstBuf")),
                       "Instance buffer init failed")) {
                return false;
            }

            // 1. Exact BVH GPU-vs-CPU parity (d = 1.5, 15.0, 180.0) with expanded indices validation
            {
                const GPUInstanceData inst = MakeInstance(
                    offCbvh8k,
                    static_cast<uint32_t>(assets.Cbv8kExpanded.size()),
                    assets.BoundsMin8k,
                    assets.BoundsMax8k,
                    glm::vec3(0.0f));
                ok &= Check(instBuf.UpdateData(&inst, sizeof(inst)), "Instance upload (test 1) failed");

                GPUClusterBVHHeader bh8k{};
                std::memcpy(&bh8k, assets.Cbv8kExpanded.data(), sizeof(bh8k));
                ok &= Check(bh8k.IndicesByteOffset > 0u, "cbvh8k must carry expanded indices (IndicesByteOffset > 0)");

                const float testDists[3] = { 1.5f, 15.0f, 180.0f };
                for (float d : testDists) {
                    DAGCutConstants c{};
                    c.CameraPosAndNear = { 0.0f, d, 0.0f, 0.05f };
                    c.ProjectionParams = { 720.0f, 1.0f, 720.0f, 1.0f };
                    c.Budgets = { 1u, selDesc.MaxOutputClusters, 512u, selDesc.MaxOutputClusters };
                    c.FlagsAndArena = { 0u, static_cast<uint32_t>(arena.GetBuffer()->GetSize()), 1u, 0u };

                    std::vector<uint32_t> cpuCut;
                    ok &= Check(EvaluateClusterBVHCutCPU(assets.Cbv8kExpanded, inst, c, cpuCut),
                                "EvaluateClusterBVHCutCPU(8k) failed");
                    std::sort(cpuCut.begin(), cpuCut.end());

                    DAGInstanceInput inp{};
                    inp.InstanceIndex = 0u;
                    inp.MaterialIndex = 7u;
                    inp.MaterialFlags = kVisMaterialFlagBuiltInOpaque;
                    inp.PartitionBase = 100u;

                    DAGCutTelemetry tel{};
                    std::vector<GPUSelectedCluster> gpuClusters;
                    std::vector<VisDrawRecord> gpuVis;
                    std::vector<nri::DrawIndexedDesc> gpuArgs;
                    ok &= Check(RunSelectorDispatch(selector, c, { &inp, 1 }, *arena.GetBuffer(), instBuf,
                                                    tel, gpuClusters, gpuVis, gpuArgs),
                                "Selector dispatch failed (test 1)");

                    std::vector<uint32_t> gpuCut;
                    gpuCut.reserve(gpuClusters.size());
                    bool fieldsValid = (gpuClusters.size() == gpuVis.size() &&
                                        gpuArgs.size() == std::min(static_cast<uint32_t>(gpuClusters.size()),
                                                                   selector.GetIndirectBatch().GetMaxDrawCount()));
                    for (size_t i = 0; i < gpuClusters.size(); ++i) {
                        gpuCut.push_back(gpuClusters[i].ClusterIndex);
                        if (gpuClusters[i].ClusterIndex >= assets.Dag8k.Nodes.size()) {
                            fieldsValid = false;
                            continue;
                        }
                        const auto& dagNode = assets.Dag8k.Nodes[gpuClusters[i].ClusterIndex];
                        const uint32_t expectedFirstIndex =
                            ((static_cast<uint32_t>(offCbvh8k) + bh8k.IndicesByteOffset) >> 2u) + dagNode.TriangleOffset;
                        const uint32_t expectedIndexCount = dagNode.TriangleCount * 3u;
                        if (gpuClusters[i].FirstIndex != expectedFirstIndex ||
                            gpuClusters[i].IndexCount != expectedIndexCount ||
                            gpuClusters[i].BaseVertex != 1 ||
                            gpuClusters[i].MaterialIndex != 7u ||
                            gpuVis[i].ClusterIndex != gpuClusters[i].ClusterIndex ||
                            gpuVis[i].BaseIndex != expectedFirstIndex ||
                            gpuVis[i].PartitionID != inp.PartitionBase + static_cast<uint32_t>(i)) {
                            fieldsValid = false;
                        }
                        if (i < gpuArgs.size()) {
                            if (gpuArgs[i].indexNum != expectedIndexCount ||
                                gpuArgs[i].instanceNum != 1u ||
                                gpuArgs[i].baseIndex != expectedFirstIndex ||
                                gpuArgs[i].baseVertex != 1 ||
                                gpuArgs[i].baseInstance != static_cast<uint32_t>(i)) {
                                fieldsValid = false;
                            }
                        }
                    }
                    std::sort(gpuCut.begin(), gpuCut.end());

                    ok &= Check(tel.DAGInstancesSelected == 1u &&
                                tel.DiscreteLODFallbackCount == 0u &&
                                tel.EmittedDrawCount == cpuCut.size() &&
                                gpuCut == cpuCut &&
                                fieldsValid,
                                std::string(backendName) + " BVH GPU-vs-CPU parity mismatch at d=" + std::to_string(d) +
                                " (gpu=" + std::to_string(gpuCut.size()) + ", cpu=" + std::to_string(cpuCut.size()) + ")");
                }
            }

            // 2. MaxWPOExtent-inflated frustum culling
            {
                const glm::mat4 view = glm::lookAtRH(
                    glm::vec3(0.0f, 0.0f, 20.0f),
                    glm::vec3(0.0f, 0.0f, 0.0f),
                    glm::vec3(0.0f, 1.0f, 0.0f));
                const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 200.0f, 0.1f);
                const glm::mat4 viewProj = proj * view;

                DAGCutConstants c{};
                c.CameraPosAndNear = { 0.0f, 0.0f, 20.0f, 0.1f };
                c.ProjectionParams = { ComputeDAGProjectionScalePixels(proj, 720u), 1.0f, 720.0f, 1.0f };
                c.Budgets = { 1u, selDesc.MaxOutputClusters, 512u, selDesc.MaxOutputClusters };
                c.FlagsAndArena = { kDAGCutFlagEnableFrustum, static_cast<uint32_t>(arena.GetBuffer()->GetSize()), 1u, 0u };
                PackMatrixColumns(viewProj, c.ViewProjCol0, c.ViewProjCol1, c.ViewProjCol2, c.ViewProjCol3);

                // Instance placed just outside the right frustum plane at z in [-4, +4] (max frustum X ~ 24.63).
                const glm::vec3 outsidePos(30.0f, 0.0f, 0.0f);
                const GPUInstanceData instNoWPO = MakeInstance(
                    offCbvh8k, static_cast<uint32_t>(assets.Cbv8kExpanded.size()),
                    assets.BoundsMin8k, assets.BoundsMax8k, outsidePos, 0.0f);
                const GPUInstanceData instWithWPO = MakeInstance(
                    offCbvh8k, static_cast<uint32_t>(assets.Cbv8kExpanded.size()),
                    assets.BoundsMin8k, assets.BoundsMax8k, outsidePos, 6.0f);

                std::vector<uint32_t> cpuNoWPO, cpuWithWPO;
                ok &= Check(EvaluateClusterBVHCutCPU(assets.Cbv8kExpanded, instNoWPO, c, cpuNoWPO) &&
                            cpuNoWPO.empty(),
                            "CPU oracle must frustum-cull instance outside frustum when MaxWPOExtent=0");
                ok &= Check(EvaluateClusterBVHCutCPU(assets.Cbv8kExpanded, instWithWPO, c, cpuWithWPO) &&
                            !cpuWithWPO.empty(),
                            "CPU oracle must retain instance when MaxWPOExtent=6.0 inflates bounds into frustum");
                std::sort(cpuWithWPO.begin(), cpuWithWPO.end());

                DAGInstanceInput inp{};
                inp.InstanceIndex = 0u;
                DAGCutTelemetry tel{};
                std::vector<GPUSelectedCluster> gpuClusters;
                std::vector<VisDrawRecord> gpuVis;
                std::vector<nri::DrawIndexedDesc> gpuArgs;

                ok &= Check(instBuf.UpdateData(&instNoWPO, sizeof(instNoWPO)), "Instance upload (WPO=0) failed");
                ok &= Check(RunSelectorDispatch(selector, c, { &inp, 1 }, *arena.GetBuffer(), instBuf,
                                                tel, gpuClusters, gpuVis, gpuArgs),
                            "Selector dispatch (WPO=0) failed");
                ok &= Check(tel.EmittedDrawCount == 0u && gpuClusters.empty(),
                            std::string(backendName) + " frustum culling with MaxWPOExtent=0 must emit 0 clusters");

                ok &= Check(instBuf.UpdateData(&instWithWPO, sizeof(instWithWPO)), "Instance upload (WPO=6) failed");
                ok &= Check(RunSelectorDispatch(selector, c, { &inp, 1 }, *arena.GetBuffer(), instBuf,
                                                tel, gpuClusters, gpuVis, gpuArgs),
                            "Selector dispatch (WPO=6) failed");
                std::vector<uint32_t> gpuCutWPO;
                for (const auto& sc : gpuClusters) {
                    gpuCutWPO.push_back(sc.ClusterIndex);
                }
                std::sort(gpuCutWPO.begin(), gpuCutWPO.end());
                ok &= Check(!gpuCutWPO.empty() && gpuCutWPO == cpuWithWPO,
                            std::string(backendName) + " MaxWPOExtent frustum-inflated GPU cut must match CPU oracle exactly");
            }

            // 3. Legacy 'CDAG' compatibility via GPUClusterDAGSelector
            {
                const GPUInstanceData instCDAG = MakeInstance(
                    offCdag8k,
                    static_cast<uint32_t>(assets.Cdag8kLegacy.size()),
                    assets.BoundsMin8k,
                    assets.BoundsMax8k,
                    glm::vec3(0.0f));
                ok &= Check(instBuf.UpdateData(&instCDAG, sizeof(instCDAG)), "Instance upload (CDAG) failed");

                DAGCutConstants c{};
                c.CameraPosAndNear = { 0.0f, 15.0f, 0.0f, 0.05f };
                c.ProjectionParams = { 720.0f, 1.0f, 720.0f, 1.0f };
                c.Budgets = { 1u, selDesc.MaxOutputClusters, 512u, selDesc.MaxOutputClusters };
                c.FlagsAndArena = { 0u, static_cast<uint32_t>(arena.GetBuffer()->GetSize()), 1u, 0u };

                DAGInstanceInput inp{};
                inp.InstanceIndex = 0u;
                inp.MaterialIndex = 3u;
                inp.PartitionBase = 1u;

                const DAGCutCPUEvalResult cpuLegacy = EvaluateClusterDAGCutCPU(
                    arenaSnapshot, { &instCDAG, 1 }, { &inp, 1 }, c);
                std::vector<uint32_t> cpuCut;
                for (const auto& sc : cpuLegacy.SelectedClusters) {
                    cpuCut.push_back(sc.ClusterIndex);
                }
                std::sort(cpuCut.begin(), cpuCut.end());

                DAGCutTelemetry tel{};
                std::vector<GPUSelectedCluster> gpuClusters;
                std::vector<VisDrawRecord> gpuVis;
                std::vector<nri::DrawIndexedDesc> gpuArgs;
                ok &= Check(RunSelectorDispatch(selector, c, { &inp, 1 }, *arena.GetBuffer(), instBuf,
                                                tel, gpuClusters, gpuVis, gpuArgs),
                            "Selector dispatch (legacy CDAG) failed");

                std::vector<uint32_t> gpuCut;
                for (const auto& sc : gpuClusters) {
                    gpuCut.push_back(sc.ClusterIndex);
                }
                std::sort(gpuCut.begin(), gpuCut.end());
                ok &= Check(!cpuCut.empty() && gpuCut == cpuCut && tel.DAGInstancesSelected == 1u,
                            std::string(backendName) + " legacy CDAG selection via GPUClusterDAGSelector must match CPU oracle");
            }

            // 4. 1,051,250-tri single mesh ('CBVH', > 4,096 clusters) far + near GPU-vs-CPU parity + RenderGraph check
            {
                const GPUInstanceData inst1M = MakeInstance(
                    offCbvh1M,
                    static_cast<uint32_t>(assets.Cbv1M.size()),
                    assets.BoundsMin1M,
                    assets.BoundsMax1M,
                    glm::vec3(0.0f));
                ok &= Check(instBuf.UpdateData(&inst1M, sizeof(inst1M)), "Instance upload (1M+) failed");

                DAGInstanceInput inp{};
                inp.InstanceIndex = 0u;

                auto check1MCut = [&](const glm::vec4& camNear, const glm::vec4& projParams, const char* label, bool expectNear) {
                    DAGCutConstants c{};
                    c.CameraPosAndNear = camNear;
                    c.ProjectionParams = projParams;
                    c.Budgets = { 1u, selDesc.MaxOutputClusters, 512u, selDesc.MaxOutputClusters };
                    c.FlagsAndArena = { 0u, static_cast<uint32_t>(arena.GetBuffer()->GetSize()), 1u, 0u };

                    std::vector<uint32_t> cpuCut;
                    ok &= Check(EvaluateClusterBVHCutCPU(assets.Cbv1M, inst1M, c, cpuCut),
                                std::string("CPU 1M+ cut failed: ") + label);
                    std::sort(cpuCut.begin(), cpuCut.end());

                    DAGCutTelemetry tel{};
                    std::vector<GPUSelectedCluster> gpuClusters;
                    std::vector<VisDrawRecord> gpuVis;
                    std::vector<nri::DrawIndexedDesc> gpuArgs;
                    ok &= Check(RunSelectorDispatch(selector, c, { &inp, 1 }, *arena.GetBuffer(), instBuf,
                                                    tel, gpuClusters, gpuVis, gpuArgs),
                                std::string("GPU 1M+ dispatch failed: ") + label);

                    std::vector<uint32_t> gpuCut;
                    gpuCut.reserve(gpuClusters.size());
                    for (const auto& sc : gpuClusters) {
                        gpuCut.push_back(sc.ClusterIndex);
                    }
                    std::sort(gpuCut.begin(), gpuCut.end());

                    ok &= Check(gpuCut == cpuCut,
                                std::string(backendName) + " 1M+ (" + label + ") GPU-vs-CPU cut mismatch (gpu=" +
                                std::to_string(gpuCut.size()) + ", cpu=" + std::to_string(cpuCut.size()) + ")");
                    if (expectNear) {
                        ok &= Check(gpuCut.size() > kClusterDAGMaxGPUNodesPerMesh,
                                    std::string(backendName) + " 1M+ near cut must exceed 4096 clusters (got " +
                                    std::to_string(gpuCut.size()) + ")");
                    } else {
                        ok &= Check(!gpuCut.empty() && gpuCut.size() < 256u,
                                    std::string(backendName) + " 1M+ far cut must select < 256 coarse clusters");
                    }
                };

                check1MCut({ 0.0f, 500.0f, 0.0f, 0.1f }, { 720.0f, 2.0f, 720.0f, 1.0f }, "far", false);
                check1MCut({ 0.0f, 0.5f, 0.0f, 0.05f }, { 1200.0f, 0.02f, 1080.0f, 1.0f }, "near", true);

                // RenderGraph DeclareSelectPass compile + live execution validation (strictPhysical + validateBindings)
                DAGCutConstants rgConst{};
                rgConst.CameraPosAndNear = { 0.0f, 500.0f, 0.0f, 0.1f };
                rgConst.ProjectionParams = { 720.0f, 2.0f, 720.0f, 1.0f };
                rgConst.Budgets = { 1u, selDesc.MaxOutputClusters, 512u, selDesc.MaxOutputClusters };
                rgConst.FlagsAndArena = { 0u, static_cast<uint32_t>(arena.GetBuffer()->GetSize()), 1u, 0u };

                std::vector<uint32_t> expectedRgCut;
                ok &= Check(EvaluateClusterBVHCutCPU(assets.Cbv1M, inst1M, rgConst, expectedRgCut),
                            "CPU 1M+ cut failed (RenderGraph check)");
                std::sort(expectedRgCut.begin(), expectedRgCut.end());

                ok &= Check(selector.Prepare(rgConst, { &inp, 1 }, *arena.GetBuffer(), instBuf),
                            "Selector Prepare for RenderGraph check failed");
                RenderGraph graph;
                ok &= Check(selector.DeclareSelectPass(graph, "M26C21BVHSelect", *arena.GetBuffer(), instBuf),
                            "DeclareSelectPass failed: " + selector.GetDiagnostic());
                ok &= Check(graph.Compile(true, true),
                            std::string("RenderGraph::Compile(true, true) failed: ") + graph.GetError());

                RHICommandBuffer rgCmd;
                ok &= Check(rgCmd.Init(device.GetGraphicsQueue()) && rgCmd.Begin(),
                            "CommandBuffer Init/Begin failed for RenderGraph check");
                ok &= Check(graph.BeginPass("M26C21BVHSelect", rgCmd),
                            std::string("RenderGraph::BeginPass failed: ") + graph.GetError());
                ok &= Check(selector.RecordSelect(rgCmd),
                            "GPUClusterDAGSelector::RecordSelect under RenderGraph failed: " + selector.GetDiagnostic());
                graph.EndRecording();
                ok &= Check(rgCmd.End() && rgCmd.Submit() && device.WaitIdle(),
                            "RenderGraph command submit/wait failed");
                selector.StampCompletion({});

                DAGCutTelemetry rgTel{};
                std::vector<GPUSelectedCluster> rgClusters;
                std::vector<VisDrawRecord> rgVis;
                std::vector<nri::DrawIndexedDesc> rgArgs;
                ok &= Check(selector.ReadbackSelection(rgTel, rgClusters, rgVis, rgArgs),
                            "RenderGraph ReadbackSelection failed");
                std::vector<uint32_t> gotRgCut;
                for (const auto& sc : rgClusters) {
                    gotRgCut.push_back(sc.ClusterIndex);
                }
                std::sort(gotRgCut.begin(), gotRgCut.end());
                ok &= Check(!gotRgCut.empty() && gotRgCut == expectedRgCut && rgTel.EmittedDrawCount == expectedRgCut.size(),
                            std::string(backendName) + " RenderGraph-backed BVHSelect live execution must match CPU oracle");
            }

            selector.Shutdown();
        }

        // ---------------------------------------------------------------------
        // Sub-test 5: High-instance scale (16,384 & 65,536 instances, up to 524,288 budget)
        // ---------------------------------------------------------------------
        {
            GPUClusterDAGSelector scaleSelector;
            GPUClusterDAGSelectorDesc scaleDesc{};
            scaleDesc.MaxInstances = 65536u;
            scaleDesc.MaxOutputClusters = kVisBufferMaxDrawRecords; // 524,288
            scaleDesc.MaxQueueNodes = kClusterDAGMaxQueueNodes;     // 1,048,576
            scaleDesc.RequestedCountMode = RHIIndirectCountMode::Auto;
            scaleDesc.FrameSlotCount = 1u;
            scaleDesc.DebugName = "M26C21ScaleSelector";
            if (!Check(scaleSelector.Init(scaleDesc),
                       "GPUClusterDAGSelector::Init (65k/524k scale) failed: " + scaleSelector.GetDiagnostic())) {
                return false;
            }

            const GPUInstanceData protoVis = MakeInstance(
                offCbvh8k, static_cast<uint32_t>(assets.Cbv8kExpanded.size()),
                assets.BoundsMin8k, assets.BoundsMax8k, glm::vec3(0.0f, 0.0f, 0.0f));
            const GPUInstanceData protoBehind = MakeInstance(
                offCbvh8k, static_cast<uint32_t>(assets.Cbv8kExpanded.size()),
                assets.BoundsMin8k, assets.BoundsMax8k, glm::vec3(0.0f, 0.0f, 200.0f));

            const glm::mat4 view = glm::lookAtRH(
                glm::vec3(0.0f, 0.0f, 80.0f),
                glm::vec3(0.0f, 0.0f, 0.0f),
                glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 500.0f, 0.1f);
            const glm::mat4 viewProj = proj * view;

            // Choose an error threshold on CPU so a single visible cbvh8k instance selects k in [7, 15] clusters:
            //   16,384 * k >= 114,688 (> 100k) and 32,768 * k <= 491,520 (<= 524,288).
            DAGCutConstants scaleConst{};
            scaleConst.CameraPosAndNear = { 0.0f, 0.0f, 80.0f, 0.1f };
            scaleConst.Budgets = { 1u, scaleDesc.MaxOutputClusters, 512u, scaleDesc.MaxOutputClusters };
            scaleConst.FlagsAndArena = { kDAGCutFlagEnableFrustum, static_cast<uint32_t>(arena.GetBuffer()->GetSize()), 1u, 0u };
            PackMatrixColumns(viewProj, scaleConst.ViewProjCol0, scaleConst.ViewProjCol1, scaleConst.ViewProjCol2, scaleConst.ViewProjCol3);

            uint32_t perInstClusters = 0u;
            const float projPx = ComputeDAGProjectionScalePixels(proj, 720u);
            for (float err = 4.0f; err >= 0.05f; err *= 0.85f) {
                scaleConst.ProjectionParams = { projPx, err, 720.0f, 1.0f };
                std::vector<uint32_t> probeCut;
                if (EvaluateClusterBVHCutCPU(assets.Cbv8kExpanded, protoVis, scaleConst, probeCut) &&
                    probeCut.size() >= 7u && probeCut.size() <= 15u) {
                    perInstClusters = static_cast<uint32_t>(probeCut.size());
                    break;
                }
            }
            if (perInstClusters == 0u) {
                // Fine linear sweep fallback to guarantee k in [7, 15]
                for (uint32_t step = 1u; step <= 200u; ++step) {
                    const float err = 0.02f * static_cast<float>(step);
                    scaleConst.ProjectionParams = { projPx, err, 720.0f, 1.0f };
                    std::vector<uint32_t> probeCut;
                    if (EvaluateClusterBVHCutCPU(assets.Cbv8kExpanded, protoVis, scaleConst, probeCut) &&
                        probeCut.size() >= 7u && probeCut.size() <= 15u) {
                        perInstClusters = static_cast<uint32_t>(probeCut.size());
                        break;
                    }
                }
            }
            ok &= Check(perInstClusters >= 7u && perInstClusters <= 15u,
                        "Scale test failed to find error threshold yielding k in [7, 15] clusters per cbvh8k instance");

            constexpr uint32_t kMaxScaleInst = 65536u;
            std::vector<GPUInstanceData> scaleInsts(kMaxScaleInst, protoBehind);
            std::vector<DAGInstanceInput> scaleInputs(kMaxScaleInst);
            for (uint32_t i = 0u; i < kMaxScaleInst; ++i) {
                scaleInsts[i] = (i < 32768u) ? protoVis : protoBehind;
                scaleInsts[i].IdentityAndGeneration.x = i + 1u;
                scaleInsts[i].IdentityAndGeneration.y = i + 1u;
                scaleInputs[i].InstanceIndex = i;
                scaleInputs[i].MaterialIndex = 0u;
                scaleInputs[i].MaterialFlags = kVisMaterialFlagBuiltInOpaque;
                scaleInputs[i].PartitionBase = 1u;
            }

            RHIBuffer scaleInstBuf;
            if (!Check(scaleInstBuf.Init(RHIBufferDesc::Structured(
                           kMaxScaleInst, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "M26C21ScaleInstBuf")) &&
                       scaleInstBuf.UpdateData(scaleInsts.data(), scaleInsts.size() * sizeof(GPUInstanceData)),
                       "Scale instance buffer init/upload failed")) {
                return false;
            }

            // 5a: 16,384 visible instances -> > 100,000 emitted clusters, 0 clamp/exhaustion
            {
                const uint32_t kInst16k = 16384u;
                scaleConst.Budgets.x = kInst16k;
                DAGCutTelemetry tel{};
                std::vector<GPUSelectedCluster> gpuClusters;
                std::vector<VisDrawRecord> gpuVis;
                std::vector<nri::DrawIndexedDesc> gpuArgs;
                const auto t0 = std::chrono::steady_clock::now();
                ok &= Check(RunSelectorDispatch(scaleSelector, scaleConst, std::span<const DAGInstanceInput>(scaleInputs.data(), kInst16k),
                                                *arena.GetBuffer(), scaleInstBuf, tel, gpuClusters, gpuVis, gpuArgs),
                            "16,384-instance selector dispatch failed");
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

                const uint32_t expectedEmitted = kInst16k * perInstClusters;
                std::cout << "[INFO] " << backendName << " 16k scale: perInst=" << perInstClusters
                          << ", emitted=" << tel.EmittedDrawCount << ", dispatch+readback=" << ms << "ms\n";
                ok &= Check(expectedEmitted > 100000u &&
                            tel.EvaluatedInstances == kInst16k &&
                            tel.DAGInstancesSelected == kInst16k &&
                            tel.EmittedDrawCount == expectedEmitted &&
                            tel.OutputBudgetClampedCount == 0u &&
                            tel.GlobalBudgetExhaustedCount == 0u &&
                            gpuClusters.size() == expectedEmitted &&
                            gpuVis.size() == expectedEmitted,
                            std::string(backendName) + " 16,384-instance scale emission mismatch");
            }

            // 5b: 65,536 instances (32,768 visible + 32,768 frustum-culled behind camera) -> <= 524,288
            {
                scaleConst.Budgets.x = kMaxScaleInst;
                DAGCutTelemetry tel{};
                std::vector<GPUSelectedCluster> gpuClusters;
                std::vector<VisDrawRecord> gpuVis;
                std::vector<nri::DrawIndexedDesc> gpuArgs;
                const auto t0 = std::chrono::steady_clock::now();
                ok &= Check(RunSelectorDispatch(scaleSelector, scaleConst, scaleInputs,
                                                *arena.GetBuffer(), scaleInstBuf, tel, gpuClusters, gpuVis, gpuArgs),
                            "65,536-instance selector dispatch failed");
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

                const uint32_t expectedEmitted = 32768u * perInstClusters;
                const uint32_t expectedArgs = std::min(expectedEmitted, scaleSelector.GetIndirectBatch().GetMaxDrawCount());
                std::cout << "[INFO] " << backendName << " 65k scale: evaluated=" << tel.EvaluatedInstances
                          << ", selectedInst=" << tel.DAGInstancesSelected << ", emitted=" << tel.EmittedDrawCount
                          << ", args=" << gpuArgs.size() << ", dispatch+readback=" << ms << "ms\n";
                ok &= Check(expectedEmitted <= kVisBufferMaxDrawRecords &&
                            tel.EvaluatedInstances == kMaxScaleInst &&
                            tel.DAGInstancesSelected == 32768u &&
                            tel.EmittedDrawCount == expectedEmitted &&
                            tel.OutputBudgetClampedCount == 0u &&
                            tel.GlobalBudgetExhaustedCount == 0u &&
                            gpuClusters.size() == expectedEmitted &&
                            gpuVis.size() == expectedEmitted &&
                            gpuArgs.size() == expectedArgs,
                            std::string(backendName) + " 65,536-instance scale emission/frustum mismatch");
            }

            scaleSelector.Shutdown();
        }

        // ---------------------------------------------------------------------
        // Sub-tests 6..8 (M26-C2.2): Subtree Two-Phase Hi-Z, Normal-Cone, Queue Routing
        // ---------------------------------------------------------------------
        {
            GPUClusterDAGSelector c22Selector;
            GPUClusterDAGSelectorDesc c22Desc{};
            c22Desc.MaxInstances = 16u;
            c22Desc.MaxOutputClusters = 32768u;
            c22Desc.MaxQueueNodes = 131072u;
            c22Desc.RequestedCountMode = RHIIndirectCountMode::Auto;
            c22Desc.FrameSlotCount = 2u;
            c22Desc.DebugName = "M26C22Selector";
            if (!Check(c22Selector.Init(c22Desc),
                       "GPUClusterDAGSelector::Init (M26-C2.2) failed: " + c22Selector.GetDiagnostic())) {
                return false;
            }

            GPUClusterCuller hizCuller;
            GPUClusterCullerDesc hcDesc{};
            hcDesc.MaxCandidates = 16u;
            hcDesc.MaxDrawCount = 16u;
            hcDesc.FrameSlotCount = 2u;
            hcDesc.DebugName = "M26C22HiZBuilder";
            if (!Check(hizCuller.Init(hcDesc), "GPUClusterCuller::Init (for Hi-Z builder) failed")) {
                return false;
            }

            RHIBuffer instBuf;
            if (!Check(instBuf.Init(RHIBufferDesc::Structured(
                           16u, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "M26C22InstBuf")),
                       "M26C22 instance buffer init failed")) {
                return false;
            }

            // Sub-test 6: Subtree Two-Phase Conservative max() Hi-Z on 1,051,250-tri mesh
            {
                constexpr uint32_t kW = 256u;
                constexpr uint32_t kH = 256u;
                ConservativeHiZPyramid pyramid;
                ok &= Check(pyramid.EnsureResolution(kW, kH, 100ull, 1ull), "ConservativeHiZPyramid::EnsureResolution failed");

                const glm::vec3 camPos(0.0f, 10.0f, 0.0f);
                const glm::mat4 view = glm::lookAtRH(camPos, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
                const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 1.0f, 200.0f, 0.1f);
                const glm::mat4 vp = proj * view;

                const GPUInstanceData inst1M = MakeInstance(
                    offCbvh1M, static_cast<uint32_t>(assets.Cbv1M.size()),
                    assets.BoundsMin1M, assets.BoundsMax1M, glm::vec3(0.0f));
                ok &= Check(instBuf.UpdateData(&inst1M, sizeof(inst1M)), "Sub-test 6 instance upload failed");

                DAGCutConstants cut{};
                cut.CameraPosAndNear = { camPos.x, camPos.y, camPos.z, 0.1f };
                cut.ProjectionParams = { ComputeDAGProjectionScalePixels(proj, kH), 0.12f, static_cast<float>(kH), 1.0f };
                cut.Budgets = { 1u, c22Desc.MaxOutputClusters, 512u, c22Desc.MaxOutputClusters };
                cut.FlagsAndArena = { kDAGCutFlagEnableFrustum | kDAGCutFlagEnableHiZ, static_cast<uint32_t>(arena.GetBuffer()->GetSize()), 1u, 0u };
                PackMatrixColumns(vp, cut.ViewProjCol0, cut.ViewProjCol1, cut.ViewProjCol2, cut.ViewProjCol3);
                PackMatrixColumns(vp, cut.PrevViewProjCol0, cut.PrevViewProjCol1, cut.PrevViewProjCol2, cut.PrevViewProjCol3);
                PackMatrixColumns(view, cut.ViewCol0, cut.ViewCol1, cut.ViewCol2, cut.ViewCol3);
                cut.HiZParams = { static_cast<float>(kW), static_cast<float>(kH), static_cast<float>(pyramid.GetLevelCount()), 1.0f };
                cut.CullThresholds = { 1e-4f, 1e-4f, 4.0f, static_cast<float>(kW) };

                DAGInstanceInput inp{};
                inp.InstanceIndex = 0u;

                std::vector<uint32_t> cpuUnoccluded;
                ok &= Check(EvaluateClusterBVHCutCPU(assets.Cbv1M, inst1M, cut, cpuUnoccluded) && !cpuUnoccluded.empty(),
                            "Sub-test 6 CPU unoccluded cut failed");
                std::sort(cpuUnoccluded.begin(), cpuUnoccluded.end());

                const std::vector<float> clearDepth(static_cast<size_t>(kW) * kH, 0.0f);
                const std::vector<float> fullOcclDepth(static_cast<size_t>(kW) * kH, 0.95f);
                std::vector<float> halfOcclDepth(static_cast<size_t>(kW) * kH, 0.0f);
                for (uint32_t y = 0u; y < kH; ++y) {
                    for (uint32_t x = 0u; x < kW / 2u; ++x) {
                        halfOcclDepth[static_cast<size_t>(y) * kW + x] = 0.95f;
                    }
                }

                // 6a: Unoccluded baseline
                ok &= Check(UploadDepthMapAndBuildMaxHiZ(hizCuller, pyramid, kW, kH, clearDepth), "6a hist build failed");
                pyramid.PromoteCurrentToHistory(vp, 100ull, 1ull);
                ok &= Check(UploadDepthMapAndBuildMaxHiZ(hizCuller, pyramid, kW, kH, clearDepth), "6a cur build failed");

                DAGCutTelemetry baseTel{};
                DAGQueueRoutingTelemetry baseQTel{};
                std::vector<GPUSelectedCluster> baseClusters;
                std::vector<VisDrawRecord> baseVis;
                std::vector<nri::DrawIndexedDesc> baseArgs;
                ok &= Check(RunSelectorDispatch(c22Selector, cut, { &inp, 1 }, *arena.GetBuffer(), instBuf,
                                                baseTel, baseClusters, baseVis, baseArgs, &pyramid, true, &baseQTel),
                            "6a unoccluded baseline dispatch failed");
                const uint32_t unocclExpanded = baseQTel.BVHNodesExpanded;
                const uint32_t unocclEmitted = baseTel.EmittedDrawCount;
                ok &= Check(unocclExpanded > 0u && unocclEmitted == cpuUnoccluded.size() && baseTel.SubtreesHiZDeferred == 0u,
                            std::string(backendName) + " 6a unoccluded baseline mismatch");

                // 6b: Full occluder (z = 0.05 in History + Current -> 0 BVH nodes expanded)
                ok &= Check(UploadDepthMapAndBuildMaxHiZ(hizCuller, pyramid, kW, kH, fullOcclDepth), "6b hist build failed");
                pyramid.PromoteCurrentToHistory(vp, 100ull, 1ull);
                ok &= Check(UploadDepthMapAndBuildMaxHiZ(hizCuller, pyramid, kW, kH, fullOcclDepth), "6b cur build failed");

                DAGCutTelemetry fullTel{};
                DAGQueueRoutingTelemetry fullQTel{};
                std::vector<GPUSelectedCluster> fullClusters;
                std::vector<VisDrawRecord> fullVis;
                std::vector<nri::DrawIndexedDesc> fullArgs;
                ok &= Check(RunSelectorDispatch(c22Selector, cut, { &inp, 1 }, *arena.GetBuffer(), instBuf,
                                                fullTel, fullClusters, fullVis, fullArgs, &pyramid, true, &fullQTel),
                            "6b full occluder dispatch failed");
                ok &= Check(fullQTel.BVHNodesExpanded == 0u &&
                            fullTel.SubtreesHiZDeferred == 1u &&
                            fullTel.SubtreesHiZOccluded >= 1u &&
                            fullTel.EmittedDrawCount == 0u,
                            std::string(backendName) + " 6b full occluder must expand 0 BVH nodes and emit 0 clusters");

                // 6c: Partial occluder (left half occluded -> occluded subtrees never expand)
                ok &= Check(UploadDepthMapAndBuildMaxHiZ(hizCuller, pyramid, kW, kH, halfOcclDepth), "6c hist build failed");
                pyramid.PromoteCurrentToHistory(vp, 100ull, 1ull);
                ok &= Check(UploadDepthMapAndBuildMaxHiZ(hizCuller, pyramid, kW, kH, halfOcclDepth), "6c cur build failed");

                DAGCutTelemetry partTel{};
                DAGQueueRoutingTelemetry partQTel{};
                std::vector<GPUSelectedCluster> partClusters;
                std::vector<VisDrawRecord> partVis;
                std::vector<nri::DrawIndexedDesc> partArgs;
                ok &= Check(RunSelectorDispatch(c22Selector, cut, { &inp, 1 }, *arena.GetBuffer(), instBuf,
                                                partTel, partClusters, partVis, partArgs, &pyramid, true, &partQTel),
                            "6c partial occluder dispatch failed");
                ok &= Check(partQTel.BVHNodesExpanded < unocclExpanded &&
                            partTel.SubtreesHiZDeferred > 0u &&
                            partTel.SubtreesHiZOccluded > 0u &&
                            partTel.EmittedDrawCount > 0u &&
                            partTel.EmittedDrawCount < unocclEmitted,
                            std::string(backendName) + " 6c partial occluder subtree Hi-Z must prune expanded BVH nodes & emitted clusters");

                // 6d: Disocclusion recovery under live RenderGraph::Compile(true, true)
                // History = z=0.05 (occluded in Phase 1 -> Deferred), Current = z=1.0 (disoccluded in Phase 2 -> Full recovery!)
                ok &= Check(UploadDepthMapAndBuildMaxHiZ(hizCuller, pyramid, kW, kH, fullOcclDepth), "6d hist build failed");
                pyramid.PromoteCurrentToHistory(vp, 100ull, 1ull);
                ok &= Check(UploadDepthMapAndBuildMaxHiZ(hizCuller, pyramid, kW, kH, clearDepth), "6d cur build failed");

                ok &= Check(c22Selector.Prepare(cut, { &inp, 1 }, *arena.GetBuffer(), instBuf, &pyramid),
                            "6d RenderGraph selector Prepare failed");
                {
                    RenderGraph rg;
                    auto* failTex = pyramid.GetFailOpenTexture();
                    const auto histPtrs = pyramid.GetHistoryLevelPtrs();
                    const auto curPtrs = pyramid.GetCurrentLevelPtrs();
                    const auto failRes = rg.Import("C22FailOpen", failTex->GetNative(), true);
                    std::vector<RenderGraph::Resource> histRes, curRes;
                    for (size_t i = 0u; i < histPtrs.size(); ++i) {
                        histRes.push_back(rg.Import("C22Hist_" + std::to_string(i), histPtrs[i]->GetNative(), true));
                    }
                    for (size_t i = 0u; i < curPtrs.size(); ++i) {
                        curRes.push_back(rg.Import("C22Cur_" + std::to_string(i), curPtrs[i]->GetNative(), true));
                    }
                    ok &= Check(c22Selector.DeclareSelectTextures(rg, "C22Phase1Select", histRes, failRes, true) &&
                                c22Selector.DeclareSelectReads(rg, "C22Phase1Select", *arena.GetBuffer(), instBuf) &&
                                c22Selector.DeclarePhase2SelectPass(rg, "C22Phase2Select", *arena.GetBuffer(), instBuf, curRes, failRes, true) &&
                                rg.Compile(true, true),
                                std::string(backendName) + " 6d two-phase RenderGraph::Compile(true, true) failed: " + rg.GetError());

                    RHICommandBuffer cmd;
                    ok &= Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin() &&
                                rg.BeginPass("C22Phase1Select", cmd) &&
                                c22Selector.RecordSelect(cmd) &&
                                rg.BeginPass("C22Phase2Select", cmd) &&
                                c22Selector.RecordSelectPhase2(cmd),
                                std::string(backendName) + " 6d two-phase RenderGraph recording failed: " + rg.GetError());
                    rg.EndRecording();
                    ok &= Check(cmd.End() && cmd.Submit() && device.WaitIdle(), "6d two-phase RenderGraph submit failed");
                    c22Selector.StampCompletion({});

                    DAGCutTelemetry disTel{};
                    DAGQueueRoutingTelemetry disQTel{};
                    std::vector<GPUSelectedCluster> disClusters;
                    std::vector<VisDrawRecord> disVis;
                    std::vector<nri::DrawIndexedDesc> disArgs;
                    std::vector<uint32_t> tmpSW, tmpHW, tmpProg;
                    ok &= Check(c22Selector.ReadbackSelection(disTel, disClusters, disVis, disArgs) &&
                                c22Selector.ReadbackQueueRouting(disQTel, tmpSW, tmpHW, tmpProg),
                                "6d disocclusion readback failed");

                    std::vector<uint32_t> gpuRecovered;
                    gpuRecovered.reserve(disClusters.size());
                    for (const auto& sc : disClusters) gpuRecovered.push_back(sc.ClusterIndex);
                    std::sort(gpuRecovered.begin(), gpuRecovered.end());
                    ok &= Check(disQTel.DeferredNodeCount == 1u &&
                                disQTel.Phase1EmittedClusters == 0u &&
                                disQTel.Phase2EmittedClusters == cpuUnoccluded.size() &&
                                gpuRecovered == cpuUnoccluded,
                                std::string(backendName) + " 6d disocclusion recovery must recover 100% of CPU oracle clusters with 0 holes");

                    std::cout << "[INFO] " << backendName << " Hi-Z 1M+ (expanded base=" << unocclExpanded
                              << ", full=" << fullQTel.BVHNodesExpanded << ", partial=" << partQTel.BVHNodesExpanded
                              << ", recovered=" << gpuRecovered.size() << "/" << cpuUnoccluded.size() << ")\n";
                }
                pyramid.Shutdown();
            }

            // Sub-test 7: Leaf Normal-Cone Culling & Fail-Open Guards on closed UV sphere
            {
                const glm::vec3 camPos(0.0f, 0.0f, 12.0f);
                const glm::mat4 view = glm::lookAtRH(camPos, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
                const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 200.0f, 0.1f);
                const glm::mat4 vp = proj * view;

                DAGCutConstants coneConst{};
                coneConst.CameraPosAndNear = { camPos.x, camPos.y, camPos.z, 0.1f };
                coneConst.ProjectionParams = { ComputeDAGProjectionScalePixels(proj, 720u), 0.15f, 720.0f, 1.0f };
                coneConst.Budgets = { 1u, c22Desc.MaxOutputClusters, 512u, c22Desc.MaxOutputClusters };
                coneConst.FlagsAndArena = { kDAGCutFlagEnableFrustum | kDAGCutFlagEnableNormalCone,
                                            static_cast<uint32_t>(arena.GetBuffer()->GetSize()), 1u, 0u };
                PackMatrixColumns(vp, coneConst.ViewProjCol0, coneConst.ViewProjCol1, coneConst.ViewProjCol2, coneConst.ViewProjCol3);
                PackMatrixColumns(view, coneConst.ViewCol0, coneConst.ViewCol1, coneConst.ViewCol2, coneConst.ViewCol3);
                coneConst.CullThresholds = { 1e-4f, 1e-4f, 4.0f, 1280.0f };

                DAGInstanceInput inp{};
                inp.InstanceIndex = 0u;

                const GPUInstanceData baseSphere = MakeInstance(
                    offCbvhSphere, static_cast<uint32_t>(assets.CbvSphere.size()),
                    assets.BoundsMinSphere, assets.BoundsMaxSphere, glm::vec3(0.0f));

                // 7a: Normal-cone enabled standard opaque
                {
                    std::vector<uint32_t> cpuCut;
                    uint32_t cpuConeRej = 0u;
                    ok &= Check(EvaluateClusterBVHCutCPU(assets.CbvSphere, baseSphere, coneConst, cpuCut, nullptr, nullptr, &cpuConeRej),
                                "7a CPU sphere cut failed");
                    std::sort(cpuCut.begin(), cpuCut.end());

                    ok &= Check(instBuf.UpdateData(&baseSphere, sizeof(baseSphere)), "7a instance upload failed");
                    DAGCutTelemetry tel{};
                    std::vector<GPUSelectedCluster> gpuClusters;
                    std::vector<VisDrawRecord> gpuVis;
                    std::vector<nri::DrawIndexedDesc> gpuArgs;
                    ok &= Check(RunSelectorDispatch(c22Selector, coneConst, { &inp, 1 }, *arena.GetBuffer(), instBuf,
                                                    tel, gpuClusters, gpuVis, gpuArgs),
                                "7a GPU sphere cone dispatch failed");

                    std::vector<uint32_t> gpuCut;
                    for (const auto& sc : gpuClusters) gpuCut.push_back(sc.ClusterIndex);
                    std::sort(gpuCut.begin(), gpuCut.end());
                    ok &= Check(cpuConeRej > 0u && tel.NormalConeRejected == cpuConeRej && gpuCut == cpuCut,
                                std::string(backendName) + " 7a sphere normal-cone rejection must match CPU oracle (" +
                                std::to_string(tel.NormalConeRejected) + " vs " + std::to_string(cpuConeRej) + ")");
                }

                // 7b: Fail-open guards (TwoSided, WPO, Mirrored, NonUniformScale)
                auto checkFailOpen = [&](const char* label, const GPUInstanceData& guardInst) {
                    DAGCutConstants noConeConst = coneConst;
                    noConeConst.FlagsAndArena.x = kDAGCutFlagEnableFrustum;
                    std::vector<uint32_t> cpuNoCone, cpuWithCone;
                    uint32_t cpuConeRej = 0u;
                    ok &= Check(EvaluateClusterBVHCutCPU(assets.CbvSphere, guardInst, noConeConst, cpuNoCone) &&
                                EvaluateClusterBVHCutCPU(assets.CbvSphere, guardInst, coneConst, cpuWithCone, nullptr, nullptr, &cpuConeRej),
                                std::string("CPU fail-open eval failed: ") + label);
                    std::sort(cpuNoCone.begin(), cpuNoCone.end());

                    ok &= Check(instBuf.UpdateData(&guardInst, sizeof(guardInst)), std::string("Upload failed: ") + label);
                    DAGCutTelemetry tel{};
                    std::vector<GPUSelectedCluster> gpuClusters;
                    std::vector<VisDrawRecord> gpuVis;
                    std::vector<nri::DrawIndexedDesc> gpuArgs;
                    ok &= Check(RunSelectorDispatch(c22Selector, coneConst, { &inp, 1 }, *arena.GetBuffer(), instBuf,
                                                    tel, gpuClusters, gpuVis, gpuArgs),
                                std::string("Dispatch failed: ") + label);
                    std::vector<uint32_t> gpuCut;
                    for (const auto& sc : gpuClusters) gpuCut.push_back(sc.ClusterIndex);
                    std::sort(gpuCut.begin(), gpuCut.end());
                    ok &= Check(cpuConeRej == 0u && tel.NormalConeRejected == 0u &&
                                cpuWithCone.size() == cpuNoCone.size() && gpuCut == cpuNoCone,
                                std::string(backendName) + " fail-open guard (" + label + ") must reject 0 normal cones");
                };

                GPUInstanceData twoSided = baseSphere;
                twoSided.MaterialAndFlags.z |= kGPUInstanceFlagTwoSided;
                checkFailOpen("TwoSided", twoSided);

                GPUInstanceData wpo = baseSphere;
                wpo.MaterialAndFlags.z |= kGPUInstanceFlagHasWPO;
                wpo.LocalBoundsMaxAndPad.w = 0.5f;
                checkFailOpen("WPO", wpo);

                GPUInstanceData mirrored = baseSphere;
                mirrored.WorldCol0.x = -1.0f;
                checkFailOpen("Mirrored", mirrored);

                GPUInstanceData nonUniform = baseSphere;
                nonUniform.WorldCol1.y = 2.0f;
                checkFailOpen("NonUniformScale", nonUniform);
            }

            // Sub-test 8: Output Queue Routing (SW / HW / Programmable)
            {
                const glm::vec3 camPos(0.0f, 0.0f, 80.0f);
                const glm::mat4 view = glm::lookAtRH(camPos, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
                const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 500.0f, 0.1f);
                const glm::mat4 vp = proj * view;

                std::vector<GPUInstanceData> qInsts(4);
                qInsts[0] = MakeInstance(offCbvh8k, static_cast<uint32_t>(assets.Cbv8kExpanded.size()),
                                         assets.BoundsMin8k, assets.BoundsMax8k, glm::vec3(-4.0f, 0.0f, -220.0f), 0.0f, 1u); // Far opaque -> SW
                qInsts[1] = MakeInstance(offCbvh8k, static_cast<uint32_t>(assets.Cbv8kExpanded.size()),
                                         assets.BoundsMin8k, assets.BoundsMax8k, glm::vec3(0.0f, 0.0f, 70.0f), 0.0f, 2u); // Close opaque -> HW
                qInsts[2] = MakeInstance(offCbvh8k, static_cast<uint32_t>(assets.Cbv8kExpanded.size()),
                                         assets.BoundsMin8k, assets.BoundsMax8k, glm::vec3(4.0f, 0.0f, -220.0f), 0.0f, 3u); // Cutout -> Programmable
                qInsts[2].MaterialAndFlags.z |= kGPUInstanceFlagCutout;
                qInsts[3] = MakeInstance(offCbvh8k, static_cast<uint32_t>(assets.Cbv8kExpanded.size()),
                                         assets.BoundsMin8k, assets.BoundsMax8k, glm::vec3(3.0f, 0.0f, 65.0f), 0.25f, 4u); // WPO -> Programmable
                qInsts[3].MaterialAndFlags.z |= kGPUInstanceFlagHasWPO;

                std::vector<DAGInstanceInput> qInputs(4);
                for (uint32_t i = 0u; i < 4u; ++i) {
                    qInputs[i].InstanceIndex = i;
                    qInputs[i].MaterialIndex = i;
                    qInputs[i].MaterialFlags = (i == 2u) ? kVisMaterialFlagCutout : kVisMaterialFlagBuiltInOpaque;
                    qInputs[i].PartitionBase = 1u + i * 1000u;
                }
                ok &= Check(instBuf.UpdateData(qInsts.data(), qInsts.size() * sizeof(GPUInstanceData)),
                            "Sub-test 8 instances upload failed");

                DAGCutConstants qConst{};
                qConst.CameraPosAndNear = { camPos.x, camPos.y, camPos.z, 0.1f };
                qConst.ProjectionParams = { ComputeDAGProjectionScalePixels(proj, 720u), 0.25f, 720.0f, 1.0f };
                qConst.Budgets = { 4u, c22Desc.MaxOutputClusters, 512u, c22Desc.MaxOutputClusters };
                qConst.FlagsAndArena = { kDAGCutFlagEnableFrustum | kDAGCutFlagEnableNormalCone | kDAGCutFlagEnableQueueRoute,
                                         static_cast<uint32_t>(arena.GetBuffer()->GetSize()), 1u, 0u };
                PackMatrixColumns(vp, qConst.ViewProjCol0, qConst.ViewProjCol1, qConst.ViewProjCol2, qConst.ViewProjCol3);
                PackMatrixColumns(view, qConst.ViewCol0, qConst.ViewCol1, qConst.ViewCol2, qConst.ViewCol3);
                qConst.CullThresholds = { 1e-4f, 1e-4f, 4.0f, 1280.0f };

                DAGCutTelemetry qSelTel{};
                DAGQueueRoutingTelemetry qRouteTel{};
                std::vector<GPUSelectedCluster> qClusters;
                std::vector<VisDrawRecord> qVis;
                std::vector<nri::DrawIndexedDesc> qArgs;
                std::vector<uint32_t> swQ, hwQ, progQ;
                std::vector<GPUBVHDispatchArg> dispArgs;
                ok &= Check(RunSelectorDispatch(c22Selector, qConst, qInputs, *arena.GetBuffer(), instBuf,
                                                qSelTel, qClusters, qVis, qArgs, nullptr, false,
                                                &qRouteTel, &swQ, &hwQ, &progQ, &dispArgs),
                            "Sub-test 8 queue routing dispatch failed");

                GPUClusterBVHHeader bh8k{};
                std::memcpy(&bh8k, assets.Cbv8kExpanded.data(), sizeof(bh8k));
                auto verifyQueueEntries = [&](std::span<const uint32_t> q, ClusterRasterQueueKind expectedKind) {
                    for (uint32_t slotIdx : q) {
                        if (slotIdx >= qClusters.size()) return false;
                        const auto& sc = qClusters[slotIdx];
                        if (sc.InstanceIndex >= 4u || sc.ClusterIndex >= bh8k.TotalDAGNodeCount) return false;
                        GPUClusterDAGNode node{};
                        std::memcpy(&node,
                                    assets.Cbv8kExpanded.data() + bh8k.DAGNodesByteOffset +
                                        static_cast<size_t>(sc.ClusterIndex) * sizeof(GPUClusterDAGNode),
                                    sizeof(node));
                        if (ClassifyClusterQueueCPU(node, qInsts[sc.InstanceIndex], qInputs[sc.InstanceIndex], qConst) != expectedKind) {
                            return false;
                        }
                    }
                    return true;
                };

                const bool swMatch = verifyQueueEntries(swQ, ClusterRasterQueueKind::SW);
                const bool hwMatch = verifyQueueEntries(hwQ, ClusterRasterQueueKind::HW);
                const bool progMatch = verifyQueueEntries(progQ, ClusterRasterQueueKind::Programmable);
                const bool argsValid = (dispArgs.size() == 6u) &&
                                       (dispArgs[3].DispatchX == qRouteTel.SWClusterCount && dispArgs[3].ActiveCount == qRouteTel.SWClusterCount) &&
                                       (dispArgs[4].DispatchX == ((qRouteTel.HWClusterCount + 31u) / 32u) && dispArgs[4].ActiveCount == qRouteTel.HWClusterCount) &&
                                       (dispArgs[5].DispatchX == ((qRouteTel.ProgrammableClusterCount + 31u) / 32u) && dispArgs[5].ActiveCount == qRouteTel.ProgrammableClusterCount);

                std::cout << "[INFO] " << backendName << " QueueRouting: SW=" << qRouteTel.SWClusterCount
                          << ", HW=" << qRouteTel.HWClusterCount
                          << ", Prog=" << qRouteTel.ProgrammableClusterCount
                          << " (Total=" << qSelTel.EmittedDrawCount << ")\n";
                ok &= Check(qRouteTel.SWClusterCount > 0u &&
                            qRouteTel.HWClusterCount > 0u &&
                            qRouteTel.ProgrammableClusterCount > 0u &&
                            (qRouteTel.SWClusterCount + qRouteTel.HWClusterCount + qRouteTel.ProgrammableClusterCount == qSelTel.EmittedDrawCount) &&
                            qSelTel.SWClustersQueued == qRouteTel.SWClusterCount &&
                            qSelTel.HWClustersQueued == qRouteTel.HWClusterCount &&
                            swMatch && hwMatch && progMatch && argsValid,
                            std::string(backendName) + " Sub-test 8 cluster queue classification/dispatch arg mismatch");
            }

            hizCuller.Shutdown();
            c22Selector.Shutdown();
        }

        // ---------------------------------------------------------------------
        // Sub-tests 9..11: M26-D1.1 64-bit InterlockedMin SW Rasterizer & Aliasing
        // ---------------------------------------------------------------------
        {
            VisBufferSWRasterizer swRaster;
            VisBufferSWRasterizerDesc swDesc{};
            swDesc.FrameSlotCount = 2u;
            swDesc.PreferredPath = VisBuffer64StoragePath::Auto;
            swDesc.EnableStats = true;
            swDesc.DebugName = "M26D11SWRasterizer";
            if (!Check(swRaster.Init(swDesc),
                       std::string(backendName) + " VisBufferSWRasterizer::Init failed: " + swRaster.GetDiagnostic())) {
                return false;
            }
            ok &= Check(swRaster.GetLayoutValidation().Valid &&
                        swRaster.SupportsBufferFallbackPath(),
                        std::string(backendName) + " VisBufferSWRasterizer must validate root sig and support buffer fallback");

            uint64_t offVerts8k = 0ull;
            if (!Check(arena.SuballocateAndUploadRaw(
                           assets.Vertices8k.data(),
                           assets.Vertices8k.size() * sizeof(RHI::RHIVertex3D),
                           offVerts8k),
                       "Arena upload Vertices8k failed")) {
                return false;
            }

            // Sub-test 9: Dense sub-pixel mesh routed through GPUClusterDAGSelector SWClusterQueue -> VisBufferSWRasterizer
            {
                GPUClusterDAGSelector swSelector;
                GPUClusterDAGSelectorDesc selDesc{};
                selDesc.MaxInstances = 8u;
                selDesc.MaxOutputClusters = 4096u;
                selDesc.MaxQueueNodes = 65536u;
                selDesc.FrameSlotCount = 2u;
                selDesc.DebugName = "M26D11SWSelector";
                if (!Check(swSelector.Init(selDesc), "Sub-test 9 selector init failed: " + swSelector.GetDiagnostic())) {
                    return false;
                }

                const uint32_t kWidth = 260u;
                const uint32_t kHeight = 180u;
                const glm::vec3 camPos(0.0f, 0.0f, 50.0f);
                const glm::vec3 meshPos(0.0f, 0.0f, -60.0f); // distance = 110 -> ~2.0 px/tri (< 4 px threshold)
                const glm::mat4 view = glm::lookAtRH(camPos, meshPos, glm::vec3(0.0f, 1.0f, 0.0f));
                const glm::mat4 proj = glm::perspectiveRH_ZO(
                    glm::radians(60.0f), static_cast<float>(kWidth) / static_cast<float>(kHeight), 500.0f, 0.1f);
                const glm::mat4 vp = proj * view;

                GPUInstanceData instReal = MakeInstance(
                    offCbvh8k, static_cast<uint32_t>(assets.Cbv8kExpanded.size()),
                    assets.BoundsMin8k, assets.BoundsMax8k, meshPos, 0.0f, 1u);
                instReal.ArenaOffsets.x = static_cast<uint32_t>(offVerts8k);
                instReal.MaterialAndFlags.z |= kGPUInstanceFlagTwoSided;

                RHIBuffer instBuf;
                if (!Check(instBuf.Init(RHIBufferDesc::Structured(
                               1u, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "M26D11Sub9Inst"),
                               &instReal),
                           "Sub-test 9 instBuf init failed")) {
                    return false;
                }

                DAGCutConstants cutC{};
                cutC.CameraPosAndNear = { camPos.x, camPos.y, camPos.z, 0.1f };
                cutC.ProjectionParams = { ComputeDAGProjectionScalePixels(proj, kHeight), 0.25f, static_cast<float>(kHeight), 1.0f };
                cutC.Budgets = { 1u, selDesc.MaxOutputClusters, 512u, selDesc.MaxOutputClusters };
                cutC.FlagsAndArena = { kDAGCutFlagEnableFrustum | kDAGCutFlagEnableQueueRoute,
                                       static_cast<uint32_t>(arena.GetBuffer()->GetSize()), 1u, 0u };
                PackMatrixColumns(vp, cutC.ViewProjCol0, cutC.ViewProjCol1, cutC.ViewProjCol2, cutC.ViewProjCol3);
                PackMatrixColumns(view, cutC.ViewCol0, cutC.ViewCol1, cutC.ViewCol2, cutC.ViewCol3);
                cutC.CullThresholds = { 1e-4f, 1e-4f, 4.0f, static_cast<float>(kWidth) };

                DAGInstanceInput inp{};
                inp.InstanceIndex = 0u;
                inp.PartitionBase = 1u;

                DAGCutTelemetry selTel{};
                DAGQueueRoutingTelemetry routeTel{};
                std::vector<GPUSelectedCluster> selClusters;
                std::vector<VisDrawRecord> selVis;
                std::vector<nri::DrawIndexedDesc> selArgs;
                std::vector<uint32_t> swQ, hwQ, progQ;
                std::vector<GPUBVHDispatchArg> dispArgs;
                ok &= Check(RunSelectorDispatch(swSelector, cutC, { &inp, 1 }, *arena.GetBuffer(), instBuf,
                                                selTel, selClusters, selVis, selArgs, nullptr, false,
                                                &routeTel, &swQ, &hwQ, &progQ, &dispArgs),
                            "Sub-test 9 selector dispatch failed");
                ok &= Check(routeTel.SWClusterCount > 0u && routeTel.SWClusterCount == selTel.EmittedDrawCount,
                            std::string(backendName) + " Sub-test 9 must route dense distant wave grid cleanly into SWClusterQueue (sw=" +
                            std::to_string(routeTel.SWClusterCount) + "/" + std::to_string(selTel.EmittedDrawCount) + ")");

                std::vector<uint64_t> imgPixels;
                std::vector<uint64_t> bufPixels;

                // Execute BufferFallback path
                {
                    RHIBuffer visBuf64;
                    ok &= Check(visBuf64.Init(VisBufferSWRasterizer::MakeTransientBufferDesc(
                                    kWidth, kHeight, "M26D11Sub9Buf")),
                                "Sub-test 9 VisBuffer64 buffer init failed");

                    VisBufferSWDispatchInputs swIn{};
                    swIn.Target.BufferTarget = &visBuf64;
                    swIn.Target.Width = kWidth;
                    swIn.Target.Height = kHeight;
                    swIn.Target.UseBufferFallback = true;
                    swIn.ViewProjection = vp;
                    swIn.CameraPosition = camPos;
                    swIn.NearClip = 0.1f;
                    swIn.Instances = &instBuf;
                    swIn.SelectedClusters = swSelector.GetSelectedClustersBuffer();
                    swIn.GeometryArena = arena.GetBuffer();
                    swIn.SWClusterQueue = swSelector.GetSWClusterQueueBuffer();
                    swIn.QueueDispatchArgs = swSelector.GetQueueDispatchArgsBuffer();
                    swIn.QueueDispatchArgsOffsetBytes = 3ull * sizeof(GPUBVHDispatchArg);
                    swIn.UseIndirectQueue = true;

                    RHICommandBuffer cmd;
                    ok &= Check(swRaster.Prepare(swIn) && cmd.Init(device.GetGraphicsQueue()) && cmd.Begin() &&
                                swRaster.RecordClearAndRaster(cmd) && cmd.End() && cmd.Submit() && device.WaitIdle(),
                                "Sub-test 9 buffer fallback SW raster dispatch failed: " + swRaster.GetDiagnostic());
                    swRaster.StampCompletion({});

                    VisBufferSWRasterStats stats{};
                    ok &= Check(swRaster.ReadbackStats(stats), "Sub-test 9 ReadbackStats (buffer) failed");
                    ok &= Check(swRaster.ReadbackVisBuffer64(swIn.Target, bufPixels), "Sub-test 9 ReadbackVisBuffer64 (buffer) failed");

                    const float avgPxPerTri = (stats.TrianglesRasterized > 0u)
                        ? (static_cast<float>(stats.PixelsWritten) / static_cast<float>(stats.TrianglesRasterized))
                        : 0.0f;
                    std::cout << "[INFO] " << backendName << " Sub-test 9 SW Raster (Buffer64 " << kWidth << "x" << kHeight
                              << "): clusters=" << stats.ClustersDispatched
                              << ", trisRast=" << stats.TrianglesRasterized
                              << ", pxWritten=" << stats.PixelsWritten
                              << ", avgPxPerTri=" << avgPxPerTri << "\n";
                    ok &= Check(stats.ClustersDispatched == routeTel.SWClusterCount &&
                                stats.TrianglesRasterized > 0u &&
                                stats.PixelsWritten > 0u &&
                                avgPxPerTri < 4.0f,
                                std::string(backendName) + " Sub-test 9 buffer SW raster telemetry mismatch");
                }

                // Execute R64_UINT Image path + verify exact bit parity with BufferFallback
                if (swRaster.SupportsImagePath()) {
                    RHITexture visImg64;
                    ok &= Check(visImg64.Init(VisBufferSWRasterizer::MakeTransientImageDesc(
                                    kWidth, kHeight, "M26D11Sub9Img")),
                                "Sub-test 9 R64_UINT image init failed");

                    VisBufferSWDispatchInputs swIn{};
                    swIn.Target.ImageTarget = &visImg64;
                    swIn.Target.Width = kWidth;
                    swIn.Target.Height = kHeight;
                    swIn.Target.UseBufferFallback = false;
                    swIn.ViewProjection = vp;
                    swIn.CameraPosition = camPos;
                    swIn.NearClip = 0.1f;
                    swIn.Instances = &instBuf;
                    swIn.SelectedClusters = swSelector.GetSelectedClustersBuffer();
                    swIn.GeometryArena = arena.GetBuffer();
                    swIn.SWClusterQueue = swSelector.GetSWClusterQueueBuffer();
                    swIn.QueueDispatchArgs = swSelector.GetQueueDispatchArgsBuffer();
                    swIn.QueueDispatchArgsOffsetBytes = 3ull * sizeof(GPUBVHDispatchArg);
                    swIn.UseIndirectQueue = true;

                    RHICommandBuffer cmd;
                    ok &= Check(swRaster.Prepare(swIn) && cmd.Init(device.GetGraphicsQueue()) && cmd.Begin() &&
                                swRaster.RecordClearAndRaster(cmd) && cmd.End() && cmd.Submit() && device.WaitIdle(),
                                "Sub-test 9 R64_UINT SW raster dispatch failed: " + swRaster.GetDiagnostic());
                    swRaster.StampCompletion({});

                    ok &= Check(swRaster.ReadbackVisBuffer64(swIn.Target, imgPixels), "Sub-test 9 ReadbackVisBuffer64 (R64_UINT) failed");

                    uint32_t validPx = 0u;
                    bool pixelFieldsOk = (imgPixels.size() == static_cast<size_t>(kWidth) * kHeight);
                    for (uint64_t key : imgPixels) {
                        if (key == kVisBuffer64ClearValue) continue;
                        uint32_t depthBits = 0u, packedVisID = 0u;
                        UnpackVisBuffer64Key(key, depthBits, packedVisID);
                        float depth = 0.0f;
                        std::memcpy(&depth, &depthBits, sizeof(float));
                        uint32_t slotIdx = 0u, triIdx = 0u;
                        if (!(depth > 0.0f && depth < 1.0f) ||
                            !DecodeVisBufferID32(packedVisID, slotIdx, triIdx) ||
                            slotIdx >= selClusters.size()) {
                            pixelFieldsOk = false;
                            break;
                        }
                        ++validPx;
                    }
                    ok &= Check(pixelFieldsOk && validPx > 0u && imgPixels == bufPixels,
                                std::string(backendName) + " Sub-test 9 R64_UINT image and 8x8 swizzled buffer pixels must be bit-identical (" +
                                std::to_string(validPx) + " covered pixels)");
                }
                swSelector.Shutdown();
            }

            // Sub-test 10: Standard-Z InterlockedMin depth ordering, watertight top-left fill rule & culling
            {
                constexpr uint32_t kW = 64u;
                constexpr uint32_t kH = 64u;
                // Pixel-center-exact quad bounds: [16.5, 48.5] -> left/top row=16 included, right/bottom row=48 excluded -> exact 32x32=1024 pixels.
                const float x0 = (16.5f / static_cast<float>(kW)) * 2.0f - 1.0f;
                const float x1 = (48.5f / static_cast<float>(kW)) * 2.0f - 1.0f;
                const float yTop = 1.0f - (16.5f / static_cast<float>(kH)) * 2.0f;
                const float yBot = 1.0f - (48.5f / static_cast<float>(kH)) * 2.0f;

                std::vector<RHI::RHIVertex3D> synVerts(12);
                auto setQuad = [&](size_t base, float z) {
                    synVerts[base + 0].Position = { x0, yTop, z }; // top-left
                    synVerts[base + 1].Position = { x0, yBot, z }; // bot-left
                    synVerts[base + 2].Position = { x1, yBot, z }; // bot-right
                    synVerts[base + 3].Position = { x1, yTop, z }; // top-right
                };
                setQuad(0u, 0.75f); // Front quad (cluster depth = 0.75 in Reversed-Z)
                setQuad(4u, 0.25f); // Back quad  (cluster depth = 0.25 in Reversed-Z)
                setQuad(8u, 0.50f); // CW quad for backface cull test

                // Tri0: (0, 1, 2) CCW; Tri1: (0, 2, 3) CCW. Diagonal (0 <-> 2) is shared watertight.
                const std::vector<uint32_t> synIndices = {
                    0u, 1u, 2u,  0u, 2u, 3u, // CCW Front (firstIdx = 0)
                    4u, 5u, 6u,  4u, 6u, 7u, // CCW Back  (firstIdx = 6)
                    8u, 10u, 9u, 8u, 11u, 10u // CW Back-facing (firstIdx = 12)
                };

                uint64_t offSynVerts = 0ull, offSynIdx = 0ull;
                ok &= Check(arena.SuballocateAndUploadRaw(synVerts.data(), synVerts.size() * sizeof(RHI::RHIVertex3D), offSynVerts) &&
                            arena.SuballocateAndUploadRaw(synIndices.data(), synIndices.size() * sizeof(uint32_t), offSynIdx),
                            "Sub-test 10 synthetic geometry arena upload failed");

                const uint32_t baseVertElem = static_cast<uint32_t>(offSynVerts >> 6u);
                const uint32_t baseIdxElem = static_cast<uint32_t>(offSynIdx >> 2u);

                GPUInstanceData idInst{};
                idInst.WorldCol0 = { 1.0f, 0.0f, 0.0f, 0.0f };
                idInst.WorldCol1 = { 0.0f, 1.0f, 0.0f, 0.0f };
                idInst.WorldCol2 = { 0.0f, 0.0f, 1.0f, 0.0f };
                idInst.WorldCol3 = { 0.0f, 0.0f, 0.0f, 1.0f };
                idInst.MaterialAndFlags = { 0u, PackLODSurfaceCull(1u, 0u, SurfaceType::Opaque, CullMode::Back), kGPUInstanceFlagVisible, 0u };
                RHIBuffer synInstBuf;
                ok &= Check(synInstBuf.Init(RHIBufferDesc::Structured(
                                1u, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "M26D11SynInst"),
                                &idInst),
                            "Sub-test 10 inst init failed");

                auto makeCluster = [&](uint32_t localIdxOffset) {
                    GPUSelectedCluster sc{};
                    sc.InstanceIndex = 0u;
                    sc.ClusterIndex = 0u;
                    sc.FirstIndex = baseIdxElem + localIdxOffset;
                    sc.IndexCount = 6u;
                    sc.BaseVertex = static_cast<int32_t>(baseVertElem);
                    return sc;
                };

                RHIBuffer synClustersBuf;
                ok &= Check(synClustersBuf.Init(RHIBufferDesc::Structured(
                                4u, sizeof(GPUSelectedCluster), false, RHIMemoryLocation::HostUpload, "M26D11SynClusters")),
                            "Sub-test 10 clusters buf init failed");

                RHIBuffer visBuf;
                ok &= Check(visBuf.Init(VisBufferSWRasterizer::MakeTransientBufferDesc(kW, kH, "M26D11Sub10Buf")),
                            "Sub-test 10 buffer init failed");
                RHITexture visImg;
                if (swRaster.SupportsImagePath()) {
                    ok &= Check(visImg.Init(VisBufferSWRasterizer::MakeTransientImageDesc(kW, kH, "M26D11Sub10Img")),
                                "Sub-test 10 R64_UINT image init failed");
                }

                auto runOrderAndVerify = [&](bool backFirst, uint32_t expectedFrontSlot, float expectedDepth) {
                    const std::array<GPUSelectedCluster, 2> order = backFirst
                        ? std::array<GPUSelectedCluster, 2>{ makeCluster(6u), makeCluster(0u) }
                        : std::array<GPUSelectedCluster, 2>{ makeCluster(0u), makeCluster(6u) };
                    ok &= Check(synClustersBuf.UpdateData(order.data(), sizeof(order)), "Sub-test 10 upload order failed");

                    auto execPath = [&](bool useBuf, std::vector<uint64_t>& outPx) {
                        VisBufferSWDispatchInputs in{};
                        in.Target.BufferTarget = useBuf ? &visBuf : nullptr;
                        in.Target.ImageTarget = useBuf ? nullptr : &visImg;
                        in.Target.Width = kW;
                        in.Target.Height = kH;
                        in.Target.UseBufferFallback = useBuf;
                        in.ViewProjection = glm::mat4(1.0f);
                        in.Instances = &synInstBuf;
                        in.SelectedClusters = &synClustersBuf;
                        in.GeometryArena = arena.GetBuffer();
                        in.ClusterBaseOffset = 0u;
                        in.ClusterCount = 2u;
                        in.UseExplicitCullState = true;
                        in.ExplicitCull = CullMode::Back;
                        in.ExplicitReverseWinding = false;

                        RHICommandBuffer cmd;
                        ok &= Check(swRaster.Prepare(in) && cmd.Init(device.GetGraphicsQueue()) && cmd.Begin() &&
                                    swRaster.RecordClearAndRaster(cmd) && cmd.End() && cmd.Submit() && device.WaitIdle(),
                                    "Sub-test 10 raster dispatch failed");
                        swRaster.StampCompletion({});
                        ok &= Check(swRaster.ReadbackVisBuffer64(in.Target, outPx), "Sub-test 10 readback failed");
                    };

                    std::vector<uint64_t> pxBuf, pxImg;
                    execPath(true, pxBuf);
                    if (swRaster.SupportsImagePath()) {
                        execPath(false, pxImg);
                        ok &= Check(pxImg == pxBuf, std::string(backendName) + " Sub-test 10 R64_UINT vs Buffer64 parity mismatch");
                    }

                    uint32_t hitCount = 0u;
                    uint32_t tri0Count = 0u, tri1Count = 0u;
                    bool quadValid = (pxBuf.size() == kW * kH);
                    for (uint32_t y = 0u; y < kH && quadValid; ++y) {
                        for (uint32_t x = 0u; x < kW; ++x) {
                            const uint64_t key = pxBuf[static_cast<size_t>(y) * kW + x];
                            const bool inQuad = (x >= 16u && x < 48u && y >= 16u && y < 48u);
                            if (!inQuad) {
                                if (key != kVisBuffer64ClearValue) quadValid = false;
                                continue;
                            }
                            if (key == kVisBuffer64ClearValue) { quadValid = false; break; }
                            uint32_t dBits = 0u, visId = 0u;
                            UnpackVisBuffer64Key(key, dBits, visId);
                            float d = 0.0f;
                            std::memcpy(&d, &dBits, sizeof(float));
                            uint32_t cSlot = 0u, tri = 0u;
                            if (!DecodeVisBufferID32(visId, cSlot, tri) ||
                                cSlot != expectedFrontSlot ||
                                std::abs(d - expectedDepth) > 1e-4f ||
                                (tri > 1u)) {
                                quadValid = false;
                                break;
                            }
                            ++hitCount;
                            if (tri == 0u) ++tri0Count; else ++tri1Count;
                        }
                    }
                    ok &= Check(quadValid && hitCount == 1024u && tri0Count > 0u && tri1Count > 0u,
                                std::string(backendName) + " Sub-test 10 Standard-Z InterlockedMin/top-left fill failed (backFirst=" +
                                std::to_string(backFirst ? 1 : 0) + ", hits=" + std::to_string(hitCount) + ")");
                };

                runOrderAndVerify(false, 0u, 0.75f);
                runOrderAndVerify(true, 1u, 0.75f);

                // Backface vs Two-Sided cull check
                {
                    const GPUSelectedCluster cwCluster = makeCluster(12u);
                    ok &= Check(synClustersBuf.UpdateData(&cwCluster, sizeof(cwCluster)), "Sub-test 10 CW cluster upload failed");

                    VisBufferSWDispatchInputs cullIn{};
                    cullIn.Target.BufferTarget = &visBuf;
                    cullIn.Target.Width = kW;
                    cullIn.Target.Height = kH;
                    cullIn.Target.UseBufferFallback = true;
                    cullIn.ViewProjection = glm::mat4(1.0f);
                    cullIn.Instances = &synInstBuf;
                    cullIn.SelectedClusters = &synClustersBuf;
                    cullIn.GeometryArena = arena.GetBuffer();
                    cullIn.ClusterBaseOffset = 0u;
                    cullIn.ClusterCount = 1u;
                    cullIn.UseExplicitCullState = true;

                    // CullMode::Back -> 0 pixels written
                    cullIn.ExplicitCull = CullMode::Back;
                    RHICommandBuffer cmdBack;
                    VisBufferSWRasterStats statsBack{};
                    ok &= Check(swRaster.Prepare(cullIn) && cmdBack.Init(device.GetGraphicsQueue()) && cmdBack.Begin() &&
                                swRaster.RecordClearAndRaster(cmdBack) && cmdBack.End() && cmdBack.Submit() && device.WaitIdle() &&
                                swRaster.ReadbackStats(statsBack) && statsBack.PixelsWritten == 0u,
                                std::string(backendName) + " Sub-test 10 backface culling must reject CW quad");
                    swRaster.StampCompletion({});

                    // CullMode::None -> 1024 pixels written
                    cullIn.ExplicitCull = CullMode::None;
                    RHICommandBuffer cmdNone;
                    VisBufferSWRasterStats statsNone{};
                    ok &= Check(swRaster.Prepare(cullIn) && cmdNone.Init(device.GetGraphicsQueue()) && cmdNone.Begin() &&
                                swRaster.RecordClearAndRaster(cmdNone) && cmdNone.End() && cmdNone.Submit() && device.WaitIdle() &&
                                swRaster.ReadbackStats(statsNone) && statsNone.PixelsWritten == 1024u,
                                std::string(backendName) + " Sub-test 10 CullMode::None must rasterize CW quad cleanly");
                    swRaster.StampCompletion({});
                }
            }

            // Sub-test 11: RenderTransientGraph / RenderTransientBorrowScope aliasing of VisBuffer64 (R64_UINT + Buffer64)
            {
                constexpr uint32_t kAW = 128u;
                constexpr uint32_t kAH = 128u;

                const auto aliasProbe = RHITransientResources::ProbeAliasing();
                ok &= Check(aliasProbe.Supported == device.GetCapabilities().SupportsTransientResourceAliasing,
                            "ProbeAliasing consistency check failed");

                RenderTransientCache transientCache;
                RenderTransientBorrowScope transientScope;
                struct TransientCacheCleanup {
                    RenderTransientBorrowScope& Scope;
                    RenderTransientCache& Cache;
                    ~TransientCacheCleanup() {
                        Scope.ClearPublished();
                        Cache.Clear();
                    }
                } tcCleanup{ transientScope, transientCache };

                GPUSelectedCluster scAlias{};
                // Reuse synthetic front quad vertices already uploaded in arena if available by uploading 1 quick triangle
                std::vector<RHI::RHIVertex3D> triV(3);
                triV[0].Position = { -0.5f,  0.5f, 0.30f };
                triV[1].Position = { -0.5f, -0.5f, 0.30f };
                triV[2].Position = {  0.5f, -0.5f, 0.30f };
                const std::vector<uint32_t> triIdx = { 0u, 1u, 2u };
                uint64_t offTV = 0ull, offTI = 0ull;
                ok &= Check(arena.SuballocateAndUploadRaw(triV.data(), triV.size() * sizeof(RHI::RHIVertex3D), offTV) &&
                            arena.SuballocateAndUploadRaw(triIdx.data(), triIdx.size() * sizeof(uint32_t), offTI),
                            "Sub-test 11 arena upload failed");
                scAlias.InstanceIndex = 0u;
                scAlias.ClusterIndex = 0u;
                scAlias.FirstIndex = static_cast<uint32_t>(offTI >> 2u);
                scAlias.IndexCount = 3u;
                scAlias.BaseVertex = static_cast<int32_t>(offTV >> 6u);

                GPUInstanceData idInst{};
                idInst.WorldCol0 = { 1.0f, 0.0f, 0.0f, 0.0f };
                idInst.WorldCol1 = { 0.0f, 1.0f, 0.0f, 0.0f };
                idInst.WorldCol2 = { 0.0f, 0.0f, 1.0f, 0.0f };
                idInst.WorldCol3 = { 0.0f, 0.0f, 0.0f, 1.0f };
                idInst.MaterialAndFlags = { 0u, PackLODSurfaceCull(1u, 0u, SurfaceType::Opaque, CullMode::Back), kGPUInstanceFlagVisible, 0u };

                RHIBuffer instBuf11, clustersBuf11;
                ok &= Check(instBuf11.Init(RHIBufferDesc::Structured(
                                1u, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "M26D11AliasInst"), &idInst) &&
                            clustersBuf11.Init(RHIBufferDesc::Structured(
                                1u, sizeof(GPUSelectedCluster), false, RHIMemoryLocation::HostUpload, "M26D11AliasCluster"), &scAlias),
                            "Sub-test 11 input buffer init failed");

                auto runAliasGraph = [&](bool testImage) {
                    using TG = RenderTransientGraph;
                    TG tgraph;
                    TG::Resource resA = UINT32_MAX, resB = UINT32_MAX;
                    if (testImage) {
                        auto dA = VisBufferSWRasterizer::MakeTransientImageDesc(kAW, kAH, "Vis64_Img_A");
                        auto dB = VisBufferSWRasterizer::MakeTransientImageDesc(kAW, kAH, "Vis64_Img_B");
                        const uint64_t bytes = static_cast<uint64_t>(kAW) * kAH * sizeof(uint64_t);
                        resA = tgraph.AddResource({ "Vis64_A", TG::Kind::TransientTexture, dA, { bytes, 1, 1, 0, false }, false, true });
                        resB = tgraph.AddResource({ "Vis64_B", TG::Kind::TransientTexture, dB, { bytes, 1, 1, 0, false }, false, true });
                    } else {
                        auto dA = VisBufferSWRasterizer::MakeTransientBufferDesc(kAW, kAH, "Vis64_Buf_A");
                        auto dB = VisBufferSWRasterizer::MakeTransientBufferDesc(kAW, kAH, "Vis64_Buf_B");
                        resA = tgraph.AddResource({ "Vis64_A", TG::Kind::TransientBuffer, dA, { dA.Size, 1, 1, 0, false }, false, true });
                        resB = tgraph.AddResource({ "Vis64_B", TG::Kind::TransientBuffer, dB, { dB.Size, 1, 1, 0, false }, false, true });
                    }
                    // Pass0 uses A (Write); Pass1 depends on Pass0 without reading A, then uses B (Write) -> disjoint lifetimes!
                    const TG::PassId p0 = tgraph.AddPass({ "SWPassA", { { resA, TG::Usage::Storage, TG::Access::Write } }, {} });
                    tgraph.AddPass({ "SWPassB", { { resB, TG::Usage::Storage, TG::Access::Write } }, { p0 } });

                    TG::Plan plan;
                    std::string err;
                    ok &= Check(tgraph.Compile(plan, { true }, &err),
                                std::string(backendName) + " RenderTransientGraph compile failed: " + err);

                    RHI::RHIViewTargetDesc targetDesc{};
                    targetDesc.Width = kAW;
                    targetDesc.Height = kAH;
                    ok &= Check(transientScope.Prepare(
                                    transientCache, targetDesc, testImage ? 1u : 2u, plan,
                                    RenderTransientFrame::AllocationMode::AliasingIfValidated,
                                    testImage ? 101ull : 102ull),
                                std::string(backendName) + " RenderTransientBorrowScope::Prepare failed: " + transientScope.GetError());

                    const auto diag = transientScope.GetDiagnostics();
                    std::cout << "[INFO] " << backendName << " Transient VisBuffer64 Alias ("
                              << (testImage ? "R64_UINT" : "Buffer64")
                              << "): requested=" << diag.NativeRequestedBytes
                              << ", allocated=" << diag.AllocatedBackingBytes
                              << ", aliasEvents=" << diag.AliasEventCount
                              << ", aliasing=" << (diag.UsesAliasing ? "YES" : "NO") << "\n";
                    if (device.GetCapabilities().SupportsTransientResourceAliasing) {
                        ok &= Check(diag.UsesAliasing &&
                                    diag.AliasEventCount == 1u &&
                                    diag.AllocatedBackingBytes < diag.NativeRequestedBytes,
                                    std::string(backendName) + " VisBuffer64 transient aliasing must reduce backing bytes");
                    }

                    VisBufferSWDispatchInputs inA{};
                    inA.Target.Width = kAW;
                    inA.Target.Height = kAH;
                    inA.Target.UseBufferFallback = !testImage;
                    inA.Target.ImageTarget = testImage ? transientScope.GetTexture(resA) : nullptr;
                    inA.Target.BufferTarget = testImage ? nullptr : transientScope.GetBuffer(resA);
                    inA.ViewProjection = glm::mat4(1.0f);
                    inA.Instances = &instBuf11;
                    inA.SelectedClusters = &clustersBuf11;
                    inA.GeometryArena = arena.GetBuffer();
                    inA.ClusterCount = 1u;

                    VisBufferSWDispatchInputs inB = inA;
                    inB.Target.ImageTarget = testImage ? transientScope.GetTexture(resB) : nullptr;
                    inB.Target.BufferTarget = testImage ? nullptr : transientScope.GetBuffer(resB);

                    // Execute PassA on aliased slot 0, then PassB on aliased slot 1 in one RenderGraph submission
                    RenderGraph rg;
                    ok &= Check(swRaster.Prepare(inA), "Sub-test 11 Prepare(A) failed");
                    ok &= Check(swRaster.DeclareClearAndRasterPass(rg, "M26D11AliasPassA", inA), "Sub-test 11 DeclarePassA failed");
                    // Pass B needs a separate Rasterizer instance so FrameSlot 0 stays bound cleanly until B opens
                    VisBufferSWRasterizer swRasterB;
                    VisBufferSWRasterizerDesc bDesc = swDesc;
                    bDesc.DebugName = "M26D11SWRasterizerB";
                    ok &= Check(swRasterB.Init(bDesc) && swRasterB.Prepare(inB) &&
                                swRasterB.DeclareClearAndRasterPass(rg, "M26D11AliasPassB", inB, { "M26D11AliasPassA" }),
                                "Sub-test 11 DeclarePassB failed");

                    rg.SetPrePassAliasHook([&](std::string_view passName,
                                               const std::vector<nri::Texture*>& textures,
                                               const std::vector<RHI::RHIResourceLayout>& layouts,
                                               RHICommandBuffer& cmds) {
                        if (testImage) {
                            return transientScope.EmitAliasesForTextures(cmds, textures, layouts);
                        }
                        if (passName == "M26D11AliasPassB") {
                            return transientScope.EmitAliasesForBuffers(
                                cmds, { inB.Target.BufferTarget->GetNative() }, { RHIAccess::ShaderResourceStorage });
                        }
                        return true;
                    });
                    ok &= Check(rg.Compile(true, true), std::string("Sub-test 11 RenderGraph::Compile failed: ") + rg.GetError());

                    RHICommandBuffer cmd;
                    ok &= Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin() &&
                                transientScope.KeepAliveAll(cmd),
                                "Sub-test 11 CommandBuffer begin failed");
                    ok &= Check(rg.BeginPass("M26D11AliasPassA", cmd) && swRaster.RecordClearAndRaster(cmd),
                                "Sub-test 11 PassA record failed: " + rg.GetError());
                    ok &= Check(rg.BeginPass("M26D11AliasPassB", cmd) && swRasterB.RecordClearAndRaster(cmd),
                                "Sub-test 11 PassB record failed: " + rg.GetError());
                    rg.EndRecording();
                    if (!Check(cmd.End() && cmd.Submit() && device.WaitIdle(), "Sub-test 11 submit/wait failed")) {
                        transientScope.Abandon();
                        return;
                    }
                    swRaster.StampCompletion({});
                    swRasterB.StampCompletion({});
                    transientScope.MarkSubmitted({});

                    VisBufferSWRasterStats statsB{};
                    std::vector<uint64_t> pxB;
                    ok &= Check(swRasterB.ReadbackStats(statsB) && statsB.PixelsWritten > 0u &&
                                swRasterB.ReadbackVisBuffer64(inB.Target, pxB) && !pxB.empty(),
                                std::string(backendName) + " Sub-test 11 aliased VisBuffer64 passB produced invalid output");
                    swRasterB.Shutdown();
                };

                if (swRaster.SupportsImagePath()) {
                    runAliasGraph(true);
                }
                if (swRaster.SupportsBufferFallbackPath()) {
                    runAliasGraph(false);
                }
            }

            auto readbackTexBytes = [&](const RHI::RHITexture& tex,
                                        nri::PlaneBits planes,
                                        uint32_t bytesPerPixel,
                                        std::vector<uint8_t>& outBytes) -> bool {
                outBytes.clear();
                if (!device.WaitIdle()) return false;
                const uint32_t w = tex.GetWidth();
                const uint32_t h = tex.GetHeight();
                const uint32_t rowAlign = std::max<uint32_t>(
                    256u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
                const uint64_t rawRowBytes = static_cast<uint64_t>(w) * bytesPerPixel;
                const uint64_t rowPitch = (rawRowBytes + rowAlign - 1ull) & ~static_cast<uint64_t>(rowAlign - 1ull);
                const uint64_t slicePitch = rowPitch * h;

                RHIBufferDesc rbDesc{};
                rbDesc.Size = slicePitch;
                rbDesc.Usage = RHIBufferUsage::None;
                rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
                rbDesc.DebugName = "M26D12TexReadback";
                RHIBuffer rb;
                RHICommandBuffer cmd;
                if (!rb.Init(rbDesc) || !cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
                cmd.KeepAlive(tex.AcquireLease());
                cmd.KeepAlive(rb.AcquireLease());
                cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::CopySource);

                nri::TextureDataLayoutDesc dl{};
                dl.rowPitch = static_cast<uint32_t>(rowPitch);
                dl.slicePitch = static_cast<uint32_t>(slicePitch);
                nri::TextureRegionDesc region{};
                region.width = static_cast<nri::Dim_t>(w);
                region.height = static_cast<nri::Dim_t>(h);
                region.depth = 1u;
                region.planes = planes;
                cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
                if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

                const auto* src = static_cast<const uint8_t*>(rb.Map(0ull, slicePitch));
                if (!src) return false;
                outBytes.resize(static_cast<size_t>(rawRowBytes) * h);
                for (uint32_t y = 0u; y < h; ++y) {
                    std::memcpy(
                        outBytes.data() + static_cast<size_t>(y) * rawRowBytes,
                        src + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(rawRowBytes));
                }
                rb.Unmap();
                return true;
            };

            auto pixelCenterToNDC = [](float px, float py, uint32_t w, uint32_t h) -> glm::vec2 {
                return glm::vec2(
                    (px / static_cast<float>(w)) * 2.0f - 1.0f,
                    1.0f - (py / static_cast<float>(h)) * 2.0f);
            };

            auto makeCCWTri = [&](std::vector<RHI::RHIVertex3D>& verts,
                                  std::vector<uint32_t>& indices,
                                  float x0Px, float y0Px,
                                  float x1Px, float y1Px,
                                  float x2Px, float y2Px,
                                  float z,
                                  uint32_t w, uint32_t h) -> std::pair<uint32_t, int32_t> {
                const uint32_t baseIdx = static_cast<uint32_t>(indices.size());
                const int32_t baseVert = static_cast<int32_t>(verts.size());
                const glm::vec2 p0 = pixelCenterToNDC(x0Px, y0Px, w, h);
                const glm::vec2 p1 = pixelCenterToNDC(x1Px, y1Px, w, h);
                const glm::vec2 p2 = pixelCenterToNDC(x2Px, y2Px, w, h);
                for (const glm::vec2& p : { p0, p1, p2 }) {
                    RHI::RHIVertex3D v{};
                    v.Position = glm::vec3(p.x, p.y, z);
                    v.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                    v.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                    verts.push_back(v);
                }
                indices.push_back(0u);
                indices.push_back(1u);
                indices.push_back(2u);
                return { baseIdx, baseVert };
            };

            // =========================================================================
            // Sub-test 12 (M26-D1.2): Unified HW/SW VisBufferDepthExport (Image + Buffer)
            // =========================================================================
            {

                VisibilityBufferPass visPass;
                VisibilityBufferPassDesc vpDesc{};
                vpDesc.FrameSlotCount = 2u;
                vpDesc.MaxDrawRecords = 64u;
                vpDesc.DebugName = "M26D12VisPass";
                ok &= Check(visPass.Init(vpDesc) && visPass.IsStage1ExtractAvailable(),
                            std::string(backendName) + " Sub-test 12 VisibilityBufferPass::Init failed: " + visPass.GetDiagnostic());

                constexpr uint32_t kW = 64u;
                constexpr uint32_t kH = 64u;

                // Build clean isolated UnifiedGeometryArena with:
                // 0: HW quad [8..56, 8..56] at z=0.50 (2 CCW tris -> draw0)
                // 1: SW T_near covering (16, 16) at z=0.75 (closer -> SW wins under Reversed-Z)
                // 2: SW T_far  covering (40, 16) at z=0.25 (farther -> HW wins under Reversed-Z)
                // 3: SW T_sky  covering (4, 4)   at z=0.40 (over sky -> SW wins)
                std::vector<RHI::RHIVertex3D> geomVerts;
                std::vector<uint32_t> geomIndices;
                const uint32_t hwFirstIdx = static_cast<uint32_t>(geomIndices.size());
                const int32_t hwBaseVert = static_cast<int32_t>(geomVerts.size());
                {
                    const glm::vec2 bl = pixelCenterToNDC(8.0f, 56.0f, kW, kH);
                    const glm::vec2 br = pixelCenterToNDC(56.0f, 56.0f, kW, kH);
                    const glm::vec2 tl = pixelCenterToNDC(8.0f, 8.0f, kW, kH);
                    const glm::vec2 tr = pixelCenterToNDC(56.0f, 8.0f, kW, kH);
                    for (const glm::vec2& p : { bl, br, tl, tr }) {
                        RHI::RHIVertex3D v{};
                        v.Position = glm::vec3(p.x, p.y, 0.50f);
                        v.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                        v.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                        geomVerts.push_back(v);
                    }
                    geomIndices.insert(geomIndices.end(), { 0u, 1u, 2u, 1u, 3u, 2u });
                }
                const auto [nearFirstIdx, nearBaseVert] = makeCCWTri(
                    geomVerts, geomIndices, 12.0f, 24.0f, 26.0f, 24.0f, 12.0f, 10.0f, 0.75f, kW, kH);
                const auto [farFirstIdx, farBaseVert] = makeCCWTri(
                    geomVerts, geomIndices, 36.0f, 24.0f, 50.0f, 24.0f, 36.0f, 10.0f, 0.25f, kW, kH);
                const auto [skyFirstIdx, skyBaseVert] = makeCCWTri(
                    geomVerts, geomIndices, 1.0f, 8.0f, 10.0f, 8.0f, 1.0f, 0.0f, 0.40f, kW, kH);

                UnifiedGeometryArena subArena;
                ok &= Check(subArena.Init({ 2u * 1024u * 1024u, 2u * 1024u * 1024u }),
                            "Sub-test 12 UnifiedGeometryArena init failed");
                uint64_t offVerts = 0ull, offIndices = 0ull;
                ok &= Check(subArena.SuballocateAndUploadRaw(
                                geomVerts.data(), geomVerts.size() * sizeof(RHI::RHIVertex3D), offVerts) &&
                            subArena.SuballocateAndUploadRaw(
                                geomIndices.data(), geomIndices.size() * sizeof(uint32_t), offIndices),
                            "Sub-test 12 arena upload failed");
                const int32_t arenaVertBase = static_cast<int32_t>(offVerts / sizeof(RHI::RHIVertex3D));
                const uint32_t arenaIdxBase = static_cast<uint32_t>(offIndices / sizeof(uint32_t));

                GPUInstanceData idInst = MakeInstance(0ull, 0u, glm::vec3(-1.0f), glm::vec3(1.0f), glm::vec3(0.0f), 0.0f, 1u);
                idInst.ClusterAndReserved.w = 0x11u;
                std::vector<GPUInstanceData> subInstances = { idInst, idInst, idInst, idInst };
                subInstances[1].ClusterAndReserved.w = 0x22u;
                subInstances[2].ClusterAndReserved.w = 0x33u;
                subInstances[3].ClusterAndReserved.w = 0x44u;

                RHIBuffer subInstBuf;
                ok &= Check(subInstBuf.Init(RHIBufferDesc::Structured(
                                static_cast<uint32_t>(subInstances.size()), sizeof(GPUInstanceData), false,
                                RHIMemoryLocation::HostUpload, "M26D12Inst"),
                            subInstances.data()),
                            "Sub-test 12 instBuf init failed");

                std::vector<VisDrawRecord> drawRecs(4);
                drawRecs[0].InstanceIndex = 0u;
                drawRecs[0].ClusterIndex = UINT32_MAX;
                drawRecs[0].BaseIndex = arenaIdxBase + hwFirstIdx;
                drawRecs[0].BaseVertex = arenaVertBase + hwBaseVert;
                drawRecs[0].PartitionID = 1u;

                std::vector<GPUSelectedCluster> selClusters(4);
                auto fillSWCluster = [&](uint32_t slot, uint32_t firstIdx, int32_t baseVert) {
                    GPUSelectedCluster sc{};
                    sc.InstanceIndex = slot;
                    sc.ClusterIndex = UINT32_MAX;
                    sc.FirstIndex = arenaIdxBase + firstIdx;
                    sc.IndexCount = 3u;
                    sc.BaseVertex = arenaVertBase + baseVert;
                    sc.GeometryGeneration = 1u;
                    selClusters[slot] = sc;

                    VisDrawRecord dr{};
                    dr.InstanceIndex = slot;
                    dr.ClusterIndex = UINT32_MAX;
                    dr.BaseIndex = arenaIdxBase + firstIdx;
                    dr.BaseVertex = arenaVertBase + baseVert;
                    dr.PartitionID = slot + 1u;
                    drawRecs[slot] = dr;
                };
                fillSWCluster(1u, nearFirstIdx, nearBaseVert);
                fillSWCluster(2u, farFirstIdx, farBaseVert);
                fillSWCluster(3u, skyFirstIdx, skyBaseVert);

                RHIBuffer subSelBuf;
                ok &= Check(subSelBuf.Init(RHIBufferDesc::Structured(
                                static_cast<uint32_t>(selClusters.size()), sizeof(GPUSelectedCluster), false,
                                RHIMemoryLocation::HostUpload, "M26D12SelClusters"),
                            selClusters.data()),
                            "Sub-test 12 subSelBuf init failed");

                const std::array<uint32_t, 3> swQueueIndices = { 1u, 2u, 3u };
                RHIBuffer subQueueBuf;
                ok &= Check(subQueueBuf.Init(RHIBufferDesc::Structured(
                                3u, sizeof(uint32_t), false, RHIMemoryLocation::HostUpload, "M26D12SWQueue"),
                            swQueueIndices.data()),
                            "Sub-test 12 subQueueBuf init failed");

                GPUBVHDispatchArg dispArg{};
                dispArg.DispatchX = 3u;
                dispArg.DispatchY = 1u;
                dispArg.DispatchZ = 1u;
                dispArg.ActiveCount = 3u;
                RHIBuffer subArgBuf;
                {
                    RHIBufferDesc ad{};
                    ad.Size = sizeof(GPUBVHDispatchArg);
                    ad.StructureStride = sizeof(GPUBVHDispatchArg);
                    ad.Usage = RHIBufferUsage::ShaderResource | RHIBufferUsage::Argument;
                    ad.MemoryLocation = RHIMemoryLocation::HostUpload;
                    ad.DebugName = "M26D12SWArg";
                    ok &= Check(subArgBuf.Init(ad, &dispArg), "Sub-test 12 subArgBuf init failed");
                }

                auto runUnifiedDepthExport = [&](bool useBufFallback) {
                    RHITexture visTex;
                    auto visDesc = RHITextureDesc::RenderTarget2D(kW, kH, FromNRIFormat(RHI::ToNRIFormat(kVisBufferFormat)), "M26D12Vis");
                    visDesc.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
                    ok &= Check(visTex.Init(visDesc), "Sub-test 12 VisBuffer texture init failed");

                    RHITexture depthTex;
                    auto depthDesc = RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M26D12Depth");
                    depthDesc.Usage = RHITextureUsage::DepthStencil | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
                    ok &= Check(depthTex.Init(depthDesc), "Sub-test 12 SceneDepth texture init failed");

                    RHITexture swImg;
                    RHIBuffer swBuf;
                    if (useBufFallback) {
                        ok &= Check(swBuf.Init(VisBufferSWRasterizer::MakeTransientBufferDesc(kW, kH, "M26D12Vis64Buf")),
                                    "Sub-test 12 swBuf init failed");
                    } else {
                        ok &= Check(swImg.Init(VisBufferSWRasterizer::MakeTransientImageDesc(kW, kH, "M26D12Vis64Img")),
                                    "Sub-test 12 swImg init failed");
                    }

                    const glm::mat4 identityVP(1.0f);
                    ok &= Check(visPass.BeginFrame() &&
                                visPass.PrepareDrawData(identityVP, glm::vec3(0.0f, 0.0f, 1.0f), drawRecs, &subInstBuf),
                                "Sub-test 12 visPass prepare failed");

                    VisBufferSWDispatchInputs swIn{};
                    swIn.Target.Width = kW;
                    swIn.Target.Height = kH;
                    swIn.Target.UseBufferFallback = useBufFallback;
                    swIn.Target.ImageTarget = useBufFallback ? nullptr : &swImg;
                    swIn.Target.BufferTarget = useBufFallback ? &swBuf : nullptr;
                    swIn.ViewProjection = identityVP;
                    swIn.CameraPosition = glm::vec3(0.0f, 0.0f, 1.0f);
                    swIn.NearClip = 0.01f;
                    swIn.Instances = &subInstBuf;
                    swIn.SelectedClusters = &subSelBuf;
                    swIn.GeometryArena = subArena.GetBuffer();
                    swIn.SWClusterQueue = &subQueueBuf;
                    swIn.QueueDispatchArgs = &subArgBuf;
                    swIn.QueueDispatchArgsOffsetBytes = 0ull;
                    swIn.UseIndirectQueue = true;
                    swIn.ClusterCount = 3u;
                    ok &= Check(swRaster.Prepare(swIn), "Sub-test 12 swRaster.Prepare failed: " + swRaster.GetDiagnostic());

                    VisBufferDepthExportInputs expIn{};
                    expIn.Source64 = swIn.Target;
                    expIn.VisBuffer = &visTex;
                    expIn.SceneDepth = &depthTex;
                    expIn.DepthFormat = nri::Format::D32_SFLOAT;
                    ok &= Check(swRaster.PrepareDepthExport(expIn, false),
                                "Sub-test 12 swRaster.PrepareDepthExport failed: " + swRaster.GetDiagnostic());

                    RenderGraph rg;
                    const auto visRes = rg.Import("D12_VisBuffer", visTex.GetNative(), false);
                    const auto depthRes = rg.Import("D12_SceneDepth", depthTex.GetNative(), false);
                    const RenderGraph::Resource swRes = useBufFallback
                        ? UINT32_MAX
                        : rg.Import("D12_Vis64Img", swImg.GetNative(), false);

                    rg.AddPass("D12_HWRaster", {
                        { visRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                        { depthRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
                    });
                    ok &= Check(visPass.DeclareRasterReads(rg, "D12_HWRaster", *subArena.GetBuffer(), subInstBuf),
                                "Sub-test 12 DeclareRasterReads failed");

                    if (useBufFallback) {
                        rg.AddPass("D12_SWRaster", {});
                    } else {
                        rg.AddPass("D12_SWRaster", {
                            { swRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None }
                        });
                    }
                    ok &= Check(swRaster.DeclareClearAndRasterReads(rg, "D12_SWRaster", swIn),
                                "Sub-test 12 DeclareClearAndRasterReads failed");

                    ok &= Check(swRaster.DeclareDepthExportPass(
                                    rg, "D12_DepthExport", visRes, depthRes, swRes, expIn,
                                    { "D12_HWRaster", "D12_SWRaster" }),
                                "Sub-test 12 DeclareDepthExportPass failed");
                    ok &= Check(rg.Compile(true, true),
                                std::string(backendName) + " Sub-test 12 RenderGraph::Compile failed: " + rg.GetError());

                    RHICommandBuffer cmd;
                    ok &= Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(), "Sub-test 12 cmd begin failed");
                    ok &= Check(rg.BeginPass("D12_HWRaster", cmd), "Sub-test 12 BeginPass(HW) failed: " + rg.GetError());
                    {
                        nri::AttachmentDesc vc{};
                        vc.descriptor = visTex.GetRTV();
                        vc.loadOp = nri::LoadOp::CLEAR;
                        vc.storeOp = nri::StoreOp::STORE;
                        vc.clearValue.color.ui = { 0u, 0u, 0u, 0u };
                        nri::AttachmentDesc vd{};
                        vd.descriptor = depthTex.GetDSV();
                        vd.loadOp = nri::LoadOp::CLEAR;
                        vd.storeOp = nri::StoreOp::STORE;
                        vd.clearValue.depthStencil.depth = 0.0f;
                        nri::RenderingDesc rd{};
                        rd.colors = &vc;
                        rd.colorNum = 1u;
                        rd.depth = vd;
                        cmd.BeginRendering(rd);
                        ok &= Check(subArena.BindVertexAndIndexBuffers(cmd), "Sub-test 12 arena bind failed");
                        const VisRasterDrawItem hwItem{ 6u, 1u, arenaIdxBase + hwFirstIdx, arenaVertBase + hwBaseVert, 0u, CullMode::Back, false };
                        ok &= Check(visPass.RecordRasterDraws(cmd, nri::Format::D32_SFLOAT, { &hwItem, 1 }, kW, kH),
                                    "Sub-test 12 RecordRasterDraws failed");
                        cmd.EndRendering();
                    }
                    ok &= Check(rg.BeginPass("D12_SWRaster", cmd) && swRaster.RecordClearAndRaster(cmd),
                                "Sub-test 12 SW raster record failed: " + rg.GetError());
                    ok &= Check(rg.BeginPass("D12_DepthExport", cmd) && swRaster.RecordDepthExport(cmd, expIn, true),
                                "Sub-test 12 DepthExport record failed: " + rg.GetError());
                    rg.EndRecording();
                    ok &= Check(cmd.End() && cmd.Submit() && device.WaitIdle(), "Sub-test 12 submit/wait failed");
                    swRaster.StampCompletion({});
                    visPass.StampCompletion({});

                    std::vector<uint8_t> visBytes, depthBytes;
                    ok &= Check(readbackTexBytes(visTex, nri::PlaneBits::ALL, 4u, visBytes) &&
                                readbackTexBytes(depthTex, nri::PlaneBits::DEPTH, 4u, depthBytes),
                                std::string(backendName) + " Sub-test 12 VisBuffer/SceneDepth readback failed");
                    if (visBytes.size() == kW * kH * 4u && depthBytes.size() == kW * kH * 4u) {
                        const auto* visPx = reinterpret_cast<const uint32_t*>(visBytes.data());
                        const auto* depthPx = reinterpret_cast<const float*>(depthBytes.data());
                        auto pxIdx = [&](uint32_t x, uint32_t y) { return static_cast<size_t>(y) * kW + x; };

                        // Region 1: T_near (16, 16) -> SW (drawPlus1 == 2) must win at z=0.75
                        ok &= Check((visPx[pxIdx(16u, 16u)] >> 7u) == 2u && std::abs(depthPx[pxIdx(16u, 16u)] - 0.75f) < 1e-3f,
                                    std::string(backendName) + " Sub-test 12 (buf=" + (useBufFallback ? "1" : "0") +
                                    ") T_near mismatch (visDraw=" + std::to_string(visPx[pxIdx(16u, 16u)] >> 7u) +
                                    ", z=" + std::to_string(depthPx[pxIdx(16u, 16u)]) + ")");
                        // Region 2: T_far (40, 16) -> HW (drawPlus1 == 1) must win at z=0.50
                        ok &= Check((visPx[pxIdx(40u, 16u)] >> 7u) == 1u && std::abs(depthPx[pxIdx(40u, 16u)] - 0.50f) < 1e-3f,
                                    std::string(backendName) + " Sub-test 12 (buf=" + (useBufFallback ? "1" : "0") +
                                    ") T_far mismatch (visDraw=" + std::to_string(visPx[pxIdx(40u, 16u)] >> 7u) +
                                    ", z=" + std::to_string(depthPx[pxIdx(40u, 16u)]) + ")");
                        // Region 3: T_sky (4, 4) -> SW (drawPlus1 == 4) must win at z=0.40
                        ok &= Check((visPx[pxIdx(4u, 4u)] >> 7u) == 4u && std::abs(depthPx[pxIdx(4u, 4u)] - 0.40f) < 1e-3f,
                                    std::string(backendName) + " Sub-test 12 (buf=" + (useBufFallback ? "1" : "0") +
                                    ") T_sky mismatch (visDraw=" + std::to_string(visPx[pxIdx(4u, 4u)] >> 7u) +
                                    ", z=" + std::to_string(depthPx[pxIdx(4u, 4u)]) + ")");
                        // Region 4: Untouched HW pixel (30, 40) -> HW (drawPlus1 == 1) at z=0.50
                        ok &= Check((visPx[pxIdx(30u, 40u)] >> 7u) == 1u && std::abs(depthPx[pxIdx(30u, 40u)] - 0.50f) < 1e-3f,
                                    std::string(backendName) + " Sub-test 12 untouched HW pixel mismatch");
                        // Region 5: Untouched Sky pixel (60, 60) -> VisID == 0, depth == 0.0
                        ok &= Check(visPx[pxIdx(60u, 60u)] == 0u && std::abs(depthPx[pxIdx(60u, 60u)] - 0.0f) < 1e-3f,
                                    std::string(backendName) + " Sub-test 12 untouched Sky pixel mismatch");
                    }

                    // =========================================================================
                    // Sub-test 13 Part A (only on first path): Hardware SceneDepth Forward Quad Arbitration
                    // =========================================================================
                    if (useBufFallback == (!swRaster.SupportsImagePath())) {
                        auto& compiler = RHI::RHIShaderCompiler::Get();
                        if (compiler.IsDXCFallbackAllowed()) compiler.Init();
                        const auto shaderFmt = (backend == RHIType::Vulkan) ? RHI::RHIShaderFormat::SPIRV : RHI::RHIShaderFormat::DXIL;
                        const std::string fwdSrc = R"(
struct VSOut { float4 Pos : SV_Position; };
VSOut VSMain(uint vid : SV_VertexID) {
    float2 uv = float2((vid << 1u) & 2u, vid & 2u);
    VSOut o;
    o.Pos = float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.60f, 1.0f);
    return o;
}
float4 PSMain() : SV_Target0 { return float4(0.0f, 1.0f, 0.0f, 1.0f); }
)";
                        RHI::RHIShaderCompileDesc cdVS{};
                        cdVS.Source = fwdSrc;
                        cdVS.SourcePath = "M26D12ForwardArbitration.hlsl";
                        cdVS.EntryPoint = "VSMain";
                        cdVS.Stage = RHI::RHIShaderStage::Vertex;
                        cdVS.Format = shaderFmt;
                        cdVS.ShaderModel = "6_0";
                        cdVS.HLSLVersion = "2021";
                        cdVS.EnableVulkanDXLayout = true;
                        cdVS.VulkanTargetEnv = "vulkan1.3";
                        RHI::RHIShaderCompileDesc cdPS = cdVS;
                        cdPS.EntryPoint = "PSMain";
                        cdPS.Stage = RHI::RHIShaderStage::Fragment;

                        const auto resVS = compiler.Compile(cdVS);
                        const auto resPS = compiler.Compile(cdPS);
                        ok &= Check(resVS.Success && resPS.Success, "Sub-test 13A inline forward shader compile failed");

                        RHI::RHIPipelineLayout fwdLayout;
                        nri::PipelineLayoutDesc pl{};
                        pl.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
                        ok &= Check(fwdLayout.Init(pl), "Sub-test 13A fwdLayout init failed");

                        RHI::RHIGraphicsPipelineDesc gfx{};
                        gfx.Layout = &fwdLayout;
                        gfx.Shaders = { resVS.Bytecode, resPS.Bytecode };
                        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
                        gfx.Rasterizer.CullMode = nri::CullMode::NONE;
                        gfx.DepthStencil.DepthTestEnable = true;
                        gfx.DepthStencil.DepthWriteEnable = true;
                        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
                        gfx.DepthStencil.DepthStencilFormat = nri::Format::D32_SFLOAT;
                        gfx.ColorAttachments = { RHI::RHIBlendAttachmentDesc::Opaque() };
                        gfx.ColorAttachmentFormats = { nri::Format::RGBA8_UNORM };
                        nri::Pipeline* fwdPSO = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
                        ok &= Check(fwdPSO != nullptr, "Sub-test 13A fwdPSO failed");

                        RHITexture colorTex;
                        auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M26D13AColor");
                        colDesc.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::CopySource;
                        ok &= Check(colorTex.Init(colDesc), "Sub-test 13A colorTex init failed");

                        RHICommandBuffer cmd;
                        ok &= Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(), "Sub-test 13A cmd begin failed");
                        cmd.KeepAlive(colorTex.AcquireLease());
                        cmd.KeepAlive(depthTex.AcquireLease());
                        cmd.TransitionTexture(colorTex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
                        cmd.TransitionTexture(depthTex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::DepthStencilWrite);

                        nri::AttachmentDesc cc{};
                        cc.descriptor = colorTex.GetRTV();
                        cc.loadOp = nri::LoadOp::CLEAR;
                        cc.storeOp = nri::StoreOp::STORE;
                        cc.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 1.0f };
                        nri::AttachmentDesc cd{};
                        cd.descriptor = depthTex.GetDSV();
                        cd.loadOp = nri::LoadOp::LOAD;
                        cd.storeOp = nri::StoreOp::STORE;
                        nri::RenderingDesc rd{};
                        rd.colors = &cc;
                        rd.colorNum = 1u;
                        rd.depth = cd;
                        cmd.BeginRendering(rd);
                        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, fwdLayout);
                        cmd.SetPipeline(fwdPSO);
                        cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f });
                        cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(kW), static_cast<nri::Dim_t>(kH) });
                        cmd.Draw(3u, 1u, 0u, 0u);
                        cmd.EndRendering();
                        ok &= Check(cmd.End() && cmd.Submit() && device.WaitIdle(), "Sub-test 13A submit failed");

                        std::vector<uint8_t> colBytes;
                        ok &= Check(readbackTexBytes(colorTex, nri::PlaneBits::ALL, 4u, colBytes), "Sub-test 13A color readback failed");
                        if (colBytes.size() == kW * kH * 4u) {
                            auto pxRGBA = [&](uint32_t x, uint32_t y) {
                                const size_t o = (static_cast<size_t>(y) * kW + x) * 4u;
                                return std::array<uint8_t, 4>{ colBytes[o], colBytes[o + 1], colBytes[o + 2], colBytes[o + 3] };
                            };
                            const auto pNear = pxRGBA(16u, 16u); // SW depth 0.75 > 0.60 -> occluded (remains black)
                            const auto pSky  = pxRGBA(4u, 4u);   // SW depth 0.40 < 0.60 -> passes (turns green)
                            ok &= Check(pNear[0] == 0u && pNear[1] == 0u && pNear[2] == 0u,
                                        std::string(backendName) + " Sub-test 13A SW pixel z=0.75 must occlude Forward z=0.60");
                            ok &= Check(pSky[0] == 0u && pSky[1] >= 250u && pSky[2] == 0u,
                                        std::string(backendName) + " Sub-test 13A Forward z=0.60 must win over SW z=0.40");
                        }
                    }
                };

                if (swRaster.SupportsImagePath()) {
                    runUnifiedDepthExport(false);
                }
                if (swRaster.SupportsBufferFallbackPath()) {
                    runUnifiedDepthExport(true);
                }

                // =====================================================================
                // Sub-test 13 Part B: Quantized CDGQ v2 SW Raster + VisBufferStage1Extract
                // =====================================================================
                {
                    KiteMeshSource srcQ{};
                    srcQ.Name = "M26D13BQuantizedTri";
                    srcQ.Vertices = {
                        glm::vec3(-0.90f, -0.90f, 0.30f),
                        glm::vec3(-0.20f, -0.90f, 0.30f),
                        glm::vec3(-0.90f, -0.20f, 0.30f)
                    };
                    srcQ.Normals = {
                        glm::vec3(0.0f, 0.0f, 1.0f),
                        glm::vec3(0.0f, 0.0f, 1.0f),
                        glm::vec3(0.0f, 0.0f, 1.0f)
                    };
                    srcQ.UVs = { glm::vec2(0.0f), glm::vec2(1.0f, 0.0f), glm::vec2(0.0f, 1.0f) };
                    srcQ.Indices = { 0u, 1u, 2u };
                    const auto qBuild = StaticClusterDAGBuilder::Build(srcQ, {}, { { 0u, 0u, 3u } });
                    std::string qErr;
                    std::vector<uint8_t> qBlob;
                    ok &= Check(qBuild.Success && !qBuild.Data.QuantizedClusterHeaders.empty() &&
                                StaticClusterDAGBuilder::PackQuantizedClusterPayload(qBuild.Data, qBlob, &qErr),
                                "Sub-test 13B PackQuantizedClusterPayload failed: " + qErr);

                    std::vector<RHI::RHIVertex3D> bVerts;
                    std::vector<uint32_t> bIndices;
                    // HW v1 triangle covering [36..56, 36..56] at z=0.50 (sample (42, 42))
                    const auto [hwBIdx, hwBVert] = makeCCWTri(
                        bVerts, bIndices, 34.0f, 56.0f, 58.0f, 56.0f, 34.0f, 32.0f, 0.50f, kW, kH);
                    // SW v1 triangle covering [36..56, 8..28] at z=0.25 (sample (42, 14))
                    const auto [swBIdx, swBVert] = makeCCWTri(
                        bVerts, bIndices, 34.0f, 26.0f, 58.0f, 26.0f, 34.0f, 2.0f, 0.25f, kW, kH);

                    UnifiedGeometryArena qArena;
                    ok &= Check(qArena.Init({ 1024u * 1024u, 1024u * 1024u }), "Sub-test 13B qArena init failed");
                    uint64_t offBV = 0ull, offBI = 0ull, offQ = 0ull;
                    ok &= Check(qArena.SuballocateAndUploadRaw(bVerts.data(), bVerts.size() * sizeof(RHI::RHIVertex3D), offBV) &&
                                qArena.SuballocateAndUploadRaw(bIndices.data(), bIndices.size() * sizeof(uint32_t), offBI) &&
                                qArena.SuballocateAndUploadRaw(qBlob.data(), qBlob.size(), offQ),
                                "Sub-test 13B qArena upload failed");
                    const int32_t qArenaVertBase = static_cast<int32_t>(offBV / sizeof(RHI::RHIVertex3D));
                    const uint32_t qArenaIdxBase = static_cast<uint32_t>(offBI / sizeof(uint32_t));

                    std::vector<VisDrawRecord> qDraws(3);
                    qDraws[0].InstanceIndex = 0u;
                    qDraws[0].ClusterIndex = UINT32_MAX;
                    qDraws[0].BaseIndex = qArenaIdxBase + hwBIdx;
                    qDraws[0].BaseVertex = qArenaVertBase + hwBVert;
                    qDraws[0].PartitionID = 1u;

                    qDraws[1].InstanceIndex = 1u;
                    qDraws[1].ClusterIndex = UINT32_MAX;
                    qDraws[1].BaseIndex = qArenaIdxBase + swBIdx;
                    qDraws[1].BaseVertex = qArenaVertBase + swBVert;
                    qDraws[1].PartitionID = 2u;

                    qDraws[2].InstanceIndex = 2u;
                    qDraws[2].ClusterIndex = 0u;
                    qDraws[2].BaseIndex = static_cast<uint32_t>(offQ);
                    qDraws[2].BaseVertex = 0;
                    qDraws[2].MaterialFlags = kVisMaterialFlagQuantizedCDAG;
                    qDraws[2].PartitionID = 3u;

                    std::vector<GPUSelectedCluster> qSel(3);
                    qSel[1].InstanceIndex = 1u;
                    qSel[1].ClusterIndex = UINT32_MAX;
                    qSel[1].FirstIndex = qArenaIdxBase + swBIdx;
                    qSel[1].IndexCount = 3u;
                    qSel[1].BaseVertex = qArenaVertBase + swBVert;
                    qSel[1].GeometryGeneration = 1u;

                    qSel[2].InstanceIndex = 2u;
                    qSel[2].ClusterIndex = 0u;
                    qSel[2].FirstIndex = static_cast<uint32_t>(offQ);
                    qSel[2].IndexCount = 3u;
                    qSel[2].Flags = kSelectedClusterFlagQuantizedCDAG | kSelectedClusterFlagSWRaster;
                    qSel[2].GeometryGeneration = 1u;

                    RHIBuffer qSelBuf, qQueueBuf, qArgBuf;
                    const std::array<uint32_t, 2> qQueue = { 1u, 2u };
                    GPUBVHDispatchArg qArg{};
                    qArg.DispatchX = 2u; qArg.DispatchY = 1u; qArg.DispatchZ = 1u; qArg.ActiveCount = 2u;
                    RHIBufferDesc qArgDesc{};
                    qArgDesc.Size = sizeof(GPUBVHDispatchArg);
                    qArgDesc.StructureStride = sizeof(GPUBVHDispatchArg);
                    qArgDesc.Usage = RHIBufferUsage::ShaderResource | RHIBufferUsage::Argument;
                    qArgDesc.MemoryLocation = RHIMemoryLocation::HostUpload;
                    ok &= Check(qSelBuf.Init(RHIBufferDesc::Structured(3u, sizeof(GPUSelectedCluster), false, RHIMemoryLocation::HostUpload, "M26D13BSel"), qSel.data()) &&
                                qQueueBuf.Init(RHIBufferDesc::Structured(2u, sizeof(uint32_t), false, RHIMemoryLocation::HostUpload, "M26D13BQueue"), qQueue.data()) &&
                                qArgBuf.Init(qArgDesc, &qArg),
                                "Sub-test 13B SW buffers init failed");

                    RHITexture qVis, qDepth, qNorm, qMask, qSwImg;
                    RHIBuffer qSwBuf;
                    const bool qUseBuf = swRaster.UsesBufferFallbackByDefault();
                    auto visD = RHITextureDesc::RenderTarget2D(kW, kH, FromNRIFormat(RHI::ToNRIFormat(kVisBufferFormat)), "M26D13BVis");
                    visD.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
                    auto depthD = RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M26D13BDepth");
                    depthD.Usage = RHITextureUsage::DepthStencil | RHITextureUsage::ShaderResource;
                    auto normD = RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "M26D13BNorm");
                    normD.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
                    auto maskD = RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::R32_UINT, "M26D13BMask");
                    maskD.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
                    ok &= Check(qVis.Init(visD) && qDepth.Init(depthD) && qNorm.Init(normD) && qMask.Init(maskD),
                                "Sub-test 13B Stage1 target init failed");
                    if (qUseBuf) {
                        ok &= Check(qSwBuf.Init(VisBufferSWRasterizer::MakeTransientBufferDesc(kW, kH, "M26D13BVis64Buf")), "Sub-test 13B swBuf init failed");
                    } else {
                        ok &= Check(qSwImg.Init(VisBufferSWRasterizer::MakeTransientImageDesc(kW, kH, "M26D13BVis64Img")), "Sub-test 13B swImg init failed");
                    }

                    const glm::mat4 identityVP(1.0f);
                    ok &= Check(visPass.BeginFrame() &&
                                visPass.PrepareDrawData(identityVP, glm::vec3(0.0f, 0.0f, 1.0f), qDraws, &subInstBuf),
                                "Sub-test 13B visPass prepare failed");

                    VisBufferSWDispatchInputs qSwIn{};
                    qSwIn.Target.Width = kW;
                    qSwIn.Target.Height = kH;
                    qSwIn.Target.UseBufferFallback = qUseBuf;
                    qSwIn.Target.ImageTarget = qUseBuf ? nullptr : &qSwImg;
                    qSwIn.Target.BufferTarget = qUseBuf ? &qSwBuf : nullptr;
                    qSwIn.ViewProjection = identityVP;
                    qSwIn.CameraPosition = glm::vec3(0.0f, 0.0f, 1.0f);
                    qSwIn.NearClip = 0.01f;
                    qSwIn.Instances = &subInstBuf;
                    qSwIn.SelectedClusters = &qSelBuf;
                    qSwIn.GeometryArena = qArena.GetBuffer();
                    qSwIn.SWClusterQueue = &qQueueBuf;
                    qSwIn.QueueDispatchArgs = &qArgBuf;
                    qSwIn.QueueDispatchArgsOffsetBytes = 0ull;
                    qSwIn.UseIndirectQueue = true;
                    qSwIn.ClusterCount = 2u;
                    ok &= Check(swRaster.Prepare(qSwIn), "Sub-test 13B swRaster.Prepare failed");

                    VisBufferDepthExportInputs qExpIn{};
                    qExpIn.Source64 = qSwIn.Target;
                    qExpIn.VisBuffer = &qVis;
                    qExpIn.SceneDepth = &qDepth;
                    qExpIn.DepthFormat = nri::Format::D32_SFLOAT;
                    ok &= Check(swRaster.PrepareDepthExport(qExpIn, false), "Sub-test 13B PrepareDepthExport failed");

                    VisStage1ExtractDispatchInputs s1In{};
                    s1In.ViewProjection = identityVP;
                    s1In.Width = kW;
                    s1In.Height = kH;
                    s1In.DrawRecordCount = static_cast<uint32_t>(qDraws.size());
                    s1In.VisBuffer = &qVis;
                    s1In.GeometryArena = qArena.GetBuffer();
                    s1In.Instances = &subInstBuf;
                    s1In.OutReceiverGeometricNormal = &qNorm;
                    s1In.OutReceiverLayerMask = &qMask;

                    RenderGraph rg;
                    const auto vRes = rg.Import("D13B_Vis", qVis.GetNative(), false);
                    const auto dRes = rg.Import("D13B_Depth", qDepth.GetNative(), false);
                    const auto swRes = qUseBuf ? UINT32_MAX : rg.Import("D13B_Vis64", qSwImg.GetNative(), false);
                    const auto nRes = rg.Import("D13B_Norm", qNorm.GetNative(), false);
                    const auto mRes = rg.Import("D13B_Mask", qMask.GetNative(), false);

                    rg.AddPass("D13B_HWRaster", {
                        { vRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                        { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
                    });
                    ok &= Check(visPass.DeclareRasterReads(rg, "D13B_HWRaster", *qArena.GetBuffer(), subInstBuf),
                                "Sub-test 13B DeclareRasterReads failed");

                    rg.AddPass("D13B_SWRaster", qUseBuf
                        ? std::vector<RenderGraph::Use>{}
                        : std::vector<RenderGraph::Use>{ { swRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None } });
                    ok &= Check(swRaster.DeclareClearAndRasterReads(rg, "D13B_SWRaster", qSwIn),
                                "Sub-test 13B DeclareClearAndRasterReads failed");

                    ok &= Check(swRaster.DeclareDepthExportPass(rg, "D13B_DepthExport", vRes, dRes, swRes, qExpIn, { "D13B_HWRaster", "D13B_SWRaster" }),
                                "Sub-test 13B DeclareDepthExportPass failed");

                    rg.AddPass("D13B_Stage1Extract", {
                        { vRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
                        { nRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
                        { mRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None }
                    }, { "D13B_DepthExport" });
                    ok &= Check(visPass.DeclareStage1ExtractReads(rg, "D13B_Stage1Extract", s1In),
                                "Sub-test 13B DeclareStage1ExtractReads failed");
                    ok &= Check(rg.Compile(true, true),
                                std::string(backendName) + " Sub-test 13B RenderGraph::Compile failed: " + rg.GetError());

                    RHICommandBuffer cmd;
                    ok &= Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(), "Sub-test 13B cmd begin failed");
                    ok &= Check(rg.BeginPass("D13B_HWRaster", cmd), "Sub-test 13B BeginPass(HW) failed");
                    {
                        nri::AttachmentDesc vc{};
                        vc.descriptor = qVis.GetRTV(); vc.loadOp = nri::LoadOp::CLEAR; vc.storeOp = nri::StoreOp::STORE;
                        vc.clearValue.color.ui = { 0u, 0u, 0u, 0u };
                        nri::AttachmentDesc vd{};
                        vd.descriptor = qDepth.GetDSV(); vd.loadOp = nri::LoadOp::CLEAR; vd.storeOp = nri::StoreOp::STORE;
                        vd.clearValue.depthStencil.depth = 0.0f;
                        nri::RenderingDesc rd{};
                        rd.colors = &vc; rd.colorNum = 1u; rd.depth = vd;
                        cmd.BeginRendering(rd);
                        ok &= Check(qArena.BindVertexAndIndexBuffers(cmd), "Sub-test 13B arena bind failed");
                        const VisRasterDrawItem hwItem{ 3u, 1u, qArenaIdxBase + hwBIdx, qArenaVertBase + hwBVert, 0u, CullMode::Back, false };
                        ok &= Check(visPass.RecordRasterDraws(cmd, nri::Format::D32_SFLOAT, { &hwItem, 1 }, kW, kH),
                                    "Sub-test 13B RecordRasterDraws failed");
                        cmd.EndRendering();
                    }
                    ok &= Check(rg.BeginPass("D13B_SWRaster", cmd) && swRaster.RecordClearAndRaster(cmd),
                                "Sub-test 13B SW raster record failed");
                    ok &= Check(rg.BeginPass("D13B_DepthExport", cmd) && swRaster.RecordDepthExport(cmd, qExpIn, true),
                                "Sub-test 13B DepthExport record failed");
                    ok &= Check(rg.BeginPass("D13B_Stage1Extract", cmd) && visPass.RecordStage1Extract(cmd, s1In),
                                "Sub-test 13B Stage1Extract record failed: " + rg.GetError());
                    rg.EndRecording();
                    ok &= Check(cmd.End() && cmd.Submit() && device.WaitIdle(), "Sub-test 13B submit failed");
                    swRaster.StampCompletion({});
                    visPass.StampCompletion({});

                    std::vector<uint8_t> normBytes, maskBytes;
                    ok &= Check(readbackTexBytes(qNorm, nri::PlaneBits::ALL, 8u, normBytes) &&
                                readbackTexBytes(qMask, nri::PlaneBits::ALL, 4u, maskBytes),
                                "Sub-test 13B Stage1Extract readback failed");

                    auto halfToFloat = [](uint16_t h) -> float {
                        const uint32_t sign = (static_cast<uint32_t>(h & 0x8000u)) << 16u;
                        const uint32_t exp = (h >> 10u) & 0x1Fu;
                        const uint32_t mant = h & 0x3FFu;
                        uint32_t fBits = 0u;
                        if (exp == 0u) {
                            if (mant != 0u) {
                                uint32_t m = mant;
                                int e = -14;
                                while ((m & 0x400u) == 0u) { m <<= 1u; --e; }
                                m &= 0x3FFu;
                                fBits = sign | (static_cast<uint32_t>(e + 127) << 23u) | (m << 13u);
                            } else {
                                fBits = sign;
                            }
                        } else if (exp == 31u) {
                            fBits = sign | 0x7F800000u | (mant << 13u);
                        } else {
                            fBits = sign | ((exp + 112u) << 23u) | (mant << 13u);
                        }
                        float outF = 0.0f;
                        std::memcpy(&outF, &fBits, sizeof(float));
                        return outF;
                    };

                    if (normBytes.size() == kW * kH * 8u && maskBytes.size() == kW * kH * 4u) {
                        const auto* maskPx = reinterpret_cast<const uint32_t*>(maskBytes.data());
                        const auto* normPx = reinterpret_cast<const uint16_t*>(normBytes.data());
                        auto checkPixel = [&](uint32_t x, uint32_t y, uint32_t expectedMask, const char* label) {
                            const size_t idx = static_cast<size_t>(y) * kW + x;
                            const glm::vec3 nrm(
                                halfToFloat(normPx[idx * 4u + 0u]),
                                halfToFloat(normPx[idx * 4u + 1u]),
                                halfToFloat(normPx[idx * 4u + 2u]));
                            const float validW = halfToFloat(normPx[idx * 4u + 3u]);
                            ok &= Check(maskPx[idx] == expectedMask,
                                        std::string(backendName) + " Sub-test 13B " + label + " DecalReceiverMask mismatch (got=" +
                                        std::to_string(maskPx[idx]) + ", exp=" + std::to_string(expectedMask) + ")");
                            if (expectedMask != 0u) {
                                ok &= Check(validW > 0.5f && std::abs(nrm.x) < 0.08f && std::abs(nrm.y) < 0.08f && nrm.z > 0.95f,
                                            std::string(backendName) + " Sub-test 13B " + label + " decoded normal mismatch (" +
                                            std::to_string(nrm.x) + "," + std::to_string(nrm.y) + "," + std::to_string(nrm.z) + ")");
                            }
                        };
                        checkPixel(42u, 42u, 0x11u, "HW_v1");
                        checkPixel(42u, 14u, 0x22u, "SW_v1");
                        checkPixel(9u,  54u, 0x33u, "SW_CDGQ_v2");
                        checkPixel(4u,  4u,  0x00u, "EmptySky");
                    }
                }

                visPass.Shutdown();
            }

            // =========================================================================
            // Sub-test 14 (M26-D1.2): Post-M28 M23/M24 Pass Ordering Contract Enforcement
            // =========================================================================
            {
                EffectiveViewRouteDecision route{};
                route.VisibilityBufferActive = true;
                route.ReceiverSurfacePrepRequired = true;
                route.SharedDepthForwardArbitrationRequired = true;
                route.DecalRoute = EffectiveDecalRoute::NativeDBuffer;

                std::string contractErr;
                using M23Pass = M23GraphContract::M23PassKind;
                const std::vector<M23Pass> validM23 = {
                    M23Pass::InstanceUploadAndAdmission,
                    M23Pass::ClusterCutAndPhase1Cull,
                    M23Pass::Phase1VisibilityRaster,
                    M23Pass::BuildConservativeHiZ,
                    M23Pass::Phase2RetestDeferred,
                    M23Pass::Phase2VisibilityRaster,
                    M23Pass::SoftwareVisibilityRaster,
                    M23Pass::VisibilityDepthExport,
                    M23Pass::ForwardFallbackAndSkeletalCoverage,
                    M23Pass::ReceiverSurfacePrep,
                    M23Pass::VisibilityResolve
                };
                ok &= Check(M23GraphContract::ValidateHybridPassOrder(validM23, route, contractErr),
                            "Sub-test 14 valid M23 order rejected: " + contractErr);

                const std::vector<M23Pass> badM23 = {
                    M23Pass::InstanceUploadAndAdmission,
                    M23Pass::ClusterCutAndPhase1Cull,
                    M23Pass::Phase1VisibilityRaster,
                    M23Pass::BuildConservativeHiZ,
                    M23Pass::Phase2RetestDeferred,
                    M23Pass::Phase2VisibilityRaster,
                    M23Pass::SoftwareVisibilityRaster,
                    M23Pass::ForwardFallbackAndSkeletalCoverage,
                    M23Pass::VisibilityDepthExport,
                    M23Pass::ReceiverSurfacePrep,
                    M23Pass::VisibilityResolve
                };
                ok &= Check(!M23GraphContract::ValidateHybridPassOrder(badM23, route, contractErr),
                            "Sub-test 14 must reject VisibilityDepthExport placed after ForwardFallbackAndSkeletalCoverage");

                using M28Pass = M23GraphContract::M28PassKind;
                const std::vector<M28Pass> validM28 = {
                    M28Pass::VisibilityDepthExport,
                    M28Pass::Stage1VisExtract,
                    M28Pass::PreOpaqueReceiverPrep,
                    M28Pass::GTAO,
                    M28Pass::DecalTileCull,
                    M28Pass::DecalProject,
                    M28Pass::ForwardOpaque,
                    M28Pass::VisMaterialEvaluate,
                    M28Pass::VisDeferredLighting
                };
                ok &= Check(M23GraphContract::ValidateM28PassOrder(validM28, route, contractErr),
                            "Sub-test 14 valid M28 order rejected: " + contractErr);

                for (size_t insertPos = 1u; insertPos <= 5u; ++insertPos) {
                    std::vector<M28Pass> badM28 = {
                        M28Pass::Stage1VisExtract,
                        M28Pass::PreOpaqueReceiverPrep,
                        M28Pass::GTAO,
                        M28Pass::DecalTileCull,
                        M28Pass::DecalProject,
                        M28Pass::ForwardOpaque,
                        M28Pass::VisMaterialEvaluate,
                        M28Pass::VisDeferredLighting
                    };
                    badM28.insert(badM28.begin() + static_cast<ptrdiff_t>(insertPos), M28Pass::VisibilityDepthExport);
                    ok &= Check(!M23GraphContract::ValidateM28PassOrder(badM28, route, contractErr),
                                "Sub-test 14 must reject M28 VisibilityDepthExport placed after Stage1/PreOpaque/GTAO/Decals");
                }
            }

            // =========================================================================
            // Sub-test 15 (M26-D2.1): Watertight Zero-Hole Shared Edges & HW-vs-SW Parity (256x256)
            // =========================================================================
            {
                constexpr uint32_t kPW = 256u;
                constexpr uint32_t kPH = 256u;
                constexpr uint32_t kPatchesXY = 8u;
                constexpr uint32_t kQuadsPerPatch = 7u; // 8x8 = 64 verts, 7*7*2 = 98 tris <= cluster limit
                constexpr uint32_t kClusterCount = kPatchesXY * kPatchesXY;
                constexpr uint32_t kGridQuads = kPatchesXY * kQuadsPerPatch; // 56x56 quads = 6272 tris

                std::vector<RHI::RHIVertex3D> pVerts;
                std::vector<uint32_t> pIndices;
                std::vector<VisDrawRecord> pDraws(kClusterCount);
                std::vector<GPUSelectedCluster> pSel(kClusterCount);
                std::vector<VisRasterDrawItem> pHWItems(kClusterCount);

                for (uint32_t cy = 0u; cy < kPatchesXY; ++cy) {
                    for (uint32_t cx = 0u; cx < kPatchesXY; ++cx) {
                        const uint32_t cIdx = cy * kPatchesXY + cx;
                        const int32_t baseV = static_cast<int32_t>(pVerts.size());
                        const uint32_t baseI = static_cast<uint32_t>(pIndices.size());

                        for (uint32_t ly = 0u; ly <= kQuadsPerPatch; ++ly) {
                            const uint32_t gy = cy * kQuadsPerPatch + ly;
                            const float v = static_cast<float>(gy) / static_cast<float>(kGridQuads);
                            const float ndcY = -0.85f + v * 1.70f;
                            for (uint32_t lx = 0u; lx <= kQuadsPerPatch; ++lx) {
                                const uint32_t gx = cx * kQuadsPerPatch + lx;
                                const float u = static_cast<float>(gx) / static_cast<float>(kGridQuads);
                                const float ndcX = -0.85f + u * 1.70f;
                                const float z = 0.35f + 0.08f * std::sin(ndcX * 4.0f) * std::cos(ndcY * 4.0f);
                                RHI::RHIVertex3D vert{};
                                vert.Position = glm::vec3(ndcX, ndcY, z);
                                vert.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                                vert.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                                vert.TexCoord = glm::vec2(u, v);
                                pVerts.push_back(vert);
                            }
                        }

                        const uint32_t stride = kQuadsPerPatch + 1u;
                        for (uint32_t ly = 0u; ly < kQuadsPerPatch; ++ly) {
                            for (uint32_t lx = 0u; lx < kQuadsPerPatch; ++lx) {
                                const uint32_t i00 = ly * stride + lx;
                                const uint32_t i10 = i00 + 1u;
                                const uint32_t i01 = i00 + stride;
                                const uint32_t i11 = i01 + 1u;
                                pIndices.push_back(i00); pIndices.push_back(i10); pIndices.push_back(i01);
                                pIndices.push_back(i10); pIndices.push_back(i11); pIndices.push_back(i01);
                            }
                        }

                        const uint32_t triIdxCount = kQuadsPerPatch * kQuadsPerPatch * 6u;
                        pDraws[cIdx].InstanceIndex = 0u;
                        pDraws[cIdx].ClusterIndex = UINT32_MAX;
                        pDraws[cIdx].BaseIndex = baseI;
                        pDraws[cIdx].BaseVertex = baseV;
                        pDraws[cIdx].PartitionID = cIdx + 1u;

                        pSel[cIdx].InstanceIndex = 0u;
                        pSel[cIdx].ClusterIndex = UINT32_MAX;
                        pSel[cIdx].FirstIndex = baseI;
                        pSel[cIdx].IndexCount = triIdxCount;
                        pSel[cIdx].BaseVertex = baseV;
                        pSel[cIdx].GeometryGeneration = 1u;

                        pHWItems[cIdx] = { triIdxCount, 1u, baseI, baseV, cIdx, CullMode::Back, false };
                    }
                }

                UnifiedGeometryArena pArena;
                ok &= Check(pArena.Init({ 2u * 1024u * 1024u, 2u * 1024u * 1024u }),
                            "Sub-test 15 UnifiedGeometryArena init failed");
                uint64_t pOffV = 0ull, pOffI = 0ull;
                ok &= Check(pArena.SuballocateAndUploadRaw(pVerts.data(), pVerts.size() * sizeof(RHI::RHIVertex3D), pOffV) &&
                            pArena.SuballocateAndUploadRaw(pIndices.data(), pIndices.size() * sizeof(uint32_t), pOffI),
                            "Sub-test 15 arena upload failed");
                const int32_t pArenaVBase = static_cast<int32_t>(pOffV / sizeof(RHI::RHIVertex3D));
                const uint32_t pArenaIBase = static_cast<uint32_t>(pOffI / sizeof(uint32_t));
                for (uint32_t cIdx = 0u; cIdx < kClusterCount; ++cIdx) {
                    pDraws[cIdx].BaseVertex += pArenaVBase;
                    pDraws[cIdx].BaseIndex += pArenaIBase;
                    pSel[cIdx].BaseVertex += pArenaVBase;
                    pSel[cIdx].FirstIndex += pArenaIBase;
                    pHWItems[cIdx].BaseVertex += pArenaVBase;
                    pHWItems[cIdx].FirstIndex += pArenaIBase;
                }

                GPUInstanceData pInst = MakeInstance(0ull, 0u, glm::vec3(-1.0f), glm::vec3(1.0f), glm::vec3(0.0f), 0.0f, 1u);
                RHIBuffer pInstBuf, pSelBuf;
                ok &= Check(pInstBuf.Init(RHIBufferDesc::Structured(1u, sizeof(GPUInstanceData), false, RHIMemoryLocation::Device, "M26D21PInst"), &pInst) &&
                            pSelBuf.Init(RHIBufferDesc::Structured(kClusterCount, sizeof(GPUSelectedCluster), false, RHIMemoryLocation::Device, "M26D21PSel"), pSel.data()),
                            "Sub-test 15 instance/cluster buffers init failed");

                VisibilityBufferPass pVisPass;
                VisibilityBufferPassDesc pvpDesc{};
                pvpDesc.FrameSlotCount = 2u;
                pvpDesc.MaxDrawRecords = 128u;
                pvpDesc.DebugName = "M26D21ParityVisPass";
                ok &= Check(pVisPass.Init(pvpDesc), "Sub-test 15 VisibilityBufferPass::Init failed");

                struct ParityOutput {
                    std::vector<uint32_t> Vis;
                    std::vector<float> Depth;
                    uint32_t InteriorHoles = 0u;
                    uint32_t CoveredCount = 0u;
                };

                auto runParityMode = [&](bool useHW, bool useSW, bool swBufFallback,
                                         uint32_t hwCount, uint32_t swOffset, uint32_t swCount,
                                         ParityOutput& out) {
                    RHITexture pVisTex, pDepthTex, pSwImg;
                    RHIBuffer pSwBuf;
                    auto visD = RHITextureDesc::RenderTarget2D(kPW, kPH, FromNRIFormat(RHI::ToNRIFormat(kVisBufferFormat)), "M26D21Vis");
                    visD.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
                    auto depD = RHITextureDesc::DepthStencil2D(kPW, kPH, RHITextureFormat::D32_FLOAT, "M26D21Depth");
                    depD.Usage = RHITextureUsage::DepthStencil | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
                    ok &= Check(pVisTex.Init(visD) && pDepthTex.Init(depD), "Sub-test 15 Vis/Depth init failed");
                    if (useSW) {
                        if (swBufFallback) {
                            ok &= Check(pSwBuf.Init(VisBufferSWRasterizer::MakeTransientBufferDesc(kPW, kPH, "M26D21SwBuf")), "Sub-test 15 SwBuf init failed");
                        } else {
                            ok &= Check(pSwImg.Init(VisBufferSWRasterizer::MakeTransientImageDesc(kPW, kPH, "M26D21SwImg")), "Sub-test 15 SwImg init failed");
                        }
                    }

                    const glm::mat4 idVP(1.0f);
                    if (useHW) {
                        ok &= Check(pVisPass.BeginFrame() &&
                                    pVisPass.PrepareDrawData(idVP, glm::vec3(0.0f, 0.0f, 1.0f), pDraws, &pInstBuf),
                                    "Sub-test 15 PrepareDrawData failed");
                    }

                    VisBufferSWDispatchInputs swIn{};
                    VisBufferDepthExportInputs expIn{};
                    if (useSW) {
                        swIn.Target.Width = kPW;
                        swIn.Target.Height = kPH;
                        swIn.Target.UseBufferFallback = swBufFallback;
                        swIn.Target.ImageTarget = swBufFallback ? nullptr : &pSwImg;
                        swIn.Target.BufferTarget = swBufFallback ? &pSwBuf : nullptr;
                        swIn.ViewProjection = idVP;
                        swIn.CameraPosition = glm::vec3(0.0f, 0.0f, 1.0f);
                        swIn.NearClip = 0.01f;
                        swIn.Instances = &pInstBuf;
                        swIn.SelectedClusters = &pSelBuf;
                        swIn.GeometryArena = pArena.GetBuffer();
                        swIn.UseIndirectQueue = false;
                        swIn.ClusterBaseOffset = swOffset;
                        swIn.ClusterCount = swCount;
                        ok &= Check(swRaster.Prepare(swIn), "Sub-test 15 swRaster.Prepare failed");

                        expIn.Source64 = swIn.Target;
                        expIn.VisBuffer = &pVisTex;
                        expIn.SceneDepth = &pDepthTex;
                        expIn.DepthFormat = nri::Format::D32_SFLOAT;
                        ok &= Check(swRaster.PrepareDepthExport(expIn, false), "Sub-test 15 PrepareDepthExport failed");
                    }

                    RenderGraph rg;
                    const auto vRes = rg.Import("P15_Vis", pVisTex.GetNative(), false);
                    const auto dRes = rg.Import("P15_Depth", pDepthTex.GetNative(), false);
                    const auto swRes = (useSW && !swBufFallback) ? rg.Import("P15_Vis64", pSwImg.GetNative(), false) : UINT32_MAX;

                    if (useHW) {
                        rg.AddPass("P15_HW", {
                            { vRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                            { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
                        });
                        ok &= Check(pVisPass.DeclareRasterReads(rg, "P15_HW", *pArena.GetBuffer(), pInstBuf), "Sub-test 15 DeclareRasterReads failed");
                    } else {
                        rg.AddPass("P15_Clear", {
                            { vRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                            { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
                        });
                    }
                    if (useSW) {
                        rg.AddPass("P15_SW", swBufFallback
                            ? std::vector<RenderGraph::Use>{}
                            : std::vector<RenderGraph::Use>{ { swRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None } });
                        ok &= Check(swRaster.DeclareClearAndRasterReads(rg, "P15_SW", swIn), "Sub-test 15 DeclareSW failed");
                        std::vector<std::string> deps = { useHW ? "P15_HW" : "P15_Clear", "P15_SW" };
                        ok &= Check(swRaster.DeclareDepthExportPass(rg, "P15_Export", vRes, dRes, swRes, expIn, std::move(deps)), "Sub-test 15 DeclareExport failed");
                    }
                    ok &= Check(rg.Compile(true, true), std::string(backendName) + " Sub-test 15 Compile failed: " + rg.GetError());

                    RHICommandBuffer cmd;
                    ok &= Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(), "Sub-test 15 cmd begin failed");
                    {
                        const char* clearOrHwName = useHW ? "P15_HW" : "P15_Clear";
                        ok &= Check(rg.BeginPass(clearOrHwName, cmd), "Sub-test 15 BeginPass(HW/Clear) failed");
                        nri::AttachmentDesc vc{};
                        vc.descriptor = pVisTex.GetRTV(); vc.loadOp = nri::LoadOp::CLEAR; vc.storeOp = nri::StoreOp::STORE;
                        vc.clearValue.color.ui = { 0u, 0u, 0u, 0u };
                        nri::AttachmentDesc vd{};
                        vd.descriptor = pDepthTex.GetDSV(); vd.loadOp = nri::LoadOp::CLEAR; vd.storeOp = nri::StoreOp::STORE;
                        vd.clearValue.depthStencil.depth = 0.0f;
                        nri::RenderingDesc rd{};
                        rd.colors = &vc; rd.colorNum = 1u; rd.depth = vd;
                        cmd.BeginRendering(rd);
                        if (useHW && hwCount > 0u) {
                            ok &= Check(pArena.BindVertexAndIndexBuffers(cmd), "Sub-test 15 arena bind failed");
                            ok &= Check(pVisPass.RecordRasterDraws(cmd, nri::Format::D32_SFLOAT, { pHWItems.data(), hwCount }, kPW, kPH),
                                        "Sub-test 15 RecordRasterDraws failed");
                        }
                        cmd.EndRendering();
                    }
                    if (useSW) {
                        ok &= Check(rg.BeginPass("P15_SW", cmd) && swRaster.RecordClearAndRaster(cmd), "Sub-test 15 RecordSW failed");
                        ok &= Check(rg.BeginPass("P15_Export", cmd) && swRaster.RecordDepthExport(cmd, expIn, true), "Sub-test 15 RecordExport failed");
                    }
                    rg.EndRecording();
                    ok &= Check(cmd.End() && cmd.Submit() && device.WaitIdle(), "Sub-test 15 submit failed");
                    if (useSW) swRaster.StampCompletion({});
                    if (useHW) pVisPass.StampCompletion({});

                    std::vector<uint8_t> vb, db;
                    ok &= Check(readbackTexBytes(pVisTex, nri::PlaneBits::ALL, 4u, vb) &&
                                readbackTexBytes(pDepthTex, nri::PlaneBits::DEPTH, 4u, db),
                                "Sub-test 15 readback failed");
                    if (vb.size() == kPW * kPH * 4u && db.size() == kPW * kPH * 4u) {
                        out.Vis.resize(kPW * kPH);
                        out.Depth.resize(kPW * kPH);
                        std::memcpy(out.Vis.data(), vb.data(), vb.size());
                        std::memcpy(out.Depth.data(), db.data(), db.size());
                        for (uint32_t y = 0u; y < kPH; ++y) {
                            for (uint32_t x = 0u; x < kPW; ++x) {
                                const size_t i = static_cast<size_t>(y) * kPW + x;
                                if (out.Vis[i] != 0u) ++out.CoveredCount;
                                if (x >= 36u && x <= 219u && y >= 36u && y <= 219u) {
                                    if (out.Vis[i] == 0u || out.Depth[i] <= 0.0f) {
                                        ++out.InteriorHoles;
                                    }
                                }
                            }
                        }
                    }
                };

                ParityOutput outHW, outSWImg, outSWBuf, outMixed;
                runParityMode(true, false, false, kClusterCount, 0u, 0u, outHW);
                if (swRaster.SupportsImagePath()) {
                    runParityMode(false, true, false, 0u, 0u, kClusterCount, outSWImg);
                }
                if (swRaster.SupportsBufferFallbackPath()) {
                    runParityMode(false, true, true, 0u, 0u, kClusterCount, outSWBuf);
                }
                runParityMode(true, true, swRaster.UsesBufferFallbackByDefault(), kClusterCount / 2u, kClusterCount / 2u, kClusterCount / 2u, outMixed);

                ok &= Check(outHW.CoveredCount > 40000u && outHW.InteriorHoles == 0u,
                            std::string(backendName) + " Sub-test 15 HW reference must have 0 interior holes");
                ok &= Check(outMixed.InteriorHoles == 0u && outMixed.CoveredCount > 40000u,
                            std::string(backendName) + " Sub-test 15 Mixed HW/SW seam split must have 0 interior holes (got=" +
                            std::to_string(outMixed.InteriorHoles) + ")");

                if (swRaster.SupportsImagePath() && swRaster.SupportsBufferFallbackPath() &&
                    outSWImg.Vis.size() == outSWBuf.Vis.size() && !outSWImg.Vis.empty()) {
                    uint32_t bitDiffs = 0u;
                    for (size_t i = 0u; i < outSWImg.Vis.size(); ++i) {
                        if (outSWImg.Vis[i] != outSWBuf.Vis[i] || outSWImg.Depth[i] != outSWBuf.Depth[i]) {
                            ++bitDiffs;
                        }
                    }
                    ok &= Check(bitDiffs == 0u,
                                std::string(backendName) + " Sub-test 15 R64_UINT vs Buffer64 must be 100% bit-exact (diffs=" +
                                std::to_string(bitDiffs) + ")");
                }

                const ParityOutput& swPrimary = swRaster.SupportsImagePath() ? outSWImg : outSWBuf;
                if (swPrimary.Vis.size() == outHW.Vis.size() && !swPrimary.Vis.empty()) {
                    ok &= Check(swPrimary.InteriorHoles == 0u,
                                std::string(backendName) + " Sub-test 15 SW watertight grid must have 0 interior holes (got=" +
                                std::to_string(swPrimary.InteriorHoles) + ")");
                    uint32_t interiorAgree = 0u;
                    uint32_t fullAgree = 0u;
                    uint32_t mutualCov = 0u;
                    float maxDepthErr = 0.0f;
                    double sumDepthErr = 0.0;
                    for (uint32_t y = 0u; y < kPH; ++y) {
                        for (uint32_t x = 0u; x < kPW; ++x) {
                            const size_t i = static_cast<size_t>(y) * kPW + x;
                            const bool hwCov = outHW.Vis[i] != 0u;
                            const bool swCov = swPrimary.Vis[i] != 0u;
                            if (hwCov == swCov) ++fullAgree;
                            if (x >= 36u && x <= 219u && y >= 36u && y <= 219u && hwCov && swCov) {
                                ++interiorAgree;
                            }
                            if (hwCov && swCov) {
                                const float derr = std::abs(outHW.Depth[i] - swPrimary.Depth[i]);
                                maxDepthErr = std::max(maxDepthErr, derr);
                                sumDepthErr += static_cast<double>(derr);
                                ++mutualCov;
                            }
                        }
                    }
                    const double fullAgreePct = 100.0 * static_cast<double>(fullAgree) / static_cast<double>(kPW * kPH);
                    const double meanDepthErr = mutualCov > 0u ? (sumDepthErr / static_cast<double>(mutualCov)) : 1.0;
                    std::cout << "[INFO] " << backendName << " Sub-test 15 Parity (256x256, 6272 tris, 64 clusters): "
                              << "holesHW=" << outHW.InteriorHoles << ", holesSW=" << swPrimary.InteriorHoles
                              << ", holesMixed=" << outMixed.InteriorHoles
                              << ", fullCovAgree=" << fullAgreePct << "%, maxDepthErr=" << maxDepthErr
                              << ", meanDepthErr=" << meanDepthErr << "\n";
                    ok &= Check(interiorAgree == (184u * 184u) && fullAgreePct >= 99.5 &&
                                maxDepthErr < 2e-3f && meanDepthErr < 1e-4f,
                                std::string(backendName) + " Sub-test 15 HW-vs-SW parity gate failed");
                }
                pVisPass.Shutdown();
            }

            // =========================================================================
            // Sub-test 16 (M26-D2.1): Sub-Pixel Micro-Triangle GPU Benchmark (1280x720, 1M+ tris)
            // =========================================================================
            if (device.GetCapabilities().TimestampFrequencyHz > 0 && device.GetNRICore().CreateQueryPool) {
                constexpr uint32_t kBW = 1280u;
                constexpr uint32_t kBH = 720u;
                constexpr uint32_t kGridX = 16u;
                constexpr uint32_t kGridZ = 8u;
                constexpr uint32_t kLayers = 3u;
                constexpr uint32_t kInstCount = kGridX * kGridZ * kLayers; // 384 instances -> 384 * 8192 = 3,145,728 tris

                VisBufferSWRasterizer benchSW;
                VisBufferSWRasterizerDesc bSwDesc{};
                bSwDesc.FrameSlotCount = 2u;
                bSwDesc.PreferredPath = VisBuffer64StoragePath::Auto;
                bSwDesc.EnableStats = false; // Production path for timing
                bSwDesc.DebugName = "M26D21BenchSW";
                ok &= Check(benchSW.Init(bSwDesc), "Sub-test 16 benchSW.Init failed");

                VisibilityBufferPass benchHW;
                VisibilityBufferPassDesc bHwDesc{};
                bHwDesc.FrameSlotCount = 2u;
                bHwDesc.MaxDrawRecords = 512u;
                bHwDesc.DebugName = "M26D21BenchHW";
                ok &= Check(benchHW.Init(bHwDesc), "Sub-test 16 benchHW.Init failed");

                // Expand all Dag8k leaf clusters (~66 clusters, 8192 tris total) and pack CDGQ v2 payload
                std::vector<uint32_t> leafIndices8k;
                std::vector<uint32_t> leafNodeIds8k;
                for (uint32_t n = 0u; n < static_cast<uint32_t>(assets.Dag8k.Nodes.size()); ++n) {
                    const auto& node = assets.Dag8k.Nodes[n];
                    if (node.Level == 0u && node.TriangleCount > 0u) {
                        for (uint32_t t = 0u; t < node.TriangleCount; ++t) {
                            const uint32_t tBase = node.TriangleOffset + t * 3u;
                            leafIndices8k.push_back(assets.Dag8k.ClusterVertices[node.VertexOffset + assets.Dag8k.ClusterTriangles[tBase + 0u]]);
                            leafIndices8k.push_back(assets.Dag8k.ClusterVertices[node.VertexOffset + assets.Dag8k.ClusterTriangles[tBase + 1u]]);
                            leafIndices8k.push_back(assets.Dag8k.ClusterVertices[node.VertexOffset + assets.Dag8k.ClusterTriangles[tBase + 2u]]);
                        }
                        leafNodeIds8k.push_back(n);
                    }
                }
                std::vector<uint8_t> qBlob8k;
                std::string qErr8k;
                ok &= Check(StaticClusterDAGBuilder::PackQuantizedClusterPayload(assets.Dag8k, qBlob8k, &qErr8k),
                            "Sub-test 16 PackQuantizedClusterPayload(Dag8k) failed: " + qErr8k);

                UnifiedGeometryArena benchArena;
                ok &= Check(benchArena.Init({ 2u * 1024u * 1024u, 2u * 1024u * 1024u }),
                            "Sub-test 16 benchArena init failed");
                uint64_t offBV = 0ull, offBI = 0ull, offBQ = 0ull;
                ok &= Check(benchArena.SuballocateAndUploadRaw(assets.Vertices8k.data(), assets.Vertices8k.size() * sizeof(RHI::RHIVertex3D), offBV) &&
                            benchArena.SuballocateAndUploadRaw(leafIndices8k.data(), leafIndices8k.size() * sizeof(uint32_t), offBI) &&
                            benchArena.SuballocateAndUploadRaw(qBlob8k.data(), qBlob8k.size(), offBQ),
                            "Sub-test 16 benchArena upload failed");
                const int32_t bvBase = static_cast<int32_t>(offBV / sizeof(RHI::RHIVertex3D));
                const uint32_t biBase = static_cast<uint32_t>(offBI / sizeof(uint32_t));
                const uint32_t idxPerInst = static_cast<uint32_t>(leafIndices8k.size());
                const uint32_t totalBenchTris = kInstCount * (idxPerInst / 3u);

                std::vector<GPUInstanceData> bInstances(kInstCount);
                std::vector<VisDrawRecord> bDraws(kInstCount);
                std::vector<VisRasterDrawItem> bHWItems(kInstCount);
                std::vector<GPUSelectedCluster> bSWClusters;
                bSWClusters.reserve(static_cast<size_t>(kInstCount) * leafNodeIds8k.size());

                for (uint32_t i = 0u; i < kInstCount; ++i) {
                    const uint32_t layer = i / (kGridX * kGridZ);
                    const uint32_t tileIdx = i % (kGridX * kGridZ);
                    const uint32_t gx = tileIdx % kGridX;
                    const uint32_t gz = tileIdx / kGridX;
                    const float tx = -120.0f + static_cast<float>(gx) * 16.0f;
                    const float tz = -63.0f + static_cast<float>(gz) * 18.0f;
                    const float ty = -1.5f * static_cast<float>(layer);
                    bInstances[i] = MakeInstance(0ull, 0u, assets.BoundsMin8k, assets.BoundsMax8k,
                                                 glm::vec3(tx, ty, tz), 0.0f, i + 1u);

                    bDraws[i].InstanceIndex = i;
                    bDraws[i].ClusterIndex = UINT32_MAX;
                    bDraws[i].BaseIndex = biBase;
                    bDraws[i].BaseVertex = bvBase;
                    bDraws[i].PartitionID = i + 1u;

                    bHWItems[i] = { idxPerInst, 1u, biBase, bvBase, i, CullMode::Back, false };

                    for (uint32_t nodeIdx : leafNodeIds8k) {
                        GPUSelectedCluster sc{};
                        sc.InstanceIndex = i;
                        sc.ClusterIndex = nodeIdx;
                        sc.FirstIndex = static_cast<uint32_t>(offBQ);
                        sc.IndexCount = assets.Dag8k.Nodes[nodeIdx].TriangleCount * 3u;
                        sc.BaseVertex = 0;
                        sc.Flags = kSelectedClusterFlagQuantizedCDAG | kSelectedClusterFlagSWRaster;
                        sc.GeometryGeneration = 1u;
                        bSWClusters.push_back(sc);
                    }
                }

                RHIBuffer bInstBuf, bSWClustersBuf;
                ok &= Check(bInstBuf.Init(RHIBufferDesc::Structured(
                                kInstCount, sizeof(GPUInstanceData), false, RHIMemoryLocation::Device, "M26D21BenchInst"),
                                bInstances.data()) &&
                            bSWClustersBuf.Init(RHIBufferDesc::Structured(
                                static_cast<uint32_t>(bSWClusters.size()), sizeof(GPUSelectedCluster), false, RHIMemoryLocation::Device, "M26D21BenchSWClus"),
                                bSWClusters.data()),
                            "Sub-test 16 bench device buffers init failed");

                const glm::vec3 camPos(0.0f, 120.0f, 0.0f);
                const glm::mat4 view = glm::lookAtRH(camPos, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
                const glm::mat4 proj = glm::orthoRH_ZO(-128.0f, 128.0f, -72.0f, 72.0f, 250.0f, 1.0f);
                const glm::mat4 benchVP = proj * view;

                RHITexture bVisTex, bDepthTex, bSwImg;
                RHIBuffer bSwBuf;
                auto bVisD = RHITextureDesc::RenderTarget2D(kBW, kBH, FromNRIFormat(RHI::ToNRIFormat(kVisBufferFormat)), "M26D21BenchVis");
                bVisD.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
                auto bDepD = RHITextureDesc::DepthStencil2D(kBW, kBH, RHITextureFormat::D32_FLOAT, "M26D21BenchDepth");
                bDepD.Usage = RHITextureUsage::DepthStencil | RHITextureUsage::ShaderResource;
                ok &= Check(bVisTex.Init(bVisD) && bDepthTex.Init(bDepD), "Sub-test 16 Vis/Depth targets failed");
                if (benchSW.SupportsImagePath()) {
                    ok &= Check(bSwImg.Init(VisBufferSWRasterizer::MakeTransientImageDesc(kBW, kBH, "M26D21BenchSwImg")),
                                "Sub-test 16 BenchSwImg failed");
                }
                if (benchSW.SupportsBufferFallbackPath()) {
                    ok &= Check(bSwBuf.Init(VisBufferSWRasterizer::MakeTransientBufferDesc(kBW, kBH, "M26D21BenchSwBuf")),
                                "Sub-test 16 BenchSwBuf failed");
                }

                const auto& core = device.GetNRICore();
                nri::QueryPool* tsPool = nullptr;
                nri::QueryPoolDesc qpDesc{};
                qpDesc.queryType = nri::QueryType::TIMESTAMP;
                qpDesc.capacity = 6u;
                RHIBuffer tsReadback;
                {
                    RHIBufferDesc tDesc{};
                    tDesc.Size = 6u * sizeof(uint64_t);
                    tDesc.Usage = RHIBufferUsage::None;
                    tDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
                    tDesc.DebugName = "M26D21TSReadback";
                    ok &= Check(core.CreateQueryPool(*device.GetNRIDevice(), qpDesc, tsPool) == nri::Result::SUCCESS &&
                                tsPool != nullptr && tsReadback.Init(tDesc),
                                "Sub-test 16 QueryPool init failed");
                }

                auto runTimedBench = [&](uint32_t modeKind,
                                         double& outMeanMs,
                                         double& outRastMs,
                                         double& outExpMs,
                                         uint32_t& outCoveredPx) {
                    // modeKind: 0 = HW-only, 1 = SW Image R64 + DepthExport, 2 = SW Buffer64 + DepthExport
                    constexpr uint32_t kWarmups = 4u;
                    constexpr uint32_t kTimedIters = 8u;
                    const uint64_t freq = device.GetCapabilities().TimestampFrequencyHz;
                    outMeanMs = 0.0;
                    outRastMs = 0.0;
                    outExpMs = 0.0;

                    VisBufferSWDispatchInputs swIn{};
                    VisBufferDepthExportInputs expIn{};
                    if (modeKind == 0u) {
                        ok &= Check(benchHW.BeginFrame() &&
                                    benchHW.PrepareDrawData(benchVP, camPos, bDraws, &bInstBuf),
                                    "Sub-test 16 benchHW PrepareDrawData failed");
                    } else {
                        const bool useBuf = (modeKind == 2u);
                        swIn.Target.Width = kBW;
                        swIn.Target.Height = kBH;
                        swIn.Target.UseBufferFallback = useBuf;
                        swIn.Target.ImageTarget = useBuf ? nullptr : &bSwImg;
                        swIn.Target.BufferTarget = useBuf ? &bSwBuf : nullptr;
                        swIn.ViewProjection = benchVP;
                        swIn.CameraPosition = camPos;
                        swIn.NearClip = 1.0f;
                        swIn.Instances = &bInstBuf;
                        swIn.SelectedClusters = &bSWClustersBuf;
                        swIn.GeometryArena = benchArena.GetBuffer();
                        swIn.UseIndirectQueue = false;
                        swIn.ClusterCount = static_cast<uint32_t>(bSWClusters.size());
                        ok &= Check(benchSW.Prepare(swIn), "Sub-test 16 benchSW.Prepare failed");

                        expIn.Source64 = swIn.Target;
                        expIn.VisBuffer = &bVisTex;
                        expIn.SceneDepth = &bDepthTex;
                        expIn.DepthFormat = nri::Format::D32_SFLOAT;
                        ok &= Check(benchSW.PrepareDepthExport(expIn, false), "Sub-test 16 PrepareDepthExport failed");
                    }

                    auto recordIterations = [&](uint32_t iters, bool emitTimestamps) {
                        const uint32_t qCount = (modeKind != 0u) ? 5u : 2u;
                        if (emitTimestamps) {
                            core.ResetQueries(*tsPool, 0u, qCount);
                        }
                        RHICommandBuffer cmd;
                        ok &= Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(), "Sub-test 16 cmd begin failed");
                        cmd.KeepAlive(bVisTex.AcquireLease());
                        cmd.KeepAlive(bDepthTex.AcquireLease());
                        cmd.KeepAlive(benchArena.GetBuffer()->AcquireLease());
                        cmd.KeepAlive(bInstBuf.AcquireLease());
                        cmd.KeepAlive(tsReadback.AcquireLease());

                        cmd.TransitionTexture(bVisTex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
                        cmd.TransitionTexture(bDepthTex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::DepthStencilWrite);
                        if (modeKind == 0u) {
                            cmd.TransitionBuffer(benchArena.GetBuffer()->GetNative(), RHIAccess::None,
                                                 RHIAccess::VertexBuffer | RHIAccess::IndexBuffer,
                                                 RHIPipelineStage::None, RHIPipelineStage::IndexInput | RHIPipelineStage::VertexShader);
                            cmd.TransitionBuffer(bInstBuf.GetNative(), RHIAccess::None,
                                                 RHIAccess::ShaderResourceRead, RHIPipelineStage::None, RHIPipelineStage::VertexShader);
                        }

                        if (emitTimestamps) {
                            core.CmdEndQuery(*cmd.GetNative(), *tsPool, 0u);
                        }
                        for (uint32_t it = 0u; it < iters; ++it) {
                            const bool recordBreakdown = emitTimestamps && (modeKind != 0u) && (it + 1u == iters);
                            if (modeKind == 2u && it > 0u) {
                                cmd.TransitionBuffer(bSwBuf.GetNative(), RHIAccess::ShaderResourceRead,
                                                     RHIAccess::ShaderResourceStorage,
                                                     RHIPipelineStage::FragmentShader, RHIPipelineStage::ComputeShader);
                            }
                            {
                                nri::AttachmentDesc vc{};
                                vc.descriptor = bVisTex.GetRTV(); vc.loadOp = nri::LoadOp::CLEAR; vc.storeOp = nri::StoreOp::STORE;
                                vc.clearValue.color.ui = { 0u, 0u, 0u, 0u };
                                nri::AttachmentDesc vd{};
                                vd.descriptor = bDepthTex.GetDSV(); vd.loadOp = nri::LoadOp::CLEAR; vd.storeOp = nri::StoreOp::STORE;
                                vd.clearValue.depthStencil.depth = 0.0f;
                                nri::RenderingDesc rd{};
                                rd.colors = &vc; rd.colorNum = 1u; rd.depth = vd;
                                cmd.BeginRendering(rd);
                                if (modeKind == 0u) {
                                    ok &= Check(benchArena.BindVertexAndIndexBuffers(cmd) &&
                                                benchHW.RecordRasterDraws(cmd, nri::Format::D32_SFLOAT, bHWItems, kBW, kBH),
                                                "Sub-test 16 benchHW RecordRasterDraws failed");
                                }
                                cmd.EndRendering();
                            }
                            if (modeKind != 0u) {
                                if (recordBreakdown) core.CmdEndQuery(*cmd.GetNative(), *tsPool, 2u);
                                ok &= Check(benchSW.RecordClearAndRaster(cmd), "Sub-test 16 benchSW raster failed");
                                if (recordBreakdown) core.CmdEndQuery(*cmd.GetNative(), *tsPool, 3u);
                                ok &= Check(benchSW.RecordDepthExport(cmd, expIn, true), "Sub-test 16 benchSW export failed");
                                if (recordBreakdown) core.CmdEndQuery(*cmd.GetNative(), *tsPool, 4u);
                            }
                        }
                        if (emitTimestamps) {
                            core.CmdEndQuery(*cmd.GetNative(), *tsPool, 1u);
                            core.CmdCopyQueries(*cmd.GetNative(), *tsPool, 0u, qCount, *tsReadback.GetNative(), 0ull);
                        }
                        ok &= Check(cmd.End() && cmd.Submit() && device.WaitIdle(), "Sub-test 16 submit failed");
                    };

                    // Warmup submission (locks boost clocks) then steady-state back-to-back timed submission
                    recordIterations(kWarmups, false);
                    recordIterations(kTimedIters, true);

                    if (modeKind == 0u) benchHW.StampCompletion({});
                    else benchSW.StampCompletion({});

                    const uint32_t qCount = (modeKind != 0u) ? 5u : 2u;
                    const auto* ts = static_cast<const uint64_t*>(tsReadback.Map(0ull, qCount * sizeof(uint64_t)));
                    if (ts) {
                        if (ts[1] >= ts[0]) {
                            outMeanMs = (static_cast<double>(ts[1] - ts[0]) * 1000.0 / static_cast<double>(freq)) /
                                        static_cast<double>(kTimedIters);
                        }
                        if (modeKind != 0u) {
                            if (ts[3] >= ts[2]) {
                                outRastMs = static_cast<double>(ts[3] - ts[2]) * 1000.0 / static_cast<double>(freq);
                            }
                            if (ts[4] >= ts[3]) {
                                outExpMs = static_cast<double>(ts[4] - ts[3]) * 1000.0 / static_cast<double>(freq);
                            }
                        }
                        tsReadback.Unmap();
                    }

                    std::vector<uint8_t> visBytes;
                    ok &= Check(readbackTexBytes(bVisTex, nri::PlaneBits::ALL, 4u, visBytes), "Sub-test 16 coverage readback failed");
                    outCoveredPx = 0u;
                    if (visBytes.size() == kBW * kBH * 4u) {
                        const auto* px = reinterpret_cast<const uint32_t*>(visBytes.data());
                        for (size_t pi = 0u; pi < static_cast<size_t>(kBW) * kBH; ++pi) {
                            if (px[pi] != 0u) ++outCoveredPx;
                        }
                    }
                };

                double hwMs = 0.0, hwRast = 0.0, hwExp = 0.0;
                double swImgMs = 0.0, swImgRast = 0.0, swImgExp = 0.0;
                double swBufMs = 0.0, swBufRast = 0.0, swBufExp = 0.0;
                uint32_t covHW = 0u, covImg = 0u, covBuf = 0u;
                runTimedBench(0u, hwMs, hwRast, hwExp, covHW);
                if (benchSW.SupportsImagePath()) {
                    runTimedBench(1u, swImgMs, swImgRast, swImgExp, covImg);
                }
                if (benchSW.SupportsBufferFallbackPath()) {
                    runTimedBench(2u, swBufMs, swBufRast, swBufExp, covBuf);
                }

                if (tsPool) {
                    core.DestroyQueryPool(tsPool);
                    tsPool = nullptr;
                }

                const double speedupImg = (swImgMs > 1e-6) ? (hwMs / swImgMs) : 0.0;
                const double speedupBuf = (swBufMs > 1e-6) ? (hwMs / swBufMs) : 0.0;
                std::cout << "[BENCH] " << backendName << " " << kBW << "x" << kBH
                          << " (" << totalBenchTris << " sub-pixel tris): HW=" << hwMs << "ms"
                          << ", SW_R64=" << swImgMs << "ms (" << speedupImg << "x, rast=" << swImgRast << "ms, exp=" << swImgExp << "ms)"
                          << ", SW_Buf64=" << swBufMs << "ms (" << speedupBuf << "x, rast=" << swBufRast << "ms, exp=" << swBufExp << "ms)"
                          << ", coveredHW=" << covHW
                          << ", coveredSW=" << (benchSW.SupportsImagePath() ? covImg : covBuf) << "\n";

                ok &= Check(covHW > 50000u && (benchSW.SupportsImagePath() ? covImg : covBuf) > 50000u,
                            std::string(backendName) + " Sub-test 16 coverage sanity check failed");
                if (benchSW.SupportsImagePath()) {
                    ok &= Check(swImgMs < hwMs,
                                std::string(backendName) + " Sub-test 16 SW_R64 must beat HW on sub-pixel workload (HW=" +
                                std::to_string(hwMs) + "ms, SW_R64=" + std::to_string(swImgMs) + "ms)");
                }
                if (benchSW.SupportsBufferFallbackPath()) {
                    ok &= Check(swBufMs < hwMs,
                                std::string(backendName) + " Sub-test 16 SW_Buf64 must beat HW on sub-pixel workload (HW=" +
                                std::to_string(hwMs) + "ms, SW_Buf64=" + std::to_string(swBufMs) + "ms)");
                }

                benchHW.Shutdown();
                benchSW.Shutdown();
            }

            swRaster.Shutdown();
        }

        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(backendName) + " RHI device must record 0 validation/API errors");
        device.WaitIdle();
        return ok;
    }

} // namespace

int main() {
    struct GlobalCleanupGuard {
        ~GlobalCleanupGuard() {
            if (Kite::JobSystem::IsInitialized() && Kite::JobSystem::IsMainThread()) {
                Kite::JobSystem::Shutdown();
            }
            Kite::MemoryTelemetryRegistry::Get().Shutdown();
            Kite::Log::Shutdown();
        }
    } globalGuard;

    CookedTestAssets assets{};
    if (!BuildCookedAssets(assets)) {
        std::cerr << "KiteM26RasterAndCullTests FAILED during synthetic mesh cooking" << std::endl;
        return 1;
    }

    bool ok = true;
    ok &= RunBackendTests(Kite::RHI::RHIType::Direct3D12, assets);
    ok &= RunBackendTests(Kite::RHI::RHIType::Vulkan, assets);

    if (!ok) {
        std::cerr << "KiteM26RasterAndCullTests FAILED" << std::endl;
        return 1;
    }
    std::cout << "KiteM26RasterAndCullTests PASSED" << std::endl;
    return 0;
}
