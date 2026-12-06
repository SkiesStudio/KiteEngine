#include <Kite/Components.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderTransientFrame.hpp>
#include <Kite/RenderTransientGraph.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/ViewRequest.hpp>
#include "Test_MinimalRenderSettings.hpp"
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHITransientResources.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <glm/gtc/matrix_transform.hpp>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    using namespace Kite;

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    double ComputePSNRRGBA8(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mse = 0.0;
        for (size_t i = 0; i < a.size(); ++i) {
            const double diff = static_cast<double>(a[i]) - static_cast<double>(b[i]);
            mse += diff * diff;
        }
        mse /= static_cast<double>(a.size());
        if (mse <= 1e-12) return 120.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    bool ReadbackTextureRegionRGBA8(RHI::RHIDevice& device,
                                    const RHI::RHITexture& tex,
                                    RHI::RHIResourceLayout currentLayout,
                                    uint32_t mipLevel,
                                    uint32_t width,
                                    uint32_t height,
                                    std::vector<uint8_t>& outBytes) {
        if (!tex.IsValid() || !device.WaitIdle()) return false;
        const auto align = std::max<uint32_t>(
            256u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowBytes = width * 4u;
        const uint32_t rowPitch = (rowBytes + align - 1u) & ~(align - 1u);
        const uint32_t sliceAlign = std::max<uint32_t>(
            512u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureSlice);
        const uint32_t slicePitch = (rowPitch * height + sliceAlign - 1u) & ~(sliceAlign - 1u);

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc bd{};
        bd.Size = slicePitch;
        bd.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M29BUnifiedRB";
        if (!rb.Init(bd)) return false;

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin() || !cmd.KeepAlive(tex.AcquireLease()) || !cmd.KeepAlive(rb.AcquireLease())) {
            return false;
        }
        if (currentLayout != RHI::RHIResourceLayout::CopySource) {
            RHI::RHIBarrierGroup b;
            b.AddTexture(RHI::RHITextureBarrier{
                tex.GetNative(), currentLayout, RHI::RHIResourceLayout::CopySource,
                RHI::RHISubresourceRange{ static_cast<uint16_t>(mipLevel), 1u, 0u, 1u }
            });
            cmd.PipelineBarrier(b);
        }
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = slicePitch;
        nri::TextureRegionDesc region{};
        region.mipOffset = static_cast<uint16_t>(mipLevel);
        region.width = static_cast<uint16_t>(width);
        region.height = static_cast<uint16_t>(height);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outBytes.clear();
        outBytes.reserve(static_cast<size_t>(rowBytes) * height);
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t* src = mapped + static_cast<size_t>(y) * rowPitch;
            outBytes.insert(outBytes.end(), src, src + rowBytes);
        }
        rb.Unmap();
        return true;
    }

    bool TestCpuUnifiedRDGDeadPassCulling() {
        bool ok = true;
        RenderGraph graph;
        graph.SetEnableDeadPassCulling(true);
        graph.SetViewKind(RenderViewKind::Main);

        auto tLive0 = graph.CreateTexture("Live0", RHI::RHITextureDesc::RenderTarget2D(64, 64));
        auto tLiveOut = graph.CreateTexture("LiveOut", RHI::RHITextureDesc::RenderTarget2D(64, 64));
        auto tDead = graph.CreateTexture("DeadTex", RHI::RHITextureDesc::RenderTarget2D(64, 64));
        auto tOverwrite = graph.CreateTexture("OverwriteTex", RHI::RHITextureDesc::RenderTarget2D(64, 64));
        auto bDead = graph.CreateBuffer("DeadBuf", RHI::RHIBufferDesc::Structured(64, 16, true));
        auto bSideEffect = graph.CreateBuffer("SideEffectBuf", RHI::RHIBufferDesc::Structured(64, 16, true));

        graph.AddPass("LivePassA", {
            { tLive0, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write,
              RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
        });
        graph.AddPass("DeadProducer", {
            { tDead, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write,
              RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
        });
        graph.DeclareTransientBuffer("DeadProducer", bDead, RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write);

        graph.AddPass("DeadConsumer", {
            { tDead, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read }
        });
        graph.DeclareTransientBuffer("DeadConsumer", bDead, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read);

        // Stale prior write overwritten via full Load::Clear in OverwriteConsumer -> must allow DeadOverwritePrior to cull.
        graph.AddPass("DeadOverwritePrior", {
            { tOverwrite, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write,
              RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
        });
        graph.AddPass("LivePassB", {
            { tLive0, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
            { tOverwrite, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write,
              RenderGraph::Load::Clear, RenderGraph::Store::Preserve },
            { tLiveOut, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write,
              RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
        });
        graph.AddPass("SideEffectPass", {});
        graph.DeclareTransientBuffer("SideEffectPass", bSideEffect, RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write);

        graph.MarkOutput(tLiveOut);
        graph.MarkPassSideEffect("SideEffectPass");

        ok &= Check(graph.Compile(false, true), "C29B-05: CPU Unified RDG compile with dead pass culling must succeed");
        const auto stats = graph.GetCompileStats();
        std::cout << "[INFO] CPU DeadPassCulling total=" << stats.TotalPasses
                  << " live=" << stats.LivePasses
                  << " culledPasses=" << stats.CulledPasses
                  << " culledTransients=" << stats.CulledTransientResources << "\n";

        ok &= Check(!graph.IsPassCulled("LivePassA") && !graph.IsPassCulled("LivePassB"),
                    "C29B-05: Live producer/consumer passes must not be culled");
        ok &= Check(!graph.IsPassCulled("SideEffectPass"),
                    "C29B-05: MarkPassSideEffect must keep side-effect pass alive");
        ok &= Check(graph.IsPassCulled("DeadProducer") && graph.IsPassCulled("DeadConsumer"),
                    "C29B-05: Unconsumed transient branch must be culled");
        ok &= Check(graph.IsPassCulled("DeadOverwritePrior"),
                    "C29B-05: Prior write fully overwritten by Load::Clear must be culled");
        ok &= Check(stats.CulledPasses >= 3u && stats.CulledTransientResources >= 2u,
                    "C29B-05: Culled pass and transient resource counts must increment");

        // Verify RenderPassScheduler skips Record() on culled IRenderPass adapters.
        RenderGraph schedGraph;
        schedGraph.SetEnableDeadPassCulling(true);
        auto outTex = schedGraph.CreateTexture("SchedOut", RHI::RHITextureDesc::RenderTarget2D(32, 32));
        auto deadTex = schedGraph.CreateTexture("SchedDead", RHI::RHITextureDesc::RenderTarget2D(32, 32));
        schedGraph.MarkOutput(outTex);

        uint32_t deadRecordCalls = 0u;
        uint32_t liveRecordCalls = 0u;
        RenderPassScheduler scheduler;
        scheduler.Add(std::make_unique<CallbackRenderPass>(
            "CulledFeaturePass",
            nullptr,
            [&](const RenderPassContext&) {
                ++deadRecordCalls;
                return RenderPassResult{};
            },
            [&](RenderGraph& g) {
                g.AddPass("UnusedSubpass", {
                    { deadTex, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write,
                      RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
                });
            }));
        scheduler.Add(std::make_unique<CallbackRenderPass>(
            "LiveFeaturePass",
            nullptr,
            [&](const RenderPassContext&) {
                ++liveRecordCalls;
                return RenderPassResult{};
            },
            [&](RenderGraph& g) {
                g.AddPass("MainOutSubpass", {
                    { outTex, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write,
                      RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
                });
            }));

        RenderPassContext ctx{};
        ctx.Graph = &schedGraph;
        ok &= Check(bool(scheduler.Configure(ctx)), "RenderPassScheduler::Configure must succeed");
        scheduler.Declare(schedGraph);
        ok &= Check(schedGraph.Compile(false, true), "SchedGraph compile must succeed");
        ok &= Check(bool(scheduler.Prepare(ctx)), "RenderPassScheduler::Prepare must succeed");
        ok &= Check(bool(scheduler.Record(ctx)), "RenderPassScheduler::Record must succeed");
        ok &= Check(deadRecordCalls == 0u && liveRecordCalls == 1u,
                    "C29B-05: RenderPassScheduler must skip Record() when all declared graph passes are culled");
        return ok;
    }

    bool TestCpu2DIntervalPackedAllocator() {
        bool ok = true;
        for (uint32_t heapTier : { 0u, 1u }) {
            RenderTransientGraph graph;
            const uint32_t W = 2560u, H = 1440u;
            const uint64_t gran = 4096ull;
            auto makeMem = [&](uint64_t bytes, uint64_t align, RHI::RHITransientHeapCategory cat) {
                RenderTransientGraph::MemoryRequirements m{};
                m.SizeBytes = bytes;
                m.Alignment = align;
                m.Granularity = gran;
                m.MemoryType = 1u;
                m.HeapCategory = cat;
                return m;
            };

            const auto rVis64 = graph.AddResource({
                "Vis64", RenderTransientGraph::Kind::TransientTexture,
                RHI::RHITextureDesc::StorageTexture2D(W, H, RHI::RHITextureFormat::R64_UINT),
                makeMem(static_cast<uint64_t>(W) * H * 8ull, 65536ull, RHI::RHITransientHeapCategory::Texture),
                false, true
            });
            const auto rDepth = graph.AddResource({
                "Depth", RenderTransientGraph::Kind::TransientTexture,
                RHI::RHITextureDesc::DepthStencil2D(W, H, RHI::RHITextureFormat::D32_FLOAT),
                makeMem(static_cast<uint64_t>(W) * H * 4ull, 65536ull, RHI::RHITransientHeapCategory::RenderTargetOrDepth),
                false, true
            });
            const auto rNormal = graph.AddResource({
                "Normal", RenderTransientGraph::Kind::TransientTexture,
                RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA16_FLOAT),
                makeMem(static_cast<uint64_t>(W) * H * 8ull, 65536ull, RHI::RHITransientHeapCategory::RenderTargetOrDepth),
                false, true
            });
            const auto rTileBuf = graph.AddResource({
                "TileBuf", RenderTransientGraph::Kind::TransientBuffer,
                RHI::RHIBufferDesc::Structured(1024u * 1024u, 16u, true),
                makeMem(16ull * 1024ull * 1024ull, 256ull, RHI::RHITransientHeapCategory::Buffer),
                false, true
            });
            const auto rHDR = graph.AddResource({
                "HDR", RenderTransientGraph::Kind::TransientTexture,
                RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA16_FLOAT),
                makeMem(static_cast<uint64_t>(W) * H * 8ull, 65536ull, RHI::RHITransientHeapCategory::RenderTargetOrDepth),
                false, true
            });
            const auto rBloom = graph.AddResource({
                "BloomFull", RenderTransientGraph::Kind::TransientTexture,
                RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA16_FLOAT),
                makeMem(static_cast<uint64_t>(W) * H * 8ull, 65536ull, RHI::RHITransientHeapCategory::RenderTargetOrDepth),
                false, true
            });
            const auto rSpecular = graph.AddResource({
                "SpecularTex", RenderTransientGraph::Kind::TransientTexture,
                RHI::RHITextureDesc::StorageTexture2D(W, H, RHI::RHITextureFormat::RGBA16_FLOAT),
                makeMem(static_cast<uint64_t>(W) * H * 8ull, 65536ull, RHI::RHITransientHeapCategory::Texture),
                false, true
            });
            const auto rPost = graph.AddResource({
                "Post", RenderTransientGraph::Kind::TransientTexture,
                RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA8_UNORM),
                makeMem(static_cast<uint64_t>(W) * H * 4ull, 65536ull, RHI::RHITransientHeapCategory::RenderTargetOrDepth),
                false, true
            });
            const auto rMask = graph.AddResource({
                "MaskR8", RenderTransientGraph::Kind::TransientTexture,
                RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::R8_UNORM),
                makeMem(static_cast<uint64_t>(W) * H, 65536ull, RHI::RHITransientHeapCategory::RenderTargetOrDepth),
                false, true
            });

            using U = RenderTransientGraph::Usage;
            using A = RenderTransientGraph::Access;
            using L = RenderTransientGraph::Load;
            using S = RenderTransientGraph::Store;
            const auto p0 = graph.AddPass({ "Stage1VisAndTile", {
                { rVis64, U::Storage, A::Write, L::None, S::Preserve },
                { rDepth, U::DepthAttachment, A::Write, L::Clear, S::Preserve },
                { rTileBuf, U::Storage, A::Write, L::None, S::Preserve }
            } });
            const auto p1 = graph.AddPass({ "Stage2ResolveNormal", {
                { rVis64, U::ShaderResource, A::Read },
                { rTileBuf, U::ShaderResource, A::Read },
                { rNormal, U::ColorAttachment, A::Write, L::Clear, S::Preserve }
            }, { p0 } });
            const auto p2 = graph.AddPass({ "Stage3DeferredHDR", {
                { rDepth, U::DepthAttachment, A::Read },
                { rNormal, U::ShaderResource, A::Read },
                { rSpecular, U::Storage, A::Write, L::None, S::Preserve },
                { rHDR, U::ColorAttachment, A::Write, L::Clear, S::Preserve }
            }, { p1 } });
            const auto p3 = graph.AddPass({ "Stage4Bloom", {
                { rSpecular, U::ShaderResource, A::Read },
                { rHDR, U::ShaderResource, A::Read },
                { rBloom, U::ColorAttachment, A::Write, L::Clear, S::Preserve }
            }, { p2 } });
            graph.AddPass({ "Stage5PostAndMask", {
                { rBloom, U::ShaderResource, A::Read },
                { rPost, U::ColorAttachment, A::Write, L::Clear, S::Preserve },
                { rMask, U::ColorAttachment, A::Write, L::Clear, S::Preserve }
            }, { p3 } });

            RenderTransientGraph::Plan plan{};
            std::string err;
            ok &= Check(graph.Compile(plan, { true, heapTier }, &err),
                        "C29B-06: 2D interval-packed plan compile must succeed");
            std::cout << "[INFO] CPU 2D Aliasing heapTier=" << heapTier
                      << " unaliased=" << (plan.UnaliasedAllocationBytes / (1024.0 * 1024.0)) << " MB"
                      << " planned=" << (plan.PlannedAllocationBytes / (1024.0 * 1024.0)) << " MB"
                      << " heaps=" << plan.BlockCount
                      << " aliasEvents=" << plan.AliasEvents.size() << "\n";

            ok &= Check(plan.Mode == RenderTransientGraph::AllocationKind::IntervalPacked &&
                        !plan.AliasEvents.empty(),
                        "C29B-06: IntervalPacked mode and AliasEvents must be generated");
            ok &= Check(plan.PlannedAllocationBytes * 100ull <= plan.UnaliasedAllocationBytes * 70ull,
                        "C29B-06: 1440p 2D interval-packed plan must achieve >= 30% VRAM savings");

            // Verify zero byte overlap among time-overlapping resources and granularity separation on concurrent Tex+Buf.
            for (size_t i = 0; i < plan.Lifetimes.size(); ++i) {
                const auto& li = plan.Lifetimes[i];
                const auto& ai = plan.Allocations[i];
                const bool texI = plan.Resources[li.Id].Type == RenderTransientGraph::Kind::TransientTexture;
                const uint64_t endI = ai.OffsetBytes + li.Key.SizeBytes;
                for (size_t j = i + 1; j < plan.Lifetimes.size(); ++j) {
                    const auto& lj = plan.Lifetimes[j];
                    const auto& aj = plan.Allocations[j];
                    if (ai.Block != aj.Block) continue;
                    const bool timeOverlap = !(li.LastPass < lj.FirstPass || lj.LastPass < li.FirstPass);
                    if (!timeOverlap) continue;
                    const bool texJ = plan.Resources[lj.Id].Type == RenderTransientGraph::Kind::TransientTexture;
                    uint64_t sI = ai.OffsetBytes, eI = endI;
                    uint64_t sJ = aj.OffsetBytes, eJ = aj.OffsetBytes + lj.Key.SizeBytes;
                    if (texI != texJ) {
                        sI = (sI / gran) * gran;
                        eI = ((eI + gran - 1ull) / gran) * gran;
                        sJ = (sJ / gran) * gran;
                        eJ = ((eJ + gran - 1ull) / gran) * gran;
                    }
                    ok &= Check(!(sI < eJ && sJ < eI),
                                "C29B-06: Concurrent heap occupants must not overlap in bytes/granularity pages");
                }
            }
        }
        return ok;
    }

    bool TestSubresourceMipBarriersGPU(RHI::RHIDevice& device, const char* label) {
        bool ok = true;
        RHI::RHITextureDesc desc = RHI::RHITextureDesc::RenderTarget2D(32, 32, RHI::RHITextureFormat::RGBA8_UNORM, "M29B_MipChainTex");
        desc.MipLevels = 4u;
        desc.Usage = RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::CopyDest | RHI::RHITextureUsage::ShaderResource;

        RHI::RHITexture tex;
        ok &= Check(tex.Init(desc), "Subresource mip texture init must succeed");
        if (!ok) return false;

        const uint32_t align = std::max<uint32_t>(
            256u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowBytes = 32u * 4u;
        const uint32_t rowPitch = (rowBytes + align - 1u) & ~(align - 1u);
        std::vector<uint8_t> seedPixels(static_cast<size_t>(rowPitch) * 32u, 0u);
        for (uint32_t y = 0; y < 32u; ++y) {
            for (uint32_t x = 0; x < 32u; ++x) {
                uint8_t* p = seedPixels.data() + static_cast<size_t>(y) * rowPitch + x * 4u;
                p[0] = 255u; p[1] = 64u; p[2] = 128u; p[3] = 255u;
            }
        }

        RHI::RHIBuffer uploadBuf;
        RHI::RHIBufferDesc ubDesc{};
        ubDesc.Size = seedPixels.size();
        ubDesc.MemoryLocation = RHI::RHIMemoryLocation::HostUpload;
        ubDesc.DebugName = "M29B_MipSeedUpload";
        ok &= Check(uploadBuf.Init(ubDesc, seedPixels.data()), "Subresource upload buffer init must succeed");
        if (!ok) return false;

        RenderGraph rg;
        const auto resTex = rg.Import("MipChainTex", tex.GetNative(), false);
        rg.MarkOutput(resTex);

        rg.AddPass("UploadMip0", {
            { resTex, RHI::RHIResourceLayout::CopyDest, RenderGraph::Access::Write,
              RenderGraph::Load::None, RenderGraph::Store::Preserve,
              RHI::RHISubresourceRange{ 0u, 1u, 0u, 1u } }
        });
        rg.AddPass("CopyMip0To1", {
            { resTex, RHI::RHIResourceLayout::CopySource, RenderGraph::Access::Read,
              RenderGraph::Load::None, RenderGraph::Store::Preserve,
              RHI::RHISubresourceRange{ 0u, 1u, 0u, 1u } },
            { resTex, RHI::RHIResourceLayout::CopyDest, RenderGraph::Access::Write,
              RenderGraph::Load::None, RenderGraph::Store::Preserve,
              RHI::RHISubresourceRange{ 1u, 1u, 0u, 1u } }
        });
        rg.AddPass("CopyMip1To2", {
            { resTex, RHI::RHIResourceLayout::CopySource, RenderGraph::Access::Read,
              RenderGraph::Load::None, RenderGraph::Store::Preserve,
              RHI::RHISubresourceRange{ 1u, 1u, 0u, 1u } },
            { resTex, RHI::RHIResourceLayout::CopyDest, RenderGraph::Access::Write,
              RenderGraph::Load::None, RenderGraph::Store::Preserve,
              RHI::RHISubresourceRange{ 2u, 1u, 0u, 1u } }
        });
        rg.AddPass("CopyMip2To3", {
            { resTex, RHI::RHIResourceLayout::CopySource, RenderGraph::Access::Read,
              RenderGraph::Load::None, RenderGraph::Store::Preserve,
              RHI::RHISubresourceRange{ 2u, 1u, 0u, 1u } },
            { resTex, RHI::RHIResourceLayout::CopyDest, RenderGraph::Access::Write,
              RenderGraph::Load::None, RenderGraph::Store::Preserve,
              RHI::RHISubresourceRange{ 3u, 1u, 0u, 1u } }
        });

        ok &= Check(rg.Compile(true, true), "Subresource RenderGraph compile must succeed");
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        RHI::RHICommandBuffer cmd;
        ok &= Check(cmd.Init() && cmd.Begin() && cmd.KeepAlive(tex.AcquireLease()) && cmd.KeepAlive(uploadBuf.AcquireLease()),
                    "Subresource command init/begin must succeed");

        ok &= Check(rg.BeginPass("UploadMip0", cmd), "BeginPass(UploadMip0)");
        {
            nri::TextureDataLayoutDesc srcLayout{};
            srcLayout.rowPitch = rowPitch;
            srcLayout.slicePitch = static_cast<uint32_t>(seedPixels.size());
            nri::TextureRegionDesc dstRegion{};
            dstRegion.mipOffset = 0u;
            dstRegion.width = 32u; dstRegion.height = 32u; dstRegion.depth = 1u;
            device.GetNRICore().CmdUploadBufferToTexture(*cmd.GetNative(), *tex.GetNative(), dstRegion, *uploadBuf.GetNative(), srcLayout);
        }

        auto copyMip = [&](const char* passName, uint16_t srcMip, uint16_t dstMip, uint16_t dim) {
            if (!rg.BeginPass(passName, cmd)) return false;
            nri::TextureRegionDesc dstReg{};
            dstReg.mipOffset = dstMip; dstReg.width = dim; dstReg.height = dim; dstReg.depth = 1u;
            nri::TextureRegionDesc srcReg{};
            srcReg.mipOffset = srcMip; srcReg.width = dim; srcReg.height = dim; srcReg.depth = 1u;
            cmd.CopyTexture(*tex.GetNative(), &dstReg, *tex.GetNative(), &srcReg);
            return true;
        };
        ok &= Check(copyMip("CopyMip0To1", 0u, 1u, 16u), "CopyMip0To1");
        ok &= Check(copyMip("CopyMip1To2", 1u, 2u, 8u), "CopyMip1To2");
        ok &= Check(copyMip("CopyMip2To3", 2u, 3u, 4u), "CopyMip2To3");
        rg.EndRecording();
        ok &= Check(cmd.End() && cmd.Submit() && device.WaitIdle(), "Subresource mip chain submit must succeed");

        std::vector<uint8_t> mip3Pixels;
        ok &= Check(ReadbackTextureRegionRGBA8(device, tex, RHI::RHIResourceLayout::CopyDest, 3u, 4u, 4u, mip3Pixels),
                    "Mip 3 readback must succeed");
        bool texelsMatch = mip3Pixels.size() == 4u * 4u * 4u;
        for (size_t p = 0; texelsMatch && p < mip3Pixels.size(); p += 4u) {
            texelsMatch = (mip3Pixels[p + 0] == 255u && mip3Pixels[p + 1] == 64u &&
                           mip3Pixels[p + 2] == 128u && mip3Pixels[p + 3] == 255u);
        }
        const auto cStats = rg.GetCompileStats();
        std::cout << "[INFO] " << label << " SubresourceMipChain emittedTexBarriers=" << cStats.EmittedTextureBarriers
                  << " valErrors=" << (RHI::GetRHIValidationErrorCount() - errBefore) << "\n";
        ok &= Check(texelsMatch, "C29B-05: Mip 3 readback must match Mip 0 seeded pixel color");
        ok &= Check(cStats.EmittedTextureBarriers >= 4u, "C29B-05: RenderGraph must track per-mip subresource transitions");
        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    "C29B-05: Subresource mip barriers must produce 0 [NRI Error]");
        return ok;
    }

    struct Pipeline1440pOutput {
        RenderGraph::TransientStats Stats{};
        RenderGraph::CompileStats CompileStats{};
        uint64_t UnaliasedDomainBytes = 0;
        uint64_t AliasedDomainBytes = 0;
        std::vector<uint8_t> OutColorBytes;
        std::vector<uint8_t> HdrSampleBytes;
        std::vector<uint8_t> DepthSampleBytes;
        std::vector<uint32_t> TileWords;
    };

    bool Run1440pUnifiedRDGPipeline(RHI::RHIDevice& device,
                                   RenderGraph::TransientAllocationMode allocMode,
                                   Pipeline1440pOutput& out) {
        const uint32_t W = 2560u, H = 1440u;
        const auto rowAlign = std::max<uint32_t>(
            256u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t sliceAlign = std::max<uint32_t>(
            512u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureSlice);

        const uint32_t hdrPitch = (16u * 8u + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint32_t hdrSlice = (hdrPitch * 16u + sliceAlign - 1u) & ~(sliceAlign - 1u);
        const uint32_t depthPitch = (16u * 4u + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint32_t depthSlice = (depthPitch * 16u + sliceAlign - 1u) & ~(sliceAlign - 1u);

        RHI::RHITexture outColorTex;
        auto outColorDesc = RHI::RHITextureDesc::RenderTarget2D(16u, 16u, RHI::RHITextureFormat::RGBA8_UNORM, "M29B_1440pOut");
        outColorDesc.Usage = outColorDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::CopyDest;
        if (!outColorTex.Init(outColorDesc)) return false;

        std::array<uint32_t, 64> seedWords{};
        for (uint32_t i = 0; i < 64u; ++i) seedWords[i] = 0xA5000000u + i * 31u;

        RHI::RHIBuffer uploadBuf, hdrRb, depthRb, tileRb;
        RHI::RHIBufferDesc ubDesc{};
        ubDesc.Size = sizeof(seedWords);
        ubDesc.MemoryLocation = RHI::RHIMemoryLocation::HostUpload;
        ubDesc.DebugName = "M29B_1440pTileUpload";
        if (!uploadBuf.Init(ubDesc, seedWords.data())) return false;

        RHI::RHIBufferDesc rbDesc{};
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.Size = hdrSlice;
        if (!hdrRb.Init(rbDesc)) return false;
        rbDesc.Size = depthSlice;
        if (!depthRb.Init(rbDesc)) return false;
        rbDesc.Size = sizeof(seedWords);
        if (!tileRb.Init(rbDesc)) return false;

        RenderGraph rg;
        rg.SetEnableDeadPassCulling(true);
        rg.SetViewKind(RenderViewKind::Main);

        RenderTransientCache transientCache;
        RHI::RHIViewTargetDesc targetDesc{};
        targetDesc.Width = W;
        targetDesc.Height = H;
        targetDesc.UseTransientIntermediates = true;
        rg.BindTransientCache(&transientCache, targetDesc, 1ull, allocMode, 0x29B00001ull + static_cast<uint64_t>(allocMode));

        const auto outId = rg.Import("FinalColor", outColorTex.GetNative(), false);
        rg.MarkOutput(outId);

        auto vis64Desc = RHI::RHITextureDesc::StorageTexture2D(
            W, H,
            device.GetCapabilities().SupportsR64UIntStorageTexture
                ? RHI::RHITextureFormat::R64_UINT
                : RHI::RHITextureFormat::RG32_UINT,
            "T1440_Vis64");
        vis64Desc.Usage = RHI::RHITextureUsage::Storage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::CopyDest;
        auto depthDesc = RHI::RHITextureDesc::DepthStencil2D(W, H, RHI::RHITextureFormat::D32_FLOAT, "T1440_Depth");
        depthDesc.Usage = depthDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
        auto hdrDesc = RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA16_FLOAT, "T1440_HDR");
        hdrDesc.Usage = hdrDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
        auto normDesc = RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA16_FLOAT, "T1440_Normal");
        normDesc.Usage = normDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
        auto postDesc = RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA8_UNORM, "T1440_Post");
        postDesc.Usage = postDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
        auto deadDesc = RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA16_FLOAT, "T1440_Dead");

        const auto tVis64 = rg.CreateTexture("T1440_Vis64", vis64Desc, true);
        const auto tDepth = rg.CreateTexture("T1440_Depth", depthDesc, true);
        const auto tNormal = rg.CreateTexture("T1440_Normal", normDesc, true);
        const auto tHDR = rg.CreateTexture("T1440_HDR", hdrDesc, true);
        const auto tBloom = rg.CreateTexture("T1440_Bloom", hdrDesc, true);
        const auto tPost = rg.CreateTexture("T1440_Post", postDesc, true);
        const auto tDead = rg.CreateTexture("T1440_Dead", deadDesc, true);
        const auto bTile = rg.CreateBuffer("B1440_Tile", RHI::RHIBufferDesc::Structured(1024u * 1024u, 16u, true), true);

        // Stage 1a: Write tDepth, bTile, tVis64
        rg.AddPass("Stage1VisAndTile", {
            { tDepth, RHI::RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve },
            { tVis64, RHI::RHIResourceLayout::CopyDest, RenderGraph::Access::Write }
        });
        rg.DeclareBuffer("Stage1VisAndTile", uploadBuf.AcquireLease(), RHI::RHIAccess::CopySource, RenderGraph::Access::Read);
        rg.DeclareTransientBuffer("Stage1VisAndTile", bTile, RHI::RHIAccess::CopyDest, RenderGraph::Access::Write);

        // Stage 1b: Consume tVis64 and bTile (which die afterward), readback depth/tile, write tNormal
        rg.AddPass("Stage1bNormalAndReadbacks", {
            { tDepth, RHI::RHIResourceLayout::CopySource, RenderGraph::Access::Read },
            { tVis64, RHI::RHIResourceLayout::CopySource, RenderGraph::Access::Read },
            { tNormal, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
        });
        rg.DeclareBuffer("Stage1bNormalAndReadbacks", depthRb.AcquireLease(), RHI::RHIAccess::CopyDest, RenderGraph::Access::Write);
        rg.DeclareBuffer("Stage1bNormalAndReadbacks", tileRb.AcquireLease(), RHI::RHIAccess::CopyDest, RenderGraph::Access::Write);
        rg.DeclareTransientBuffer("Stage1bNormalAndReadbacks", bTile, RHI::RHIAccess::CopySource, RenderGraph::Access::Read);

        // Dead unconsumed branch must be culled by Unified RDG before allocating memory.
        rg.AddPass("Dead1440Pass", {
            { tDead, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
        });

        // Stage 2: Consume tNormal -> write tHDR (aliases dead tVis64/bTile/tDepth)
        rg.AddPass("Stage2HDRClearAndReadbacks", {
            { tNormal, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
            { tHDR, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
        });

        // Stage 3: Readback tHDR and write tBloom (aliases dead Stage 1 heaps)
        rg.AddPass("Stage3BloomClear", {
            { tHDR, RHI::RHIResourceLayout::CopySource, RenderGraph::Access::Read },
            { tBloom, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
        });
        rg.DeclareBuffer("Stage3BloomClear", hdrRb.AcquireLease(), RHI::RHIAccess::CopyDest, RenderGraph::Access::Write);

        // Stage 4: Consume tBloom, clear tPost -> copy into FinalColor
        rg.AddPass("Stage4PostAndOutput", {
            { tBloom, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
            { tPost, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
        });
        rg.AddPass("CopyToFinal", {
            { tPost, RHI::RHIResourceLayout::CopySource, RenderGraph::Access::Read },
            { outId, RHI::RHIResourceLayout::CopyDest, RenderGraph::Access::Write }
        });

        if (!rg.Compile(true, true)) {
            std::cerr << "[ERR] 1440p rg.Compile failed: " << rg.GetError() << "\n";
            return false;
        }
        out.Stats = rg.GetTransientStats();
        out.CompileStats = rg.GetCompileStats();
        out.UnaliasedDomainBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHITransientUnaliased).CurrentBytes;
        out.AliasedDomainBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHITransientAliased).CurrentBytes;

        auto* depthTex = rg.GetTransientTexture(tDepth);
        auto* normalTex = rg.GetTransientTexture(tNormal);
        auto* hdrTex = rg.GetTransientTexture(tHDR);
        auto* bloomTex = rg.GetTransientTexture(tBloom);
        auto* postTex = rg.GetTransientTexture(tPost);
        auto* tileBuf = rg.GetTransientBuffer(bTile);
        if (!depthTex || !normalTex || !hdrTex || !bloomTex || !postTex || !tileBuf) {
            std::cerr << "[ERR] 1440p GetTransientTexture/Buffer returned null\n";
            return false;
        }

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin() ||
            !cmd.KeepAlive(outColorTex.AcquireLease()) ||
            !cmd.KeepAlive(uploadBuf.AcquireLease()) ||
            !cmd.KeepAlive(hdrRb.AcquireLease()) ||
            !cmd.KeepAlive(depthRb.AcquireLease()) ||
            !cmd.KeepAlive(tileRb.AcquireLease())) {
            std::cerr << "[ERR] 1440p cmd init/begin/keepalive failed\n";
            return false;
        }

        // Stage 1a
        if (!rg.BeginPass("Stage1VisAndTile", cmd)) {
            std::cerr << "[ERR] 1440p BeginPass(Stage1a): " << rg.GetError() << "\n";
            return false;
        }
        {
            nri::AttachmentDesc dAtt{};
            dAtt.descriptor = depthTex->GetDSV();
            dAtt.loadOp = nri::LoadOp::CLEAR;
            dAtt.storeOp = nri::StoreOp::STORE;
            dAtt.clearValue.depthStencil.depth = 0.375f;
            nri::RenderingDesc rDesc{};
            rDesc.depth = dAtt;
            cmd.BeginRendering(rDesc);
            cmd.EndRendering();

            cmd.CopyBuffer(*tileBuf->GetNative(), 0ull, *uploadBuf.GetNative(), 0ull, sizeof(seedWords));
        }

        // Stage 1b
        if (!rg.BeginPass("Stage1bNormalAndReadbacks", cmd)) {
            std::cerr << "[ERR] 1440p BeginPass(Stage1b): " << rg.GetError() << "\n";
            return false;
        }
        {
            nri::TextureRegionDesc sampleReg{};
            sampleReg.width = 16u; sampleReg.height = 16u; sampleReg.depth = 1u;
            sampleReg.planes = nri::PlaneBits::DEPTH;
            nri::TextureDataLayoutDesc dLayout{};
            dLayout.rowPitch = depthPitch;
            dLayout.slicePitch = depthSlice;
            cmd.ReadbackTextureToBuffer(*depthRb.GetNative(), dLayout, *depthTex->GetNative(), sampleReg);
            cmd.CopyBuffer(*tileRb.GetNative(), 0ull, *tileBuf->GetNative(), 0ull, sizeof(seedWords));

            nri::AttachmentDesc nAtt{};
            nAtt.descriptor = normalTex->GetRTV();
            nAtt.loadOp = nri::LoadOp::CLEAR;
            nAtt.storeOp = nri::StoreOp::STORE;
            nAtt.clearValue.color.f = nri::Color32f{ 0.125f, 0.75f, 0.25f, 1.0f };
            nri::RenderingDesc rDesc{};
            rDesc.colorNum = 1u;
            rDesc.colors = &nAtt;
            cmd.BeginRendering(rDesc);
            cmd.EndRendering();
        }

        // Stage 2
        if (!rg.BeginPass("Stage2HDRClearAndReadbacks", cmd)) {
            std::cerr << "[ERR] 1440p BeginPass(Stage2): " << rg.GetError() << "\n";
            return false;
        }
        {
            nri::AttachmentDesc hAtt{};
            hAtt.descriptor = hdrTex->GetRTV();
            hAtt.loadOp = nri::LoadOp::CLEAR;
            hAtt.storeOp = nri::StoreOp::STORE;
            hAtt.clearValue.color.f = nri::Color32f{ 0.25f, 0.5f, 0.75f, 1.0f };
            nri::RenderingDesc rDesc{};
            rDesc.colorNum = 1u;
            rDesc.colors = &hAtt;
            cmd.BeginRendering(rDesc);
            cmd.EndRendering();
        }

        // Stage 3
        if (!rg.BeginPass("Stage3BloomClear", cmd)) {
            std::cerr << "[ERR] 1440p BeginPass(Stage3): " << rg.GetError() << "\n";
            return false;
        }
        {
            nri::TextureRegionDesc sampleReg{};
            sampleReg.width = 16u; sampleReg.height = 16u; sampleReg.depth = 1u;
            nri::TextureDataLayoutDesc hLayout{};
            hLayout.rowPitch = hdrPitch;
            hLayout.slicePitch = hdrSlice;
            cmd.ReadbackTextureToBuffer(*hdrRb.GetNative(), hLayout, *hdrTex->GetNative(), sampleReg);

            nri::AttachmentDesc bAtt{};
            bAtt.descriptor = bloomTex->GetRTV();
            bAtt.loadOp = nri::LoadOp::CLEAR;
            bAtt.storeOp = nri::StoreOp::STORE;
            bAtt.clearValue.color.f = nri::Color32f{ 0.75f, 0.25f, 0.5f, 1.0f };
            nri::RenderingDesc rDesc{};
            rDesc.colorNum = 1u;
            rDesc.colors = &bAtt;
            cmd.BeginRendering(rDesc);
            cmd.EndRendering();
        }

        // Stage 4
        if (!rg.BeginPass("Stage4PostAndOutput", cmd)) {
            std::cerr << "[ERR] 1440p BeginPass(Stage4): " << rg.GetError() << "\n";
            return false;
        }
        {
            nri::AttachmentDesc pAtt{};
            pAtt.descriptor = postTex->GetRTV();
            pAtt.loadOp = nri::LoadOp::CLEAR;
            pAtt.storeOp = nri::StoreOp::STORE;
            pAtt.clearValue.color.f = nri::Color32f{ 0.5f, 0.25f, 1.0f, 1.0f };
            nri::RenderingDesc rDesc{};
            rDesc.colorNum = 1u;
            rDesc.colors = &pAtt;
            cmd.BeginRendering(rDesc);
            cmd.EndRendering();
        }

        if (!rg.BeginPass("CopyToFinal", cmd)) {
            std::cerr << "[ERR] 1440p BeginPass(CopyToFinal): " << rg.GetError() << "\n";
            return false;
        }
        {
            nri::TextureRegionDesc copyReg{};
            copyReg.width = 16u; copyReg.height = 16u; copyReg.depth = 1u;
            cmd.CopyTexture(*outColorTex.GetNative(), &copyReg, *postTex->GetNative(), &copyReg);
        }

        rg.EndRecording();
        if (!cmd.End() || !cmd.Submit()) {
            std::cerr << "[ERR] 1440p cmd End/Submit failed\n";
            rg.AbandonTransients();
            return false;
        }
        if (!rg.MarkTransientsSubmitted(device.GetLastSubmittedToken()) || !device.WaitIdle()) {
            std::cerr << "[ERR] 1440p MarkTransientsSubmitted/WaitIdle failed\n";
            return false;
        }

        auto extractSlice = [](RHI::RHIBuffer& rb, uint32_t rowBytes, uint32_t h, uint32_t pitch, std::vector<uint8_t>& bytes) {
            const auto* m = static_cast<const uint8_t*>(rb.Map());
            if (!m) return false;
            bytes.clear();
            bytes.reserve(static_cast<size_t>(rowBytes) * h);
            for (uint32_t y = 0; y < h; ++y) {
                const uint8_t* row = m + static_cast<size_t>(y) * pitch;
                bytes.insert(bytes.end(), row, row + rowBytes);
            }
            rb.Unmap();
            return true;
        };
        if (!extractSlice(hdrRb, 16u * 8u, 16u, hdrPitch, out.HdrSampleBytes) ||
            !extractSlice(depthRb, 16u * 4u, 16u, depthPitch, out.DepthSampleBytes)) {
            return false;
        }
        const auto* tw = static_cast<const uint32_t*>(tileRb.Map());
        if (!tw) return false;
        out.TileWords.assign(tw, tw + 64u);
        tileRb.Unmap();

        if (!ReadbackTextureRegionRGBA8(device, outColorTex, RHI::RHIResourceLayout::CopyDest, 0u, 16u, 16u, out.OutColorBytes)) {
            return false;
        }
        return true;
    }

    bool TestUnifiedRDG1440pAliasingAndTelemetryGPU(RHI::RHIDevice& device, const char* label) {
        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        Pipeline1440pOutput committedOut{}, aliasedOut{};
        ok &= Check(Run1440pUnifiedRDGPipeline(device, RenderGraph::TransientAllocationMode::Committed, committedOut),
                    "C29B-06: 1440p Committed Unified RDG pipeline must succeed");
        ok &= Check(Run1440pUnifiedRDGPipeline(device, RenderGraph::TransientAllocationMode::AliasingIfValidated, aliasedOut),
                    "C29B-06: 1440p Aliased Unified RDG pipeline must succeed");
        if (!ok) return false;

        const double reductionPct = committedOut.Stats.AllocatedBackingBytes > 0
            ? 100.0 * (1.0 - static_cast<double>(aliasedOut.Stats.AllocatedBackingBytes) /
                                 static_cast<double>(committedOut.Stats.AllocatedBackingBytes))
            : 0.0;

        std::cout << "[INFO] " << label << " 1440p UnifiedRDG:"
                  << " committedMB=" << (committedOut.Stats.AllocatedBackingBytes / (1024.0 * 1024.0))
                  << " aliasedMB=" << (aliasedOut.Stats.AllocatedBackingBytes / (1024.0 * 1024.0))
                  << " reductionPct=" << reductionPct << "%"
                  << " heaps=" << aliasedOut.Stats.HeapCount
                  << " aliasEvents=" << aliasedOut.Stats.AliasEventCount
                  << " culledPasses=" << aliasedOut.CompileStats.CulledPasses
                  << " culledTransients=" << aliasedOut.CompileStats.CulledTransientResources
                  << "\n";

        ok &= Check(aliasedOut.Stats.Valid && aliasedOut.Stats.UsesPlacedMemory &&
                    aliasedOut.Stats.UsesAliasing && aliasedOut.Stats.AliasEventCount > 0u,
                    "C29B-06: 1440p Unified RDG must report active placed aliasing");
        ok &= Check(aliasedOut.CompileStats.CulledPasses >= 1u &&
                    aliasedOut.CompileStats.CulledTransientResources >= 1u,
                    "C29B-05: 1440p Unified RDG must cull dead branch before transient allocation");
        ok &= Check(aliasedOut.Stats.AllocatedBackingBytes * 100ull <= committedOut.Stats.AllocatedBackingBytes * 70ull,
                    "C29B-06: Real 1440p GPU backing allocation must reduce VRAM by >= 30%");
        ok &= Check(aliasedOut.UnaliasedDomainBytes > 0ull &&
                    aliasedOut.AliasedDomainBytes == aliasedOut.Stats.AllocatedBackingBytes &&
                    aliasedOut.AliasedDomainBytes * 100ull <= aliasedOut.UnaliasedDomainBytes * 70ull,
                    "C29B-06: MemoryTelemetry RHITransientUnaliased/RHITransientAliased gauges must report >= 30% savings");

        ok &= Check(aliasedOut.OutColorBytes == committedOut.OutColorBytes &&
                    aliasedOut.HdrSampleBytes == committedOut.HdrSampleBytes &&
                    aliasedOut.DepthSampleBytes == committedOut.DepthSampleBytes &&
                    aliasedOut.TileWords == committedOut.TileWords,
                    "C29B-06: 1440p aliased vs committed GPU outputs must match bit-for-bit");
        ok &= Check(ComputePSNRRGBA8(aliasedOut.OutColorBytes, committedOut.OutColorBytes) >= 40.0,
                    "C29B-06: 1440p aliased vs committed PSNR must be >= 40 dB");
        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    "C29B-06: 1440p Unified RDG aliasing must produce 0 [NRI Error]");
        return ok;
    }

    bool TestLiveSceneRendererTransientParityGPU(RHI::RHIDevice& device, const char* label) {
        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        Scene scene;
        auto mesh = std::make_shared<RHI::RHIMesh>();
        {
            std::vector<RHI::RHIVertex3D> verts(3);
            verts[0].Position = { -0.8f, -0.8f, 0.0f };
            verts[1].Position = {  0.8f, -0.8f, 0.0f };
            verts[2].Position = {  0.0f,  0.8f, 0.0f };
            for (auto& v : verts) {
                v.Normal = { 0.0f, 0.0f, 1.0f };
                v.Color = { 0.9f, 0.55f, 0.25f, 1.0f };
            }
            if (!mesh->Init(verts, { 0u, 1u, 2u }, "M29B_ParityTri")) return false;
        }
        RHI::RHIMaterialDesc md{};
        md.Name = "M29B_ParityMat";
        md.ShadingModel = RHI::RHIShadingModel::SolidColor;
        md.BaseColor = { 0.9f, 0.55f, 0.25f, 1.0f };
        md.Roughness = 0.35f;
        auto mat = std::make_shared<RHI::RHIMaterial>(md);

        Entity entObj = scene.CreateEntity("Tri");
        const entt::entity ent = static_cast<entt::entity>(entObj);
        auto& mc = scene.GetRegistry().emplace<MeshInstance3D>(ent);
        mc.RHIMeshAsset = mesh;
        mc.RHIMaterialAsset = mat;
        auto& tr = scene.GetRegistry().get<TransformComponent>(ent);
        tr.Translation = { 0.0f, 0.0f, -2.2f };
        scene.MarkTransformDirty(ent);

        Entity sunObj = scene.CreateEntity("Sun");
        auto& dl = scene.GetRegistry().emplace<DirectionalLightComponent>(static_cast<entt::entity>(sunObj));
        dl.Intensity = 3.0f;
        dl.Azimuth = 35.0f;
        dl.Elevation = 55.0f;
        scene.UpdateWorldTransforms();

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });
        cam.SetPerspective(60.0f, 512.0f / 288.0f, 0.1f, 100.0f);

        auto& svc = RenderService::Get();
        ok &= Check(svc.Init(), "RenderService::Init for scene parity must succeed");
        if (!ok) return false;

        const uint32_t W = 512u, H = 288u;
        RHI::RHITexture colAliased, depAliased, colRef, depRef;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA8_UNORM, "M29B_SceneCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
        auto depDesc = RHI::RHITextureDesc::DepthStencil2D(W, H, RHI::RHITextureFormat::D32_FLOAT, "M29B_SceneDep");
        ok &= Check(colAliased.Init(colDesc) && depAliased.Init(depDesc) && colRef.Init(colDesc) && depRef.Init(depDesc),
                    "Scene parity color/depth target init must succeed");
        if (!ok) {
            svc.Shutdown();
            return false;
        }

        struct SvcGuard {
            RenderService& S;
            RHI::RHIDevice& D;
            ~SvcGuard() {
                D.WaitIdle();
                S.Shutdown();
            }
        } svcGuard{ svc, device };

        RenderWorld world{};
        ExtractRenderWorldInto(scene, world, {});

        ViewRequest req{};
        req.Settings = Kite::TestSupport::MakeMinimalRenderSettings();
        req.Kind = RenderViewKind::Main;
        req.Width = W;
        req.Height = H;
        req.Camera = cam;
        req.CameraCut = true;
        req.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        req.Settings.EnableToneMapping = true;
        req.Settings.EnableBloom = true;
        req.Settings.EnableGTAO = true;
        req.Settings.EnableSSR = true;
        req.Settings.EnableTAA = false;
        req.Settings.EnableShadows = false;
        req.Settings.EnableSkybox = false;

        // 1) Canonical transient-aliased ViewTargets (UseTransientIntermediates = true)
        req.ViewTargets = nullptr;
        req.ColorTarget = &colAliased;
        req.DepthTarget = &depAliased;
        req.ViewInstanceKey = 0x29B101ull;
        const auto resAliased = svc.RenderView(world, req);
        ok &= Check(resAliased.Success, "Live scene aliased render must succeed");
        const auto diag = svc.GetSceneRendererForTest()->GetTransientDiagnostics();

        // 2) Reference explicit ViewTargets without transient aliasing
        auto vtRef = std::make_shared<RHI::RHIViewTargets>();
        RHI::RHIViewTargetDesc refDesc{};
        refDesc.Width = W;
        refDesc.Height = H;
        refDesc.HDR = true;
        refDesc.OwnPrimary = false;
        refDesc.UseTransientIntermediates = false;
        refDesc.EnableBloom = true;
        refDesc.EnableGTAO = true;
        refDesc.EnableNormal = true;
        refDesc.EnableScreenStorage = true;
        refDesc.EnableReflectionTerms = true;
        refDesc.EnableHiZ = true;
        ok &= Check(vtRef->Configure(refDesc, nullptr, nullptr, RHI::FroxelHistoryPolicy::AllowStaticFog),
                    "Reference ViewTargets configure must succeed");

        req.ViewTargets = vtRef;
        req.ColorTarget = &colRef;
        req.DepthTarget = &depRef;
        req.ViewInstanceKey = 0x29B102ull;
        const auto resRef = svc.RenderView(world, req);
        ok &= Check(resRef.Success, "Live scene non-transient reference render must succeed");

        std::vector<uint8_t> pxAliased, pxRef;
        ok &= Check(ReadbackTextureRegionRGBA8(device, colAliased, RHI::RHIResourceLayout::ShaderResource, 0u, W, H, pxAliased) &&
                    ReadbackTextureRegionRGBA8(device, colRef, RHI::RHIResourceLayout::ShaderResource, 0u, W, H, pxRef),
                    "Scene parity color readbacks must succeed");

        const double psnr = ComputePSNRRGBA8(pxAliased, pxRef);
        std::cout << "[INFO] " << label << " LiveSceneTransientParity usesAliasing=" << (diag.UsesAliasing ? 1 : 0)
                  << " aliasEvents=" << diag.AliasEventCount
                  << " psnr=" << psnr << " dB\n";

        ok &= Check(diag.UsesPlacedMemory && diag.UsesAliasing && diag.AliasEventCount > 0u,
                    "C29B-06: Live RHISceneRenderer must activate transient aliasing on HDR+Bloom+GTAO+SSR");
        ok &= Check(psnr >= 40.0,
                    "C29B-06: Live RHISceneRenderer aliased vs non-aliased PSNR must be >= 40 dB");
        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    "C29B-06: Live RHISceneRenderer transient aliasing must produce 0 [NRI Error]");
        return ok;
    }

    bool RunBackendGPU(RHI::RHIType backend, const char* label) {
        MemoryTelemetryRegistry::Get().ResetForTests();

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.ProbeTransientAliasingOnInit = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << label << " unavailable; skipping backend GPU test.\n";
            return true;
        }
        struct DeviceGuard {
            RHI::RHIDevice& Dev;
            ~DeviceGuard() {
                Dev.WaitIdle();
                RenderService::Get().Shutdown();
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                Dev.Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
            }
        } guard{ device };

        bool ok = true;
        const auto& caps = device.GetCapabilities();
        ok &= Check(caps.SupportsPlacedResources && caps.SupportsTransientResourceAliasing,
                    "C29B-06: RHIDevice::Init auto-probe must enable SupportsPlacedResources and SupportsTransientResourceAliasing");
        ok &= Check(RHI::GetRHIValidationErrorCount() == 0ull,
                    "C29B-06: RHIDevice::Init auto-probe must leave 0 validation errors");

        ok &= Check(TestSubresourceMipBarriersGPU(device, label), "TestSubresourceMipBarriersGPU");
        ok &= Check(TestUnifiedRDG1440pAliasingAndTelemetryGPU(device, label), "TestUnifiedRDG1440pAliasingAndTelemetryGPU");
        ok &= Check(TestLiveSceneRendererTransientParityGPU(device, label), "TestLiveSceneRendererTransientParityGPU");
        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= Check(TestCpuUnifiedRDGDeadPassCulling(), "TestCpuUnifiedRDGDeadPassCulling");
    ok &= Check(TestCpu2DIntervalPackedAllocator(), "TestCpu2DIntervalPackedAllocator");
    ok &= Check(RunBackendGPU(RHI::RHIType::Direct3D12, "Direct3D12"), "RunBackendGPU(Direct3D12)");
    ok &= Check(RunBackendGPU(RHI::RHIType::Vulkan, "Vulkan"), "RunBackendGPU(Vulkan)");
    MemoryTelemetryRegistry::Get().Shutdown();
    Log::Shutdown();

    if (!ok) {
        std::cerr << "[FAIL] KiteM29BUnifiedRDGAndAliasingTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM29BUnifiedRDGAndAliasingTests checks passed.\n";
    return 0;
}
