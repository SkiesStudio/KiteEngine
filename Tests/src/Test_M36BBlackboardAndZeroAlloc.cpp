#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Log.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include "Test_MinimalRenderSettings.hpp"
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/TrackedTempArena.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIResource.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <vector>

#if defined(_WIN32) && defined(_DEBUG)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <DbgHelp.h>
#include <crtdbg.h>
#pragma comment(lib, "Dbghelp.lib")
#endif

namespace {

    using namespace Kite;

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

#if defined(_WIN32) && defined(_DEBUG)
    struct CRTProbeState {
        std::thread::id TargetThread{};
        const char* Label = "";
        uint64_t AllocCount = 0u;
        uint64_t NonProxyAllocCount = 0u;
        bool Active = false;
        bool InsideHook = false;
        bool DumpStacks = false;
    };
    CRTProbeState g_CRTProbeState{};

    void DumpAllocStack(size_t size) {
        static bool s_SymInit = false;
        if (!s_SymInit) {
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
            SymInitialize(GetCurrentProcess(), nullptr, TRUE);
            s_SymInit = true;
        }
        void* frames[16]{};
        const USHORT captured = CaptureStackBackTrace(2u, 14u, frames, nullptr);
        std::fprintf(stdout, "  [CRT_ALLOC %s #%llu size=%zu]:",
                     g_CRTProbeState.Label,
                     static_cast<unsigned long long>(g_CRTProbeState.AllocCount),
                     size);
        alignas(SYMBOL_INFO) char symBuf[sizeof(SYMBOL_INFO) + 256]{};
        auto* sym = reinterpret_cast<SYMBOL_INFO*>(symBuf);
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 255;
        for (USHORT i = 0u; i < captured; ++i) {
            DWORD64 disp = 0;
            if (SymFromAddr(GetCurrentProcess(), reinterpret_cast<DWORD64>(frames[i]), &disp, sym)) {
                std::fprintf(stdout, " -> %s", sym->Name);
            }
        }
        std::fprintf(stdout, "\n");
        std::fflush(stdout);
    }

    int __cdecl TestCRTAllocHook(int allocType,
                                 void* /*userData*/,
                                 size_t size,
                                 int blockType,
                                 long /*requestNumber*/,
                                 const unsigned char* /*filename*/,
                                 int /*lineNumber*/) {
        if (!g_CRTProbeState.Active || g_CRTProbeState.InsideHook || blockType == _CRT_BLOCK) {
            return 1;
        }
        if ((allocType == _HOOK_ALLOC || allocType == _HOOK_REALLOC) &&
            std::this_thread::get_id() == g_CRTProbeState.TargetThread) {
            ++g_CRTProbeState.AllocCount;
            if (size > 16u) {
                ++g_CRTProbeState.NonProxyAllocCount;
            }
            if (g_CRTProbeState.DumpStacks && g_CRTProbeState.AllocCount <= 16u) {
                g_CRTProbeState.InsideHook = true;
                DumpAllocStack(size);
                g_CRTProbeState.InsideHook = false;
            }
        }
        return 1;
    }

    class ScopedCRTAllocProbe {
    public:
        explicit ScopedCRTAllocProbe(const char* label = "Probe") {
            g_CRTProbeState.TargetThread = std::this_thread::get_id();
            g_CRTProbeState.Label = label ? label : "Probe";
            g_CRTProbeState.AllocCount = 0u;
            g_CRTProbeState.NonProxyAllocCount = 0u;
            g_CRTProbeState.Active = true;
            m_PrevHook = _CrtSetAllocHook(&TestCRTAllocHook);
        }
        ~ScopedCRTAllocProbe() {
            _CrtSetAllocHook(m_PrevHook);
            g_CRTProbeState.Active = false;
        }
        uint64_t Count() const noexcept { return g_CRTProbeState.AllocCount; }
        uint64_t NonProxyCount() const noexcept { return g_CRTProbeState.NonProxyAllocCount; }
    private:
        _CRT_ALLOC_HOOK m_PrevHook = nullptr;
    };
#else
    class ScopedCRTAllocProbe {
    public:
        explicit ScopedCRTAllocProbe(const char* = "") {}
        uint64_t Count() const noexcept { return 0u; }
        uint64_t NonProxyCount() const noexcept { return 0u; }
    };
#endif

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
        const uint32_t align = (std::max)(
            256u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rawRowBytes = w * 4u;
        const uint32_t rowPitch = (rawRowBytes + align - 1u) & ~(align - 1u);
        const uint64_t byteSize = static_cast<uint64_t>(rowPitch) * h;

        RHIBuffer rb;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = byteSize;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M36BZeroAllocReadback";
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

    double ComputePSNR(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.empty() || a.size() != b.size()) return 0.0;
        double sumSq = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            const uint32_t pa = a[i];
            const uint32_t pb = b[i];
            for (uint32_t c = 0u; c < 3u; ++c) {
                const double da = static_cast<double>((pa >> (c * 8u)) & 0xFFu);
                const double db = static_cast<double>((pb >> (c * 8u)) & 0xFFu);
                const double d = da - db;
                sumSq += d * d;
            }
        }
        const double mse = sumSq / static_cast<double>(a.size() * 3u);
        if (mse <= 1e-12) return 120.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    double Percentile(std::vector<double> values, double q) {
        if (values.empty()) return 0.0;
        std::sort(values.begin(), values.end());
        const double pos = q * static_cast<double>(values.size() - 1u);
        const size_t lo = static_cast<size_t>(std::floor(pos));
        const size_t hi = (std::min)(values.size() - 1u, lo + 1u);
        const double t = pos - static_cast<double>(lo);
        return values[lo] * (1.0 - t) + values[hi] * t;
    }

    // -------------------------------------------------------------------------
    // Part 1: RenderFrameBlackboard Unit Tests
    // -------------------------------------------------------------------------
    bool TestBlackboardUnit() {
        bool ok = true;

        TrackedTempArena arena(256ull * 1024ull, MemoryDomain::RenderExtractionScratch);
        RenderFrameBlackboard bb(&arena);

        for (uint32_t cycle = 0u; cycle < 4u; ++cycle) {
            arena.Reset();
            bb.Reset(&arena);

            auto& bt = bb.Emplace<BlackboardBaseTargets>();
            bt.Width = 1920u;
            bt.Height = 1080u;
            auto& bv = bb.Emplace<BlackboardVisibility>();
            bv.UseVisibilityBuffer = true;
            auto& bs = bb.Emplace<BlackboardShadow>();
            bs.UseVSM = true;
            auto& bl = bb.GetOrEmplace<BlackboardLighting>();
            bl.UseClusteredLighting = true;
            auto& bp = bb.GetOrEmplace<BlackboardPostProcess>();
            bp.UseTAA = true;
            auto& btp = bb.GetOrEmplace<BlackboardTransientPlan>();
            btp.Width = 64u;
            btp.AnyDeclared = true;

            ok &= Check(bb.EntryCount() == 6u, "Blackboard expected 6 domain entries");
            ok &= Check(bb.Has<BlackboardBaseTargets>() &&
                        bb.Find<BlackboardBaseTargets>() != nullptr &&
                        bb.Find<BlackboardBaseTargets>()->Width == 1920u,
                        "BlackboardBaseTargets lookup mismatch");
            ok &= Check(bb.Find<BlackboardVisibility>() != nullptr &&
                        bb.Find<BlackboardVisibility>()->UseVisibilityBuffer,
                        "BlackboardVisibility lookup mismatch");
            ok &= Check(bb.Find<BlackboardShadow>() != nullptr &&
                        bb.Find<BlackboardShadow>()->UseVSM,
                        "BlackboardShadow lookup mismatch");
            ok &= Check(bb.Find<BlackboardLighting>() != nullptr &&
                        bb.Find<BlackboardLighting>()->UseClusteredLighting,
                        "BlackboardLighting lookup mismatch");
            ok &= Check(bb.Find<BlackboardPostProcess>() != nullptr &&
                        bb.Find<BlackboardPostProcess>()->UseTAA,
                        "BlackboardPostProcess lookup mismatch");
            ok &= Check(bb.Find<BlackboardTransientPlan>() != nullptr &&
                        bb.Find<BlackboardTransientPlan>()->Width == 64u &&
                        bb.Find<BlackboardTransientPlan>()->AnyDeclared,
                        "BlackboardTransientPlan lookup mismatch");
            ok &= Check(arena.OverflowAllocCount() == 0u,
                        "Blackboard arena overflowed during domain struct placement");
        }

        // Reverse-order destructor order verification
        static std::vector<int> s_DestroyOrder;
        s_DestroyOrder.clear();
        struct DestructTrackerA {
            int Id = 1;
            ~DestructTrackerA() { s_DestroyOrder.push_back(Id); }
        };
        struct DestructTrackerB {
            int Id = 2;
            ~DestructTrackerB() { s_DestroyOrder.push_back(Id); }
        };
        struct DestructTrackerC {
            int Id = 3;
            ~DestructTrackerC() { s_DestroyOrder.push_back(Id); }
        };
        {
            arena.Reset();
            RenderFrameBlackboard dtorBB(&arena);
            dtorBB.Emplace<DestructTrackerA>();
            dtorBB.Emplace<DestructTrackerB>();
            dtorBB.Emplace<DestructTrackerC>();
            dtorBB.Reset(&arena);
            const std::vector<int> expected = { 3, 2, 1 };
            ok &= Check(s_DestroyOrder == expected,
                        "Blackboard Reset must destroy entries in strict reverse insertion order");
        }

        // Inline fallback + >8192B overflow fallback
        struct alignas(64) LargeBlackboardBlob {
            std::array<uint8_t, 12000> Payload{};
            uint32_t Tag = 0xCAFEBABEu;
        };
        {
            RenderFrameBlackboard inlineBB(nullptr);
            auto& smallEntry = inlineBB.Emplace<BlackboardShadow>();
            smallEntry.ActiveDirectionalClipmaps = 2u;
            ok &= Check(inlineBB.InlineUsedBytes() > 0u, "Inline blackboard did not use inline storage");

            auto& largeEntry = inlineBB.Emplace<LargeBlackboardBlob>();
            largeEntry.Payload[0] = 0x5Au;
            largeEntry.Payload[11999] = 0xA5u;
            const auto* foundLarge = inlineBB.Find<LargeBlackboardBlob>();
            ok &= Check(foundLarge != nullptr && foundLarge->Tag == 0xCAFEBABEu &&
                        foundLarge->Payload[11999] == 0xA5u,
                        "Large overflow blackboard entry corrupted");
            inlineBB.Reset(nullptr);
            ok &= Check(inlineBB.EntryCount() == 0u && inlineBB.Find<LargeBlackboardBlob>() == nullptr,
                        "Inline blackboard Reset did not clear overflow state");
        }

        std::cout << "[M36B-UNIT] RenderFrameBlackboard checks PASSED\n";
        return ok;
    }

    // -------------------------------------------------------------------------
    // Part 2A & 2B: CPU RenderGraph::Compile & RenderPassScheduler CRT Probes
    // -------------------------------------------------------------------------
    bool TestOfflineRenderGraphAndSchedulerZeroAlloc(uint64_t& outCompileAllocs,
                                                     uint64_t& outSchedulerAllocs) {
        outCompileAllocs = 0u;
        outSchedulerAllocs = 0u;
        bool ok = true;

        // Preallocate stable names & dummy texture pointers outside the probe window
        std::array<std::string, 16> passNames;
        for (size_t i = 0u; i < 16u; ++i) {
            passNames[i] = "M36BZeroAllocOfflineGraphPassName_NonSSO_" + std::to_string(i);
        }
        std::array<std::string, 8> texNames;
        for (size_t i = 0u; i < 8u; ++i) {
            texNames[i] = "M36BZeroAllocTexName_Long_" + std::to_string(i);
        }

        RenderGraph graph;
        auto declareAndCompile = [&](bool probe) -> uint64_t {
            graph.Reset();
            std::array<RenderGraph::Resource, 8> tex{};
            for (size_t i = 0u; i < 8u; ++i) {
                tex[i] = graph.Import(texNames[i], nullptr, i == 0u);
            }

            // 16 passes covering multi-mip/layer subresources, deps, side effects, and AsyncCompute queue sync
            for (uint32_t p = 0u; p < 16u; ++p) {
                const uint32_t outTexIdx = (p % 7u) + 1u;
                const uint32_t inTexIdx = p % 7u;
                std::vector<RenderGraph::Use> uses;
                uses.push_back({
                    tex[inTexIdx],
                    RHI::RHIResourceLayout::ShaderResource,
                    RenderGraph::Access::Read,
                    RenderGraph::Load::None,
                    RenderGraph::Store::Preserve,
                    RHI::RHISubresourceRange{ 0u, 1u, 0u, 1u }
                });
                uses.push_back({
                    tex[outTexIdx],
                    RHI::RHIResourceLayout::ColorAttachment,
                    RenderGraph::Access::Write,
                    RenderGraph::Load::Clear,
                    RenderGraph::Store::Preserve,
                    RHI::RHISubresourceRange{ 0u, 1u, 0u, 1u }
                });
                std::vector<std::string> deps;
                if (p > 0u) {
                    deps.push_back(passNames[p - 1u]);
                }
                const auto q = (p == 5u || p == 11u)
                    ? RenderGraph::PassQueue::AsyncCompute
                    : RenderGraph::PassQueue::Graphics;
                graph.AddPass(passNames[p], q, std::move(uses), std::move(deps));
            }
            graph.MarkOutput(tex[7]);
            graph.MarkPassSideEffect(passNames[15]);
            graph.SetEnableDeadPassCulling(true);

            uint64_t allocs = 0u;
            bool compiled = false;
            {
                if (probe) {
                    ScopedCRTAllocProbe crtProbe("OfflineCompile");
                    compiled = graph.Compile(false, false);
                    allocs = crtProbe.Count();
                } else {
                    compiled = graph.Compile(false, false);
                }
            }
            ok &= Check(compiled, "Offline RenderGraph::Compile failed: " + graph.GetError());
            return allocs;
        };

        // Cycle 0: warmup capacity
        declareAndCompile(false);
        // Cycles 1..4: steady-state Compile() must perform 0 heap allocations
        for (int c = 0; c < 4; ++c) {
            outCompileAllocs += declareAndCompile(true);
        }
        ok &= Check(outCompileAllocs == 0u,
                    "Steady-state RenderGraph::Compile allocated " + std::to_string(outCompileAllocs) + " heap blocks in Debug CRT");

        // Probe B: RenderPassScheduler Prepare/Record string reuse (>32 char non-SSO names)
        RenderPassScheduler scheduler;
        const std::array<std::string, 4> schedPassNames = {
            "M36BSchedulerLongPassName_NonSSO_VisibilityPreparePass",
            "M36BSchedulerLongPassName_NonSSO_ShadowRasterPass",
            "M36BSchedulerLongPassName_NonSSO_DeferredLightingPass",
            "M36BSchedulerLongPassName_NonSSO_PostProcessResolvePass"
        };
        RenderPassContext dummyCtx{};

        auto runSchedCycle = [&](bool probe) -> uint64_t {
            scheduler.Clear();
            for (const auto& nm : schedPassNames) {
                scheduler.Add(std::make_unique<CallbackRenderPass>(
                    nm,
                    [](const RenderPassContext&) { return RenderPassResult{}; },
                    [](const RenderPassContext&) { return RenderPassResult{}; }));
            }
            scheduler.Configure(dummyCtx);
            uint64_t allocs = 0u;
            RenderPassResult prepRes{};
            RenderPassResult recRes{};
            {
                if (probe) {
                    ScopedCRTAllocProbe crtProbe("Scheduler");
                    prepRes = scheduler.Prepare(dummyCtx);
                    recRes = scheduler.Record(dummyCtx);
                    allocs = crtProbe.NonProxyCount();
                } else {
                    prepRes = scheduler.Prepare(dummyCtx);
                    recRes = scheduler.Record(dummyCtx);
                }
            }
            ok &= Check(static_cast<bool>(prepRes) && static_cast<bool>(recRes),
                        "RenderPassScheduler Prepare/Record failed");
            scheduler.Finalize(dummyCtx, RenderPassResult{});
            return allocs;
        };

        // Warmup Prepare/Record timings capacity
        runSchedCycle(false);
        const size_t capPrepWarmup = scheduler.GetLastTimings().SlowestPreparePass.capacity();
        const size_t capRecWarmup = scheduler.GetLastTimings().SlowestRecordPass.capacity();
        for (int c = 0; c < 4; ++c) {
            outSchedulerAllocs += runSchedCycle(true);
            ok &= Check(scheduler.GetLastTimings().SlowestPreparePass.capacity() == capPrepWarmup &&
                        scheduler.GetLastTimings().SlowestRecordPass.capacity() == capRecWarmup,
                        "RenderPassScheduler timings string capacity changed during steady state");
        }
        ok &= Check(outSchedulerAllocs == 0u,
                    "RenderPassScheduler Prepare/Record allocated " + std::to_string(outSchedulerAllocs) + " non-proxy heap blocks in Debug CRT");

        std::cout << "[M36B-PROBE-CPU] CompileAllocs=" << outCompileAllocs
                  << " SchedulerAllocs=" << outSchedulerAllocs << "\n";
        return ok;
    }

    // -------------------------------------------------------------------------
    // Part 2C: Live GPU RHI & RenderGraph BeginPass CRT Probes
    // -------------------------------------------------------------------------
    bool TestLiveGPUZeroAllocProbes(RHI::RHIDevice& device,
                                    const char* backendTag,
                                    uint64_t& outDescAllocs,
                                    uint64_t& outLiveCompileAllocs,
                                    uint64_t& outBeginPassAllocs) {
        outDescAllocs = 0u;
        outLiveCompileAllocs = 0u;
        outBeginPassAllocs = 0u;
        bool ok = true;

        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        std::array<nri::DescriptorRangeDesc, 2> ranges = {
            nri::DescriptorRangeDesc{ 0u, 4u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE },
            nri::DescriptorRangeDesc{ 4u, 4u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE }
        };
        nri::DescriptorSetDesc setDesc{ 0u, ranges.data(), static_cast<uint32_t>(ranges.size()), nri::DescriptorSetBits::NONE };
        nri::PipelineLayoutDesc plDesc{};
        plDesc.rootRegisterSpace = 0u;
        plDesc.descriptorSets = &setDesc;
        plDesc.descriptorSetNum = 1u;
        plDesc.shaderStages = cs;

        RHI::RHIPipelineLayout layout;
        RHI::RHIDescriptorPool pool;
        RHI::RHIDescriptorPoolDesc poolDesc{};
        poolDesc.MaxDescriptorSets = 8u;
        poolDesc.MaxTextures = 16u;
        poolDesc.MaxStructuredBuffers = 16u;
        if (!Check(layout.Init(plDesc) && pool.Init(poolDesc),
                   std::string(backendTag) + ": Probe C layout/pool Init failed")) {
            return false;
        }
        nri::DescriptorSet* set = pool.AllocateDescriptorSet(layout, 0u);
        if (!Check(set != nullptr, std::string(backendTag) + ": Probe C descriptor set alloc failed")) {
            return false;
        }

        std::array<RHI::RHITexture, 4> texs;
        std::array<RHI::RHIBuffer, 4> bufs;
        std::array<nri::Descriptor*, 4> texSRVs{};
        std::array<nri::Descriptor*, 4> bufSRVs{};
        for (size_t i = 0u; i < 4u; ++i) {
            auto td = RHI::RHITextureDesc::RenderTarget2D(16u, 16u, RHI::RHITextureFormat::RGBA8_UNORM,
                                                          "ZeroAllocProbeTex_" + std::to_string(i));
            td.Usage = td.Usage | RHI::RHITextureUsage::ShaderResource;
            if (!Check(texs[i].Init(td), std::string(backendTag) + ": Probe C texture Init failed")) {
                return false;
            }
            auto bd = RHI::RHIBufferDesc::Structured(4u, 16u, true, RHI::RHIMemoryLocation::Device,
                                                     "ZeroAllocProbeBuf_" + std::to_string(i));
            if (!Check(bufs[i].Init(bd), std::string(backendTag) + ": Probe C buffer Init failed")) {
                return false;
            }
            texSRVs[i] = texs[i].GetSRV();
            bufSRVs[i] = bufs[i].GetSRV();
        }

        // Warm up descriptor set ranges
        ok &= Check(pool.UpdateTextureRange(set, 0u, 0u, texSRVs) &&
                    pool.UpdateBufferRange(set, 1u, 0u, bufSRVs),
                    std::string(backendTag) + ": Probe C descriptor warmup update failed");

        // Steady-state unchanged updates must perform 0 heap allocations
        for (int i = 0; i < 4; ++i) {
            bool uTex = false;
            bool uBuf = false;
            {
                ScopedCRTAllocProbe crtProbe("Desc");
                uTex = pool.UpdateTextureRange(set, 0u, 0u, texSRVs);
                uBuf = pool.UpdateBufferRange(set, 1u, 0u, bufSRVs);
                outDescAllocs += crtProbe.Count();
            }
            ok &= Check(uTex && uBuf, std::string(backendTag) + ": Probe C descriptor steady update failed");
        }
        ok &= Check(outDescAllocs == 0u,
                    std::string(backendTag) + ": UpdateTextureRange/UpdateBufferRange allocated " +
                    std::to_string(outDescAllocs) + " heap blocks in Debug CRT");

        // Live RenderGraph::Compile(true, true) + BeginPass CRT probe
        RenderGraph rg;
        RHI::RHICommandBuffer cmd;
        if (!Check(cmd.Init(device.GetGraphicsQueue()), std::string(backendTag) + ": Probe C command buffer Init failed")) {
            return false;
        }

        const std::array<std::string, 3> passNames = { "LiveProbePass0", "LiveProbePass1", "LiveProbePass2" };
        const std::array<std::string, 2> texNames = { "ProbeLiveTex0", "ProbeLiveTex1" };
        const std::array<std::string, 2> bufNames = { "ProbeLiveBuf0", "ProbeLiveBuf1" };

        auto runLiveCycle = [&](bool probe) -> bool {
            if (!cmd.Reset(true) || !cmd.Begin()) return false;
            rg.Reset();
            const auto t0 = rg.Import(texNames[0], texs[0].GetNative(), true);
            const auto t1 = rg.Import(texNames[1], texs[1].GetNative(), true);

            rg.AddPass(passNames[0], {
                { t0, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve },
                { t1, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
            });
            rg.AddPass(passNames[1], {
                { t0, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
                { t1, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Load, RenderGraph::Store::Preserve }
            }, { passNames[0] });
            rg.AddPass(passNames[2], {
                { t0, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve },
                { t1, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read }
            }, { passNames[1] });

            for (const auto& pn : passNames) {
                if (!rg.DeclareBuffer(pn, bufs[0].AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, bufNames[0]) ||
                    !rg.DeclareBuffer(pn, bufs[1].AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, true, bufNames[1])) {
                    return false;
                }
            }

            {
                if (probe) {
                    ScopedCRTAllocProbe crtProbe("LiveCompile");
                    if (!rg.Compile(true, true)) return false;
                    outLiveCompileAllocs += crtProbe.Count();
                } else {
                    if (!rg.Compile(true, true)) return false;
                }
            }

            // Pass0 warms KeepAlive/PendingStates/RHICommandBuffer barrier scratch on cmd;
            // Pass1 & Pass2 transition the already-retained resources and must allocate 0 bytes.
            if (!rg.BeginPass(passNames[0], cmd)) return false;
            {
                if (probe) {
                    ScopedCRTAllocProbe crtProbe("BeginPass");
                    const bool ok1 = rg.BeginPass(passNames[1], cmd);
                    const bool ok2 = ok1 && rg.BeginPass(passNames[2], cmd);
                    outBeginPassAllocs += crtProbe.Count();
                    if (!ok2) return false;
                } else {
                    if (!rg.BeginPass(passNames[1], cmd) || !rg.BeginPass(passNames[2], cmd)) return false;
                }
            }

            rg.EndRecording();
            if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
            return true;
        };

        ok &= Check(runLiveCycle(false), std::string(backendTag) + ": Probe C warmup live cycle failed");
        for (int c = 0; c < 3; ++c) {
            ok &= Check(runLiveCycle(true), std::string(backendTag) + ": Probe C steady live cycle failed");
        }

        device.WaitIdle();
        ok &= Check(outLiveCompileAllocs == 0u,
                    std::string(backendTag) + ": Live RenderGraph::Compile(true,true) allocated " +
                    std::to_string(outLiveCompileAllocs) + " heap blocks in Debug CRT");
        ok &= Check(outBeginPassAllocs == 0u,
                    std::string(backendTag) + ": Steady-state RenderGraph::BeginPass + PipelineBarrier allocated " +
                    std::to_string(outBeginPassAllocs) + " heap blocks in Debug CRT");

        return ok;
    }

    // -------------------------------------------------------------------------
    // Part 3: End-to-End Scene + Parity + Release commandRecordMs Gate
    // -------------------------------------------------------------------------
    struct CookedStaticAsset {
        std::string Name;
        KiteMeshSource Source;
        StaticMeshLODChain LODChain;
        StaticMeshletData Meshlets;
        StaticClusterDAGData ClusterDAG;
        std::vector<uint8_t> CBVHBlob;
    };

    KiteMeshSource MakeBoxMesh(float hx, float hy, float hz, const std::string& name) {
        KiteMeshSource src{};
        src.Name = name;
        struct Face {
            glm::vec3 n;
            glm::vec3 p0, p1, p2, p3;
        };
        const std::array<Face, 6> faces = { {
            { { 0,  0,  1}, {-hx,-hy, hz}, { hx,-hy, hz}, { hx, hy, hz}, {-hx, hy, hz} },
            { { 0,  0, -1}, { hx,-hy,-hz}, {-hx,-hy,-hz}, {-hx, hy,-hz}, { hx, hy,-hz} },
            { { 1,  0,  0}, { hx,-hy, hz}, { hx,-hy,-hz}, { hx, hy,-hz}, { hx, hy, hz} },
            { {-1,  0,  0}, {-hx,-hy,-hz}, {-hx,-hy, hz}, {-hx, hy, hz}, {-hx, hy,-hz} },
            { { 0,  1,  0}, {-hx, hy, hz}, { hx, hy, hz}, { hx, hy,-hz}, {-hx, hy,-hz} },
            { { 0, -1,  0}, {-hx,-hy,-hz}, { hx,-hy,-hz}, { hx,-hy, hz}, {-hx,-hy, hz} }
        } };
        for (const auto& f : faces) {
            const uint32_t base = static_cast<uint32_t>(src.Vertices.size());
            src.Vertices.push_back(f.p0); src.Normals.push_back(f.n); src.UVs.push_back({ 0, 0 });
            src.Vertices.push_back(f.p1); src.Normals.push_back(f.n); src.UVs.push_back({ 1, 0 });
            src.Vertices.push_back(f.p2); src.Normals.push_back(f.n); src.UVs.push_back({ 1, 1 });
            src.Vertices.push_back(f.p3); src.Normals.push_back(f.n); src.UVs.push_back({ 0, 1 });
            src.Indices.push_back(base + 0u);
            src.Indices.push_back(base + 1u);
            src.Indices.push_back(base + 2u);
            src.Indices.push_back(base + 0u);
            src.Indices.push_back(base + 2u);
            src.Indices.push_back(base + 3u);
        }
        src.BoundingSize = { hx * 2.0f, hy * 2.0f, hz * 2.0f };
        src.HalfExtent = { hx, hy, hz };
        return src;
    }

    bool BuildCookedAssets(std::vector<CookedStaticAsset>& outAssets) {
        outAssets.clear();
        std::array<KiteMeshSource, 2> sources = {
            MakeBoxMesh(0.75f, 0.75f, 0.75f, "M36B_Cube"),
            MakeBoxMesh(6.0f, 0.25f, 6.0f, "M36B_Floor")
        };
        for (size_t i = 0u; i < sources.size(); ++i) {
            CookedStaticAsset asset{};
            asset.Name = sources[i].Name;
            asset.Source = std::move(sources[i]);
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

    struct Options {
        uint32_t Frames = 8u;
        bool EnableValidation = true;
        bool RunD3D12 = true;
        bool RunVulkan = true;
    };

    bool RunBackendEndToEnd(RHI::RHIType backend,
                            const std::vector<CookedStaticAsset>& assets,
                            const Options& opts) {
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
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
            return true;
        }
        const auto& caps = device.GetCapabilities();
        if (!caps.SupportsR32UIntStorageAtomics || !caps.SupportsMeshShaderInterface) {
            std::cout << "[WARN] " << tag << " lacks VisBuffer/MeshShader caps; skipping.\n";
            device.Shutdown();
            return true;
        }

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

        uint64_t descAllocs = 0u, liveCompileAllocs = 0u, beginPassAllocs = 0u;
        ok &= TestLiveGPUZeroAllocProbes(device, tag, descAllocs, liveCompileAllocs, beginPassAllocs);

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

        std::vector<std::shared_ptr<RHI::RHIMesh>> rhiMeshes;
        std::vector<std::shared_ptr<const RHI::RHIMeshView>> rhiViews;
        for (size_t i = 0u; i < assets.size(); ++i) {
            const auto& asset = assets[i];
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
            if (!Check(mesh && mesh->IsValid(), std::string(tag) + ": RHIMesh create failed")) return false;
            auto view = mesh->CaptureView();
            AssetGeometryAdmissionRequest req{};
            req.AssetKey = 88001ull + i;
            req.AssetName = asset.Name;
            req.FallbackMeshView = view;
            req.OptionalMeshlets = &asset.Meshlets;
            req.OptionalHierarchyData = asset.CBVHBlob.data();
            req.OptionalHierarchyBytes = asset.CBVHBlob.size();
            AssetAdmissionReport rep{};
            const ArenaGeometryHandle h = renderer.GetGeometryArena()->AdmitAssetGeneration(req, nullptr, &rep);
            ok &= Check(h.Valid && rep.Status == GeometryAdmissionStatus::AdmittedFallbackAndMeshlets,
                        std::string(tag) + ": AdmitAssetGeneration failed: " + rep.Reason);
            rhiMeshes.push_back(std::move(mesh));
            rhiViews.push_back(std::move(view));
        }

        RHI::RHIMaterialDesc md{};
        md.Name = "M36BZeroAllocMat";
        md.ShadingModel = RHI::RHIShadingModel::SolidColor;
        md.BaseColor = { 0.45f, 0.65f, 0.78f, 1.0f };
        md.Roughness = 0.42f;
        md.Metallic = 0.25f;
        auto mat = std::make_shared<RHI::RHIMaterial>(md);

        RenderWorld world{};
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.45f, 0.85f, 0.28f));
            sun.Color = { 1.0f, 0.96f, 0.92f };
            sun.Intensity = 3.0f;
            sun.AmbientIntensity = 0.22f;
            sun.CastsShadows = true;
            sun.MaxShadowDistance = 80.0f;
            world.DirectionalLight = sun;

            auto addMesh = [&](uint32_t id, size_t aIdx, const glm::vec3& pos) {
                const glm::mat4 xf = glm::translate(glm::mat4(1.0f), pos);
                RenderMeshInstance inst{};
                inst.EntityID = id;
                inst.StableUUID = id;
                inst.WorldTransform = xf;
                inst.PrevWorldTransform = xf;
                inst.CastsShadows = true;
                RenderMeshRecord mrec{};
                mrec.NativeMesh = rhiMeshes[aIdx];
                mrec.NativeView = rhiViews[aIdx];
                RenderMaterialRecord matRec{};
                matRec.RHIMaterialAsset = mat;
                matRec.MaterialUUID = 88900ull;
                matRec.AlbedoColor = md.BaseColor;
                matRec.Roughness = md.Roughness;
                matRec.Metallic = md.Metallic;
                world.EmplaceMeshInstance(inst, mrec, matRec);
            };
            addMesh(100u, 1u, { 0.0f, -0.5f, -6.0f });
            for (uint32_t i = 0u; i < 12u; ++i) {
                const float x = (static_cast<float>(i % 4u) - 1.5f) * 2.5f;
                const float z = -4.0f - static_cast<float>(i / 4u) * 3.0f;
                addMesh(200u + i, 0u, { x, 0.5f, z });
            }
        }

        constexpr uint32_t kW = 1280u;
        constexpr uint32_t kH = 720u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M36BZeroCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M36BZeroDep")),
                   std::string(tag) + ": Failed allocating render targets")) {
            return false;
        }

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 4000.0f);
        const glm::vec3 eye{ 0.0f, 3.2f, 6.0f };
        cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f, 0.4f, -6.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);

        SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityMeshShader;
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = true;
        settings.EnableVirtualShadowMaps = true;
        settings.EnableToneMapping = true;
        settings.EnableBloom = true;

        // Warmup frames (PSO / transient / VSM cache convergence)
        for (uint32_t f = 0u; f < 12u; ++f) {
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, f == 0u);
            ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": warmup RenderWorldView failed");
        }

        std::vector<double> compileSamples;
        std::vector<double> recordSamples;
        std::vector<double> totalCpuSamples;
        compileSamples.reserve(opts.Frames);
        recordSamples.reserve(opts.Frames);
        totalCpuSamples.reserve(opts.Frames);

        std::vector<uint32_t> frameAPixels;
        std::vector<uint32_t> frameBPixels;
        bool sawVisActive = false;
        std::string slowestRecName = "None";
        double slowestRecMs = 0.0;
        std::vector<RenderPassDiagnostic> lastPasses;

        for (uint32_t f = 0u; f < opts.Frames; ++f) {
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
            ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": steady RenderWorldView failed");
            const auto& frameDiag = renderer.GetDiagnostics().GetFrame();
            sawVisActive = sawVisActive || frameDiag.NaniteTelemetry.Active;
            compileSamples.push_back(frameDiag.SchedulerCompileMs);
            recordSamples.push_back(frameDiag.SchedulerRecordMs);
            totalCpuSamples.push_back(frameDiag.TotalCPUTimeMilliseconds);
            if (frameDiag.SlowestRecordMs > slowestRecMs) {
                slowestRecMs = frameDiag.SlowestRecordMs;
                slowestRecName = frameDiag.SlowestRecordPass;
            }
            if (f == opts.Frames - 1u) {
                lastPasses = frameDiag.Passes;
            }
        }
        auto captureStaticFrame = [&](std::vector<uint32_t>& dst) -> bool {
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
            if (!Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": parity RenderWorldView failed")) {
                return false;
            }
            const auto lease = device.GetResources().AcquireNative(col.GetNative());
            const auto state = lease
                ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
                : std::nullopt;
            const auto curLayout = state.has_value()
                ? FromNRILayout(state->layout)
                : RHI::RHIResourceLayout::ShaderResource;
            return Check(ReadbackRGBA8Texture(device, col, curLayout, dst),
                         std::string(tag) + ": steady frame RGBA8 readback failed");
        };
        ok &= captureStaticFrame(frameAPixels);
        ok &= captureStaticFrame(frameBPixels);
        device.WaitIdle();

        ok &= Check(sawVisActive, std::string(tag) + ": expected NaniteTelemetry.Active == true via Blackboard/IRenderFeature");
        const double psnr = ComputePSNR(frameAPixels, frameBPixels);
        ok &= Check(psnr >= 120.0,
                    std::string(tag) + ": consecutive static frames PSNR = " + std::to_string(psnr) + " dB < 120.0 dB");

        const double compileP50 = Percentile(compileSamples, 0.50);
        const double compileP95 = Percentile(compileSamples, 0.95);
        const double recordP50 = Percentile(recordSamples, 0.50);
        const double recordP95 = Percentile(recordSamples, 0.95);
        const double cpuP50 = Percentile(totalCpuSamples, 0.50);
        const double cpuP95 = Percentile(totalCpuSamples, 0.95);

        const uint64_t valErrors = RHI::GetRHIValidationErrorCount() - valErrorsStart;
        if (opts.EnableValidation) {
            ok &= Check(valErrors == 0ull, std::string(tag) + ": validation errors = " + std::to_string(valErrors));
        }
        ok &= Check(!device.GetFirstError().has_value(), std::string(tag) + ": RHIDevice reported error");

#if !defined(_DEBUG)
        if (!opts.EnableValidation) {
            ok &= Check(recordP95 < 1.5,
                        std::string(tag) + ": Release SchedulerRecordMs p95 = " + std::to_string(recordP95) + " ms >= 1.5 ms");
        } else {
            ok &= Check(recordP95 < 150.0,
                        std::string(tag) + ": SchedulerRecordMs p95 = " + std::to_string(recordP95) + " ms >= 150.0 ms");
        }
#else
        ok &= Check(recordP95 < 150.0,
                    std::string(tag) + ": Debug SchedulerRecordMs p95 = " + std::to_string(recordP95) + " ms >= 150.0 ms");
#endif

        std::cout << std::fixed << std::setprecision(3)
                  << "[M36B-ZEROALLOC] " << tag
                  << " | Compile(p50/p95)=" << compileP50 << "/" << compileP95 << "ms"
                  << " | Record(p50/p95)=" << recordP50 << "/" << recordP95 << "ms"
                  << " | TotalCPU(p50/p95)=" << cpuP50 << "/" << cpuP95 << "ms"
                  << " | SlowestRec=" << slowestRecName << "(" << slowestRecMs << "ms)"
                  << " | ParityPSNR=" << std::setprecision(1) << psnr << "dB"
                  << " | CRTAllocs(LiveCompile/Desc/BeginPass)="
                  << liveCompileAllocs << "/" << descAllocs << "/" << beginPassAllocs
                  << "\n" << std::flush;

        std::sort(lastPasses.begin(), lastPasses.end(),
                  [](const RenderPassDiagnostic& a, const RenderPassDiagnostic& b) {
                      return a.CPUTimeMilliseconds > b.CPUTimeMilliseconds;
                  });
        std::cout << std::fixed << std::setprecision(3) << "[M36B-TOPPASSES] " << tag << " |";
        const size_t topCount = (std::min<size_t>)(5u, lastPasses.size());
        for (size_t pi = 0u; pi < topCount; ++pi) {
            std::cout << (pi == 0u ? " " : ", ") << lastPasses[pi].Name
                      << "(" << lastPasses[pi].CPUTimeMilliseconds << "ms)";
        }
        std::cout << "\n" << std::flush;

        return ok;
    }

} // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    PROCESS_POWER_THROTTLING_STATE throttle{};
    throttle.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    throttle.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    throttle.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttle, sizeof(throttle));
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
#endif
    Options opts{};
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--frames" && i + 1 < argc) {
            opts.Frames = (std::max)(4u, static_cast<uint32_t>(std::stoul(argv[++i])));
        } else if (arg == "--no-validation") {
            opts.EnableValidation = false;
        } else if (arg == "--d3d12-only") {
            opts.RunD3D12 = true;
            opts.RunVulkan = false;
        } else if (arg == "--vulkan-only") {
            opts.RunD3D12 = false;
            opts.RunVulkan = true;
        } else if (arg == "--dump-allocs") {
#if defined(_WIN32) && defined(_DEBUG)
            g_CRTProbeState.DumpStacks = true;
#endif
        }
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }

    bool ok = true;
    ok &= TestBlackboardUnit();

    uint64_t compileAllocs = 0u;
    uint64_t schedAllocs = 0u;
    ok &= TestOfflineRenderGraphAndSchedulerZeroAlloc(compileAllocs, schedAllocs);

    std::vector<CookedStaticAsset> assets;
    if (!BuildCookedAssets(assets)) {
        subsystems.ShutdownAll();
        return 1;
    }

    if (opts.RunD3D12) {
        ok &= RunBackendEndToEnd(RHI::RHIType::Direct3D12, assets, opts);
    }
    if (opts.RunVulkan) {
        ok &= RunBackendEndToEnd(RHI::RHIType::Vulkan, assets, opts);
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM36BBlackboardAndZeroAllocTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM36BBlackboardAndZeroAllocTests PASSED\n";
    return 0;
}
