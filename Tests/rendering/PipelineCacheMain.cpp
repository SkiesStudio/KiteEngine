#include "RenderTestCommon.hpp"
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Package.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDriverPipelineCache.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace Kite;
using namespace Kite::RHI;

namespace {

    nri::DeviceDesc MakeSyntheticDeviceDesc(nri::GraphicsAPI api, uint32_t deviceId, uint32_t driverVersion) {
        nri::DeviceDesc desc{};
        desc.graphicsAPI = api;
        desc.nriVersion = 150;
        desc.adapterDesc.vendor = nri::Vendor::NVIDIA;
        desc.adapterDesc.deviceId = deviceId;
        desc.adapterDesc.driverVersion = driverVersion;
        desc.adapterDesc.architecture = nri::Architecture::DISCRETE;
        desc.adapterDesc.uid.low = 0x1122334455667788ULL;
        desc.adapterDesc.uid.high = 0x99AABBCCDDEEFF00ULL;
        return desc;
    }

    struct ScopedEnvVar {
        std::string Name;
        bool HadOriginal = false;
        std::string OriginalValue;

        explicit ScopedEnvVar(std::string name) : Name(std::move(name)) {
#ifdef _WIN32
            char* buf = nullptr;
            size_t len = 0;
            if (_dupenv_s(&buf, &len, Name.c_str()) == 0 && buf) {
                HadOriginal = true;
                OriginalValue = buf;
                std::free(buf);
            }
#else
            if (const char* v = std::getenv(Name.c_str())) {
                HadOriginal = true;
                OriginalValue = v;
            }
#endif
        }

        void Set(const std::string& val) const {
#ifdef _WIN32
            _putenv_s(Name.c_str(), val.c_str());
#else
            setenv(Name.c_str(), val.c_str(), 1);
#endif
        }

        ~ScopedEnvVar() {
#ifdef _WIN32
            _putenv_s(Name.c_str(), HadOriginal ? OriginalValue.c_str() : "");
#else
            if (HadOriginal) setenv(Name.c_str(), OriginalValue.c_str(), 1);
            else unsetenv(Name.c_str());
#endif
        }
    };

    bool TestCPU() {
        // 1. Default directory resolves under <LocalAppData>/KiteEngine/PSOCache when unset
        {
            ScopedEnvVar envGuard("KITE_PSO_CACHE_DIR");
            envGuard.Set("");
            const auto defaultDir = RHIDevice::GetDefaultDriverPipelineCacheDirectory();
            const std::string utf8 = PathToUtf8(defaultDir);
            RENDER_CHECK(!defaultDir.empty(), "Default PSO cache directory must be non-empty");
            RENDER_CHECK(utf8.find("KiteEngine/PSOCache") != std::string::npos,
                         "Default PSO cache directory ends with KiteEngine/PSOCache");

            const std::filesystem::path customOverride = PathFromUtf8(KITE_TEST_WORKSPACE_DIR) / "CustomPSOCacheOverride";
            envGuard.Set(PathToUtf8(customOverride));
            RENDER_CHECK(RHIDevice::GetDefaultDriverPipelineCacheDirectory() == customOverride,
                         "KITE_PSO_CACHE_DIR overrides default PSO cache directory");
        }

        // 2. Cache filenames uniquely partition backend, device, and driver version
        const auto dxDescA = MakeSyntheticDeviceDesc(nri::GraphicsAPI::D3D12, 0x2684, 55186);
        const auto vkDescA = MakeSyntheticDeviceDesc(nri::GraphicsAPI::VK, 0x2684, 55186);
        const auto dxDescB = MakeSyntheticDeviceDesc(nri::GraphicsAPI::D3D12, 0x2684, 55200);
        const auto dxDescC = MakeSyntheticDeviceDesc(nri::GraphicsAPI::D3D12, 0x2786, 55186);
        const std::string nameDxA = RHIDriverPipelineCache::BuildCacheFilename(dxDescA);
        const std::string nameVkA = RHIDriverPipelineCache::BuildCacheFilename(vkDescA);
        const std::string nameDxB = RHIDriverPipelineCache::BuildCacheFilename(dxDescB);
        const std::string nameDxC = RHIDriverPipelineCache::BuildCacheFilename(dxDescC);
        RENDER_CHECK(nameDxA.rfind("pso_dx12_", 0) == 0 && nameDxA.ends_with(".kitepso"), "DX12 cache filename format");
        RENDER_CHECK(nameVkA.rfind("pso_vulkan_", 0) == 0 && nameVkA.ends_with(".kitepso"), "Vulkan cache filename format");
        RENDER_CHECK(nameDxA != nameVkA && nameDxA != nameDxB && nameDxA != nameDxC,
                     "PSO cache filenames isolate API, driver version, and deviceId");

        // 3. Header/payload round-trip and negative validation guards
        static_assert(sizeof(RHIDriverPipelineCache::Header) == 64);
        const std::vector<uint8_t> samplePayload = { 0x10, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
        std::vector<uint8_t> encoded;
        uint32_t crcOut = 0;
        RENDER_CHECK(RHIDriverPipelineCache::EncodeFile(dxDescA, samplePayload.data(), samplePayload.size(), encoded, &crcOut),
                     "EncodeFile succeeds on valid payload");
        RENDER_CHECK(encoded.size() == sizeof(RHIDriverPipelineCache::Header) + samplePayload.size(),
                     "Encoded file size matches 64-byte header plus payload");

        std::span<const uint8_t> decoded;
        std::string reason;
        uint32_t decodedCRC = 0;
        RENDER_CHECK(RHIDriverPipelineCache::DecodeAndValidateFile(encoded, dxDescA, decoded, &reason, &decodedCRC),
                     "DecodeAndValidateFile accepts matching device desc and valid CRC");
        RENDER_CHECK(decodedCRC == crcOut && decoded.size() == samplePayload.size() &&
                         std::memcmp(decoded.data(), samplePayload.data(), samplePayload.size()) == 0,
                     "Decoded span matches original payload and CRC");

        // Reject wrong API / driver / device
        RENDER_CHECK(!RHIDriverPipelineCache::DecodeAndValidateFile(encoded, vkDescA, decoded, &reason),
                     "Reject mismatched GraphicsAPI");
        RENDER_CHECK(!RHIDriverPipelineCache::DecodeAndValidateFile(encoded, dxDescB, decoded, &reason),
                     "Reject mismatched DriverVersion");
        RENDER_CHECK(!RHIDriverPipelineCache::DecodeAndValidateFile(encoded, dxDescC, decoded, &reason),
                     "Reject mismatched DeviceId");

        // Reject corrupt magic
        {
            auto badMagic = encoded;
            badMagic[0] = 'X';
            RENDER_CHECK(!RHIDriverPipelineCache::DecodeAndValidateFile(badMagic, dxDescA, decoded, &reason),
                         "Reject corrupt magic");
        }
        // Reject bad format version
        {
            auto badVer = encoded;
            RHIDriverPipelineCache::Header hdr{};
            std::memcpy(&hdr, badVer.data(), sizeof(hdr));
            hdr.FormatVersion = 99;
            std::memcpy(badVer.data(), &hdr, sizeof(hdr));
            RENDER_CHECK(!RHIDriverPipelineCache::DecodeAndValidateFile(badVer, dxDescA, decoded, &reason),
                         "Reject unsupported format version");
        }
        // Reject oversized PayloadSize
        {
            auto badSize = encoded;
            RHIDriverPipelineCache::Header hdr{};
            std::memcpy(&hdr, badSize.data(), sizeof(hdr));
            hdr.PayloadSize = RHIDriverPipelineCache::kMaxPayloadBytes + 1;
            std::memcpy(badSize.data(), &hdr, sizeof(hdr));
            RENDER_CHECK(!RHIDriverPipelineCache::DecodeAndValidateFile(badSize, dxDescA, decoded, &reason),
                         "Reject oversized payload length");
        }
        // Reject truncated payload
        {
            auto truncated = encoded;
            truncated.pop_back();
            RENDER_CHECK(!RHIDriverPipelineCache::DecodeAndValidateFile(truncated, dxDescA, decoded, &reason),
                         "Reject truncated payload");
        }
        // Reject CRC mismatch
        {
            auto tampered = encoded;
            tampered.back() ^= 0xFF;
            RENDER_CHECK(!RHIDriverPipelineCache::DecodeAndValidateFile(tampered, dxDescA, decoded, &reason),
                         "Reject bit-flipped payload CRC32 mismatch");
        }

        std::cout << "[PASS] PipelineCacheCPU\n";
        return true;
    }

    struct TestShaders {
        RHIShaderBytecode Vertex;
        RHIShaderBytecode Pixel;
        RHIShaderBytecode Compute;
    };

    bool CompileTestShaders(RHIShaderFormat format, TestShaders& outShaders) {
        auto& compiler = RHIShaderCompiler::Get();
        RENDER_CHECK(compiler.Init(), "Initialize DXC compiler for test shader compilation");

        const char* vsSrc = R"(
struct VSOut { float4 pos : SV_Position; };
VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    float2 p = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(p * 2.0f - 1.0f, 0.0f, 1.0f);
    return o;
}
)";
        const char* psSrc = R"(
float4 PSMain() : SV_Target0 {
    return float4(0.25f, 0.5f, 0.75f, 1.0f);
}
)";
        const char* csSrc = R"(
[numthreads(1, 1, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    (void)dtid;
}
)";

        auto compileOne = [&](RHIShaderStage stage, const char* entry, const char* src, RHIShaderBytecode& outBc) -> bool {
            RHIShaderCompileDesc desc;
            desc.Source = src;
            desc.EntryPoint = entry;
            desc.Stage = stage;
            desc.Format = format;
            desc.ShaderModel = "6_0";
            auto res = compiler.Compile(desc);
            if (!res.Success) {
                std::cerr << "[Shader Compile Error] " << entry << ": " << res.ErrorMessage << "\n";
                return false;
            }
            outBc = std::move(res.Bytecode);
            return true;
        };

        RENDER_CHECK(compileOne(RHIShaderStage::Vertex, "VSMain", vsSrc, outShaders.Vertex), "Compile test VS");
        RENDER_CHECK(compileOne(RHIShaderStage::Fragment, "PSMain", psSrc, outShaders.Pixel), "Compile test PS");
        RENDER_CHECK(compileOne(RHIShaderStage::Compute, "CSMain", csSrc, outShaders.Compute), "Compile test CS");
        return true;
    }

    bool CreateProbeLayouts(RHIPipelineLayout& outGfxLayout, RHIPipelineLayout& outCompLayout) {
        nri::PipelineLayoutDesc gfxLayoutDesc{};
        gfxLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        RENDER_CHECK(outGfxLayout.Init(gfxLayoutDesc), "Create test graphics pipeline layout");

        nri::PipelineLayoutDesc compLayoutDesc{};
        compLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        RENDER_CHECK(outCompLayout.Init(compLayoutDesc), "Create test compute pipeline layout");
        return true;
    }

    RHIGraphicsPipelineDesc BuildTestGraphicsDesc(const RHIPipelineLayout& layout, const TestShaders& shaders) {
        RHIGraphicsPipelineDesc desc;
        desc.Layout = &layout;
        desc.Shaders = { shaders.Vertex, shaders.Pixel };
        desc.Rasterizer.CullMode = nri::CullMode::NONE;
        desc.DepthStencil.DepthTestEnable = false;
        desc.DepthStencil.DepthWriteEnable = false;
        desc.ColorAttachmentFormats = { nri::Format::RGBA8_UNORM };
        desc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        return desc;
    }

    RHIComputePipelineDesc BuildTestComputeDesc(const RHIPipelineLayout& layout, const TestShaders& shaders) {
        RHIComputePipelineDesc desc;
        desc.Layout = &layout;
        desc.ComputeShader = shaders.Compute;
        return desc;
    }

    bool TestGPU(RHIType backend) {
        const std::string backendName = (backend == RHIType::Direct3D12) ? "dx12" : "vulkan";
        const std::filesystem::path workDir = PathFromUtf8(KITE_TEST_WORKSPACE_DIR) / "PipelineCacheTests" / backendName;
        std::error_code ec;
        std::filesystem::remove_all(workDir, ec);
        const std::filesystem::path psoDir = workDir / "PSOCache";
        const std::filesystem::path pakPath = workDir / "pkg" / "Data.kitepak";
        std::filesystem::create_directories(pakPath.parent_path(), ec);
        RENDER_CHECK(!ec, "Create test package directory");

        // Package dummy asset and mount it to prove PSO cache stays strictly outside Data.kitepak
        {
            PackageWriter writer;
            RENDER_CHECK(writer.Begin(pakPath), "Begin dummy package write");
            const std::string payload = "dummy-package-marker";
            RENDER_CHECK(writer.AddData("assets/dummy.txt", payload.data(), payload.size(), 12345ULL, 0),
                         "Add dummy asset to package");
            RENDER_CHECK(writer.Finish(), "Finish dummy package");
        }
        RENDER_CHECK(FileSystem::MountPackage(pakPath), "Mount dummy Data.kitepak");

        const RHIShaderFormat shaderFormat = (backend == RHIType::Direct3D12) ? RHIShaderFormat::DXIL : RHIShaderFormat::SPIRV;
        TestShaders shaders;
        if (!CompileTestShaders(shaderFormat, shaders)) {
            FileSystem::UnmountPackage();
            return false;
        }

        RHIDeviceDesc devDesc;
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableNRIValidation = true;
        devDesc.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(backend);
        devDesc.EnableDriverPipelineCache = true;
        devDesc.DriverPipelineCacheDirectory = PathToUtf8(psoDir);

        const uint64_t errStart = GetRHIValidationErrorCount();

        // Session 1: Cold startup -> compiles graphics + compute PSO -> saves cache to user-local dir
        nri::DeviceDesc capturedDeviceDesc{};
        RHIDriverPipelineCacheStats coldStats{};
        {
            RENDER_CHECK(RHIDevice::Get().Init(devDesc), "Session 1 RHIDevice::Init");
            RENDER_CHECK(RHIDevice::Get().GetBackend() == backend, "Active backend matches requested backend");
            RENDER_CHECK(RHIDevice::Get().GetCapabilities().SupportsPipelineCache,
                         "Backend supports nri::PipelineCache");
            RENDER_CHECK(RHIDevice::Get().GetDriverPipelineCache() != nullptr,
                         "Driver pipeline cache handle created");
            capturedDeviceDesc = RHIDevice::Get().GetNRICore().GetDeviceDesc(*RHIDevice::Get().GetNRIDevice());

            const auto& initStats = RHIDevice::Get().GetDriverPipelineCacheStats();
            RENDER_CHECK(initStats.Status == RHIDriverPipelineCacheStatus::ColdEmpty,
                         "Cold session begins with ColdEmpty status");
            RENDER_CHECK(initStats.FilePath.find("PSOCache") != std::string::npos,
                         "Cache file resides in configured PSOCache directory outside pak");

            {
                RHIPipelineLayout gfxLayout, compLayout;
                RENDER_CHECK(CreateProbeLayouts(gfxLayout, compLayout), "Session 1 layouts");
                auto gfxDesc = BuildTestGraphicsDesc(gfxLayout, shaders);
                auto compDesc = BuildTestComputeDesc(compLayout, shaders);
                nri::Pipeline* gfxPso = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
                nri::Pipeline* compPso = RHIPipelineCache::Get().GetOrCreateComputePipeline(compDesc);
                RENDER_CHECK(gfxPso != nullptr && compPso != nullptr,
                             "Session 1 created Graphics and Compute PSOs");
            }

            RENDER_CHECK(RHIDevice::Get().Shutdown(), "Session 1 RHIDevice::Shutdown");
            coldStats = RHIDevice::Get().GetDriverPipelineCacheStats();
            RENDER_CHECK(coldStats.SaveCount >= 1 && coldStats.SavedPayloadBytes > 0,
                         "Session 1 saved non-empty driver PSO payload");
            RENDER_CHECK(GetRHIValidationErrorCount() == errStart, "Zero NRI validation errors in Session 1");

            const std::filesystem::path cacheFile = PathFromUtf8(coldStats.FilePath);
            RENDER_CHECK(std::filesystem::is_regular_file(cacheFile, ec),
                         "PSO cache file exists on user-local disk after shutdown");
            RENDER_CHECK(std::filesystem::file_size(cacheFile, ec) ==
                             sizeof(RHIDriverPipelineCache::Header) + coldStats.SavedPayloadBytes,
                         "PSO cache file length equals header + saved payload");

            // Confirm Data.kitepak contains zero PSO cache entries
            Package checkPak;
            RENDER_CHECK(checkPak.Open(pakPath), "Reopen dummy package");
            RENDER_CHECK(checkPak.GetEntryCount() == 1, "Package contains only dummy asset and no PSO cache");
        }

        // Session 2: Warm relaunch -> loads cache from disk -> verifies reuse
        {
            RENDER_CHECK(RHIDevice::Get().Init(devDesc), "Session 2 RHIDevice::Init");
            const auto& warmStats = RHIDevice::Get().GetDriverPipelineCacheStats();
            RENDER_CHECK(warmStats.Status == RHIDriverPipelineCacheStatus::LoadedFromDisk,
                         "Warm session loaded existing driver PSO cache from disk");
            RENDER_CHECK(warmStats.LoadedPayloadBytes == coldStats.SavedPayloadBytes,
                         "Warm session loaded exact saved payload byte count");
            RENDER_CHECK(RHIDevice::Get().GetDriverPipelineCache() != nullptr,
                         "Warm session has non-null nri::PipelineCache");

            {
                RHIPipelineLayout gfxLayout, compLayout;
                RENDER_CHECK(CreateProbeLayouts(gfxLayout, compLayout), "Session 2 layouts");
                auto gfxDesc = BuildTestGraphicsDesc(gfxLayout, shaders);
                auto compDesc = BuildTestComputeDesc(compLayout, shaders);
                nri::Pipeline* gfxPso = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
                nri::Pipeline* compPso = RHIPipelineCache::Get().GetOrCreateComputePipeline(compDesc);
                RENDER_CHECK(gfxPso != nullptr && compPso != nullptr,
                             "Session 2 created Graphics and Compute PSOs using loaded cache");

                if (RHIDevice::Get().GetCapabilities().SupportsPipelineCacheControl) {
                    const auto& core = RHIDevice::Get().GetNRICore();
                    auto* nativeDev = RHIDevice::Get().GetNRIDevice();
                    auto* nativeCache = RHIDevice::Get().GetDriverPipelineCache();

                    nri::ShaderDesc gfxShaders[2] = {
                        shaders.Vertex.ToNRIShaderDesc(),
                        shaders.Pixel.ToNRIShaderDesc()
                    };
                    nri::RasterizationDesc raster{};
                    raster.fillMode = nri::FillMode::SOLID;
                    raster.cullMode = nri::CullMode::NONE;
                    nri::InputAssemblyDesc ia{};
                    ia.topology = nri::Topology::TRIANGLE_LIST;
                    nri::ColorAttachmentDesc cad{};
                    cad.format = nri::Format::RGBA8_UNORM;
                    cad.colorBlend = { nri::BlendFactor::ONE, nri::BlendFactor::ZERO, nri::BlendOp::ADD };
                    cad.alphaBlend = { nri::BlendFactor::ONE, nri::BlendFactor::ZERO, nri::BlendOp::ADD };
                    cad.colorWriteMask = nri::ColorWriteBits::RGBA;
                    nri::OutputMergerDesc om{};
                    om.colors = &cad;
                    om.colorNum = 1;
                    nri::MultisampleDesc ms{};
                    ms.sampleNum = 1;
                    ms.sampleMask = nri::ALL;

                    nri::GraphicsPipelineDesc nriGfx{};
                    nriGfx.pipelineLayout = gfxLayout.GetNative();
                    nriGfx.shaders = gfxShaders;
                    nriGfx.shaderNum = 2;
                    nriGfx.rasterization = raster;
                    nriGfx.inputAssembly = ia;
                    nriGfx.outputMerger = om;
                    nriGfx.multisample = &ms;
                    nriGfx.flags = nri::GraphicsPipelineBits::FAIL_ON_CACHE_MISS;
                    nriGfx.cache = nativeCache;

                    nri::Pipeline* probeGfx = nullptr;
                    const nri::Result gfxHit = core.CreateGraphicsPipeline(*nativeDev, nriGfx, probeGfx);
                    if (probeGfx) core.DestroyPipeline(probeGfx);

                    nri::ComputePipelineDesc nriComp{};
                    nriComp.pipelineLayout = compLayout.GetNative();
                    nriComp.shader = shaders.Compute.ToNRIShaderDesc();
                    nriComp.flags = nri::ComputePipelineBits::FAIL_ON_CACHE_MISS;
                    nriComp.cache = nativeCache;

                    nri::Pipeline* probeComp = nullptr;
                    const nri::Result compHit = core.CreateComputePipeline(*nativeDev, nriComp, probeComp);
                    if (probeComp) core.DestroyPipeline(probeComp);

                    std::cout << "[Info] " << backendName << " FAIL_ON_CACHE_MISS probe: gfx="
                              << static_cast<uint32_t>(gfxHit) << " comp=" << static_cast<uint32_t>(compHit) << "\n";
                    if (backend == RHIType::Direct3D12) {
                        RENDER_CHECK(gfxHit == nri::Result::SUCCESS && compHit == nri::Result::SUCCESS,
                                     "D3D12 FAIL_ON_CACHE_MISS succeeds against persisted ID3D12PipelineLibrary");
                    }
                }
            }

            RENDER_CHECK(RHIDevice::Get().Shutdown(), "Session 2 RHIDevice::Shutdown");
            RENDER_CHECK(GetRHIValidationErrorCount() == errStart, "Zero NRI validation errors in Session 2");
        }

        // Session 3: Valid APSO header+CRC with invalidated driver payload -> NRI OUT_OF_DATE -> clean recreate & heal
        {
            const std::vector<uint8_t> staleDriverBlob(4096, 0xA5);
            std::vector<uint8_t> staleFile;
            RENDER_CHECK(RHIDriverPipelineCache::EncodeFile(capturedDeviceDesc, staleDriverBlob.data(), staleDriverBlob.size(), staleFile),
                         "Encode valid-header stale driver payload");
            std::string writeErr;
            RENDER_CHECK(FileSystem::WriteBinaryFileAtomically(PathFromUtf8(coldStats.FilePath), staleFile.data(), staleFile.size(), &writeErr),
                         "Write stale driver payload to PSO cache file");

            RENDER_CHECK(RHIDevice::Get().Init(devDesc), "Session 3 RHIDevice::Init");
            const auto& recStats = RHIDevice::Get().GetDriverPipelineCacheStats();
            RENDER_CHECK(recStats.Status == RHIDriverPipelineCacheStatus::RecreatedAfterInvalidation,
                         "Session 3 recovered cleanly after driver cache invalidation");
            RENDER_CHECK(recStats.DriverReturnedOutOfDate,
                         "Session 3 observed NRI OUT_OF_DATE on stale driver blob");
            RENDER_CHECK(recStats.InvalidationRecreateCount == 1,
                         "Session 3 incremented InvalidationRecreateCount");
            RENDER_CHECK(RHIDevice::Get().GetDriverPipelineCache() != nullptr,
                         "Session 3 holds recreated empty nri::PipelineCache");

            {
                RHIPipelineLayout gfxLayout, compLayout;
                RENDER_CHECK(CreateProbeLayouts(gfxLayout, compLayout), "Session 3 layouts");
                auto gfxDesc = BuildTestGraphicsDesc(gfxLayout, shaders);
                auto compDesc = BuildTestComputeDesc(compLayout, shaders);
                nri::Pipeline* gfxPso = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
                nri::Pipeline* compPso = RHIPipelineCache::Get().GetOrCreateComputePipeline(compDesc);
                RENDER_CHECK(gfxPso != nullptr && compPso != nullptr,
                             "Session 3 created Graphics and Compute PSOs after recreation");
            }

            RENDER_CHECK(RHIDevice::Get().Shutdown(), "Session 3 RHIDevice::Shutdown");
            const auto& healedStats = RHIDevice::Get().GetDriverPipelineCacheStats();
            RENDER_CHECK(healedStats.SaveCount >= 1 && healedStats.SavedPayloadBytes > 0,
                         "Session 3 re-saved valid driver PSO cache");
            RENDER_CHECK(GetRHIValidationErrorCount() == errStart, "Zero NRI validation errors in Session 3");

            // Confirm healed file loads cleanly
            RENDER_CHECK(RHIDevice::Get().Init(devDesc), "Session 3 post-heal verify Init");
            RENDER_CHECK(RHIDevice::Get().GetDriverPipelineCacheStats().Status == RHIDriverPipelineCacheStatus::LoadedFromDisk,
                         "Healed PSO cache loads cleanly on next startup");
            RENDER_CHECK(RHIDevice::Get().Shutdown(), "Session 3 post-heal verify Shutdown");
            RENDER_CHECK(GetRHIValidationErrorCount() == errStart, "Zero NRI validation errors in Session 3 verify");
        }

        // Session 4: Corrupt/truncated PSO file -> header/CRC rejection -> recreate cleanly without error
        {
            const std::string corruptBytes = "CORRUPT_PSO_PAYLOAD";
            std::string writeErr;
            RENDER_CHECK(FileSystem::WriteBinaryFileAtomically(PathFromUtf8(coldStats.FilePath), corruptBytes.data(), corruptBytes.size(), &writeErr),
                         "Write corrupt bytes to PSO cache file");

            RENDER_CHECK(RHIDevice::Get().Init(devDesc), "Session 4 RHIDevice::Init");
            const auto& corruptStats = RHIDevice::Get().GetDriverPipelineCacheStats();
            RENDER_CHECK(corruptStats.Status == RHIDriverPipelineCacheStatus::RecreatedAfterInvalidation,
                         "Session 4 recreated after corrupt file header/CRC rejection");
            RENDER_CHECK(!corruptStats.DriverReturnedOutOfDate,
                         "Session 4 rejected file before driver CreatePipelineCache call");
            RENDER_CHECK(RHIDevice::Get().GetDriverPipelineCache() != nullptr,
                         "Session 4 holds valid recreated cache");

            {
                RHIPipelineLayout gfxLayout, compLayout;
                RENDER_CHECK(CreateProbeLayouts(gfxLayout, compLayout), "Session 4 layouts");
                auto gfxDesc = BuildTestGraphicsDesc(gfxLayout, shaders);
                auto compDesc = BuildTestComputeDesc(compLayout, shaders);
                RENDER_CHECK(RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc) != nullptr &&
                                 RHIPipelineCache::Get().GetOrCreateComputePipeline(compDesc) != nullptr,
                             "Session 4 created PSOs cleanly");
            }

            RENDER_CHECK(RHIDevice::Get().Shutdown(), "Session 4 RHIDevice::Shutdown");
            RENDER_CHECK(GetRHIValidationErrorCount() == errStart, "Zero NRI validation errors in Session 4");
        }

        FileSystem::UnmountPackage();
        std::cout << "[PASS] PipelineCache_" << backendName << "\n";
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Kite::RenderTests::ConfigureFailureReporting();
    Kite::Log::Init();

    if (argc < 2) {
        std::cerr << "Usage: KitePipelineCacheTests <cpu|dx12|vulkan>\n";
        return 1;
    }

    const std::string mode = argv[1];
    bool ok = false;
    if (mode == "cpu") ok = TestCPU();
    else if (mode == "dx12") ok = TestGPU(RHIType::Direct3D12);
    else if (mode == "vulkan") ok = TestGPU(RHIType::Vulkan);
    else {
        std::cerr << "Unknown test mode: " << mode << "\n";
        return 1;
    }

    return ok ? 0 : 1;
}
