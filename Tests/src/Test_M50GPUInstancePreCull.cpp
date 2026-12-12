#include <Kite/ClusterDAGData.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include "Test_MinimalRenderSettings.hpp"
#include <Kite/GPUIndirectCuller.hpp>
#include <Kite/GPUClusterDAGSelector.hpp>
#include <Kite/GPUClusterCuller.hpp>
#include <Kite/VSMPageCache.hpp>
#include <Kite/StaticRepresentation.hpp>
#include <Kite/VisBufferSWRasterizer.hpp>
#include <bit>
#include <fstream>
#include "../../Engine/SceneRendering/src/DAGAdmission.hpp"
#include <array>
#include <Kite/JobSystem.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>
#include "../../Engine/SceneRendering/src/GPUInstanceCullMirror.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace Kite;

namespace {
    void Require(bool condition, const char* diagnostic) {
        if (!condition) throw std::runtime_error(diagnostic);
    }

    using namespace Kite::RHI;

    std::shared_ptr<RHIMesh> MakeTriangle() {
        std::vector<RHIVertex3D> verts(3);
        verts[0].Position = {-0.5f, -0.5f, 0};
        verts[1].Position = { 0.5f, -0.5f, 0};
        verts[2].Position = { 0.0f,  0.5f, 0};
        auto mesh = std::make_shared<RHIMesh>();
        Require(mesh->Init(verts, std::vector<uint32_t>{0, 1, 2}, "M50Triangle"), "mesh init");
        return mesh;
    }

    void CheckIndirect() {
        auto& device = RHIDevice::Get();
        UnifiedGeometryArena arena;
        UnifiedGeometryArenaDesc desc{};
        desc.InitialCapacityBytes = 1024u * 1024u;
        Require(arena.Init(desc), "arena init");
        GPUInstanceStream stream;
        GPUInstanceStreamDesc sd{};
        sd.MinSlots = 1;
        sd.InitialInstanceCapacity = 1;
        Require(stream.Init(sd), "stream init");
        RenderWorld world;
        auto mesh = MakeTriangle();
        auto& record = world.MeshTable.emplace_back();
        record.NativeMesh = mesh;
        record.NativeView = mesh->CaptureView();
        for (uint32_t i = 0; i < 6; ++i) {
            auto& m = world.Meshes.emplace_back();
            m.EntityID = i + 1;
            m.MeshIndex = 0;
            m.WorldTransform[3].z = -10.0f;
            m.MinScreenSizePx = -1;
        }
        world.Meshes[0].MaxDrawDistance = 8;
        world.Meshes[1].MinScreenSizePx = 16;
        world.Meshes[2].MaxDrawDistance = 10; // tie
        world.Meshes[3].MaxDrawDistance = 8;
        world.Meshes[3].MaxDisplacementExtent = 3;
        world.Meshes[4].MinScreenSizePx = 0; // inherited 12px
        auto& batch = world.InstancedBatches.emplace_back();
        batch.OwnerId = 1;
        batch.BatchId = 2;
        batch.ContentRevision = 1;
        batch.Visible = true;
        batch.NativeMesh = mesh;
        batch.NativeView = record.NativeView;
        batch.CullDistance = 20;
        auto pods = std::make_shared<std::vector<RenderFoliageInstancePOD>>(2);
        for (uint32_t i = 0; i < 2; ++i) {
            auto& pod = (*pods)[i];
            pod.DensityAndMaskFlags = 1;
            pod.TransformRow0[0] = pod.TransformRow1[1] = pod.TransformRow2[2] = 1;
            pod.TransformRow2[3] = i ? -30.0f : -8.0f;
        }
        batch.Instances = pods;
        auto check = [&](bool neutral, std::vector<uint32_t> expected) {
            RHICommandBuffer cmd;
            Require(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(), "begin indirect");
            auto slice = stream.BeginUploadSlice(world, &arena, nullptr, &cmd);
            Require(slice.Valid && slice.InstanceCount == world.Meshes.size() + world.InstancedBatches.size() * 2 &&
                slice.CullMetaLease.IsLive(), "live slice and metadata");
            if (neutral) {
                slice.CullMetaBuffer = nullptr;
                slice.CullMetaLease.Reset();
                slice.FoliageMetaBuffer = nullptr;
                slice.FoliageMetaLease.Reset();
            }
            GPUIndirectCuller culler;
            auto view = GPUIndirectCuller::BuildCameraCullView(glm::mat4(1),
                glm::perspectiveZO(glm::radians(60.0f), 1.0f, 300.f, 0.1f),
                0.1f, 128, 128, LODSelectionPolicy{}, 0, slice.InstanceCount, 0, 16, 0, 0, 1, 0);
            view.CullPolicy.y = 12;
            if (!culler.Init() || !culler.Prepare(slice, arena, std::span(&view, 1)))
                throw std::runtime_error(culler.GetDiagnostic());
            RenderGraph graph;
            graph.AddPass("M50Indirect", {});
            Require(culler.DeclareCullPass(graph, "M50Indirect") && graph.Compile(false, false) &&
                graph.BeginPass("M50Indirect", cmd) && culler.RecordCull(cmd), "indirect graph");
            graph.EndRecording();
            RHIBuffer readback;
            RHIBufferDesc rb{};
            rb.Size = 128;
            rb.MemoryLocation = RHIMemoryLocation::HostReadback;
            Require(readback.Init(rb), "indirect readback init");
            auto copy = [&](const RHIBuffer* src, uint64_t offset, uint64_t bytes) {
                cmd.TransitionBuffer(src->GetNative(), RHIAccess::ShaderResourceStorage, RHIAccess::CopySource,
                                     RHIPipelineStage::ComputeShader, RHIPipelineStage::Copy);
                cmd.CopyBuffer(*readback.GetNative(), offset, *src->GetNative(), 0, bytes);
            };
            copy(culler.GetActiveCountBuffer(), 0, 8);
            copy(culler.GetActiveInstanceLookupBuffer(), 8, slice.InstanceCount * 4);
            cmd.End();
            Require(cmd.Submit() && device.WaitIdle(), "indirect submit");
            const auto* result = static_cast<const uint32_t*>(readback.Map());
            Require(result != nullptr, "map indirect results");
            bool same = result[0] == expected.size() && result[1] == expected.size() &&
                std::equal(expected.begin(), expected.end(), result + 2);
            std::cout << "M50 indirect generation=" << slice.SliceGeneration << " neutral=" << neutral
                      << " emitted=" << result[0] << " total=" << result[1] << " ids=";
            for (uint32_t i = 0; i < std::min(result[0], slice.InstanceCount); ++i)
                std::cout << result[i + 2] << ',';
            std::cout << " metadataBytes=" << stream.GetStats().LastCullMetaUploadedBytes << '\n';
            readback.Unmap();
            cmd.Shutdown();
            stream.AbandonSlice(slice);
            Require(same, "GPU indirect survivors differ from fixture oracle");
        };
        check(false, {2, 3, 5, 6});
        world.Meshes[0].MaxDrawDistance = 12;
        check(false, {0, 2, 3, 5, 6});
        Require(stream.GetStats().LastCullMetaUploadedBytes == 16, "single record delta");
        std::swap(world.Meshes[0], world.Meshes[1]);
        check(false, {1, 2, 3, 5, 6});
        check(true, {0, 1, 2, 3, 4, 5, 6, 7});
        world.Meshes.erase(world.Meshes.begin());
        check(false, {0, 1, 2, 4, 5});
        // An ordinary mesh can reuse the first cached foliage slot for one frame.
        auto saved = world.InstancedBatches.front();
        world.InstancedBatches.clear();
        world.Meshes.push_back(world.Meshes.front());
        world.Meshes.back().EntityID = 99;
        world.Meshes.back().MaxDrawDistance = 1;
        check(false, {0, 1, 2, 4});
        world.Meshes.pop_back();
        world.InstancedBatches.push_back(saved);
        check(false, {0, 1, 2, 4, 5});
        stream.RetireView(0);
        check(false, {0, 1, 2, 4, 5});
    }

    struct DAGResult {
        std::array<uint32_t, 16> Counters{};
        DAGCutTelemetry Cut{};
        std::vector<VisDrawRecord> Draws;
        std::vector<GPUSelectedCluster> Clusters;
        std::vector<nri::DrawIndexedDesc> Args;
    };

    DAGResult Select(GPUClusterDAGSelector& selector, const RHIBuffer& arena, const RHIBuffer& instances,
                     const DAGCutConstants& cut, std::span<const DAGInstanceInput> inputs,
                     const DAGInstanceCullOptions& cull, ConservativeHiZPyramid* pyramid = nullptr) {
        if (!selector.Prepare(cut, inputs, arena, instances, pyramid, nullptr, nullptr, 2, nullptr, cull))
            throw std::runtime_error(selector.GetDiagnostic());
        RHICommandBuffer cmd;
        Require(cmd.Init() && cmd.Begin(), "begin DAG");
        if (!selector.RecordSelect(cmd) || (pyramid && !selector.RecordSelectPhase2(cmd)))
            throw std::runtime_error(selector.GetDiagnostic());
        DAGResult result;
        RHIBuffer readback;
        RHIBufferDesc desc{};
        desc.Size = sizeof(result.Counters);
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        Require(readback.Init(desc), "DAG counters readback");
        auto* counts = selector.GetQueueCountsBuffer()->GetNative();
        cmd.TransitionBuffer(counts, RHIAccess::ShaderResourceStorage, RHIAccess::CopySource,
                             RHIPipelineStage::ComputeShader, RHIPipelineStage::Copy);
        cmd.CopyBuffer(*readback.GetNative(), 0, *counts, sizeof(DAGQueueRoutingTelemetry), desc.Size);
        cmd.TransitionBuffer(counts, RHIAccess::CopySource, RHIAccess::ShaderResourceStorage,
                             RHIPipelineStage::Copy, RHIPipelineStage::ComputeShader);
        RHICompletionToken completion{};
        Require(cmd.End() && cmd.SubmitAsync(completion), "submit DAG");
        selector.StampCompletion(completion);
        Require(RHIDevice::Get().WaitForCompletion(completion), "wait for test readback");
        if (cull.Identity.Generation) {
            GPUInstanceTelemetry sample;
            Require(!selector.PollInstanceTelemetry(cull.Identity.ViewKey + 1, sample), "cross-view counters");
            Require(selector.PollInstanceTelemetry(cull.Identity.ViewKey, sample) &&
                    sample.Generation == cull.Identity.Generation && sample.Frame == cull.Identity.Frame &&
                    sample.Counters.Reconciles() && sample.Counters.GPUInstancesTested == inputs.size(),
                    "asynchronous counter identity or reconciliation");
            std::cout << "M50 telemetry view=" << sample.ViewKey << " frame=" << sample.Frame
                      << " generation=" << sample.Generation << " overflow=" << sample.Counters.RetestOverflow
                      << " recovered=" << sample.Counters.Recovered << '\n';
        }
        auto* src = static_cast<const uint32_t*>(readback.Map());
        Require(src, "map seed telemetry");
        std::copy_n(src, result.Counters.size(), result.Counters.data());
        readback.Unmap();
        Require(selector.ReadbackSelection(result.Cut, result.Clusters, result.Draws, result.Args), "DAG readback");
        return result;
    }

    bool UploadDepthMapAndBuildMaxHiZ(GPUClusterCuller& culler,
                                         ConservativeHiZPyramid& pyramid,
                                         uint32_t width,
                                         uint32_t height,
                                         const std::vector<float>& depthPixels) {
        using namespace RHI;
        auto& device = RHIDevice::Get();
        if (depthPixels.size() != static_cast<size_t>(width) * height) return false;

        auto texDesc = RHITextureDesc::StorageTexture2D(width, height, RHITextureFormat::R32_FLOAT, "M50SyntheticDepth");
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
        bufDesc.DebugName = "M50SyntheticDepthUpload";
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
        const auto depthRes = graph.Import("M50SynDepth", depthTex.GetNative(), true);
        std::vector<RenderGraph::Resource> hizRes;
        auto curPtrs = pyramid.GetCurrentLevelPtrs();
        hizRes.reserve(curPtrs.size());
        for (size_t i = 0u; i < curPtrs.size(); ++i) {
            hizRes.push_back(graph.Import("CurHiZ_" + std::to_string(i), curPtrs[i]->GetNative(), false));
        }
        if (!culler.DeclareCurrentMaxHiZPasses(graph, depthRes, hizRes, "M50HiZMax")) return false;
        // The last reduction mip has no subsequent reader inside the builder.
        // End both banks in SRV layout, including the instance-bypass case.
        std::vector<RenderGraph::Use> reads;
        for (auto resource : hizRes) reads.push_back({resource, RHIResourceLayout::ShaderResource});
        graph.AddPass("M50HiZReady", std::move(reads));
        if (!graph.Compile(true, true)) {
            return false;
        }

        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        uint32_t dispCount = 0u;
        const bool recOk = culler.RecordCurrentMaxHiZ(cmd, graph, &depthTex, pyramid, dispCount, "M50HiZMax", nullptr);
        const bool ready = recOk && graph.BeginPass("M50HiZReady", cmd);
        graph.EndRecording();
        if (!ready || !cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            culler.StampCompletion({});
            return false;
        }
        culler.StampCompletion({});
        return true;
    }

    void CheckRetest(GPUClusterDAGSelector& selector, const RHIBuffer& arena, const RHIBuffer& instances,
                     const RHIBuffer* meta, DAGCutConstants cut, std::span<const DAGInstanceInput> inputs) {
        ConservativeHiZPyramid pyramid;
        constexpr uint32_t n = 128;
        Require(pyramid.EnsureResolution(n, n, 42, 7), "pyramid");
        GPUClusterCuller builder;
        GPUClusterCullerDesc cd{};
        cd.MaxCandidates = cd.MaxDrawCount = 16;
        Require(builder.Init(cd), "pyramid builder");
        std::vector<float> wall(n * n, 0.8f), sky(n * n, 0.0f);
        const glm::mat4 vp(cut.ViewProjCol0, cut.ViewProjCol1, cut.ViewProjCol2, cut.ViewProjCol3);
        cut.FlagsAndArena.x |= kDAGCutFlagEnableHiZ;
        cut.HiZParams = {n, n, float(pyramid.GetLevelCount()), 1.0f};
        PackMatrixColumns(vp, cut.PrevViewProjCol0, cut.PrevViewProjCol1, cut.PrevViewProjCol2, cut.PrevViewProjCol3);
        Require(UploadDepthMapAndBuildMaxHiZ(builder, pyramid, n, n, wall), "history wall");
        pyramid.PromoteCurrentToHistory(vp, 42, 7);
        uint64_t serial = 0;
        for (bool reveal : {false, true}) {
            Require(UploadDepthMapAndBuildMaxHiZ(builder, pyramid, n, n, reveal ? sky : wall), "current depth");
            for (auto mode : {DAGSeedStrategy::Fused, DAGSeedStrategy::Compact}) {
                DAGInstanceCullOptions opt{meta, mode};
                opt.RetestInstances = true;
                ++serial;
                opt.Identity = {42, serial, 100 + serial};
                auto result = Select(selector, arena, instances, cut, inputs, opt, &pyramid);
                auto& c = result.Counters;
                std::cout << "M50 HiZ history=wall reveal=" << reveal << " deferred=" << c[6]
                          << " recovered=" << c[7] << " hidden=" << c[8] << " draws=" << result.Draws.size() << '\n';
                Require(c[6] == 44 && c[7] == (reveal ? 44 : 0) && c[8] == (reveal ? 0 : 44) &&
                    c[4] == result.Draws.size() && c[4] + c[8] + c[1] == c[0],
                    "deferred item must resolve exactly once on current frame");
                if (!reveal) {
                    opt.RetestCapacity = 1;
                    opt.Identity = {42, ++serial, 100 + serial};
                    auto overflow = Select(selector, arena, instances, cut, inputs, opt, &pyramid);
                    Require(overflow.Counters[9] == 43 && overflow.Draws.size() == 43, "overflow must fail open");
                    auto stale = cut;
                    stale.HiZParams.x *= 2;
                    opt.Identity = {42, ++serial, 100 + serial};
                    Require(Select(selector, arena, instances, stale, inputs, opt, &pyramid).Draws.size() == 44,
                            "stale dimensions must fail open");
                    stale = cut;
                    stale.HiZParams.w = 0;
                    opt.Identity = {42, ++serial, 100 + serial};
                    Require(Select(selector, arena, instances, stale, inputs, opt, &pyramid).Draws.size() == 44,
                            "camera cut must fail open");
                }
            }
        }
    }

    void CheckShadowBounds() {
        RenderWorld world;
        auto& m = world.Meshes.emplace_back();
        m.EntityID = 11;
        m.WorldTransform[3].x = 100;
        m.MaxDrawDistance = 2;
        m.MaxWPOExtent = 1;
        m.MaxDisplacementExtent = 3;
        m.MaterialIndex = 0;
        world.MaterialTable.emplace_back().MaxDisplacementExtent = 4;
        Detail::DAGAdmission capacity{3, 3, 3};
        Require(capacity.Reserve(2, 0, 3) && !capacity.Reserve(2, 0, 3) &&
                capacity.Reserve(1, 0, 3) && capacity.Fallback == 2, "whole submesh group fallback");
        VSMPageCache cache;
        std::vector<uint32_t> table;
        cache.DiffAndInvalidate(world, {}, table);
        Require(cache.GetTrackedCasters().size() == 1, "offscreen caster");
        const auto bounds = cache.GetTrackedCasters().begin()->second;
        Require(bounds.Visible && bounds.CastsShadows && bounds.WorldMin.x <= 94.5f && bounds.WorldMax.x >= 105.5f,
                "VSM displaced coverage");
        m.IsHLODProxy = true;
        Require(cache.DiffAndInvalidate(world, {}, table).SwappedCasters == 1, "old and new proxy coverage");
    }

    void CheckSeeds() {
        GPUClusterDAGSelector selector;
        GPUClusterDAGSelectorDesc sd{};
        sd.MaxInstances = 256;
        sd.MaxOutputClusters = 256;
        if (!selector.Init(sd)) throw std::runtime_error(selector.GetDiagnostic());
        UnifiedGeometryArena arena;
        UnifiedGeometryArenaDesc desc{};
        desc.InitialCapacityBytes = 1024u * 1024u;
        Require(arena.Init(desc), "DAG arena");
        auto mesh = MakeTriangle();
        RenderWorld world;
        auto& rec = world.MeshTable.emplace_back();
        rec.NativeMesh = mesh;
        rec.NativeView = mesh->CaptureView();
        std::vector<DAGInstanceInput> inputs;
        std::vector<uint32_t> expected;
        for (uint32_t i = 0; i < 130; ++i) {
            auto& m = world.Meshes.emplace_back();
            m.EntityID = i + 1;
            m.MeshIndex = 0;
            m.WorldTransform[3].z = -10;
            m.HasMotionHistory = true;
            m.PrevWorldTransform = m.WorldTransform;
            m.MaxDrawDistance = i % 3 ? 8.0f : 12.0f;
            auto& input = inputs.emplace_back();
            input.InstanceIndex = 129 - i;
            input.MaterialIndex = 1000 + i;
            input.PartitionBase = 2000 + i;
            input.ForceDiscreteLOD = 1;
            input.Reserved1 = 0x80000000u;
            if (input.InstanceIndex % 3 == 0) expected.push_back(input.InstanceIndex);
        }
        std::sort(expected.begin(), expected.end());
        GPUInstanceStream stream;
        Require(stream.Init(), "DAG stream");
        DAGCutConstants cut{};
        cut.FlagsAndArena.x = kDAGCutFlagEnableFrustum;
        const auto vp = glm::perspectiveZO(glm::radians(60.0f), 1.0f, 300.f, 0.1f);
        PackMatrixColumns(vp, cut.ViewProjCol0, cut.ViewProjCol1, cut.ViewProjCol2, cut.ViewProjCol3);
        for (int pass = 0; pass < 2; ++pass) {
            if (pass) {
                for (auto& m : world.Meshes) m.MaxDrawDistance = 2;
                expected.clear();
            }
            RHICommandBuffer cmd;
            Require(cmd.Init() && cmd.Begin(), "begin upload");
            const auto slice = stream.BeginUploadSlice(world, &arena, nullptr, &cmd);
            Require(slice.Valid && slice.InstanceCount == 130 && cmd.End() && cmd.Submit() &&
                    RHIDevice::Get().WaitIdle(), "upload DAG instances");
            for (auto mode : {DAGSeedStrategy::Fused, DAGSeedStrategy::Compact}) {
                DAGInstanceCullOptions opt{slice.CullMetaBuffer, mode};
                auto result = Select(selector, *arena.GetBuffer(), *slice.Buffer, cut, inputs, opt);
                auto& counts = result.Counters;
                std::vector<uint32_t> actual;
                for (size_t i = 0; i < result.Draws.size(); ++i) {
                    const auto& d = result.Draws[i];
                    actual.push_back(d.InstanceIndex);
                    Require(d.MaterialIndex == 1129 - d.InstanceIndex &&
                        d.PartitionID == 2129 - d.InstanceIndex + i &&
                        result.Clusters.at(i).InstanceIndex == d.InstanceIndex, "lost original DAG identity");
                }
                std::sort(actual.begin(), actual.end());
                const bool compact = mode == DAGSeedStrategy::Compact;
                std::cout << "M50 seed compact=" << compact << " inputs=" << counts[0]
                          << " distance=" << counts[1] << " roots=" << counts[5]
                          << " seedGroups=" << counts[11] << " draws=" << actual.size() << '\n';
                const uint32_t seeded = uint32_t(compact ? expected.size() : inputs.size());
                Require(actual == expected && counts[0] == 130 && counts[1] == 130 - expected.size() &&
                    counts[4] == expected.size() && counts[5] == 0 && counts[11] == (seeded + 63) / 64 &&
                    counts[13] == seeded && result.Args.size() == actual.size(), "seed parity and empty dispatch");
            }
            if (!pass) CheckRetest(selector, *arena.GetBuffer(), *slice.Buffer, slice.CullMetaBuffer, cut, inputs);
            stream.AbandonSlice(slice);
        }
    }

    void CheckAtomicSwitch(std::string_view backend) {
        VisBufferSWRasterizer raster;
        VisBufferSWRasterizerDesc rd{};
        rd.PreferredPath = VisBuffer64StoragePath::BufferFallback;
        Require(raster.Init(rd), "visibility raster init");
        GPUClusterDAGSelector selector;
        GPUClusterDAGSelectorDesc sd{};
        sd.MaxInstances = 2;
        sd.MaxOutputClusters = 16;
        Require(selector.Init(sd), "transition selector");
        UnifiedGeometryArena arena;
        UnifiedGeometryArenaDesc ad{};
        ad.InitialCapacityBytes = 1024u * 1024u;
        Require(arena.Init(ad), "switch arena");
        GPUInstanceStream stream;
        Require(stream.Init(), "switch stream");
        auto mesh = MakeTriangle();
        RenderWorld world;
        auto& rec = world.MeshTable.emplace_back();
        rec.NativeMesh = mesh;
        rec.NativeView = mesh->CaptureView();
        RenderMeshInstance detail{};
        detail.EntityID = 101;
        detail.StableUUID = 4001;
        detail.MeshIndex = 0;
        detail.WorldTransform[3].z = -2;
        detail.PrevWorldTransform[3].x = 99;
        detail.HasMotionHistory = true;
        auto proxy = detail;
        proxy.EntityID = 202;
        proxy.StableUUID = 4002;
        auto previous = StaticRepresentation::Detail;
        const auto vp = glm::perspectiveZO(glm::radians(60.0f), 1.0f, 300.f, 0.1f);
        DAGCutConstants cut{};
        PackMatrixColumns(vp, cut.ViewProjCol0, cut.ViewProjCol1, cut.ViewProjCol2, cut.ViewProjCol3);
        std::vector<uint64_t> reference;
        constexpr uint32_t size = 128;
        for (unsigned frame = 0; frame < 3; ++frame) {
            world.Meshes.clear();
            auto owner = AppendStaticRepresentation(world, std::span(&detail, 1), std::span(&proxy, 1),
                frame != 2, frame != 0, previous);
            Require(world.Meshes.size() == 1 && (owner == StaticRepresentation::Proxy) == (frame == 1), "atomic owner");
            const auto& item = world.Meshes.front();
            Require(item.EntityID == (frame == 1 ? 202u : 101u), "atomic picking ID");
            if (previous != owner)
                Require(!item.HasMotionHistory && item.PrevWorldTransform == item.WorldTransform, "switch motion");
            previous = owner;
            RHICommandBuffer upload;
            Require(upload.Init() && upload.Begin(), "transition upload begin");
            const auto slice = stream.BeginUploadSlice(world, &arena, nullptr, &upload);
            Require(slice.Valid && slice.InstanceCount == 1 && upload.End() && upload.Submit() &&
                RHIDevice::Get().WaitIdle(), "transition upload");
            DAGInstanceInput input{};
            input.MaterialIndex = item.EntityID;
            input.ForceDiscreteLOD = 1;
            auto result = Select(selector, *arena.GetBuffer(), *slice.Buffer, cut, std::span(&input, 1),
                                 DAGInstanceCullOptions{slice.CullMetaBuffer});
            Require(result.Draws.size() == 1 && result.Draws[0].MaterialIndex == item.EntityID, "GPU owner");
            RHIBuffer target;
            Require(target.Init(VisBufferSWRasterizer::MakeTransientBufferDesc(size, size, "M50Coverage")), "target");
            VisBufferSWDispatchInputs in{};
            in.Target.BufferTarget = &target;
            in.Target.Width = in.Target.Height = size;
            in.Target.UseBufferFallback = true;
            in.ViewProjection = vp;
            in.Instances = slice.Buffer;
            in.SelectedClusters = selector.GetSelectedClustersBuffer();
            in.GeometryArena = arena.GetBuffer();
            in.ClusterCount = 1;
            in.UseExplicitCullState = true;
            in.ExplicitCull = CullMode::None;
            RHICommandBuffer cmd;
            if (!raster.Prepare(in) || !cmd.Init() || !cmd.Begin() || !raster.RecordClearAndRaster(cmd) ||
                !cmd.End() || !cmd.Submit() || !RHIDevice::Get().WaitIdle())
                throw std::runtime_error(raster.GetDiagnostic());
            raster.StampCompletion({});
            std::vector<uint64_t> pixels;
            Require(raster.ReadbackVisBuffer64(in.Target, pixels), "coverage readback");
            unsigned covered = 0;
            for (auto key : pixels) {
                if (!key) continue;
                uint32_t z, packed, draw, tri;
                UnpackVisBuffer64Key(key, z, packed);
                Require(DecodeVisBufferID32(packed, draw, tri) && draw == 0 && tri == 0 &&
                    std::bit_cast<float>(z) > 0 && std::bit_cast<float>(z) < 1, "depth and draw ID");
                ++covered;
            }
            Require(covered > 100 && (frame == 0 || reference == pixels), "transition coverage mismatch");
            if (!frame) {
                reference = pixels;
                std::ofstream out(std::string("build/m50_coverage_") + std::string(backend) + ".bin", std::ios::binary);
                out.write(reinterpret_cast<const char*>(pixels.data()), pixels.size() * sizeof(uint64_t));
                Require(bool(out), "archive coverage");
            }
            std::cout << "M50 atomic frame=" << frame << " id=" << item.EntityID << " pixels=" << covered << '\n';
            stream.AbandonSlice(slice);
        }
    }

    struct ScaleScene {
        UnifiedGeometryArena Arena;
        GPUInstanceStream Stream;
        GPUInstanceStreamSlice Slice;
        RenderWorld World;
        std::vector<DAGInstanceInput> Inputs;
        DAGCutConstants Cut{};
        glm::mat4 Projection = glm::perspectiveZO(glm::radians(60.0f), 1920.f / 1080.f, 300.f, 0.1f);

        explicit ScaleScene(uint32_t count) {
            auto& mesh = World.MeshTable.emplace_back();
            mesh.NativeMesh = MakeTriangle();
            mesh.NativeView = mesh.NativeMesh->CaptureView();
            UnifiedGeometryArenaDesc ad{};
            ad.InitialCapacityBytes = 1024u * 1024u;
            GPUInstanceStreamDesc sd{};
            sd.InitialInstanceCapacity = count;
            sd.MinSlots = sd.MaxSlots = 1;
            Require(Arena.Init(ad) && Stream.Init(sd), "scale scene init");
            Inputs.resize(count);
            World.Meshes.resize(count);
            for (uint32_t i = 0; i < count; ++i) {
                auto& item = World.Meshes[i];
                item.EntityID = i + 1;
                item.MeshIndex = 0;
                item.WorldTransform[3].z = -10;
                Inputs[i].InstanceIndex = i;
                Inputs[i].MaterialIndex = 500000u + i;
                Inputs[i].ForceDiscreteLOD = 1;
            }
            PackMatrixColumns(Projection, Cut.ViewProjCol0, Cut.ViewProjCol1, Cut.ViewProjCol2, Cut.ViewProjCol3);
            PackMatrixColumns(Projection, Cut.PrevViewProjCol0, Cut.PrevViewProjCol1,
                              Cut.PrevViewProjCol2, Cut.PrevViewProjCol3);
            Cut.CullThresholds.w = 1920;
            Cut.ProjectionParams.z = 1080;
            Cut.Budgets.y = count;
            Cut.FlagsAndArena.x = kDAGCutFlagEnableFrustum;
        }

        void Upload() {
            if (Slice.Valid) Stream.AbandonSlice(Slice);
            RHICommandBuffer cmd;
            Require(cmd.Init() && cmd.Begin(), "begin scale upload");
            Slice = Stream.BeginUploadSlice(World, &Arena, nullptr, &cmd);
            Require(Slice.Valid && Slice.InstanceCount == Inputs.size() && cmd.End() &&
                cmd.Submit() && RHIDevice::Get().WaitIdle(), "scale upload");
        }
    };

    void CheckCapacity() {
        constexpr uint32_t limit = kClusterDAGMaxInstances;
        static_assert(limit == 131072);
        ScaleScene scene(limit + 1);
        scene.Upload();
        GPUClusterDAGSelector selector;
        GPUClusterDAGSelectorDesc desc{};
        desc.MaxInstances = desc.MaxOutputClusters = limit;
        desc.FrameSlotCount = 2;
        Require(selector.Init(desc), "capacity selector");
        auto exercise = [&](uint32_t requested, uint32_t queues, uint32_t draws) {
            Detail::DAGAdmission budget{limit, queues, draws};
            std::vector<DAGInstanceInput> primary, recovery;
            for (uint32_t i = 0; i < requested; ++i)
                (budget.Reserve(1, 0, 3) ? primary : recovery).push_back(scene.Inputs[i]);
            Require(budget.Requested == requested && budget.Fallback == recovery.size(), "capacity accounting");
            std::vector<uint8_t> hits(requested);
            auto dispatch = [&](const auto& batch, DAGSeedStrategy strategy) {
                if (batch.empty()) return;
                DAGInstanceCullOptions options{scene.Slice.CullMetaBuffer, strategy};
                const auto result = Select(selector, *scene.Arena.GetBuffer(), *scene.Slice.Buffer,
                                           scene.Cut, batch, options);
                Require(result.Draws.size() == batch.size() && result.Counters[14] == 0 && result.Counters[15] == 0,
                        "capacity overflow or lost work");
                for (const auto& draw : result.Draws)
                    Require(draw.InstanceIndex < requested && draw.MaterialIndex == 500000u + draw.InstanceIndex &&
                        ++hits[draw.InstanceIndex] == 1, "duplicate draw or remapped material");
            };
            dispatch(primary, DAGSeedStrategy::Compact);
            dispatch(recovery, DAGSeedStrategy::Fused);
            Require(std::count(hits.begin(), hits.end(), uint8_t{1}) == requested, "missing visible IDs");
            std::cout << "M50 capacity requested=" << requested << " primary=" << primary.size()
                      << " recovery=" << recovery.size() << " unique=" << hits.size() << '\n';
        };
        for (auto count : {limit - 1, limit, limit + 1}) exercise(count, limit + 1, limit + 1);
        exercise(259, 7, 259);
        exercise(259, 259, 3);

        // Fill the queue, then shrink it to a partially occupied last row.
        // Padded lanes must never consume a stale cluster from the longer frame.
        scene.Cut.FlagsAndArena.x |= kDAGCutFlagEnableQueueRoute | kDAGCutFlagEnableProgSW;
        scene.Cut.CullThresholds.z = 512;
        for (auto& in : scene.Inputs) in.MaterialFlags = kVisMaterialFlagCutout;
        for (uint32_t n : {limit, 65535u, 65537u}) {
            auto draws = Select(selector, *scene.Arena.GetBuffer(), *scene.Slice.Buffer,
                                scene.Cut, std::span(scene.Inputs).first(n), {});
            DAGQueueRoutingTelemetry queues;
            std::vector<uint32_t> sw, hw, prog;
            std::vector<GPUBVHDispatchArg> args;
            Require(draws.Draws.size() == n && selector.ReadbackQueueRouting(queues, sw, hw, prog, &args) &&
                    args.size() == 6 && queues.ProgrammableClusterCount == n && prog.size() == n,
                    "programmable routing");
            const auto& arg = args[5];
            Require(arg.ActiveCount == n && arg.DispatchX == (n > 65535 ? 64 : n) &&
                    arg.DispatchY == (n > 65535 ? (n + 63) / 64 : 1) && arg.DispatchZ == 1,
                    "programmable dispatch dimensions");
            std::cout << "M50 cutout count=" << n << " groups=" << arg.DispatchX << 'x' << arg.DispatchY << '\n';
            const uint32_t padding = arg.DispatchX * arg.DispatchY - n;
            if (!padding) continue;
            RHIBuffer readback;
            RHIBufferDesc rb{};
            rb.MemoryLocation = RHIMemoryLocation::HostReadback;
            rb.Size = padding * sizeof(uint32_t);
            RHICommandBuffer cmd;
            Require(readback.Init(rb) && cmd.Init() && cmd.Begin(), "padding readback");
            auto& queue = *selector.GetProgrammableQueueBuffer()->GetNative();
            cmd.CopyBuffer(*readback.GetNative(), 0, queue, n * sizeof(uint32_t), rb.Size);
            Require(cmd.End() && cmd.Submit() && RHIDevice::Get().WaitIdle(), "padding copy");
            auto* data = static_cast<const uint32_t*>(readback.Map());
            Require(data && std::all_of(data, data + padding, [](uint32_t x) { return x == UINT32_MAX; }),
                    "uninitialized dispatch padding");
            readback.Unmap();
        }
    }

    struct GPUClock {
        nri::QueryPool* Queries = nullptr;
        RHIBuffer Times;
        GPUClock() {
            auto& device = RHIDevice::Get();
            nri::QueryPoolDesc query{};
            query.queryType = nri::QueryType::TIMESTAMP;
            query.capacity = 3;
            RHIBufferDesc desc{};
            desc.Size = 3 * sizeof(uint64_t);
            desc.MemoryLocation = RHIMemoryLocation::HostReadback;
            Require(device.GetCapabilities().TimestampFrequencyHz > 0 && Times.Init(desc) &&
                device.GetNRICore().CreateQueryPool(*device.GetNRIDevice(), query, Queries) == nri::Result::SUCCESS,
                "GPU timestamp queries");
        }
        ~GPUClock() { if (Queries) RHIDevice::Get().GetNRICore().DestroyQueryPool(Queries); }
        void Mark(RHICommandBuffer& cmd, uint32_t index) {
            const auto& core = RHIDevice::Get().GetNRICore();
            if (!index) core.ResetQueries(*Queries, 0, 3);
            core.CmdEndQuery(*cmd.GetNative(), *Queries, index);
            if (index == 2) core.CmdCopyQueries(*cmd.GetNative(), *Queries, 0, 3, *Times.GetNative(), 0);
        }
        std::array<double, 2> Read() {
            const auto* t = static_cast<const uint64_t*>(Times.Map());
            Require(t && t[2] > t[1] && t[1] > t[0], "timestamp order");
            double ms = 1000.0 / double(RHIDevice::Get().GetCapabilities().TimestampFrequencyHz);
            std::array<double, 2> times{ms * (t[1] - t[0]), ms * (t[2] - t[0])};
            Times.Unmap();
            return times;
        }
    };

    void PositionScaleScene(ScaleScene& scene, bool reject) {
        const uint32_t count = static_cast<uint32_t>(scene.Inputs.size());
        for (uint32_t i = 0; i < count; ++i) {
            auto& m = scene.World.Meshes[i];
            // Each row has 400 single-triangle objects. Every twenty IDs
            // contain 1 visible, 5 distance, 5 size, 4 frustum and 5 hidden.
            const uint32_t reason = reject ? i % 20 : 0;
            const bool tiny = reason >= 6 && reason <= 10;
            const bool outside = reason >= 11 && reason <= 14;
            const bool hidden = reason >= 15;
            float x = (float(i % 400) + 0.5f) / 400;
            float y = (float(i / 400) + 0.5f) / 250;
            float ndcX = reject ? (outside ? 1.5f : (hidden ? -0.9f : 0.1f) + 0.8f * x) : 1.98f * x - 0.99f;
            const float scale = tiny ? 0.005f : 0.032f;
            m.WorldTransform = glm::scale(glm::mat4(1), glm::vec3(scale));
            m.WorldTransform[3] = {ndcX * 10 / scene.Projection[0][0],
                (1.96f * y - 0.98f) * 10 / scene.Projection[1][1], -10, 1};
            m.PrevWorldTransform = m.WorldTransform;
            m.HasMotionHistory = true;
            m.MaxDrawDistance = reason >= 1 && reason <= 5 ? 5.0f : 0.0f;
            m.MinScreenSizePx = tiny ? 1.5f : -1.0f;
        }
    }

    RHIResourceLayout FromNRILayout(nri::Layout layout) {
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

    template<typename Pixel>
    bool ReadbackFrameTexture(RHIDevice& device, const RHITexture& tex, std::vector<Pixel>& outPixels) {
        static_assert(sizeof(Pixel) == 4 || sizeof(Pixel) == 8);
        const auto format = sizeof(Pixel) == 4 ? RHITextureFormat::RGBA8_UNORM : RHITextureFormat::RGBA16_FLOAT;
        if (tex.GetFormat() != format) return false;
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = (std::max)(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * uint32_t(sizeof(Pixel))) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHIBuffer rb;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M50FrameReadback";
        if (!rb.Init(rbDesc)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHIResourceLayout::ShaderResource;

        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), curLayout, RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = bufSize;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, curLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        srcBytes + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * sizeof(Pixel));
        }
        rb.Unmap();
        return true;
    }

    void CheckLiveFrame(std::string_view backend) {
        auto& device = RHIDevice::Get();
        RHISceneRenderer renderer;
        Require(renderer.Init(device, false), "init scene renderer");
        struct Shutdown {
            RHISceneRenderer& Renderer;
            ~Shutdown() { RHIDevice::Get().WaitIdle(); Renderer.Shutdown(); }
        } shutdown{renderer};
        constexpr uint32_t width = 1920, height = 1080;
        RHITexture color, depth;
        auto desc = RHITextureDesc::RenderTarget2D(width, height, RHITextureFormat::RGBA8_UNORM, "M50Frame");
        desc.Usage = desc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        Require(color.Init(desc) && depth.Init(RHITextureDesc::DepthStencil2D(
            width, height, RHITextureFormat::D32_FLOAT, "M50Depth")), "live targets");
        PerspectiveCamera camera(60.0f, float(width) / height, 0.1f, 300.0f);
        camera.SetViewMatrix(glm::mat4(1), glm::vec3(0));
        auto settings = TestSupport::MakeMinimalRenderSettings();
        settings.EnableBindlessMaterials = true;
        settings.EnableClusteredLighting = true;
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        ScaleScene scene(100000);
        auto& world = scene.World;
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.3f, 0.3f, 1));
        sun.Intensity = 2;
        sun.AmbientIntensity = 0.3f;
        sun.CastsShadows = false;
        world.DirectionalLight = sun;
        RHIMaterialDesc md{};
        md.Name = "M50Scale";
        md.CullMode = CullMode::None;
        md.BaseColor = {0.9f, 0.65f, 0.25f, 1};
        auto& material = world.MaterialTable.emplace_back();
        material.RHIMaterialAsset = std::make_shared<RHIMaterial>(md);
        material.AlbedoColor = md.BaseColor;
        material.ContentRevision = 1;
        for (auto& mesh : world.Meshes) {
            mesh.StableUUID = mesh.EntityID;
            mesh.MaterialIndex = 0;
        }
        auto& box = world.MeshTable.emplace_back();
        box.NativeMesh = RHIMesh::CreateCube(1);
        Require(bool(box.NativeMesh), "live occluder");
        box.NativeView = box.NativeMesh->CaptureView();
        std::vector<uint32_t> pixels;
        for (bool reject : {false, true}) {
            PositionScaleScene(scene, reject);
            if (reject) {
                auto& wall = world.Meshes.emplace_back();
                wall.MeshIndex = 1;
                wall.MaterialIndex = 0;
                wall.EntityID = 100001;
                wall.StableUUID = wall.EntityID;
                wall.WorldTransform = glm::scale(glm::mat4(1), glm::vec3(5.2f, 6, 0.05f));
                wall.WorldTransform[3] = {-2.6f, 0, -5, 1};
                wall.PrevWorldTransform = wall.WorldTransform;
                wall.HasMotionHistory = true;
            }
            const std::string layout = reject ? "reject" : "visible";
            bool reconciled = false;
            for (int f = 0; f < 5; ++f) {
                renderer.RenderWorldView(world, camera, &color, &depth, settings, nullptr, {}, f == 0);
                Require(device.WaitIdle() && renderer.WasLastRenderSuccessful(), "live frame submission");
                auto& sample = renderer.GetLastDrawBatchStats().GPUInstances;
                const auto& c = sample.Counters;
                std::cout << "M50 frame " << layout << " f=" << f << " candidates="
                          << renderer.GetLastVisibilityDAGCandidateCount() << " tested=" << c.GPUInstancesTested
                          << " deferred=" << c.DeferredAttempts << " hidden=" << c.CulledHiZ
                          << " visible=" << c.Visible << " fallback=" << sample.CapacityFallback
                          << " gpu_ms=" << renderer.GetLastGPUTimestampMilliseconds() << std::endl;
                if (sample.Valid) {
                    Require(c.Reconciles() && !c.QueueOverflow && !c.DrawOverflow, "live instance totals");
                    // Samples may lag the camera cut by a frame. Require the
                    // exact steady-state population including the opaque wall.
                    const uint32_t expected = reject ? 30001u : 100000u;
                    if (c.GPUInstancesTested == expected && !sample.CapacityFallback &&
                        c.CulledHiZ == (reject ? 25000u : 0u) && c.Visible == (reject ? 5001u : 100000u))
                        reconciled = true;
                }
            }
            Require(reconciled, "live telemetry missing");
            Require(ReadbackFrameTexture(device, color, pixels) &&
                    std::count_if(pixels.begin(), pixels.end(), [&](auto p) { return p != pixels[0]; }) > 1000,
                    "live RGB capture");
            std::ofstream image("build/m50_frame_" + std::string(backend) + "_" + layout + ".rgba", std::ios::binary);
            image.write(reinterpret_cast<const char*>(pixels.data()), pixels.size() * sizeof(uint32_t));
            Require(bool(image), "live frame archive");
            if (!reject) continue;

            // Remove the occluder without cutting history. The very first frame
            // must match the stationary frame after the delayed queue drains.
            world.Meshes.pop_back();
            std::vector<uint32_t> revealed;
            uint32_t recovered = 0;
            for (int f = 0; f < 4; ++f) {
                renderer.RenderWorldView(world, camera, &color, &depth, settings, nullptr, {}, false);
                Require(device.WaitIdle() && renderer.WasLastRenderSuccessful(), "live reveal");
                const auto& sample = renderer.GetLastDrawBatchStats().GPUInstances;
                if (sample.Valid) {
                    Require(sample.Counters.Reconciles(), "live reveal counters");
                    recovered = std::max(recovered, sample.Counters.Recovered);
                }
                if (!f) Require(ReadbackFrameTexture(device, color, revealed), "first frame readback");
            }
            Require(ReadbackFrameTexture(device, color, pixels), "settled frame readback");
            std::cout << "M50 disocclusion recovered=" << recovered << " firstMatchesSettled="
                      << (pixels == revealed) << std::endl;
            Require(recovered == 25000 && pixels == revealed, "first-frame disocclusion");
        }

        // Reuse each owner's identity after a switch. A stale previous transform
        // would create a horizontal streak in the renderer's motion attachment.
        world.Meshes.clear();
        RenderMeshInstance detail{};
        detail.EntityID = 101;
        detail.StableUUID = 4001;
        detail.MeshIndex = 1;
        detail.MaterialIndex = 0;
        detail.WorldTransform[3].z = -5;
        detail.PrevWorldTransform = detail.WorldTransform;
        detail.HasMotionHistory = true;
        auto proxy = detail;
        proxy.EntityID = 202;
        proxy.StableUUID = 4002;
        auto previous = StaticRepresentation::Detail;
        for (int f = 0; f < 3; ++f) {
            world.Meshes.clear();
            const bool useProxy = f == 1;
            if (f) {
                detail.PrevWorldTransform[3].x = 2;
                proxy.PrevWorldTransform[3].x = -2;
            }
            previous = AppendStaticRepresentation(world, std::span(&detail, 1), std::span(&proxy, 1),
                                                  useProxy, true, previous);
            renderer.RenderWorldView(world, camera, &color, &depth, settings, nullptr, {}, !f);
            Require(device.WaitIdle() && renderer.WasLastRenderSuccessful(), "motion frame");
            if (!f) continue;
            auto* motion = renderer.GetLastReceiverMotionValidityTexture();
            std::vector<uint64_t> samples;
            Require(motion && ReadbackFrameTexture(device, *motion, samples), "read motion target");
            const uint64_t center = samples.at((height / 2) * width + width / 2);
            const glm::vec2 velocity = glm::unpackHalf2x16(uint32_t(center));
            const glm::vec2 history = glm::unpackHalf2x16(uint32_t(center >> 32));
            std::cout << "M50 motion owner=" << world.Meshes.front().EntityID << " dx=" << velocity.x
                      << " dy=" << velocity.y << " validity=" << history.x << " previousDepth=" << history.y
                      << std::endl;
            Require(history.x == 0 && history.y > 0 && glm::length(velocity) < 0.001f, "handoff velocity");
        }
    }

    void CheckHierarchyRoots() {
        KiteMeshSource source{};
        source.Name = "M50TwoSlots";
        source.Vertices = {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}};
        source.Normals.assign(4, glm::vec3(0, 0, 1));
        source.UVs = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        source.Indices = {0, 1, 2, 0, 2, 3};
        const auto dag = StaticClusterDAGBuilder::Build(source, {}, {{0, 0, 3}, {1, 3, 3}});
        Require(dag.Success, "build fixture DAG");
        GPUClusterDAGSelector selector;
        GPUClusterDAGSelectorDesc sd{};
        sd.MaxInstances = 4;
        sd.MaxOutputClusters = 16;
        Require(selector.Init(sd), "hierarchy selector");
        UnifiedGeometryArena arena;
        Require(arena.Init({1024 * 1024, 1024 * 1024}), "hierarchy arena");
        for (bool legacy : {true, false}) {
            std::vector<uint8_t> blob;
            uint64_t offset = 0;
            Require((legacy ? StaticClusterDAGBuilder::PackGPUHierarchyBlob(dag.Data, blob)
                            : StaticClusterDAGBuilder::PackGPUBVHBlob(dag.Data, blob, nullptr, true)) &&
                    arena.SuballocateAndUploadRaw(blob.data(), blob.size(), offset), "pack hierarchy");
            GPUInstanceData data[2]{};
            GPUInstanceCullMeta meta[2]{};
            meta[1].MaxDrawDistance = 1;
            for (auto& inst : data) {
                inst.LocalBoundsMinAndScale = {-1, -1, 0, 1};
                inst.LocalBoundsMaxAndPad = {1, 1, 0, 0};
                inst.WorldBoundsSphere = {0, 0, 0, 1.5f};
                inst.MaterialAndFlags = {0, 1, kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident |
                                          kGPUInstanceFlagHasClusterDAG, 0};
                inst.ClusterAndReserved = {0, uint32_t(offset), uint32_t(blob.size()), 0};
            }
            RHIBuffer instances, metadata;
            Require(instances.Init(RHIBufferDesc::Structured(2, sizeof(data[0]), false,
                        RHIMemoryLocation::HostUpload, "M50HierarchyInstances"), data) &&
                    metadata.Init(RHIBufferDesc::Structured(2, sizeof(meta[0]), false,
                        RHIMemoryLocation::HostUpload, "M50HierarchyPolicy"), meta), "upload hierarchy");
            DAGCutConstants cut{};
            cut.CameraPosAndNear = {0, 0, 10, 0.1f};
            cut.ProjectionParams = {720, 1, 720, 1};
            cut.Budgets = {4, 16, 512, 16};
            cut.FlagsAndArena = {0, uint32_t(arena.GetBuffer()->GetSize()), 1, 0};
            std::array<DAGInstanceInput, 4> inputs{};
            for (unsigned i = 0; i < 4; ++i) {
                inputs[i].InstanceIndex = i / 2;
                inputs[i].Reserved1 = 0x80000000u | (i & 1u);
                inputs[i].MaterialIndex = 40 + i;
            }
            for (auto strategy : {DAGSeedStrategy::Fused, DAGSeedStrategy::Compact}) {
                DAGInstanceCullOptions opt{};
                opt.Strategy = strategy;
                opt.Metadata = &metadata;
                auto accepted = Select(selector, *arena.GetBuffer(), instances, cut, inputs, opt);
                auto rejected = Select(selector, *arena.GetBuffer(), instances, cut, std::span(inputs).subspan(2), opt);
                std::cout << "M50 hierarchy legacy=" << legacy << " roots=" << accepted.Counters[5]
                          << " rejectedRoots=" << rejected.Counters[5] << " draws=" << accepted.Draws.size()
                          << " rejectedDraws=" << rejected.Draws.size() << std::endl;
                Require(accepted.Counters[1] == 2 && accepted.Counters[5] == 2 && accepted.Draws.size() == 2 &&
                        rejected.Counters[1] == 2 && rejected.Counters[5] == 0 && rejected.Draws.empty(),
                        "two-slot hierarchy totals");
                auto& d = accepted.Draws;
                Require(d[0].InstanceIndex == 0 && d[1].InstanceIndex == 0 &&
                        d[0].ClusterIndex != d[1].ClusterIndex &&
                        std::min(d[0].MaterialIndex, d[1].MaterialIndex) == 40 &&
                        std::max(d[0].MaterialIndex, d[1].MaterialIndex) == 41, "hierarchy slot identity");
            }
        }
    }

    void CheckScale(std::string_view backend, bool benchmark) {
        const int warmup = benchmark ? 120 : 3;
        const int samples = benchmark ? 3000 : 24;
        constexpr uint32_t count = 100000;
        constexpr uint32_t width = 1920, height = 1080;
        ScaleScene scene(count);
        GPUClusterDAGSelector selector;
        GPUClusterDAGSelectorDesc desc{};
        desc.MaxInstances = desc.MaxOutputClusters = count;
        desc.FrameSlotCount = 2;
        Require(selector.Init(desc), "100K selector");
        GPUClusterCuller builder;
        GPUClusterCullerDesc cd{};
        cd.MaxCandidates = cd.MaxDrawCount = count;
        Require(builder.Init(cd), "100K pyramid builder");
        ConservativeHiZPyramid pyramid;
        Require(pyramid.EnsureResolution(width, height, 14, 1), "100K pyramid");
        VisBufferSWRasterizer raster;
        VisBufferSWRasterizerDesc rd{};
        rd.PreferredPath = VisBuffer64StoragePath::BufferFallback;
        Require(raster.Init(rd), "scale raster init");
        RHIBuffer target;
        Require(target.Init(VisBufferSWRasterizer::MakeTransientBufferDesc(width, height, "M50Scale")), "scale target");
        GPUClock clock;
        RHIBuffer downstream;
        RHIBufferDesc readDesc{};
        readDesc.Size = 64;
        readDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        Require(downstream.Init(readDesc), "cluster totals");
        const std::string prefix = benchmark ? "build/m50_perf_" : "build/m50_100k_";
        std::ofstream trace(prefix + std::string(backend) + ".csv");
        trace << "layout,mode,trial,phase1_ms,visibility_ms,selected,roots,seed_groups,metadata_bytes,raster_draws\n";
        for (bool reject : {false, true}) {
            std::vector<float> depth(width * height, 0.0f);
            if (reject) {
                for (uint32_t y = 0; y < height; ++y)
                    std::fill_n(depth.data() + y * width, width / 2, 0.8f);
            }
            for (unsigned i = 0; i < 2; ++i) {
                Require(UploadDepthMapAndBuildMaxHiZ(builder, pyramid, width, height, depth), "scale depth");
                if (!i) pyramid.PromoteCurrentToHistory(scene.Projection, 14, 1);
            }
            PositionScaleScene(scene, reject);
            scene.Upload();
            Require(scene.Slice.CullMetaLease.IsLive() && bool(scene.Slice.CullMetaBuffer) == reject,
                    "neutral metadata binding and reactivation");
            const char* layout = reject ? "reject" : "visible";
            std::array<std::vector<double>, 3> totals;
            std::array<uint32_t, 3> selected{}, roots{}, groups{};
            for (int trial = -warmup; trial < samples; ++trial) {
                if (trial % 250 == 0) std::cout << "M50 layout=" << layout << " frame=" << trial << std::endl;
                // Rotate order to distribute boost and thermal effects.
                for (int k = 0; k < 3; ++k) {
                    const int mode = (trial + k + warmup) % 3;
                    auto cut = scene.Cut;
                    cut.HiZParams = {width, height, float(pyramid.GetLevelCount()), 1};
                    DAGInstanceCullOptions opt{};
                    if (mode) {
                        cut.FlagsAndArena.x |= kDAGCutFlagEnableHiZ;
                        opt.Metadata = scene.Slice.CullMetaBuffer;
                        opt.RetestInstances = true;
                        opt.Strategy = mode == 1 ? DAGSeedStrategy::Fused : DAGSeedStrategy::Compact;
                    }
                    const auto& arena = *scene.Arena.GetBuffer();
                    if (trial == -warmup) {
                        auto result = Select(selector, arena, *scene.Slice.Buffer, cut, scene.Inputs, opt,
                                             mode ? &pyramid : nullptr);
                        auto& c = result.Counters;
                        roots[mode] = c[5];
                        groups[mode] = c[11];
                        selected[mode] = uint32_t(result.Draws.size());
                        std::cout << "M50 scale " << layout << " mode=" << mode << " selected=" << selected[mode]
                                  << " distance=" << c[1] << " size=" << c[2] << " frustum=" << c[3]
                                  << " hidden=" << c[8] << " roots=" << c[5] << " groups=" << c[11] << '\n';
                        Require(c[0] == count && !c[14] && !c[15] && selected[mode] ==
                            (reject ? (mode ? 5000u : 80000u) : count), "100K classification");
                        if (reject && mode) Require(c[1] == 25000 && c[2] == 25000 && c[3] == 20000 &&
                            c[8] == 25000, "100K exclusive reasons");
                        std::vector<bool> seen(count);
                        for (auto& draw : result.Draws) {
                            uint32_t id = draw.InstanceIndex;
                            Require(id < count && !seen[id] && draw.MaterialIndex == 500000 + id &&
                                (!reject || (mode ? id % 20 == 0 : id % 20 < 11 || id % 20 >= 15)), "100K ID");
                            seen[id] = true;
                        }
                    }
                    Require(selector.Prepare(cut, scene.Inputs, arena, *scene.Slice.Buffer,
                        mode ? &pyramid : nullptr, nullptr, nullptr, 2, nullptr, opt), "100K prepare");
                    VisBufferSWDispatchInputs in{};
                    in.Target.BufferTarget = &target;
                    in.Target.Width = width;
                    in.Target.Height = height;
                    in.Target.UseBufferFallback = true;
                    in.ViewProjection = scene.Projection;
                    in.Instances = scene.Slice.Buffer;
                    in.SelectedClusters = selector.GetSelectedClustersBuffer();
                    in.GeometryArena = &arena;
                    GPUClusterCullPrepParams view{};
                    view.ViewID = 14;
                    view.TargetGeneration = 1;
                    view.ProjMatrixZO = scene.Projection;
                    auto* meshArgs = selector.GetMeshTaskArgBuffer();
                    Require(builder.PrepareTwoPhaseDAG(scene.Slice, scene.Arena, *in.SelectedClusters, *meshArgs,
                                                        count, view, pyramid), "cluster culling prepare");
                    // Frozen occluder. The reference defers all 25K hidden clusters downstream.
                    // Check the predicted raster count against both GPU phases below.
                    in.ClusterCount = reject ? (mode ? 5000 : 55000) : count;
                    in.UseIndirectQueue = true;
                    in.SWClusterQueue = builder.GetActivePhase1LookupBuffer();
                    in.UseExplicitCullState = true;
                    in.ExplicitCull = CullMode::None;
                    RHICommandBuffer cmd;
                    Require(raster.Prepare(in) && cmd.Init() && cmd.Begin(), "scale begin");
                    clock.Mark(cmd, 0);
                    Require(selector.RecordSelect(cmd), "scale selection");
                    clock.Mark(cmd, 1);
                    auto transition = [&](const RHIBuffer* buffer, RHIAccess from, RHIAccess to) {
                        cmd.TransitionBuffer(buffer->GetNative(), from, to,
                                             RHIPipelineStage::ComputeShader, RHIPipelineStage::ComputeShader);
                    };
                    constexpr auto write = RHIAccess::ShaderResourceStorage;
                    constexpr auto read = RHIAccess::ShaderResourceRead;
                    transition(in.SelectedClusters, write, read);
                    transition(meshArgs, write, read);
                    Require(builder.RecordPhase1Cull(cmd), "cluster culling");
                    transition(in.SWClusterQueue, write, read);
                    transition(builder.GetActivePhase1CountBuffer(), write, read);
                    Require(raster.RecordClearAndRaster(cmd), "scale raster");
                    if (mode) {
                        transition(in.SelectedClusters, read, write);
                        transition(meshArgs, read, write);
                        Require(selector.RecordSelectPhase2(cmd), "instance retest");
                        transition(in.SelectedClusters, write, read);
                        transition(meshArgs, write, read);
                    }
                    RHIBarrierGroup barrier;
                    barrier.AddGlobal({write, read, RHIPipelineStage::ComputeShader, RHIPipelineStage::ComputeShader});
                    cmd.PipelineBarrier(barrier);
                    Require(builder.RecordPhase2Retest(cmd), "cluster retest");
                    clock.Mark(cmd, 2);
                    // A read-to-read transition alone does not order a copy on a
                    // separate engine after the original compute writes.
                    RHIBarrierGroup readbackBarrier;
                    readbackBarrier.AddGlobal({write, RHIAccess::CopySource,
                        RHIPipelineStage::ComputeShader, RHIPipelineStage::Copy});
                    cmd.PipelineBarrier(readbackBarrier);
                    auto copyCounts = [&](const RHIBuffer* buffer, RHIAccess access, uint64_t dest) {
                        cmd.TransitionBuffer(buffer->GetNative(), access, RHIAccess::CopySource,
                                             RHIPipelineStage::ComputeShader, RHIPipelineStage::Copy);
                        cmd.CopyBuffer(*downstream.GetNative(), dest, *buffer->GetNative(), 0, 32);
                        cmd.TransitionBuffer(buffer->GetNative(), RHIAccess::CopySource, write,
                                             RHIPipelineStage::Copy, RHIPipelineStage::ComputeShader);
                    };
                    copyCounts(builder.GetActivePhase1CountBuffer(), read, 0);
                    copyCounts(builder.GetActivePhase2CountBuffer(), write, 32);
                    transition(in.SWClusterQueue, read, write);
                    transition(in.SelectedClusters, read, write);
                    transition(meshArgs, read, write);
                    Require(cmd.End() && cmd.Submit() && RHIDevice::Get().WaitIdle(), "scale submit");
                    builder.StampCompletion({});
                    auto* counts = static_cast<const uint32_t*>(downstream.Map());
                    Require(counts, "map cluster totals");
                    if (trial == -warmup || counts[0] != in.ClusterCount || counts[8])
                        std::cout << "M50 downstream draws=" << counts[0] << " deferred=" << counts[3]
                                  << " evaluated=" << counts[6] << " selected=" << counts[7]
                                  << " phase2=" << counts[8] << " occluded=" << counts[13] << std::endl;
                    Require(counts[0] == in.ClusterCount && counts[1] == counts[0] && counts[8] == 0 &&
                            counts[3] == (reject && !mode ? 25000u : 0u) &&
                            counts[13] == counts[3], "100K downstream results");
                    downstream.Unmap();
                    raster.StampCompletion({});
                    selector.StampCompletion({});
                    const auto times = clock.Read();
                    if (trial >= 0) totals[mode].push_back(times[1]);
                    trace << layout << ',' << mode << ',' << trial << ',' << times[0] << ',' << times[1] << ','
                          << selected[mode] << ',' << roots[mode] << ',' << groups[mode]
                          << ',' << scene.Stream.GetStats().CullMetaCapacityBytes << ',' << in.ClusterCount << '\n';
                    if (trial == -1 && mode) {
                        std::vector<uint64_t> pixels;
                        Require(raster.ReadbackVisBuffer64(in.Target, pixels), "scale image");
                        DAGResult frame;
                        Require(selector.ReadbackSelection(frame.Cut, frame.Clusters, frame.Draws, frame.Args),
                                "scale draw table");
                        std::string stem = prefix + std::string(backend) + "_" + layout + std::to_string(mode);
                        std::ofstream image(stem + ".bin", std::ios::binary);
                        std::ofstream ids(stem + ".ids", std::ios::binary);
                        std::vector<bool> seen(count);
                        size_t coverage = 0;
                        for (uint64_t key : pixels) {
                            uint32_t depthBits, packed, index, triangle, id = 0;
                            UnpackVisBuffer64Key(key, depthBits, packed);
                            if (depthBits) {
                                Require(DecodeVisBufferID32(packed, index, triangle) && triangle == 0 &&
                                        index < frame.Draws.size(), "invalid scale visibility key");
                                uint32_t original = frame.Draws[index].InstanceIndex;
                                Require(original < count && (!reject || original % 20 == 0), "unexpected contributor");
                                seen[original] = true;
                                id = original + 1;
                                ++coverage;
                            }
                            image.write(reinterpret_cast<const char*>(&depthBits), sizeof(depthBits));
                            ids.write(reinterpret_cast<const char*>(&id), sizeof(id));
                        }
                        Require(coverage > 1000 && bool(image) && bool(ids) &&
                                std::count(seen.begin(), seen.end(), true) == in.ClusterCount,
                                "missing scale contributors");
                    }
                }
            }
            for (int mode = 0; mode < 3; ++mode) {
                auto& samples = totals[mode];
                std::sort(samples.begin(), samples.end());
                const auto p95 = (samples.size() * 95 + 99) / 100 - 1;
                const auto mid = samples.size() / 2;
                const double median = (samples[mid] + samples[(samples.size() - 1) / 2]) * 0.5;
                std::cout << "M50 total " << layout << " mode=" << mode << " median_ms=" << median
                          << " p95_ms=" << samples[p95] << " p95_ratio=" << samples[p95] / totals[0][p95] << '\n';
            }
        }
        Require(bool(trace), "archive trace");
    }

    void RunGPU(std::string_view backend, bool benchmark, bool live) {
        Require(backend == "D3D12" || backend == "Vulkan", "backend");
        JobSystem::Init(4);
        auto& device = RHIDevice::Get();
        RHIDeviceDesc desc{};
        desc.PreferredBackend = backend == "Vulkan" ? RHIType::Vulkan : RHIType::Direct3D12;
        desc.AllowFallback = false;
        desc.Headless = true;
        desc.EnableValidation = !benchmark;
        Require(device.Init(desc), "headless RHI init");
        struct Cleanup {
            ~Cleanup() {
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIShaderCompiler::Get().Shutdown();
                RHIDevice::Get().Shutdown();
                JobSystem::Shutdown();
            }
        } cleanup;
        Require(RHIShaderCompiler::Get().Init(), "compiler init");
        const auto errors = GetRHIValidationErrorCount();
        if (live) {
            CheckLiveFrame(backend);
        } else if (!benchmark) {
            CheckIndirect();
            CheckSeeds();
            CheckHierarchyRoots();
            CheckAtomicSwitch(backend);
            CheckCapacity();
        }
        if (!live) CheckScale(backend, benchmark);
        Require(errors == GetRHIValidationErrorCount(), "RHI validation error");
        std::cout << "M50 GPU " << backend << " PASS\n";
    }

    void CheckMetadata() {
        static_assert(sizeof(GPUInstanceData) == 256 && sizeof(DAGInstanceInput) == 32);
        static_assert(sizeof(GPUInstanceCullMeta) == 16 && alignof(GPUInstanceCullMeta) == 16);
        static_assert(offsetof(DAGInstanceInput, InstanceIndex) == 0);
        static_assert(offsetof(DAGInstanceInput, MaterialIndex) == 4);
        static_assert(offsetof(DAGInstanceInput, Reserved1) == 28);
        RenderMeshInstance a{}, b{};
        a.MaxDrawDistance = 32;
        a.MinScreenSizePx = 1.5f;
        a.IsHLODProxy = a.DisableHiZInstanceCull = a.DisableShadowDistanceCull = true;
        b.MaxDrawDistance = 95;
        Require(Detail::PackCullMeta(a) == GPUInstanceCullMeta{32, 1.5f, 0, 7}, "metadata ABI");
        Require(Detail::PackCullMeta(b) == GPUInstanceCullMeta{95, 0, 0, 0}, "inherited size");
        Detail::InstanceCullMirror mirror;
        struct Slot {
            uint64_t Epoch = 0;
            std::vector<GPUInstanceCullMeta> Data;
        } x, y;
        uint64_t epoch = 1;
        auto sync = [&](Slot& slot, std::initializer_list<const RenderMeshInstance*> meshes, size_t expected) {
            ++epoch;
            mirror.Resize(meshes.size());
            size_t index = 0;
            std::vector<GPUInstanceCullMeta> reference;
            for (auto* mesh : meshes) {
                reference.push_back(mesh ? Detail::PackCullMeta(*mesh) : GPUInstanceCullMeta{});
                mirror.Set(index++, reference.back(), epoch);
            }
            if (slot.Data.size() != meshes.size()) slot.Epoch = 0;
            slot.Data.resize(meshes.size());
            size_t touched = 0;
            Require(mirror.Upload(slot.Epoch, [&](size_t start, const auto* data, size_t count) {
                std::copy_n(data, count, slot.Data.begin() + start);
                touched += count;
                return true;
            }), "mirror upload");
            slot.Epoch = epoch;
            Require(touched == expected && reference == slot.Data, "delta differs from fresh upload");
            const auto active = std::count_if(reference.begin(), reference.end(),
                [](const auto& meta) { return meta != GPUInstanceCullMeta{}; });
            Require(mirror.NonNeutral == size_t(active), "neutral metadata count");
        };
        sync(x, {&a, &b}, 2);
        sync(y, {&a, &b}, 2);
        a.MinScreenSizePx = -1;
        sync(x, {&a, &b}, 1);
        sync(x, {&a, &b}, 0);
        b.MaxDrawDistance = 97;
        sync(y, {&a, &b}, 2);
        sync(x, {&b, &a}, 2);
        sync(x, {&b, &a, &a, &b}, 4);
        sync(x, {nullptr, &a, &a, &b}, 1);
        sync(x, {&a}, 1);
        sync(x, {}, 0);
        RenderMeshInstance inherited{};
        sync(x, {&inherited}, 1);
        Require(mirror.NonNeutral == 1, "inherited screen size needs policy");
        inherited.MinScreenSizePx = -1;
        sync(x, {&inherited}, 1);
        Require(mirror.NonNeutral == 0, "explicit size opt-out is neutral");
        sync(x, {&b}, 1);
        Require(!mirror.Upload(0, [](auto...) { return false; }), "write failure must propagate");
        std::cout << "M50 metadata layouts=256/32/16 full+delta lag reorder resize tombstone reuse PASS\n";
    }
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--cpu-only") {
            CheckMetadata();
            CheckShadowBounds();
            return 0;
        }
        if (argc == 3) {
            const std::string_view mode(argv[1]);
            Require(mode == "--gpu" || mode == "--benchmark" || mode == "--frame", "unknown GPU mode");
            RunGPU(argv[2], mode == "--benchmark", mode == "--frame");
            return 0;
        }
        throw std::runtime_error("Unexpected suite B arguments");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
