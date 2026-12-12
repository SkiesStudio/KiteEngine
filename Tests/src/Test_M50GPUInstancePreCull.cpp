#include <Kite/ClusterDAGData.hpp>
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
            Require(slice.Valid && slice.InstanceCount == world.Meshes.size() + 2 &&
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
        if (!culler.DeclareCurrentMaxHiZPasses(graph, depthRes, hizRes, "M50HiZMax") ||
            !graph.Compile(true, true)) {
            return false;
        }

        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        uint32_t dispCount = 0u;
        const bool recOk = culler.RecordCurrentMaxHiZ(cmd, graph, &depthTex, pyramid, dispCount, "M50HiZMax", nullptr);
        graph.EndRecording();
        if (!recOk || !cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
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
    }

    void RunGPU(std::string_view backend) {
        Require(backend == "D3D12" || backend == "Vulkan", "backend");
        JobSystem::Init(4);
        auto& device = RHIDevice::Get();
        RHIDeviceDesc desc{};
        desc.PreferredBackend = backend == "Vulkan" ? RHIType::Vulkan : RHIType::Direct3D12;
        desc.AllowFallback = false;
        desc.Headless = true;
        desc.EnableValidation = true;
        Require(device.Init(desc), "headless RHI init");
        struct Cleanup {
            ~Cleanup() {
                RHIShaderCompiler::Get().Shutdown();
                RHIDevice::Get().Shutdown();
                JobSystem::Shutdown();
            }
        } cleanup;
        Require(RHIShaderCompiler::Get().Init(), "compiler init");
        CheckIndirect();
        CheckSeeds();
        CheckAtomicSwitch(backend);
        CheckCapacity();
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
        if (argc == 3 && std::string_view(argv[1]) == "--gpu") {
            RunGPU(argv[2]);
            return 0;
        }
        throw std::runtime_error("Unexpected suite B arguments");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
