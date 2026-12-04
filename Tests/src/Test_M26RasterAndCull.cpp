#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/GPUClusterCuller.hpp>
#include <Kite/GPUClusterDAGSelector.hpp>
#include <Kite/GPUInstanceData.hpp>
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
                const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 200.0f);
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
            const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 500.0f);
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
                const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 1.0f, 0.1f, 200.0f);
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

                const std::vector<float> clearDepth(static_cast<size_t>(kW) * kH, 1.0f);
                const std::vector<float> fullOcclDepth(static_cast<size_t>(kW) * kH, 0.05f);
                std::vector<float> halfOcclDepth(static_cast<size_t>(kW) * kH, 1.0f);
                for (uint32_t y = 0u; y < kH; ++y) {
                    for (uint32_t x = 0u; x < kW / 2u; ++x) {
                        halfOcclDepth[static_cast<size_t>(y) * kW + x] = 0.05f;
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
                const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 200.0f);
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
                const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 500.0f);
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
                    glm::radians(60.0f), static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f, 500.0f);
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
                setQuad(0u, 0.25f); // Front quad (cluster depth = 0.25)
                setQuad(4u, 0.75f); // Back quad  (cluster depth = 0.75)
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

                runOrderAndVerify(false, 0u, 0.25f);
                runOrderAndVerify(true, 1u, 0.25f);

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
