#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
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
#include <Kite/RenderGraph.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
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

    struct CookedTestAssets {
        StaticClusterDAGData Dag8k;
        std::vector<uint8_t> Cbv8kExpanded;
        std::vector<uint8_t> Cdag8kLegacy;
        StaticClusterDAGData Dag1M;
        std::vector<uint8_t> Cbv1M;
        glm::vec3 BoundsMin8k{ -4.0f, -0.45f, -4.0f };
        glm::vec3 BoundsMax8k{ 4.0f, 0.45f, 4.0f };
        glm::vec3 BoundsMin1M{ -4.0f, -0.45f, -4.0f };
        glm::vec3 BoundsMax1M{ 4.0f, 0.45f, 4.0f };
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

    bool RunSelectorDispatch(GPUClusterDAGSelector& selector,
                             const DAGCutConstants& constants,
                             std::span<const DAGInstanceInput> inputs,
                             const RHI::RHIBuffer& arenaBuf,
                             const RHI::RHIBuffer& instBuf,
                             DAGCutTelemetry& outTelemetry,
                             std::vector<GPUSelectedCluster>& outClusters,
                             std::vector<VisDrawRecord>& outVisRecords,
                             std::vector<nri::DrawIndexedDesc>& outArgs) {
        auto& device = RHI::RHIDevice::Get();
        if (!Check(selector.Prepare(constants, inputs, arenaBuf, instBuf),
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
        if (!Check(cmd.End() && cmd.Submit() && device.WaitIdle(),
                   "GPUClusterDAGSelector command submit/wait failed")) {
            selector.StampCompletion({});
            return false;
        }
        selector.StampCompletion({});

        return Check(selector.ReadbackSelection(outTelemetry, outClusters, outVisRecords, outArgs),
                     "GPUClusterDAGSelector::ReadbackSelection failed: " + selector.GetDiagnostic());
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
        if (!Check(arena.SuballocateAndUploadRaw(assets.Cbv8kExpanded.data(), assets.Cbv8kExpanded.size(), offCbvh8k),
                   "Arena upload cbvh8k failed") ||
            !Check(arena.SuballocateAndUploadRaw(assets.Cdag8kLegacy.data(), assets.Cdag8kLegacy.size(), offCdag8k),
                   "Arena upload cdag8k failed") ||
            !Check(arena.SuballocateAndUploadRaw(assets.Cbv1M.data(), assets.Cbv1M.size(), offCbvh1M),
                   "Arena upload cbvh1M failed")) {
            return false;
        }

        // Keep an exact contiguous snapshot of arena bytes matching the uploaded region for CPU legacy CDAG parity check.
        const uint64_t usedArenaBytes = std::max({
            offCbvh8k + assets.Cbv8kExpanded.size(),
            offCdag8k + assets.Cdag8kLegacy.size(),
            offCbvh1M + assets.Cbv1M.size()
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
