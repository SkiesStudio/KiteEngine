#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

    struct alignas(16) ProbeConstants {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t Param2 = 0; // ClearLo or Seed
        uint32_t Param3 = 0; // ClearHi or Unused
    };

    bool Check(bool condition, const char* message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << std::endl;
            return false;
        }
        return true;
    }

    uint64_t ComputeExpectedMinKey(uint32_t x, uint32_t y, uint32_t seed) {
        uint64_t best = 0xFFFFFFFF00000000ull;
        for (uint32_t lane = 0; lane < 64u; ++lane) {
            const uint32_t permuted = (lane * 17u + seed + x * 3u + y * 5u) & 63u;
            const uint32_t depthBits = 0x3F000000u + (permuted * 0x00010000u);
            const uint32_t visID = 1000u + lane;
            const uint64_t candidate = (static_cast<uint64_t>(depthBits) << 32) | static_cast<uint64_t>(visID);
            best = std::min(best, candidate);
        }
        return best;
    }

    bool CompileSM66Shader(const std::string& vfsName,
                           const std::string& entryPoint,
                           Kite::RHI::RHIShaderFormat fmt,
                           const std::vector<Kite::RHI::RHIShaderMacro>& macros,
                           Kite::RHI::RHIShaderBytecode& outBytecode) {
        using namespace Kite::RHI;
        LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHIShaderLibrary::Get().LoadShader(vfsName, loaded, &loadErr)) {
            std::cerr << "[FAIL] Failed to load VFS shader '" << vfsName << "': " << loadErr << std::endl;
            return false;
        }

        RHIShaderCompileDesc desc{};
        desc.Source = std::move(loaded.Source);
        desc.SourcePath = vfsName;
        desc.EntryPoint = entryPoint;
        desc.Stage = RHIShaderStage::Compute;
        desc.Format = fmt;
        desc.ShaderModel = "6_6";
        desc.HLSLVersion = "2021";
        desc.Optimization = true;
        desc.EnableVulkanDXLayout = true;
        desc.VulkanTargetEnv = "vulkan1.3";
        desc.Macros = macros;
        desc.IncludeDirs = std::move(loaded.IncludeDirs);

        const auto res = RHIShaderCompiler::Get().Compile(desc);
        if (!res.Success || !res.Bytecode.IsValid()) {
            std::cerr << "[FAIL] SM 6_6 compile failed for " << vfsName << ":" << entryPoint
                      << " (" << (fmt == RHIShaderFormat::SPIRV ? "SPIRV" : "DXIL") << "): "
                      << res.ErrorMessage << std::endl;
            return false;
        }
        outBytecode = res.Bytecode;
        return true;
    }

    bool RunBackendProbes(Kite::RHI::RHIType backend) {
        using namespace Kite::RHI;
        const char* backendName = (backend == RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        std::cout << "[STEP] Running M26-A0.2b SM 6.6 Int64 atomic probes on " << backendName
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

        bool ok = true;
        const auto& caps = device.GetCapabilities();
        ok &= Check(caps.SupportsShaderModel66, "Active device must support Shader Model 6.6+");
        ok &= Check(caps.SupportsInt64BufferAtomics, "Active device must support Int64 buffer atomics");

        const RHIShaderFormat shaderFmt =
            (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
        const uint32_t kWidth = 8u;
        const uint32_t kHeight = 8u;
        const uint64_t kPixelCount = static_cast<uint64_t>(kWidth) * kHeight;
        const uint64_t kByteSize = kPixelCount * sizeof(uint64_t);
        constexpr uint64_t kExpectedClearVal = 0xFFFFFFFF00000000ull;

        RHIDescriptorPool descPool;
        RHIDescriptorPoolDesc poolDesc{};
        poolDesc.MaxDescriptorSets = 16u;
        poolDesc.MaxStorageTextures = 16u;
        poolDesc.MaxStorageStructuredBuffers = 16u;
        poolDesc.MaxConstantBuffers = 16u;
        poolDesc.DebugName = "M26ProbePool";
        if (!Check(descPool.Init(poolDesc), "RHIDescriptorPool::Init failed")) return false;

        RHIBuffer constBufClear;
        RHIBuffer constBufProbe;
        if (!Check(constBufClear.Init(RHIBufferDesc::Constant(sizeof(ProbeConstants), RHIMemoryLocation::HostUpload, "ProbeClearCB")),
                   "Clear constant buffer init failed") ||
            !Check(constBufProbe.Init(RHIBufferDesc::Constant(sizeof(ProbeConstants), RHIMemoryLocation::HostUpload, "ProbeMinCB")),
                   "Probe constant buffer init failed")) {
            return false;
        }

        // -----------------------------------------------------------------
        // Path A: Native RWTexture2D<uint64_t> (RHITextureFormat::R64_UINT)
        // -----------------------------------------------------------------
        if (caps.SupportsInt64ImageAtomics && caps.SupportsR64UIntStorageTexture) {
            RHIShaderBytecode clearImgCS, probeImgCS;
            ok &= CompileSM66Shader("CSClearVisBuffer64.hlsl", "CSClearVisBuffer64", shaderFmt, {}, clearImgCS);
            ok &= CompileSM66Shader("M26Int64AtomicProbe.hlsl", "CSInt64AtomicProbe", shaderFmt, {}, probeImgCS);
            if (!ok) return false;

            const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
            nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs };
            nri::DescriptorRangeDesc s2Range{ 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            nri::DescriptorSetDesc s2Set{ 2u, &s2Range, 1u, nri::DescriptorSetBits::NONE };

            nri::PipelineLayoutDesc plDesc{};
            plDesc.rootRegisterSpace = 0u;
            plDesc.rootDescriptors = &rootCB;
            plDesc.rootDescriptorNum = 1u;
            plDesc.descriptorSets = &s2Set;
            plDesc.descriptorSetNum = 1u;
            plDesc.shaderStages = cs;

            RHIPipelineLayout imgLayout;
            if (!Check(imgLayout.Init(plDesc), "R64_UINT pipeline layout init failed")) return false;

            RHIComputePipelineDesc clearPsoDesc{ &imgLayout, clearImgCS };
            RHIComputePipelineDesc probePsoDesc{ &imgLayout, probeImgCS };
            nri::Pipeline* clearPso = RHIPipelineCache::Get().GetOrCreateComputePipeline(clearPsoDesc);
            nri::Pipeline* probePso = RHIPipelineCache::Get().GetOrCreateComputePipeline(probePsoDesc);
            if (!Check(clearPso != nullptr && probePso != nullptr, "R64_UINT compute PSO creation failed")) return false;

            RHITextureDesc texDesc{};
            texDesc.Width = kWidth;
            texDesc.Height = kHeight;
            texDesc.Format = RHITextureFormat::R64_UINT;
            texDesc.Usage = RHITextureUsage::Storage | RHITextureUsage::CopySource;
            texDesc.DebugName = "M26ProbeR64Tex";
            RHITexture visTex;
            if (!Check(visTex.Init(texDesc), "RHITexture R64_UINT init failed")) return false;

            nri::DescriptorSet* imgSet = descPool.AllocateDescriptorSet(imgLayout, 0u);
            if (!Check(imgSet != nullptr && descPool.UpdateStorageTexture(imgSet, 0u, 0u, visTex.GetUAV()),
                       "R64_UINT descriptor set binding failed")) {
                return false;
            }

            RHIBuffer readbackImg;
            RHIBufferDesc rbDesc{};
            rbDesc.Size = kByteSize;
            rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "M26ProbeImgReadback";
            if (!Check(readbackImg.Init(rbDesc), "Image readback buffer init failed")) return false;

            ProbeConstants clearC{ kWidth, kHeight, 0x00000000u, 0xFFFFFFFFu };
            std::memcpy(constBufClear.Map(), &clearC, sizeof(clearC));
            constBufClear.Unmap();

            const uint32_t kSeed = 23u;
            ProbeConstants probeC{ kWidth, kHeight, kSeed, 0u };
            std::memcpy(constBufProbe.Map(), &probeC, sizeof(probeC));
            constBufProbe.Unmap();

            RHICommandBuffer cmd;
            if (!Check(cmd.Init(device.GetGraphicsQueue()), "CommandBuffer init failed")) return false;

            // 1. Dispatch CSClearVisBuffer64 + readback clear values
            if (!Check(cmd.Begin(descPool.GetNative()), "CommandBuffer::Begin (img clear) failed")) return false;
            cmd.KeepAlive(visTex.AcquireLease());
            cmd.KeepAlive(constBufClear.AcquireLease());
            cmd.TransitionTexture(visTex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResourceStorage);
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, imgLayout);
            cmd.SetPipeline(clearPso);
            cmd.SetRootDescriptor(0u, constBufClear.GetCBV(), 0u, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, imgSet, nri::BindPoint::COMPUTE);
            cmd.Dispatch(1u, 1u, 1u);
            cmd.TransitionTexture(visTex.GetNative(), RHIResourceLayout::ShaderResourceStorage, RHIResourceLayout::CopySource);

            nri::TextureDataLayoutDesc dl{};
            dl.rowPitch = kWidth * sizeof(uint64_t);
            dl.slicePitch = kByteSize;
            nri::TextureRegionDesc region{};
            region.width = static_cast<nri::Dim_t>(kWidth);
            region.height = static_cast<nri::Dim_t>(kHeight);
            region.depth = 1u;
            cmd.ReadbackTextureToBuffer(*readbackImg.GetNative(), dl, *visTex.GetNative(), region);
            cmd.End();
            if (!Check(cmd.Submit() && device.WaitIdle(), "R64_UINT clear submit/wait failed")) return false;

            {
                const auto* ptr = static_cast<const uint64_t*>(readbackImg.Map());
                bool allCleared = (ptr != nullptr);
                for (uint64_t i = 0; allCleared && i < kPixelCount; ++i) {
                    if (ptr[i] != kExpectedClearVal) allCleared = false;
                }
                if (ptr) readbackImg.Unmap();
                ok &= Check(allCleared, "CSClearVisBuffer64 (R64_UINT) must write 0xFFFFFFFF00000000 to all texels");
            }

            // 2. Dispatch competing InterlockedMin + readback atomic mins
            if (!Check(cmd.Reset() && cmd.Begin(descPool.GetNative()), "CommandBuffer::Begin (img min) failed")) return false;
            cmd.KeepAlive(visTex.AcquireLease());
            cmd.KeepAlive(constBufProbe.AcquireLease());
            cmd.TransitionTexture(visTex.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResourceStorage);
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, imgLayout);
            cmd.SetPipeline(probePso);
            cmd.SetRootDescriptor(0u, constBufProbe.GetCBV(), 0u, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, imgSet, nri::BindPoint::COMPUTE);
            cmd.Dispatch(kWidth, kHeight, 1u);
            cmd.TransitionTexture(visTex.GetNative(), RHIResourceLayout::ShaderResourceStorage, RHIResourceLayout::CopySource);
            cmd.ReadbackTextureToBuffer(*readbackImg.GetNative(), dl, *visTex.GetNative(), region);
            cmd.End();
            if (!Check(cmd.Submit() && device.WaitIdle(), "R64_UINT InterlockedMin submit/wait failed")) return false;

            {
                const auto* ptr = static_cast<const uint64_t*>(readbackImg.Map());
                bool allMatched = (ptr != nullptr);
                for (uint32_t y = 0; allMatched && y < kHeight; ++y) {
                    for (uint32_t x = 0; x < kWidth; ++x) {
                        const uint64_t got = ptr[y * kWidth + x];
                        const uint64_t exp = ComputeExpectedMinKey(x, y, kSeed);
                        if (got != exp) {
                            std::cerr << "[DIAG] Buffer64 mismatch at (" << x << "," << y << ") got=0x"
                                      << std::hex << got << " expected=0x" << exp << std::dec << std::endl;
                            allMatched = false;
                            break;
                        }
                    }
                }
                if (ptr) readbackImg.Unmap();
                ok &= Check(allMatched, "R64_UINT InterlockedMin must match exact competing uint64_t minimums");
            }
            cmd.Shutdown();
        } else {
            std::cerr << "[WARN] " << backendName << " does not report Int64ImageAtomics; skipping R64_UINT image probe." << std::endl;
        }

        // -----------------------------------------------------------------
        // Path B: RWByteAddressBuffer::InterlockedMin64 fallback
        // -----------------------------------------------------------------
        if (caps.SupportsInt64BufferAtomics) {
            const std::vector<RHIShaderMacro> bufMacro = { { "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" } };
            RHIShaderBytecode clearBufCS, probeBufCS;
            ok &= CompileSM66Shader("CSClearVisBuffer64.hlsl", "CSClearVisBuffer64", shaderFmt, bufMacro, clearBufCS);
            ok &= CompileSM66Shader("M26Int64AtomicProbe.hlsl", "CSInt64AtomicProbe", shaderFmt, bufMacro, probeBufCS);
            if (!ok) return false;

            const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
            nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs };
            nri::DescriptorRangeDesc s2Range{ 0u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            nri::DescriptorSetDesc s2Set{ 2u, &s2Range, 1u, nri::DescriptorSetBits::NONE };

            nri::PipelineLayoutDesc plDesc{};
            plDesc.rootRegisterSpace = 0u;
            plDesc.rootDescriptors = &rootCB;
            plDesc.rootDescriptorNum = 1u;
            plDesc.descriptorSets = &s2Set;
            plDesc.descriptorSetNum = 1u;
            plDesc.shaderStages = cs;

            RHIPipelineLayout bufLayout;
            if (!Check(bufLayout.Init(plDesc), "Buffer64 pipeline layout init failed")) return false;

            RHIComputePipelineDesc clearPsoDesc{ &bufLayout, clearBufCS };
            RHIComputePipelineDesc probePsoDesc{ &bufLayout, probeBufCS };
            nri::Pipeline* clearPso = RHIPipelineCache::Get().GetOrCreateComputePipeline(clearPsoDesc);
            nri::Pipeline* probePso = RHIPipelineCache::Get().GetOrCreateComputePipeline(probePsoDesc);
            if (!Check(clearPso != nullptr && probePso != nullptr, "Buffer64 compute PSO creation failed")) return false;

            RHIBufferDesc visBufDesc = RHIBufferDesc::Structured(
                kPixelCount, sizeof(uint64_t), true, RHIMemoryLocation::Device, "M26ProbeBuf64");
            RHIBuffer visBuf;
            if (!Check(visBuf.Init(visBufDesc), "RWStructuredBuffer<uint64_t> init failed")) return false;

            nri::DescriptorSet* bufSet = descPool.AllocateDescriptorSet(bufLayout, 0u);
            if (!Check(bufSet != nullptr && descPool.UpdateBufferRange(bufSet, 0u, 0u, { visBuf.GetUAV() }),
                       "Buffer64 descriptor set binding failed")) {
                return false;
            }

            RHIBuffer readbackBuf;
            RHIBufferDesc rbDesc{};
            rbDesc.Size = kByteSize;
            rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "M26ProbeBufReadback";
            if (!Check(readbackBuf.Init(rbDesc), "Buffer readback init failed")) return false;

            ProbeConstants clearC{ kWidth, kHeight, 0x00000000u, 0xFFFFFFFFu };
            std::memcpy(constBufClear.Map(), &clearC, sizeof(clearC));
            constBufClear.Unmap();

            const uint32_t kSeed = 41u;
            ProbeConstants probeC{ kWidth, kHeight, kSeed, 0u };
            std::memcpy(constBufProbe.Map(), &probeC, sizeof(probeC));
            constBufProbe.Unmap();

            RHICommandBuffer cmd;
            if (!Check(cmd.Init(device.GetGraphicsQueue()), "CommandBuffer (buf) init failed")) return false;

            if (!Check(cmd.Begin(descPool.GetNative()), "CommandBuffer::Begin (buf clear) failed")) return false;
            cmd.KeepAlive(visBuf.AcquireLease());
            cmd.KeepAlive(constBufClear.AcquireLease());
            cmd.TransitionBuffer(visBuf.GetNative(), RHIAccess::None, RHIAccess::ShaderResourceStorage,
                                 RHIPipelineStage::AllCommands, RHIPipelineStage::ComputeShader);
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, bufLayout);
            cmd.SetPipeline(clearPso);
            cmd.SetRootDescriptor(0u, constBufClear.GetCBV(), 0u, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, bufSet, nri::BindPoint::COMPUTE);
            cmd.Dispatch(1u, 1u, 1u);
            cmd.TransitionBuffer(visBuf.GetNative(), RHIAccess::ShaderResourceStorage, RHIAccess::CopySource,
                                 RHIPipelineStage::ComputeShader, RHIPipelineStage::Copy);
            cmd.CopyBuffer(*readbackBuf.GetNative(), 0u, *visBuf.GetNative(), 0u, kByteSize);
            cmd.End();
            if (!Check(cmd.Submit() && device.WaitIdle(), "Buffer64 clear submit/wait failed")) return false;

            {
                const auto* ptr = static_cast<const uint64_t*>(readbackBuf.Map());
                bool allCleared = (ptr != nullptr);
                for (uint64_t i = 0; allCleared && i < kPixelCount; ++i) {
                    if (ptr[i] != kExpectedClearVal) allCleared = false;
                }
                if (ptr) readbackBuf.Unmap();
                ok &= Check(allCleared, "CSClearVisBuffer64 (RWStructuredBuffer<uint64_t>) must write 0xFFFFFFFF00000000");
            }

            if (!Check(cmd.Reset() && cmd.Begin(descPool.GetNative()), "CommandBuffer::Begin (buf min) failed")) return false;
            cmd.KeepAlive(visBuf.AcquireLease());
            cmd.KeepAlive(constBufProbe.AcquireLease());
            cmd.TransitionBuffer(visBuf.GetNative(), RHIAccess::CopySource, RHIAccess::ShaderResourceStorage,
                                 RHIPipelineStage::Copy, RHIPipelineStage::ComputeShader);
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, bufLayout);
            cmd.SetPipeline(probePso);
            cmd.SetRootDescriptor(0u, constBufProbe.GetCBV(), 0u, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, bufSet, nri::BindPoint::COMPUTE);
            cmd.Dispatch(kWidth, kHeight, 1u);
            cmd.TransitionBuffer(visBuf.GetNative(), RHIAccess::ShaderResourceStorage, RHIAccess::CopySource,
                                 RHIPipelineStage::ComputeShader, RHIPipelineStage::Copy);
            cmd.CopyBuffer(*readbackBuf.GetNative(), 0u, *visBuf.GetNative(), 0u, kByteSize);
            cmd.End();
            if (!Check(cmd.Submit() && device.WaitIdle(), "Buffer64 InterlockedMin64 submit/wait failed")) return false;

            {
                const auto* ptr = static_cast<const uint64_t*>(readbackBuf.Map());
                bool allMatched = (ptr != nullptr);
                for (uint32_t y = 0; allMatched && y < kHeight; ++y) {
                    for (uint32_t x = 0; x < kWidth; ++x) {
                        const uint64_t got = ptr[y * kWidth + x];
                        const uint64_t exp = ComputeExpectedMinKey(x, y, kSeed);
                        if (got != exp) {
                            std::cerr << "[DIAG] Buffer64 mismatch at (" << x << "," << y << ") got=0x"
                                      << std::hex << got << " expected=0x" << exp << std::dec << std::endl;
                            allMatched = false;
                            break;
                        }
                    }
                }
                if (ptr) readbackBuf.Unmap();
                ok &= Check(allMatched, "RWStructuredBuffer<uint64_t> InterlockedMin must match exact competing uint64_t minimums");
            }
            cmd.Shutdown();
        }

        ok &= Check(!device.GetFirstError().has_value(),
                    "RHI device must record 0 validation/API errors during SM 6.6 int64 probes");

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

    bool ok = true;
    ok &= RunBackendProbes(Kite::RHI::RHIType::Direct3D12);
    ok &= RunBackendProbes(Kite::RHI::RHIType::Vulkan);

    if (!ok) {
        std::cerr << "KiteM26Int64AtomicProbesTests FAILED" << std::endl;
        return 1;
    }
    std::cout << "KiteM26Int64AtomicProbesTests PASSED" << std::endl;
    return 0;
}
