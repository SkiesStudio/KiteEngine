#include <Kite/FileSystem.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderTransientGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIResource.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/VisibilityBufferPass.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <vector>

namespace {

    bool Check(bool condition, const char* message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    float HalfToFloat(uint16_t h) {
        const uint32_t sign = (static_cast<uint32_t>(h) & 0x8000u) << 16u;
        const uint32_t exp = (static_cast<uint32_t>(h) >> 10u) & 0x1Fu;
        const uint32_t mant = static_cast<uint32_t>(h) & 0x03FFu;
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) {
                bits = sign;
            } else {
                uint32_t m = mant;
                int e = -14;
                while ((m & 0x0400u) == 0u) {
                    m <<= 1u;
                    --e;
                }
                m &= 0x03FFu;
                bits = sign | (static_cast<uint32_t>(e + 127) << 23u) | (m << 13u);
            }
        } else if (exp == 0x1Fu) {
            bits = sign | 0x7F800000u | (mant << 13u);
        } else {
            bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
        }
        float out = 0.0f;
        std::memcpy(&out, &bits, sizeof(out));
        return out;
    }

    glm::vec4 UnpackRGBA16F(uint64_t packed) {
        return {
            HalfToFloat(static_cast<uint16_t>(packed & 0xFFFFu)),
            HalfToFloat(static_cast<uint16_t>((packed >> 16u) & 0xFFFFu)),
            HalfToFloat(static_cast<uint16_t>((packed >> 32u) & 0xFFFFu)),
            HalfToFloat(static_cast<uint16_t>((packed >> 48u) & 0xFFFFu))
        };
    }

    glm::vec4 UnpackRGBA8Unorm(uint32_t packed) {
        return {
            static_cast<float>(packed & 0xFFu) / 255.0f,
            static_cast<float>((packed >> 8u) & 0xFFu) / 255.0f,
            static_cast<float>((packed >> 16u) & 0xFFu) / 255.0f,
            static_cast<float>((packed >> 24u) & 0xFFu) / 255.0f
        };
    }

    glm::vec3 OctDecodeNormalCPU(float x, float y) {
        float z = 1.0f - std::abs(x) - std::abs(y);
        if (z < 0.0f) {
            const float nx = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
            const float ny = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
            x = nx;
            y = ny;
        }
        return glm::normalize(glm::vec3(x, y, z));
    }

    glm::vec3 DecodeAnisoTangentCPU(const glm::vec3& n, float angle) {
        const glm::vec3 up = (std::abs(n.z) < 0.99f) ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
        const glm::vec3 refT = glm::normalize(glm::cross(up, n));
        const glm::vec3 refB = glm::cross(n, refT);
        return glm::normalize(refT * std::cos(angle) + refB * std::sin(angle));
    }

    Kite::RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using Kite::RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:                  return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT:          return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:            return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:                   return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:           return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:                       return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:                  return RHIResourceLayout::CopyDest;
            case nri::Layout::RESOLVE_SOURCE:                    return RHIResourceLayout::ResolveSource;
            case nri::Layout::RESOLVE_DESTINATION:               return RHIResourceLayout::ResolveDest;
            case nri::Layout::PRESENT:                           return RHIResourceLayout::Present;
            case nri::Layout::UNDEFINED:
            default:                                             return RHIResourceLayout::Undefined;
        }
    }

    double ComputeImagePSNR(const std::vector<uint32_t>& refRGBA,
                            const std::vector<uint32_t>& testRGBA) {
        if (refRGBA.empty() || refRGBA.size() != testRGBA.size()) {
            return 0.0;
        }
        double sumSq = 0.0;
        for (size_t i = 0u; i < refRGBA.size(); ++i) {
            const glm::vec4 a = UnpackRGBA8Unorm(refRGBA[i]);
            const glm::vec4 b = UnpackRGBA8Unorm(testRGBA[i]);
            const double dr = static_cast<double>(a.r) - static_cast<double>(b.r);
            const double dg = static_cast<double>(a.g) - static_cast<double>(b.g);
            const double db = static_cast<double>(a.b) - static_cast<double>(b.b);
            sumSq += dr * dr + dg * dg + db * db;
        }
        const double mse = sumSq / (3.0 * static_cast<double>(refRGBA.size()));
        if (mse <= 1e-12) {
            return 100.0;
        }
        return 10.0 * std::log10(1.0 / mse);
    }

    bool TestTransientGBufferAliasing() {
        using namespace Kite;
        using namespace Kite::RHI;
        using TGraph = RenderTransientGraph;
        using TUsage = TGraph::Usage;
        using TAccess = TGraph::Access;
        using TLoad = TGraph::Load;

        TGraph graph;
        constexpr uint32_t kW = 1920u;
        constexpr uint32_t kH = 1080u;

        auto makeTex = [&](std::string name, RHITextureFormat fmt, uint64_t bpp) {
            auto d = RHITextureDesc::StorageTexture2D(kW, kH, fmt, name);
            d.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage |
                      RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
            return graph.AddResource({
                std::move(name),
                TGraph::Kind::TransientTexture,
                std::move(d),
                { static_cast<uint64_t>(kW) * kH * bpp, 1u, 1u, 0u, false },
                false,
                true
            });
        };

        const auto gb0 = makeTex("VisGBuffer0", kVisGBuffer0Format, 4ull);
        const auto gb1 = makeTex("VisGBuffer1", kVisGBuffer1Format, 8ull);
        const auto gb2 = makeTex("VisGBuffer2", kVisGBuffer2Format, 8ull);
        const auto gb3 = makeTex("VisGBuffer3", kVisGBuffer3Format, 8ull);
        const auto ssr = makeTex("ScreenStorage", RHITextureFormat::RGBA16_FLOAT, 8ull);
        const auto bloom = makeTex("Bloom0", RHITextureFormat::RGBA16_FLOAT, 8ull);

        const auto pMat = graph.AddPass({
            "VisMaterialEvaluate",
            {
                { gb0, TUsage::Storage, TAccess::Write, TLoad::None },
                { gb1, TUsage::Storage, TAccess::Write, TLoad::None },
                { gb2, TUsage::Storage, TAccess::Write, TLoad::None },
                { gb3, TUsage::Storage, TAccess::Write, TLoad::None }
            },
            {}
        });
        const auto pLight = graph.AddPass({
            "VisDeferredLighting",
            {
                { gb0, TUsage::ShaderResource, TAccess::Read },
                { gb1, TUsage::ShaderResource, TAccess::Read },
                { gb2, TUsage::ShaderResource, TAccess::Read },
                { gb3, TUsage::ShaderResource, TAccess::Read }
            },
            { pMat }
        });
        graph.AddPass({
            "SSRAndBloom",
            {
                { ssr, TUsage::Storage, TAccess::Write, TLoad::None },
                { bloom, TUsage::Storage, TAccess::Write, TLoad::None }
            },
            { pLight }
        });

        TGraph::Plan plan;
        std::string err;
        bool ok = true;
        ok &= Check(graph.Compile(plan, { true }, &err),
                    "RenderTransientGraph must compile extended GBuffer0..3 + post-opaque passes cleanly");
        std::cout << "[INFO] Transient GBuffer aliasing: unaliased=" << (plan.UnaliasedAllocationBytes / (1024ull * 1024ull))
                  << " MB planned=" << (plan.PlannedAllocationBytes / (1024ull * 1024ull))
                  << " MB aliasEvents=" << plan.AliasEvents.size() << "\n";
        ok &= Check(!plan.AliasEvents.empty(),
                    "VisGBuffer0..3 must emit aliasing events with post-opaque transients");
        ok &= Check(plan.PlannedAllocationBytes < plan.UnaliasedAllocationBytes,
                    "Aliased RenderTransientGraph allocation must shrink peak transient memory");
        return ok;
    }

    template <typename PixelT>
    bool ReadbackTexturePixels(Kite::RHI::RHIDevice& device,
                               const Kite::RHI::RHITexture& tex,
                               Kite::RHI::RHIResourceLayout currentLayout,
                               std::vector<PixelT>& outPixels) {
        using namespace Kite::RHI;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint64_t rowPitch = static_cast<uint64_t>(w) * sizeof(PixelT);
        const uint64_t byteSize = rowPitch * h;

        RHIBuffer rb;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = byteSize;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M26B11Readback";
        if (!rb.Init(rbDesc)) {
            return false;
        }

        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) {
            return false;
        }
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (currentLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), currentLayout, RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(byteSize);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (currentLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        }
        cmd.End();
        if (!cmd.Submit() || !device.WaitIdle()) {
            return false;
        }

        const auto* mapped = static_cast<const PixelT*>(rb.Map());
        if (!mapped) return false;
        outPixels.assign(mapped, mapped + (static_cast<size_t>(w) * h));
        rb.Unmap();
        return true;
    }

    bool RunMultiGraphLiveGPUChecks(Kite::RHI::RHIDevice& device, Kite::RHISceneRenderer& renderer);
    bool RunCutoutVisRasterLiveGPUChecks(Kite::RHI::RHIDevice& device, Kite::RHISceneRenderer& renderer);

    bool TestVisMaterialEvaluateAndDualLobeFallback() {
        using namespace Kite;
        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = RHI::RHIType::Direct3D12;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless Direct3D12 init unavailable; skipping live GPU M26-B1.1a checks.\n";
            return true;
        }

        struct DeviceGuard {
            ~DeviceGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
                MemoryTelemetryRegistry::Get().Shutdown();
                Log::Shutdown();
            }
        } devGuard;

        bool ok = true;
        {
            RHISceneRenderer renderer;
            if (!renderer.Init(device, false)) {
                std::cerr << "[FAIL] RHISceneRenderer::Init failed\n";
                return false;
            }
            struct RendererGuard {
                RHI::RHIDevice* Dev = nullptr;
                RHISceneRenderer* Renderer = nullptr;
                ~RendererGuard() {
                    if (Dev) Dev->WaitIdle();
                    if (Renderer) Renderer->Shutdown();
                }
            } rGuard{ &device, &renderer };

            // 1. Verify DXIL & SPIR-V compilation of VisMaterialEvaluate.hlsl and VisDeferredLighting.hlsl
            {
                auto& compiler = RHI::RHIShaderCompiler::Get();
                RHI::LoadedShaderSource meLoaded;
                std::string loadErr;
                ok &= Check(RHI::RHIShaderLibrary::Get().LoadShader("VisMaterialEvaluate.hlsl", meLoaded, &loadErr),
                            "RHIShaderLibrary must load VisMaterialEvaluate.hlsl");
                if (!meLoaded.Source.empty()) {
                    for (auto fmt : { RHI::RHIShaderFormat::DXIL, RHI::RHIShaderFormat::SPIRV }) {
                        RHI::RHIShaderCompileDesc cd{};
                        cd.Source = meLoaded.Source;
                        cd.SourcePath = meLoaded.VirtualPath;
                        cd.IncludeDirs = meLoaded.IncludeDirs;
                        cd.EntryPoint = "CSMain";
                        cd.Stage = RHI::RHIShaderStage::Compute;
                        cd.Format = fmt;
                        cd.ShaderModel = "6_5";
                        cd.HLSLVersion = "2021";
                        cd.Macros = {
                            { "KITE_BINDLESS_CUBE_CAPACITY", fmt == RHI::RHIShaderFormat::SPIRV ? "32" : "64" },
                            { "KITE_VIS_WAVE_FAST_PATH", "1" }
                        };
                        const auto res = compiler.Compile(cd);
                        ok &= Check(res.Success && res.Bytecode.IsValid(),
                                    fmt == RHI::RHIShaderFormat::DXIL
                                        ? "VisMaterialEvaluate.hlsl must compile cleanly to DXIL"
                                        : "VisMaterialEvaluate.hlsl must compile cleanly to SPIR-V");
                    }
                }

                RHI::LoadedShaderSource dlLoaded;
                ok &= Check(RHI::RHIShaderLibrary::Get().LoadShader("VisDeferredLighting.hlsl", dlLoaded, &loadErr),
                            "RHIShaderLibrary must load VisDeferredLighting.hlsl");
                if (!dlLoaded.Source.empty()) {
                    for (auto fmt : { RHI::RHIShaderFormat::DXIL, RHI::RHIShaderFormat::SPIRV }) {
                        RHI::RHIShaderCompileDesc cd{};
                        cd.Source = dlLoaded.Source;
                        cd.SourcePath = dlLoaded.VirtualPath;
                        cd.IncludeDirs = dlLoaded.IncludeDirs;
                        cd.EntryPoint = "CSMain";
                        cd.Stage = RHI::RHIShaderStage::Compute;
                        cd.Format = fmt;
                        cd.ShaderModel = "6_5";
                        cd.HLSLVersion = "2021";
                        const auto res = compiler.Compile(cd);
                        ok &= Check(res.Success && res.Bytecode.IsValid(),
                                    fmt == RHI::RHIShaderFormat::DXIL
                                        ? "VisDeferredLighting.hlsl must compile cleanly to DXIL"
                                        : "VisDeferredLighting.hlsl must compile cleanly to SPIR-V");
                    }
                }
            }

            // 2. Direct VisMaterialEvaluate dispatch checking StandardPBR, Clearcoat/Anisotropy, Sheen & empty pixels
            {
                VisibilityBufferPass visPass;
                VisibilityBufferPassDesc passDesc{};
                passDesc.EnableMaterialBinning = true;
                passDesc.DebugName = "M26B11aDirectPass";
                ok &= Check(visPass.Init(passDesc) && visPass.IsTwoStageMaterialEvalAvailable() &&
                            visPass.IsTwoStageResolveAvailable(),
                            "VisibilityBufferPass must initialize two-stage VisMaterialEvaluate + VisDeferredLighting PSOs");
                ok &= Check(visPass.GetMatEvalLayoutValidation().Valid &&
                            visPass.GetMatEvalLayoutValidation().RootDwords < MaxD3D12RootSignatureDwords &&
                            visPass.GetDeferredLightLayoutValidation().Valid &&
                            visPass.GetDeferredLightLayoutValidation().RootDwords < MaxD3D12RootSignatureDwords,
                            "Two-stage resolve layouts must fit strictly below 64-DWORD D3D12 root ceiling");
                if (!visPass.IsTwoStageMaterialEvalAvailable()) {
                    return false;
                }
                struct VisPassGuard {
                    VisibilityBufferPass* Pass = nullptr;
                    ~VisPassGuard() { if (Pass) Pass->Shutdown(); }
                } vpGuard{ &visPass };

                constexpr uint32_t kW = 64u;
                constexpr uint32_t kH = 16u;

                RHI::RHITexture visTex, depthTex, gb0, gb1, gb2, gb3;
                RHI::RHITextureDesc visDesc{};
                visDesc.Width = kW;
                visDesc.Height = kH;
                visDesc.Format = RHI::RHITextureFormat::R32_UINT;
                visDesc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
                visDesc.DebugName = "M26B11aVisTex";
                auto depthDesc = RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M26B11aDepth");
                auto makeGBuf = [&](RHI::RHITexture& t, RHI::RHITextureFormat fmt, const char* name) {
                    auto d = RHI::RHITextureDesc::StorageTexture2D(kW, kH, fmt, name);
                    d.Usage = RHI::RHITextureUsage::Storage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
                    return t.Init(d);
                };
                if (!visTex.Init(visDesc) || !depthTex.Init(depthDesc) ||
                    !makeGBuf(gb0, kVisGBuffer0Format, "M26B11aGB0") ||
                    !makeGBuf(gb1, kVisGBuffer1Format, "M26B11aGB1") ||
                    !makeGBuf(gb2, kVisGBuffer2Format, "M26B11aGB2") ||
                    !makeGBuf(gb3, kVisGBuffer3Format, "M26B11aGB3")) {
                    std::cerr << "[FAIL] Failed creating direct VisMaterialEvaluate test textures\n";
                    return false;
                }

                // Geometry arena: 1 full-clip quad (4 vertices * 64B + 6 uint32 indices = 280B -> align 512B)
                std::vector<uint8_t> arenaBytes(512u, 0u);
                std::array<RHI::RHIVertex3D, 4> verts{};
                const glm::vec3 positions[4] = {
                    { -1.0f, -1.0f, 0.5f }, { 1.0f, -1.0f, 0.5f },
                    {  1.0f,  1.0f, 0.5f }, { -1.0f, 1.0f, 0.5f }
                };
                for (size_t i = 0u; i < 4u; ++i) {
                    verts[i].Position = positions[i];
                    verts[i].Normal = { 0.0f, 0.0f, 1.0f };
                    verts[i].Tangent = { 1.0f, 0.0f, 0.0f, 1.0f };
                    verts[i].TexCoord = { 0.5f, 0.5f };
                    verts[i].Color = { 1.0f, 1.0f, 1.0f, 1.0f };
                }
                const uint32_t indices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };
                std::memcpy(arenaBytes.data(), verts.data(), sizeof(verts));
                std::memcpy(arenaBytes.data() + 256u, indices, sizeof(indices));

                RHI::RHIBuffer arenaBuf, instBuf, recBuf, visUploadBuf;
                RHI::RHIBufferDesc arenaDesc{};
                arenaDesc.Size = arenaBytes.size();
                arenaDesc.Usage = RHI::RHIBufferUsage::ShaderResource;
                arenaDesc.MemoryLocation = RHI::RHIMemoryLocation::HostUpload;
                arenaDesc.ByteAddress = true;
                arenaDesc.DebugName = "M26B11aArena";

                GPUInstanceData inst{};
                inst.IdentityAndGeneration = { 77u, 1u, 0u, 1u };

                auto& bindless = RHI::RHIBindlessRegistry::Get();
                if (!bindless.IsInitialized()) {
                    ok &= Check(bindless.InitWithDesc({}),
                                "RHIBindlessRegistry must initialize cleanly before direct VisMaterialEvaluate test");
                }
                const uint32_t fallbackW = bindless.GetFallbackWhiteIndex();
                const uint32_t fallbackN = bindless.GetFallbackFlatNormalIndex();
                const uint32_t fallbackR = bindless.GetFallbackHalfRoughnessIndex();
                const uint32_t fallbackB = bindless.GetFallbackBlackIndex();
                const uint32_t packedSolidMeta = RHI::PackBindlessMaterialMeta(
                    RHI::RHIBindlessRegistry::SamplerAniso16xIndex, 3u, 0u);

                auto makeRec = [&](const glm::vec4& base, const glm::vec4& sec,
                                   float rough, float metal,
                                   const glm::vec4& extra, const glm::vec4& sheen) {
                    RHI::GPUBindlessMaterialRecord r{};
                    r.BaseColor = base;
                    r.SecondaryColor = sec;
                    r.PBRParams = { rough, metal, 1.0f, 1.0f };
                    r.UVAndCoat = { 1.0f, 1.0f, 0.0f, 0.0f };
                    r.ExtraMaterial = extra;
                    r.SheenAndSSS = sheen;
                    r.TextureIndices0 = { fallbackW, fallbackN, fallbackR, fallbackB };
                    r.TextureIndices1AndMeta = { fallbackW, fallbackB, packedSolidMeta, 1u };
                    return bindless.RegisterMaterialRecord(r);
                };

                const auto mStd = makeRec(
                    { 0.2f, 0.7f, 0.3f, 1.0f }, { 0.5f, 0.1f, 0.0f, 1.0f },
                    0.25f, 0.80f, { 0.0f, 0.04f, 0.0f, -1.0f }, { 0.0f, 0.0f, 0.0f, 0.0f });
                const auto mCoat = makeRec(
                    { 0.8f, 0.2f, 0.2f, 1.0f }, { 0.0f, 0.0f, 0.0f, 0.0f },
                    0.30f, 0.10f, { 0.70f, 0.15f, 0.60f, -1.0f }, { 0.0f, 0.0f, 0.0f, 0.0f });
                const auto mSheen = makeRec(
                    { 0.1f, 0.3f, 0.9f, 1.0f }, { 0.0f, 0.0f, 0.0f, 0.0f },
                    0.75f, 0.00f, { 0.0f, 0.04f, 0.0f, 0.35f }, { 0.90f, 0.40f, 0.20f, 0.0f });
                ok &= Check(mStd.IsValid() && mCoat.IsValid() && mSheen.IsValid() && bindless.FlushMaterialHeap(),
                            "Direct GBuffer test must register 3 bindless materials cleanly");

                std::array<VisDrawRecord, 3> drawRecs{};
                for (uint32_t i = 0u; i < 3u; ++i) {
                    drawRecs[i].InstanceIndex = 0u;
                    drawRecs[i].ClusterIndex = i;
                    drawRecs[i].BaseIndex = 64u; // offset 256 / 4
                    drawRecs[i].BaseVertex = 0;
                    drawRecs[i].MaterialFlags = kVisMaterialFlagBuiltInOpaque;
                    drawRecs[i].PartitionID = i;
                    drawRecs[i].GeometryGeneration = 1u;
                }
                drawRecs[0].MaterialIndex = mStd.Index;
                drawRecs[1].MaterialIndex = mCoat.Index;
                drawRecs[2].MaterialIndex = mSheen.Index;

                std::vector<uint32_t> visSeed(static_cast<size_t>(kW) * kH, 0u);
                visSeed[2u * kW + 2u] = EncodeVisBufferID32(0u, 0u);
                visSeed[2u * kW + 6u] = EncodeVisBufferID32(1u, 0u);
                visSeed[2u * kW + 10u] = EncodeVisBufferID32(2u, 0u);

                RHI::RHIBufferDesc visUpDesc{};
                visUpDesc.Size = visSeed.size() * sizeof(uint32_t);
                visUpDesc.MemoryLocation = RHI::RHIMemoryLocation::HostUpload;
                visUpDesc.DebugName = "M26B11aVisUpload";

                if (!arenaBuf.Init(arenaDesc, arenaBytes.data()) ||
                    !instBuf.Init(RHI::RHIBufferDesc::Structured(1u, sizeof(GPUInstanceData), false, RHI::RHIMemoryLocation::HostUpload, "M26B11aInst"), &inst) ||
                    !recBuf.Init(RHI::RHIBufferDesc::Structured(3u, sizeof(VisDrawRecord), false, RHI::RHIMemoryLocation::HostUpload, "M26B11aRecs"), drawRecs.data()) ||
                    !visUploadBuf.Init(visUpDesc, visSeed.data())) {
                    std::cerr << "[FAIL] Direct VisMaterialEvaluate buffer init failed\n";
                    return false;
                }

                RHI::RHICommandBuffer cmd;
                if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) {
                    return false;
                }
                cmd.KeepAlive(visTex.AcquireLease());
                cmd.KeepAlive(depthTex.AcquireLease());
                cmd.KeepAlive(gb0.AcquireLease());
                cmd.KeepAlive(gb1.AcquireLease());
                cmd.KeepAlive(gb2.AcquireLease());
                cmd.KeepAlive(gb3.AcquireLease());
                cmd.KeepAlive(arenaBuf.AcquireLease());
                cmd.KeepAlive(instBuf.AcquireLease());
                cmd.KeepAlive(recBuf.AcquireLease());
                cmd.KeepAlive(visUploadBuf.AcquireLease());

                cmd.TransitionTexture(visTex.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::CopyDest);
                nri::TextureRegionDesc upRegion{};
                upRegion.width = kW;
                upRegion.height = kH;
                upRegion.depth = 1u;
                nri::TextureDataLayoutDesc upLayout{};
                upLayout.rowPitch = kW * sizeof(uint32_t);
                upLayout.slicePitch = kW * kH * sizeof(uint32_t);
                cmd.UploadBufferToTexture(*visTex.GetNative(), upRegion, *visUploadBuf.GetNative(), upLayout);
                cmd.TransitionTexture(visTex.GetNative(), RHI::RHIResourceLayout::CopyDest, RHI::RHIResourceLayout::ShaderResource);

                cmd.TransitionTexture(depthTex.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::DepthStencilWrite);
                nri::AttachmentDesc dAtt{};
                dAtt.descriptor = depthTex.GetDSV();
                dAtt.loadOp = nri::LoadOp::CLEAR;
                dAtt.storeOp = nri::StoreOp::STORE;
                dAtt.clearValue.depthStencil.depth = 1.0f;
                nri::RenderingDesc rd{};
                rd.depth = dAtt;
                cmd.BeginRendering(rd);
                cmd.EndRendering();
                cmd.TransitionTexture(depthTex.GetNative(), RHI::RHIResourceLayout::DepthStencilWrite, RHI::RHIResourceLayout::ShaderResource);

                cmd.TransitionTexture(gb0.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResourceStorage);
                cmd.TransitionTexture(gb1.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResourceStorage);
                cmd.TransitionTexture(gb2.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResourceStorage);
                cmd.TransitionTexture(gb3.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResourceStorage);

                ok &= Check(visPass.BeginFrame(), "visPass.BeginFrame failed");

                VisResolveDispatchInputs in{};
                in.ResolveConstants.ViewProjection = glm::mat4(1.0f);
                in.ResolveConstants.PrevViewProjection = glm::mat4(1.0f);
                in.ResolveConstants.Projection = glm::mat4(1.0f);
                in.ResolveConstants.InvViewProjection = glm::mat4(1.0f);
                in.ResolveConstants.CameraPosAndHDR = { 0.0f, 0.0f, 2.0f, 1.0f };
                in.ResolveConstants.ViewportParams = { static_cast<float>(kW), static_cast<float>(kH), 1.0f / kW, 1.0f / kH };
                in.ResolveConstants.ConfigParams = { 3u, 0u, 1u, 1u };
                in.VisBuffer = &visTex;
                in.SceneDepth = &depthTex;
                in.GeometryArena = &arenaBuf;
                in.Instances = &instBuf;
                in.DrawRecords = &recBuf;
                in.GBuffer = { &gb0, &gb1, &gb2, &gb3 };

                ok &= Check(visPass.RecordMaterialEvaluate(cmd, in, bindless),
                            "RecordMaterialEvaluate must succeed");
                cmd.End();
                ok &= Check(cmd.Submit() && device.WaitIdle(),
                            "Direct VisMaterialEvaluate submit/wait failed");

                bindless.UnregisterMaterialRecord(mStd);
                bindless.UnregisterMaterialRecord(mCoat);
                bindless.UnregisterMaterialRecord(mSheen);
                bindless.ReclaimRetiredSlots();

                std::vector<uint32_t> p0;
                std::vector<uint64_t> p1, p2, p3;
                ok &= Check(ReadbackTexturePixels(device, gb0, RHI::RHIResourceLayout::ShaderResourceStorage, p0) &&
                            ReadbackTexturePixels(device, gb1, RHI::RHIResourceLayout::ShaderResourceStorage, p1) &&
                            ReadbackTexturePixels(device, gb2, RHI::RHIResourceLayout::ShaderResourceStorage, p2) &&
                            ReadbackTexturePixels(device, gb3, RHI::RHIResourceLayout::ShaderResourceStorage, p3),
                            "GBuffer0..3 readback must succeed");

                if (ok) {
                    const auto px = [&](uint32_t x, uint32_t y) { return static_cast<size_t>(y) * kW + x; };
                    const glm::vec4 stdAlbedo = UnpackRGBA8Unorm(p0[px(2u, 2u)]);
                    const glm::vec4 stdGb1 = UnpackRGBA16F(p1[px(2u, 2u)]);
                    const glm::vec4 stdGb2 = UnpackRGBA16F(p2[px(2u, 2u)]);
                    const glm::vec3 stdN = OctDecodeNormalCPU(stdGb1.x, stdGb1.y);
                    const uint32_t stdMeta = static_cast<uint32_t>(std::lround(stdGb2.w));
                    ok &= Check((stdMeta & 7u) == static_cast<uint32_t>(VisGBufferShadingModel::StandardPBR),
                                "StandardPBR pixel must encode ShadingModelID == 1");
                    ok &= Check(std::abs(stdAlbedo.r - 0.2f) < 0.02f && std::abs(stdAlbedo.g - 0.7f) < 0.02f &&
                                std::abs(stdAlbedo.b - 0.3f) < 0.02f && std::abs(stdAlbedo.a - 1.0f) < 0.02f,
                                "GBuffer0 must preserve BaseColor & AO accurately");
                    ok &= Check(glm::length(stdN - glm::vec3(0.0f, 0.0f, 1.0f)) < 1e-3f &&
                                std::abs(stdGb1.z - 0.25f) < 0.02f && std::abs(stdGb1.w - 0.80f) < 0.02f,
                                "GBuffer1 must preserve octahedral normal (< 1e-3) + roughness/metallic");
                    ok &= Check(std::abs(stdGb2.x - 0.5f) < 0.02f && std::abs(stdGb2.y - 0.1f) < 0.02f,
                                "GBuffer2 must preserve Emissive.rgb");

                    const glm::vec4 coatGb1 = UnpackRGBA16F(p1[px(6u, 2u)]);
                    const glm::vec4 coatGb2 = UnpackRGBA16F(p2[px(6u, 2u)]);
                    const glm::vec4 coatGb3 = UnpackRGBA16F(p3[px(6u, 2u)]);
                    const glm::vec3 coatN = OctDecodeNormalCPU(coatGb1.x, coatGb1.y);
                    const glm::vec3 coatT = DecodeAnisoTangentCPU(coatN, coatGb3.w);
                    ok &= Check((static_cast<uint32_t>(std::lround(coatGb2.w)) & 7u) ==
                                static_cast<uint32_t>(VisGBufferShadingModel::ClearcoatAnisotropy),
                                "Clearcoat/Anisotropy pixel must encode ShadingModelID == 2");
                    ok &= Check(std::abs(coatGb3.x - 0.70f) < 0.02f && std::abs(coatGb3.y - 0.15f) < 0.02f &&
                                std::abs(coatGb3.z - 0.60f) < 0.02f &&
                                glm::length(coatT - glm::vec3(1.0f, 0.0f, 0.0f)) < 2e-3f,
                                "GBuffer3 must preserve Clearcoat, CoatRoughness, Anisotropy & TangentAngle");

                    const glm::vec4 sheenGb2 = UnpackRGBA16F(p2[px(10u, 2u)]);
                    const glm::vec4 sheenGb3 = UnpackRGBA16F(p3[px(10u, 2u)]);
                    ok &= Check((static_cast<uint32_t>(std::lround(sheenGb2.w)) & 7u) ==
                                static_cast<uint32_t>(VisGBufferShadingModel::Sheen),
                                "Sheen pixel must encode ShadingModelID == 3");
                    ok &= Check(std::abs(sheenGb3.x - 0.90f) < 0.02f && std::abs(sheenGb3.y - 0.40f) < 0.02f &&
                                std::abs(sheenGb3.z - 0.20f) < 0.02f && std::abs(sheenGb3.w - 0.35f) < 0.02f,
                                "GBuffer3 must preserve SheenColor.rgb & SheenRoughness");

                    const glm::vec4 emptyGb2 = UnpackRGBA16F(p2[px(14u, 14u)]);
                    ok &= Check((static_cast<uint32_t>(std::lround(emptyGb2.w)) & 7u) ==
                                static_cast<uint32_t>(VisGBufferShadingModel::EmptyOrForward),
                                "Empty VisBuffer pixel must encode ShadingModelID == 0");
                }
            }

            // 3. Dual-lobe (Clearcoat + Sheen) material must fall back cleanly to ForwardOpaquePass
            {
                constexpr uint32_t kW = 128u;
                constexpr uint32_t kH = 128u;
                RHI::RHITexture col, dep;
                if (!col.Init(RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M26B11aDualCol")) ||
                    !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M26B11aDualDep"))) {
                    return false;
                }
                auto cube = RHI::RHIMesh::CreateCube(1.0f);
                RHI::RHIMaterialDesc dualDesc{};
                dualDesc.Name = "DualCoatAndSheen";
                dualDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
                dualDesc.BaseColor = { 0.4f, 0.5f, 0.7f, 1.0f };
                dualDesc.ClearcoatStrength = 0.8f;
                dualDesc.ClearcoatRoughness = 0.1f;
                dualDesc.SheenEnabled = true;
                dualDesc.SheenColor = { 0.9f, 0.3f, 0.2f };
                dualDesc.SheenRoughness = 0.4f;
                auto dualMat = std::make_shared<RHI::RHIMaterial>(dualDesc);

                RenderWorld world{};
                RenderMeshInstance inst{};
                inst.EntityID = 55u;
                inst.StableUUID = 5555ull;
                inst.NativeMesh = cube;
                inst.NativeView = cube ? cube->CaptureView() : nullptr;
                inst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -3.0f));
                inst.PrevWorldTransform = inst.WorldTransform;
                inst.Material.RHIMaterialAsset = dualMat;
                inst.Material.AlbedoColor = dualDesc.BaseColor;
                inst.Material.PatternMode = 3;
                inst.Material.SheenEnabled = true;
                inst.Material.SheenColor = dualDesc.SheenColor;
                inst.Material.SheenRoughness = dualDesc.SheenRoughness;
                world.Meshes.push_back(std::move(inst));

                PerspectiveCamera cam;
                cam.SetPosition({ 0.0f, 0.0f, 2.0f });
                cam.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);

                SceneRenderSettings settings{};
                settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
                settings.EnableClusteredLighting = true;
                settings.EnableBindlessMaterials = true;
                settings.EnableShadows = false;
                settings.EnableSkybox = false;
                settings.EnableGTAO = false;
                settings.EnableSSR = false;
                settings.EnableBloom = false;
                settings.EnableTAA = false;
                settings.EnableFXAA = false;
                settings.EnableToneMapping = false;

                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, true);
                device.WaitIdle();
                const auto& stats = renderer.GetLastReceiverSurfaceStats();
                ok &= Check(renderer.WasLastRenderSuccessful() && stats.Valid,
                            "RenderWorldView with dual-lobe fallback material must succeed");
                ok &= Check(stats.EligibleVisDrawCount == 0u && stats.FallbackForwardDrawCount >= 1u,
                            "Dual-lobe (Clearcoat + Sheen) material must fall back to ForwardOpaquePass");
            }

            // 4. End-to-End Two-Stage Deferred VisResolve vs CPUForward parity (PSNR >= 45 dB)
            {
                constexpr uint32_t kW = 256u;
                constexpr uint32_t kH = 256u;
                RHI::RHITexture col, dep;
                auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M26B11bParityCol");
                colDesc.Usage = RHI::RHITextureUsage::ColorAttachment | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
                if (!col.Init(colDesc) ||
                    !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M26B11bParityDep"))) {
                    return false;
                }

                auto cube = RHI::RHIMesh::CreateCube(0.9f);
                if (!cube) return false;
                auto cubeView = cube->CaptureView();

                auto makeSolidMat = [&](const char* name, const glm::vec4& base, float rough, float metal,
                                        float coat = 0.0f, float coatRough = 0.04f, float aniso = 0.0f,
                                        bool sheen = false, const glm::vec3& sheenCol = {}, float sheenRough = 0.5f) {
                    RHI::RHIMaterialDesc md{};
                    md.Name = name;
                    md.ShadingModel = RHI::RHIShadingModel::SolidColor;
                    md.BaseColor = base;
                    md.Roughness = rough;
                    md.Metallic = metal;
                    md.ClearcoatStrength = coat;
                    md.ClearcoatRoughness = coatRough;
                    md.AnisotropyStrength = aniso;
                    md.SheenEnabled = sheen;
                    md.SheenColor = sheenCol;
                    md.SheenRoughness = sheenRough;
                    return std::make_shared<RHI::RHIMaterial>(md);
                };

                RenderWorld world{};
                {
                    RenderDirectionalLight sun{};
                    sun.Direction = glm::normalize(glm::vec3(0.35f, 0.7f, 0.6f));
                    sun.Color = { 1.0f, 0.96f, 0.9f };
                    sun.Intensity = 2.5f;
                    sun.AmbientIntensity = 0.25f;
                    sun.CastsShadows = false;
                    world.DirectionalLight = sun;

                    RenderPointLight pt{};
                    pt.Position = { -0.8f, 0.9f, -0.5f };
                    pt.Color = { 0.4f, 0.8f, 1.0f };
                    pt.Intensity = 4.0f;
                    pt.Radius = 8.0f;
                    world.PointLights.push_back(pt);

                    struct ObjSpec {
                        uint32_t Id;
                        glm::vec3 Pos;
                        std::shared_ptr<RHI::RHIMaterial> Mat;
                    };
                    const ObjSpec specs[] = {
                        { 201u, { -1.6f,  0.8f, -2.5f }, makeSolidMat("StdPBR",  { 0.8f, 0.25f, 0.2f, 1.0f }, 0.35f, 0.75f) },
                        { 202u, {  0.0f,  0.8f, -2.5f }, makeSolidMat("Coat",    { 0.2f, 0.75f, 0.3f, 1.0f }, 0.35f, 0.10f, 0.8f, 0.12f) },
                        { 203u, {  1.6f,  0.8f, -2.5f }, makeSolidMat("Aniso",   { 0.7f, 0.70f, 0.75f, 1.0f }, 0.25f, 0.90f, 0.0f, 0.04f, 0.75f) },
                        { 204u, { -0.9f, -0.9f, -2.5f }, makeSolidMat("Sheen",   { 0.25f, 0.2f, 0.7f, 1.0f }, 0.80f, 0.00f, 0.0f, 0.04f, 0.0f, true, { 0.95f, 0.45f, 0.3f }, 0.35f) },
                        { 205u, {  0.9f, -0.9f, -2.5f }, makeSolidMat("DualLobe",{ 0.75f, 0.6f, 0.2f, 1.0f }, 0.40f, 0.20f, 0.7f, 0.15f, 0.0f, true, { 0.90f, 0.25f, 0.25f }, 0.40f) }
                    };
                    for (const auto& s : specs) {
                        RenderMeshInstance inst{};
                        inst.EntityID = s.Id;
                        inst.StableUUID = static_cast<UUID>(s.Id);
                        inst.NativeMesh = cube;
                        inst.NativeView = cubeView;
                        inst.WorldTransform = glm::translate(glm::mat4(1.0f), s.Pos);
                        inst.PrevWorldTransform = inst.WorldTransform;
                        inst.Material.RHIMaterialAsset = s.Mat;
                        inst.Material.AlbedoColor = s.Mat->GetDesc().BaseColor;
                        inst.Material.Roughness = s.Mat->GetDesc().Roughness;
                        inst.Material.Metallic = s.Mat->GetDesc().Metallic;
                        inst.Material.PatternMode = 3;
                        inst.Material.SheenEnabled = s.Mat->GetDesc().SheenEnabled;
                        inst.Material.SheenColor = s.Mat->GetDesc().SheenColor;
                        inst.Material.SheenRoughness = s.Mat->GetDesc().SheenRoughness;
                        world.Meshes.push_back(std::move(inst));
                    }
                }

                PerspectiveCamera cam;
                cam.SetPosition({ 0.0f, 0.0f, 2.8f });
                cam.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);

                SceneRenderSettings settings{};
                settings.EnableClusteredLighting = true;
                settings.EnableBindlessMaterials = true;
                settings.EnableShadows = false;
                settings.EnableSkybox = false;
                settings.EnableGTAO = false;
                settings.EnableSSR = false;
                settings.EnableBloom = false;
                settings.EnableTAA = false;
                settings.EnableFXAA = false;
                settings.EnableToneMapping = false;

                auto renderAndReadColor = [&](GeometryVisibilityMode mode, std::vector<uint32_t>& outPixels) -> bool {
                    settings.GeometryRouteMode = mode;
                    for (int f = 0; f < 2; ++f) {
                        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, f == 0);
                    }
                    if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) {
                        return false;
                    }
                    const auto lease = device.GetResources().AcquireNative(col.GetNative());
                    const auto state = lease
                        ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
                        : std::nullopt;
                    const RHI::RHIResourceLayout curLayout = state.has_value()
                        ? FromNRILayout(state->layout)
                        : RHI::RHIResourceLayout::ShaderResource;
                    return ReadbackTexturePixels(device, col, curLayout, outPixels);
                };

                std::vector<uint32_t> fwdPixels, idxPixels;
                ok &= Check(renderAndReadColor(GeometryVisibilityMode::CPUForward, fwdPixels),
                            "CPUForward parity reference render must succeed");
                ok &= Check(renderAndReadColor(GeometryVisibilityMode::VisibilityIndexed, idxPixels),
                            "Two-Stage VisibilityIndexed render must succeed");

                uint32_t nonBlackIdx = 0u;
                for (uint32_t px : idxPixels) {
                    if ((px & 0x00FFFFFFu) != 0u) ++nonBlackIdx;
                }
                const auto& idxStats = renderer.GetLastReceiverSurfaceStats();
                const double psnrIndexed = ComputeImagePSNR(fwdPixels, idxPixels);
                std::cout << "[INFO] Two-Stage VisibilityIndexed: nonBlack=" << nonBlackIdx
                          << " eligible=" << idxStats.EligibleVisDrawCount
                          << " fwdFallback=" << idxStats.FallbackForwardDrawCount
                          << " PSNR=" << psnrIndexed << " dB\n";

                ok &= Check(nonBlackIdx > 2000u,
                            "Two-Stage VisibilityIndexed scene must produce > 2000 shaded pixels");
                ok &= Check(idxStats.EligibleVisDrawCount >= 4u && idxStats.FallbackForwardDrawCount >= 1u,
                            "Two-Stage scene must route 4 built-in materials to VisBuffer and 1 Dual-Lobe to Forward");
                ok &= Check(psnrIndexed >= 45.0,
                            "Two-Stage VisibilityIndexed must achieve PSNR >= 45.0 dB vs CPUForward");

                if (device.GetCapabilities().IsMeshShaderSupported &&
                    device.GetCapabilities().SupportsMeshShaderInterface) {
                    std::vector<uint32_t> meshPixels;
                    ok &= Check(renderAndReadColor(GeometryVisibilityMode::VisibilityMeshShader, meshPixels),
                                "Two-Stage VisibilityMeshShader render must succeed");
                    const double psnrMesh = ComputeImagePSNR(fwdPixels, meshPixels);
                    std::cout << "[INFO] Two-Stage VisibilityMeshShader: PSNR=" << psnrMesh << " dB\n";
                    ok &= Check(psnrMesh >= 45.0,
                                "Two-Stage VisibilityMeshShader must achieve PSNR >= 45.0 dB vs CPUForward");
                }
            }

            // 5. Run Multi-Graph VisResolve live parity inside the same renderer session to avoid duplicating shader/PSO startup
            ok &= RunMultiGraphLiveGPUChecks(device, renderer);
            // 6. Run Cutout Programmable VisBuffer raster live parity inside the same session
            ok &= RunCutoutVisRasterLiveGPUChecks(device, renderer);
        }

        return ok;
    }

    bool RunMultiGraphLiveGPUChecks(Kite::RHI::RHIDevice& device, Kite::RHISceneRenderer& renderer) {
        using namespace Kite;
        struct AssetDirScope {
            std::filesystem::path Prev;
            AssetDirScope() : Prev(FileSystem::GetAssetDirectory()) {
                FileSystem::SetAssetDirectory(std::filesystem::path(KITE_SOURCE_DIR));
            }
            ~AssetDirScope() {
                FileSystem::SetAssetDirectory(Prev);
            }
        } assetDirScope;
        bool ok = true;
        using Type = MaterialValueType;

        auto makeVal = [](Type t, std::initializer_list<float> vals) {
            MaterialValue v{};
            v.Type = t;
            v.Components.assign(vals.begin(), vals.end());
            return v;
        };
        auto addMaster = [&](MaterialGraphDocument& doc, uint64_t id) {
            MaterialGraphNode out{};
            out.ID = id;
            out.Type = "PBRMasterOutput";
            const auto* def = MaterialNodeRegistry::Builtins().Find(out.Type);
            for (const auto& pin : def->Signatures.front().Inputs) {
                out.Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
            }
            doc.Nodes.push_back(std::move(out));
        };

        // Graph A: Parameterized textured Opaque MaterialGraph (TintColor, RoughnessVal, MetallicVal, UVScale)
        auto buildGraphA = [&]() {
            MaterialGraphDocument doc{};
            doc.Identity = 260501ull;
            doc.Name = "M26GraphA";
            doc.SurfaceType = "Opaque";
            doc.CullMode = "Back";
            doc.Parameters.push_back({ "TintColor", makeVal(Type::Float3, { 0.8f, 0.3f, 0.2f }) });
            doc.Parameters.push_back({ "RoughnessVal", makeVal(Type::Float, { 0.35f }) });
            doc.Parameters.push_back({ "MetallicVal", makeVal(Type::Float, { 0.75f }) });
            doc.Parameters.push_back({ "UVScale", makeVal(Type::Float2, { 2.0f, 2.0f }) });

            addMaster(doc, 1u);

            {
                MaterialGraphNode uv{};
                uv.ID = 2u;
                uv.Type = "InputUV";
                uv.Outputs.push_back({ "uv", Type::Float2, {} });
                doc.Nodes.push_back(std::move(uv));
            }
            {
                MaterialGraphNode uvScale{};
                uvScale.ID = 3u;
                uvScale.Type = "ParameterRef";
                uvScale.Attributes.push_back({ "parameter", std::string("UVScale") });
                uvScale.Outputs.push_back({ "value", Type::Float2, {} });
                doc.Nodes.push_back(std::move(uvScale));
            }
            {
                MaterialGraphNode tiling{};
                tiling.ID = 4u;
                tiling.Type = "TilingAndOffset";
                tiling.Inputs.push_back({ "uv", Type::Float2, {} });
                tiling.Inputs.push_back({ "tiling", Type::Float2, makeVal(Type::Float2, { 1.0f, 1.0f }) });
                tiling.Inputs.push_back({ "offset", Type::Float2, makeVal(Type::Float2, { 0.0f, 0.0f }) });
                tiling.Outputs.push_back({ "uv", Type::Float2, {} });
                doc.Nodes.push_back(std::move(tiling));
            }
            {
                MaterialGraphNode tex{};
                tex.ID = 5u;
                tex.Type = "SampleTexture2D";
                tex.Properties.push_back({ "texturePath", std::string("Engine/Resources/Icons/icon_mesh_cube.png") });
                tex.Properties.push_back({ "colorSpace", std::string("sRGB") });
                tex.Properties.push_back({ "sampler", std::string("LinearRepeat") });
                tex.Properties.push_back({ "fallback", std::string("White") });
                tex.Inputs.push_back({ "uv", Type::Float2, {} });
                tex.Outputs.push_back({ "rgba", Type::Float4, {} });
                tex.Outputs.push_back({ "rgb", Type::Float3, {} });
                tex.Outputs.push_back({ "a", Type::Float, {} });
                doc.Nodes.push_back(std::move(tex));
            }
            {
                MaterialGraphNode tint{};
                tint.ID = 6u;
                tint.Type = "ParameterRef";
                tint.Attributes.push_back({ "parameter", std::string("TintColor") });
                tint.Outputs.push_back({ "value", Type::Float3, {} });
                doc.Nodes.push_back(std::move(tint));
            }
            {
                MaterialGraphNode mul{};
                mul.ID = 7u;
                mul.Type = "Multiply";
                mul.Inputs.push_back({ "a", Type::Float3, {} });
                mul.Inputs.push_back({ "b", Type::Float3, {} });
                mul.Outputs.push_back({ "result", Type::Float3, {} });
                doc.Nodes.push_back(std::move(mul));
            }
            {
                MaterialGraphNode rough{};
                rough.ID = 8u;
                rough.Type = "ParameterRef";
                rough.Attributes.push_back({ "parameter", std::string("RoughnessVal") });
                rough.Outputs.push_back({ "value", Type::Float, {} });
                doc.Nodes.push_back(std::move(rough));
            }
            {
                MaterialGraphNode metal{};
                metal.ID = 9u;
                metal.Type = "ParameterRef";
                metal.Attributes.push_back({ "parameter", std::string("MetallicVal") });
                metal.Outputs.push_back({ "value", Type::Float, {} });
                doc.Nodes.push_back(std::move(metal));
            }

            doc.Connections.push_back({ { 2u, "uv" }, { 4u, "uv" } });
            doc.Connections.push_back({ { 3u, "value" }, { 4u, "tiling" } });
            doc.Connections.push_back({ { 4u, "uv" }, { 5u, "uv" } });
            doc.Connections.push_back({ { 5u, "rgb" }, { 7u, "a" } });
            doc.Connections.push_back({ { 6u, "value" }, { 7u, "b" } });
            doc.Connections.push_back({ { 7u, "result" }, { 1u, "BaseColor" } });
            doc.Connections.push_back({ { 8u, "value" }, { 1u, "Roughness" } });
            doc.Connections.push_back({ { 9u, "value" }, { 1u, "Metallic" } });
            return doc;
        };

        // Graph B: Second distinct MaterialGraph layout (Fresnel + Clearcoat)
        auto buildGraphB = [&]() {
            MaterialGraphDocument doc{};
            doc.Identity = 260502ull;
            doc.Name = "M26GraphB";
            doc.SurfaceType = "Opaque";
            doc.CullMode = "Back";
            doc.Parameters.push_back({ "CoreColor", makeVal(Type::Float3, { 0.25f, 0.45f, 0.85f }) });
            doc.Parameters.push_back({ "RimColor", makeVal(Type::Float3, { 0.95f, 0.85f, 0.35f }) });
            doc.Parameters.push_back({ "CoatStrength", makeVal(Type::Float, { 0.75f }) });

            MaterialGraphNode out{};
            out.ID = 1u;
            out.Type = "PBRMasterOutput";
            const auto* def = MaterialNodeRegistry::Builtins().Find(out.Type);
            for (const auto& pin : def->Signatures[1].Inputs) {
                if (pin.Name == "BaseColor" || pin.Name == "Metallic" || pin.Name == "Roughness" ||
                    pin.Name == "Normal" || pin.Name == "Emission" || pin.Name == "AO" ||
                    pin.Name == "Clearcoat" || pin.Name == "ClearcoatRoughness" ||
                    pin.Name == "Anisotropy" || pin.Name == "AnisotropyRotation") {
                    out.Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
                }
            }
            if (out.Inputs.size() < 7u) {
                out.Inputs.clear();
                for (const auto& sig : def->Signatures) {
                    const bool hasCoat = std::any_of(sig.Inputs.begin(), sig.Inputs.end(), [](const auto& p) { return p.Name == "Clearcoat"; });
                    const bool hasSheen = std::any_of(sig.Inputs.begin(), sig.Inputs.end(), [](const auto& p) { return p.Name == "SheenColor"; });
                    if (hasCoat && !hasSheen) {
                        for (const auto& pin : sig.Inputs) {
                            out.Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
                        }
                        break;
                    }
                }
            }
            doc.Nodes.push_back(std::move(out));

            {
                MaterialGraphNode fr{};
                fr.ID = 2u;
                fr.Type = "Fresnel";
                fr.Inputs.push_back({ "normal", Type::Float3, makeVal(Type::Float3, { 0.0f, 0.0f, 1.0f }) });
                fr.Inputs.push_back({ "power", Type::Float, makeVal(Type::Float, { 3.0f }) });
                fr.Outputs.push_back({ "result", Type::Float, {} });
                doc.Nodes.push_back(std::move(fr));
            }
            {
                MaterialGraphNode c0{};
                c0.ID = 3u;
                c0.Type = "ParameterRef";
                c0.Attributes.push_back({ "parameter", std::string("CoreColor") });
                c0.Outputs.push_back({ "value", Type::Float3, {} });
                doc.Nodes.push_back(std::move(c0));
            }
            {
                MaterialGraphNode c1{};
                c1.ID = 4u;
                c1.Type = "ParameterRef";
                c1.Attributes.push_back({ "parameter", std::string("RimColor") });
                c1.Outputs.push_back({ "value", Type::Float3, {} });
                doc.Nodes.push_back(std::move(c1));
            }
            {
                MaterialGraphNode lr{};
                lr.ID = 5u;
                lr.Type = "Lerp";
                lr.Inputs.push_back({ "a", Type::Float3, {} });
                lr.Inputs.push_back({ "b", Type::Float3, {} });
                lr.Inputs.push_back({ "alpha", Type::Float, {} });
                lr.Outputs.push_back({ "result", Type::Float3, {} });
                doc.Nodes.push_back(std::move(lr));
            }
            {
                MaterialGraphNode coat{};
                coat.ID = 6u;
                coat.Type = "ParameterRef";
                coat.Attributes.push_back({ "parameter", std::string("CoatStrength") });
                coat.Outputs.push_back({ "value", Type::Float, {} });
                doc.Nodes.push_back(std::move(coat));
            }

            doc.Connections.push_back({ { 3u, "value" }, { 5u, "a" } });
            doc.Connections.push_back({ { 4u, "value" }, { 5u, "b" } });
            doc.Connections.push_back({ { 2u, "result" }, { 5u, "alpha" } });
            doc.Connections.push_back({ { 5u, "result" }, { 1u, "BaseColor" } });
            doc.Connections.push_back({ { 6u, "value" }, { 1u, "Clearcoat" } });
            return doc;
        };

        const MaterialGraphDocument graphA = buildGraphA();
        const MaterialGraphDocument graphB = buildGraphB();

        // 1. CPU LowerBindlessCompute & Eligibility Checks
        {
            MaterialGraphBindlessEligibility elig{};
            MaterialHLSLSource computeSrc{};
            MaterialGraphDiagnostic diag{};
            ok &= Check(MaterialGraphHLSL::EvaluateBindlessComputeEligibility(graphA, elig, &diag),
                        "GraphA must be eligible for bindless compute VisResolve");
            ok &= Check(MaterialGraphHLSL::LowerBindlessCompute(graphA, computeSrc, &elig, &diag),
                        "LowerBindlessCompute on GraphA must succeed");
            ok &= Check(computeSrc.UsesBindlessCompute && computeSrc.UsesBindlessSpace9,
                        "LowerBindlessCompute must flag UsesBindlessCompute & UsesBindlessSpace9");
            ok &= Check(computeSrc.ComputeLayoutHash != 0ull && computeSrc.ComputeLayoutHashHex.size() == 16u,
                        "LowerBindlessCompute must produce valid 64-bit layout hash");
            ok &= Check(computeSrc.SurfaceFunction.find("g_MaterialGraphParamHeap") != std::string::npos,
                        "LowerBindlessCompute must load params from g_MaterialGraphParamHeap");
            ok &= Check(computeSrc.SurfaceFunction.find("SampleGrad(") != std::string::npos,
                        "LowerBindlessCompute must emit analytic SampleGrad() for SampleTexture2D");
            ok &= Check(computeSrc.Declarations.find("MaterialParameters") == std::string::npos &&
                        computeSrc.Declarations.find("MaterialBindlessIndices") == std::string::npos,
                        "LowerBindlessCompute must NOT emit per-draw cbuffer MaterialParameters or MaterialBindlessIndices");
            ok &= Check(!computeSrc.ComputeParamLayout.empty() &&
                        computeSrc.ComputeParamLayout.front().ByteOffset == 64u &&
                        computeSrc.ComputeParamPayloadBytes >= 80u,
                        "LowerBindlessCompute must pack scalar/vec parameters starting at byte offset 64");

            // Ineligible cases: Transparent, Subsurface, Dual-Lobe
            MaterialGraphDocument transparentDoc = graphA;
            transparentDoc.SurfaceType = "Transparent";
            ok &= Check(!MaterialGraphHLSL::EvaluateBindlessComputeEligibility(transparentDoc, elig),
                        "Transparent MaterialGraph must be ineligible for M26-B1.2 VisResolve");

            const auto* masterDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
            MaterialGraphDocument sssDoc = MaterialGraph::Create("M26IneligSSS");
            if (masterDef && masterDef->Signatures.size() > 1u) {
                sssDoc.Nodes.front().Inputs.clear();
                for (const auto& pin : masterDef->Signatures[1].Inputs) {
                    sssDoc.Nodes.front().Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
                }
            }
            for (auto& pin : sssDoc.Nodes.front().Inputs) {
                if (pin.Name == "SubsurfaceRadius") pin.Default = makeVal(Type::Float, { 0.5f });
                if (pin.Name == "SubsurfaceColor") pin.Default = makeVal(Type::Float3, { 1.0f, 0.2f, 0.2f });
            }
            ok &= Check(!MaterialGraphHLSL::EvaluateBindlessComputeEligibility(sssDoc, elig),
                        "Subsurface MaterialGraph must route to ForwardOpaquePass");

            MaterialGraphDocument dualDoc = MaterialGraph::Create("M26IneligDual");
            if (masterDef && masterDef->Signatures.size() > 3u) {
                dualDoc.Nodes.front().Inputs.clear();
                for (const auto& pin : masterDef->Signatures[3].Inputs) {
                    dualDoc.Nodes.front().Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
                }
            }
            for (auto& pin : dualDoc.Nodes.front().Inputs) {
                if (pin.Name == "Clearcoat") pin.Default = makeVal(Type::Float, { 0.8f });
                if (pin.Name == "SheenColor") pin.Default = makeVal(Type::Float3, { 0.9f, 0.3f, 0.2f });
                if (pin.Name == "SheenRoughness") pin.Default = makeVal(Type::Float, { 0.4f });
            }
            ok &= Check(!MaterialGraphHLSL::EvaluateBindlessComputeEligibility(dualDoc, elig),
                        "Dual-lobe (Clearcoat + Sheen) MaterialGraph must route to ForwardOpaquePass");
        }

        // 2. Live GPU Multi-Graph Parity (CPUForward vs VisibilityIndexed & VisibilityMeshShader)
        {
            struct CacheCleanup {
                CustomProgramCache& Cache;
                ~CacheCleanup() {
                    Cache.ClearPublishedMaterialGraph("m26_graph_a.kitemat");
                    Cache.ClearPublishedMaterialGraph("m26_graph_b.kitemat");
                }
            } cacheCleanup{ renderer.GetCustomProgramCache() };

            renderer.GetCustomProgramCache().SetPublishedMaterialGraph("m26_graph_a.kitemat", graphA);
            renderer.GetCustomProgramCache().SetPublishedMaterialGraph("m26_graph_b.kitemat", graphB);

            constexpr uint32_t kW = 256u;
            constexpr uint32_t kH = 256u;
            RHI::RHITexture col, dep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M26B12ParityCol");
            colDesc.Usage = RHI::RHITextureUsage::ColorAttachment | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            if (!col.Init(colDesc) ||
                !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M26B12ParityDep"))) {
                return false;
            }

            auto cube = RHI::RHIMesh::CreateCube(0.9f);
            if (!cube) return false;
            auto cubeView = cube->CaptureView();

            RenderWorld world{};
            {
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(0.35f, 0.7f, 0.6f));
                sun.Color = { 1.0f, 0.96f, 0.9f };
                sun.Intensity = 2.5f;
                sun.AmbientIntensity = 0.25f;
                sun.CastsShadows = false;
                world.DirectionalLight = sun;

                RenderPointLight pt{};
                pt.Position = { -0.8f, 0.9f, -0.5f };
                pt.Color = { 0.4f, 0.8f, 1.0f };
                pt.Intensity = 4.0f;
                pt.Radius = 8.0f;
                world.PointLights.push_back(pt);

                // Cube 1: Graph A Instance 1
                {
                    RenderMeshInstance inst{};
                    inst.EntityID = 301u;
                    inst.StableUUID = 301ull;
                    inst.NativeMesh = cube;
                    inst.NativeView = cubeView;
                    inst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(-1.2f, 0.85f, -2.5f));
                    inst.PrevWorldTransform = inst.WorldTransform;
                    inst.Material.UseMaterialGraph = true;
                    inst.Material.MaterialPath = "m26_graph_a.kitemat";
                    inst.Material.GraphOverrides.push_back({ "TintColor", RenderGraphOverrideType::Float3, { 0.85f, 0.25f, 0.15f, 0.0f } });
                    inst.Material.GraphOverrides.push_back({ "RoughnessVal", RenderGraphOverrideType::Float, { 0.25f, 0.0f, 0.0f, 0.0f } });
                    inst.Material.GraphOverrides.push_back({ "MetallicVal", RenderGraphOverrideType::Float, { 0.85f, 0.0f, 0.0f, 0.0f } });
                    world.Meshes.push_back(std::move(inst));
                }
                // Cube 2: Graph A Instance 2 (different parameter overrides)
                {
                    RenderMeshInstance inst{};
                    inst.EntityID = 302u;
                    inst.StableUUID = 302ull;
                    inst.NativeMesh = cube;
                    inst.NativeView = cubeView;
                    inst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(1.2f, 0.85f, -2.5f));
                    inst.PrevWorldTransform = inst.WorldTransform;
                    inst.Material.UseMaterialGraph = true;
                    inst.Material.MaterialPath = "m26_graph_a.kitemat";
                    inst.Material.GraphOverrides.push_back({ "TintColor", RenderGraphOverrideType::Float3, { 0.15f, 0.75f, 0.85f, 0.0f } });
                    inst.Material.GraphOverrides.push_back({ "RoughnessVal", RenderGraphOverrideType::Float, { 0.65f, 0.0f, 0.0f, 0.0f } });
                    inst.Material.GraphOverrides.push_back({ "MetallicVal", RenderGraphOverrideType::Float, { 0.10f, 0.0f, 0.0f, 0.0f } });
                    world.Meshes.push_back(std::move(inst));
                }
                // Cube 3: Graph B (Fresnel + Clearcoat, distinct MaterialGraph layout)
                {
                    RenderMeshInstance inst{};
                    inst.EntityID = 303u;
                    inst.StableUUID = 303ull;
                    inst.NativeMesh = cube;
                    inst.NativeView = cubeView;
                    inst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(-1.2f, -0.85f, -2.5f));
                    inst.PrevWorldTransform = inst.WorldTransform;
                    inst.Material.UseMaterialGraph = true;
                    inst.Material.MaterialPath = "m26_graph_b.kitemat";
                    world.Meshes.push_back(std::move(inst));
                }
                // Cube 4: Built-in Solid PBR coexisting alongside MaterialGraphs
                {
                    RHI::RHIMaterialDesc md{};
                    md.Name = "M26B12BuiltinStd";
                    md.ShadingModel = RHI::RHIShadingModel::SolidColor;
                    md.BaseColor = { 0.35f, 0.80f, 0.30f, 1.0f };
                    md.Roughness = 0.40f;
                    md.Metallic = 0.50f;
                    RenderMeshInstance inst{};
                    inst.EntityID = 304u;
                    inst.StableUUID = 304ull;
                    inst.NativeMesh = cube;
                    inst.NativeView = cubeView;
                    inst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(1.2f, -0.85f, -2.5f));
                    inst.PrevWorldTransform = inst.WorldTransform;
                    inst.Material.RHIMaterialAsset = std::make_shared<RHI::RHIMaterial>(md);
                    inst.Material.AlbedoColor = md.BaseColor;
                    inst.Material.Roughness = md.Roughness;
                    inst.Material.Metallic = md.Metallic;
                    inst.Material.PatternMode = 3;
                    world.Meshes.push_back(std::move(inst));
                }
            }

            PerspectiveCamera cam;
            cam.SetPosition({ 0.0f, 0.0f, 2.8f });
            cam.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);

            SceneRenderSettings settings{};
            settings.EnableClusteredLighting = true;
            settings.EnableBindlessMaterials = true;
            settings.EnableShadows = false;
            settings.EnableSkybox = false;
            settings.EnableGTAO = false;
            settings.EnableSSR = false;
            settings.EnableBloom = false;
            settings.EnableTAA = false;
            settings.EnableFXAA = false;
            settings.EnableToneMapping = false;

            auto renderAndReadColor = [&](GeometryVisibilityMode mode, std::vector<uint32_t>& outPixels) -> bool {
                settings.GeometryRouteMode = mode;
                for (int f = 0; f < 2; ++f) {
                    renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, f == 0);
                }
                if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) {
                    return false;
                }
                const auto lease = device.GetResources().AcquireNative(col.GetNative());
                const auto state = lease
                    ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
                    : std::nullopt;
                const RHI::RHIResourceLayout curLayout = state.has_value()
                    ? FromNRILayout(state->layout)
                    : RHI::RHIResourceLayout::ShaderResource;
                return ReadbackTexturePixels(device, col, curLayout, outPixels);
            };

            std::vector<uint32_t> fwdPixels, idxPixels;
            ok &= Check(renderAndReadColor(GeometryVisibilityMode::CPUForward, fwdPixels),
                        "MaterialGraph CPUForward parity reference render must succeed");
            ok &= Check(renderAndReadColor(GeometryVisibilityMode::VisibilityIndexed, idxPixels),
                        "MaterialGraph VisibilityIndexed render must succeed");

            const auto& idxStats = renderer.GetLastReceiverSurfaceStats();
            const double psnrIdx = ComputeImagePSNR(fwdPixels, idxPixels);
            std::cout << "[INFO] Multi-Graph VisIndexed: eligible=" << idxStats.EligibleVisDrawCount
                      << " fwdFallback=" << idxStats.FallbackForwardDrawCount
                      << " mgBindless=" << idxStats.MaterialGraphBindlessDrawCount
                      << " mgFallback=" << idxStats.MaterialGraphFixedFallbackCount
                      << " PSNR=" << psnrIdx << " dB\n";

            ok &= Check(idxStats.EligibleVisDrawCount >= 4u && idxStats.FallbackForwardDrawCount == 0u,
                        "All 3 MaterialGraphs + 1 Built-in must route into Visibility Buffer with 0 Forward fallbacks");
            ok &= Check(idxStats.MaterialGraphBindlessDrawCount >= 3u && idxStats.MaterialGraphFixedFallbackCount == 0u,
                        "MaterialGraphBindlessDrawCount must count all 3 VisBuffer MaterialGraph draws with 0 fallbacks");
            ok &= Check(psnrIdx >= 45.0,
                        "Multi-Graph VisibilityIndexed must achieve PSNR >= 45.0 dB vs CPUForward");

            // Steady-frame ParamHeap upload check (zero churn after warm-up)
            const uint64_t uploadsBefore = RHI::RHIBindlessRegistry::Get().GetDiagnostics().ParamHeapUploads;
            settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
            device.WaitIdle();
            const uint64_t uploadsAfter = RHI::RHIBindlessRegistry::Get().GetDiagnostics().ParamHeapUploads;
            ok &= Check(uploadsAfter == uploadsBefore,
                        "Steady frames with cached MaterialGraph params must incur 0 ParamHeap uploads");

            if (device.GetCapabilities().IsMeshShaderSupported &&
                device.GetCapabilities().SupportsMeshShaderInterface) {
                std::vector<uint32_t> meshPixels;
                ok &= Check(renderAndReadColor(GeometryVisibilityMode::VisibilityMeshShader, meshPixels),
                            "MaterialGraph VisibilityMeshShader render must succeed");
                const double psnrMesh = ComputeImagePSNR(fwdPixels, meshPixels);
                std::cout << "[INFO] Multi-Graph VisMeshShader: PSNR=" << psnrMesh << " dB\n";
                ok &= Check(psnrMesh >= 45.0,
                            "Multi-Graph VisibilityMeshShader must achieve PSNR >= 45.0 dB vs CPUForward");
            }
        }

        return ok;
    }

    bool RunCutoutVisRasterLiveGPUChecks(Kite::RHI::RHIDevice& device, Kite::RHISceneRenderer& renderer) {
        using namespace Kite;
        bool ok = true;

        // 1. Policy checks for Cutout eligibility
        {
            EffectiveViewRouteDecision bindlessRoute{};
            bindlessRoute.VisibilityBufferActive = true;
            bindlessRoute.MaterialRoute = EffectiveMaterialBindingRoute::BindlessSpace9;
            ok &= Check(ClassifyMaterialVisibilityEligibility(
                            bindlessRoute, SurfaceType::Cutout, false, false, false, false, false) ==
                            MaterialVisibilityEligibility::EligibleBuiltInCutout,
                        "Built-in Cutout under BindlessSpace9 must classify as EligibleBuiltInCutout");
            ok &= Check(ClassifyMaterialVisibilityEligibility(
                            bindlessRoute, SurfaceType::Cutout, false, false, true, true, false) ==
                            MaterialVisibilityEligibility::FallbackForwardCutout,
                        "MaterialGraph Cutout must still classify as FallbackForwardCutout in M26-B2.1");

            EffectiveViewRouteDecision fixedRoute = bindlessRoute;
            fixedRoute.MaterialRoute = EffectiveMaterialBindingRoute::FixedSlotSpace1;
            ok &= Check(ClassifyMaterialVisibilityEligibility(
                            fixedRoute, SurfaceType::Cutout, false, false, false, false, false) ==
                            MaterialVisibilityEligibility::FallbackForwardCutout,
                        "Built-in Cutout under FixedSlotSpace1 must fall back to ForwardOpaquePass");
        }

        // 2. Create 64x64 procedural cutout lattice texture (solid leaves + alpha=0 holes)
        constexpr uint32_t kTexSize = 64u;
        std::vector<uint8_t> texBytes(static_cast<size_t>(kTexSize) * kTexSize * 4u, 0u);
        for (uint32_t y = 0u; y < kTexSize; ++y) {
            for (uint32_t x = 0u; x < kTexSize; ++x) {
                const uint32_t cellX = (x / 8u) & 3u;
                const uint32_t cellY = (y / 8u) & 3u;
                const bool hole = (cellX == 1u || cellX == 2u) && (cellY == 1u || cellY == 2u);
                const size_t idx = (static_cast<size_t>(y) * kTexSize + x) * 4u;
                texBytes[idx + 0u] = 75u;
                texBytes[idx + 1u] = 195u;
                texBytes[idx + 2u] = 65u;
                texBytes[idx + 3u] = hole ? 0u : 255u;
            }
        }

        auto cutoutTex = std::make_shared<RHI::RHITexture>();
        RHI::RHITextureDesc tDesc{};
        tDesc.Width = kTexSize;
        tDesc.Height = kTexSize;
        tDesc.Format = RHI::RHITextureFormat::RGBA8_UNORM;
        tDesc.Usage = RHI::RHITextureUsage::ShaderResource;
        tDesc.DebugName = "M26B21CutoutLatticeTex";
        if (!cutoutTex->Init(tDesc)) {
            return false;
        }
        {
            nri::TextureSubresourceUploadDesc sub{};
            sub.slices = texBytes.data();
            sub.sliceNum = 1u;
            sub.rowPitch = kTexSize * 4u;
            sub.slicePitch = kTexSize * kTexSize * 4u;
            nri::TextureUploadDesc upload{};
            upload.subresources = &sub;
            upload.texture = cutoutTex->GetNative();
            upload.planes = nri::PlaneBits::COLOR;
            upload.after.access = nri::AccessBits::SHADER_RESOURCE;
            upload.after.layout = nri::Layout::SHADER_RESOURCE;
            upload.after.stages = nri::StageBits::FRAGMENT_SHADER | nri::StageBits::COMPUTE_SHADER;
            if (device.UploadData(&upload, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
                return false;
            }
        }

        constexpr uint32_t kW = 256u;
        constexpr uint32_t kH = 256u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M26B21CutoutCol");
        colDesc.Usage = RHI::RHITextureUsage::ColorAttachment | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!col.Init(colDesc) ||
            !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M26B21CutoutDep"))) {
            return false;
        }

        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        if (!cube) return false;
        auto cubeView = cube->CaptureView();

        RHI::RHIMaterialDesc bgDesc{};
        bgDesc.Name = "M26B21OpaqueBackdrop";
        bgDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        bgDesc.SurfaceType = SurfaceType::Opaque;
        bgDesc.CullMode = CullMode::Back;
        bgDesc.BaseColor = { 0.85f, 0.22f, 0.25f, 1.0f };
        bgDesc.Roughness = 0.45f;
        bgDesc.Metallic = 0.25f;
        auto bgMat = std::make_shared<RHI::RHIMaterial>(bgDesc);

        RHI::RHIMaterialDesc fgDesc{};
        fgDesc.Name = "M26B21CutoutLattice";
        fgDesc.ShadingModel = RHI::RHIShadingModel::TexturedPBR;
        fgDesc.TextureMode = TextureMode::SeparateMaps;
        fgDesc.SurfaceType = SurfaceType::Cutout;
        fgDesc.CullMode = CullMode::None;
        fgDesc.AlphaCutoff = 0.5f;
        fgDesc.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        fgDesc.Roughness = 0.55f;
        fgDesc.Metallic = 0.05f;
        auto fgMat = std::make_shared<RHI::RHIMaterial>(fgDesc);
        fgMat->SetAlbedoTexture(cutoutTex, "synthetic/m26_cutout_lattice.png");

        RenderWorld world{};
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.35f, 0.7f, 0.6f));
            sun.Color = { 1.0f, 0.96f, 0.9f };
            sun.Intensity = 2.5f;
            sun.AmbientIntensity = 0.25f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;

            RenderMeshInstance bg{};
            bg.EntityID = 401u;
            bg.StableUUID = 401ull;
            bg.NativeMesh = cube;
            bg.NativeView = cubeView;
            bg.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -2.8f)), glm::vec3(2.2f, 2.2f, 0.5f));
            bg.PrevWorldTransform = bg.WorldTransform;
            bg.Material.RHIMaterialAsset = bgMat;
            bg.Material.AlbedoColor = bgDesc.BaseColor;
            bg.Material.PatternMode = 3;
            world.Meshes.push_back(std::move(bg));

            RenderMeshInstance fg{};
            fg.EntityID = 402u;
            fg.StableUUID = 402ull;
            fg.NativeMesh = cube;
            fg.NativeView = cubeView;
            fg.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -1.2f));
            fg.PrevWorldTransform = fg.WorldTransform;
            fg.Material.RHIMaterialAsset = fgMat;
            fg.Material.AlbedoColor = fgDesc.BaseColor;
            fg.Material.PatternMode = 5;
            world.Meshes.push_back(std::move(fg));
        }

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 0.0f, 2.2f });
        cam.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);

        SceneRenderSettings settings{};
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableGTAO = false;
        settings.EnableSSR = false;
        settings.EnableBloom = false;
        settings.EnableTAA = false;
        settings.EnableFXAA = false;
        settings.EnableToneMapping = false;

        auto renderAndReadColor = [&](GeometryVisibilityMode mode, std::vector<uint32_t>& outPixels) -> bool {
            settings.GeometryRouteMode = mode;
            for (int f = 0; f < 2; ++f) {
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, f == 0);
            }
            if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) {
                return false;
            }
            const auto lease = device.GetResources().AcquireNative(col.GetNative());
            const auto state = lease
                ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
                : std::nullopt;
            const RHI::RHIResourceLayout curLayout = state.has_value()
                ? FromNRILayout(state->layout)
                : RHI::RHIResourceLayout::ShaderResource;
            return ReadbackTexturePixels(device, col, curLayout, outPixels);
        };

        std::vector<uint32_t> fwdPixels, idxPixels;
        ok &= Check(renderAndReadColor(GeometryVisibilityMode::CPUForward, fwdPixels),
                    "Cutout CPUForward parity reference render must succeed");
        ok &= Check(renderAndReadColor(GeometryVisibilityMode::VisibilityIndexed, idxPixels),
                    "Cutout VisibilityIndexed render must succeed");

        const auto& idxStats = renderer.GetLastReceiverSurfaceStats();
        const double psnrIdx = ComputeImagePSNR(fwdPixels, idxPixels);
        std::cout << "[INFO] Cutout VisIndexed: eligible=" << idxStats.EligibleVisDrawCount
                  << " fwdFallback=" << idxStats.FallbackForwardDrawCount
                  << " PSNR=" << psnrIdx << " dB\n";

        ok &= Check(idxStats.EligibleVisDrawCount >= 2u && idxStats.FallbackForwardDrawCount == 0u,
                    "Opaque backdrop + Cutout lattice must both route into VisBuffer with 0 Forward fallbacks");
        ok &= Check(psnrIdx >= 45.0,
                    "Cutout VisibilityIndexed must achieve PSNR >= 45.0 dB vs CPUForward");

        if (device.GetCapabilities().IsMeshShaderSupported &&
            device.GetCapabilities().SupportsMeshShaderInterface) {
            std::vector<uint32_t> meshPixels;
            ok &= Check(renderAndReadColor(GeometryVisibilityMode::VisibilityMeshShader, meshPixels),
                        "Cutout VisibilityMeshShader render must succeed");
            const auto& meshStats = renderer.GetLastReceiverSurfaceStats();
            const double psnrMesh = ComputeImagePSNR(fwdPixels, meshPixels);
            std::cout << "[INFO] Cutout VisMeshShader: eligible=" << meshStats.EligibleVisDrawCount
                      << " fwdFallback=" << meshStats.FallbackForwardDrawCount
                      << " PSNR=" << psnrMesh << " dB\n";
            ok &= Check(meshStats.EligibleVisDrawCount >= 2u && meshStats.FallbackForwardDrawCount == 0u,
                        "Cutout VisibilityMeshShader must route opaque + cutout into VisBuffer with 0 Forward fallbacks");
            ok &= Check(psnrMesh >= 45.0,
                        "Cutout VisibilityMeshShader must achieve PSNR >= 45.0 dB vs CPUForward");
        }

        return ok;
    }

    bool TestMaterialGraphPrewarmContracts() {
        using namespace Kite;
        bool ok = true;
        auto& shaderCompiler = RHI::RHIShaderCompiler::Get();
        const bool compilerInitHere = !shaderCompiler.IsInitialized() && shaderCompiler.Init();
        if (shaderCompiler.IsInitialized() || compilerInitHere) {
            RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
            MaterialGraphDocument doc = MaterialGraph::Create("M26PrewarmDoc");
            for (const auto fmt : { RHI::RHIShaderFormat::DXIL, RHI::RHIShaderFormat::SPIRV }) {
                const RHI::RHIType backend = (fmt == RHI::RHIShaderFormat::SPIRV)
                    ? RHI::RHIType::Vulkan : RHI::RHIType::Direct3D12;
                std::vector<RHI::RHIShaderCompileDesc> descs;
                MaterialGraphDiagnostic diag{};
                ok &= Check(MaterialGraphProgram::EnumerateCompileDescs(
                                doc, fmt, descs, &diag,
                                MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(), backend),
                            "EnumerateCompileDescs for MaterialGraph prewarm must succeed");
                bool sawVisEvalCompute = false;
                std::vector<RHI::RHIShaderReflection> refls(descs.size());
                for (size_t i = 0u; i < descs.size(); ++i) {
                    const auto res = shaderCompiler.Compile(descs[i]);
                    ok &= Check(res.Success && res.Bytecode.IsValid(),
                                "MaterialGraph prewarm blob compile must succeed");
                    refls[i] = res.Reflection;
                    if (descs[i].Stage == RHI::RHIShaderStage::Compute &&
                        descs[i].SourcePath.find("VisMaterialGraphEvaluate_") != std::string::npos) {
                        sawVisEvalCompute = true;
                    }
                }
                ok &= Check(sawVisEvalCompute,
                            "EnumerateCompileDescs must include VisMaterialGraphEvaluate_<Hash> compute shader");
                ok &= Check(MaterialGraphProgram::ValidatePrewarmedReflections(
                                doc, fmt, refls, &diag,
                                MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(), backend),
                            "ValidatePrewarmedReflections must pass with VisMaterialGraphEvaluate compute reflection");

                RHI::LoadedShaderSource vrLoaded, vmLoaded;
                std::string loadErr;
                ok &= Check(RHI::RHIShaderLibrary::Get().LoadShader("VisBufferRaster.hlsl", vrLoaded, &loadErr) &&
                            RHI::RHIShaderLibrary::Get().LoadShader("VisBufferMeshShader.hlsl", vmLoaded, &loadErr),
                            "Cutout VisBuffer shader files must load for prewarm check");
                const std::vector<RHI::RHIShaderMacro> cutoutMacros = {
                    { "KITE_BINDLESS_CUBE_CAPACITY", "32" },
                    { "KITE_VIS_CUTOUT", "1" }
                };
                for (const char* entry : { "VSMain", "VSIndirectMain", "PSMain" }) {
                    RHI::RHIShaderCompileDesc cd{};
                    cd.Source = vrLoaded.Source;
                    cd.SourcePath = vrLoaded.VirtualPath;
                    cd.IncludeDirs = vrLoaded.IncludeDirs;
                    cd.EntryPoint = entry;
                    cd.Stage = (std::string_view(entry) == "PSMain") ? RHI::RHIShaderStage::Fragment : RHI::RHIShaderStage::Vertex;
                    cd.Format = fmt;
                    cd.ShaderModel = "6_0";
                    cd.HLSLVersion = "2021";
                    cd.Macros = cutoutMacros;
                    const auto res = shaderCompiler.Compile(cd);
                    ok &= Check(res.Success && res.Bytecode.IsValid(),
                                "KITE_VIS_CUTOUT VisBufferRaster permutation must compile on DXIL and SPIR-V");
                }
                for (const auto& [entry, stage] : std::array<std::pair<const char*, RHI::RHIShaderStage>, 3>{{
                        { "TSMain", RHI::RHIShaderStage::Task },
                        { "MSMain", RHI::RHIShaderStage::Mesh },
                        { "PSMain", RHI::RHIShaderStage::Fragment } }}) {
                    RHI::RHIShaderCompileDesc cd{};
                    cd.Source = vmLoaded.Source;
                    cd.SourcePath = vmLoaded.VirtualPath;
                    cd.IncludeDirs = vmLoaded.IncludeDirs;
                    cd.EntryPoint = entry;
                    cd.Stage = stage;
                    cd.Format = fmt;
                    cd.ShaderModel = "6_5";
                    cd.HLSLVersion = "2021";
                    cd.Macros = cutoutMacros;
                    const auto res = shaderCompiler.Compile(cd);
                    ok &= Check(res.Success && res.Bytecode.IsValid(),
                                "KITE_VIS_CUTOUT VisBufferMeshShader permutation must compile on DXIL and SPIR-V");
                }
            }
            if (compilerInitHere) {
                shaderCompiler.Shutdown();
            }
        }
        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= Check(TestTransientGBufferAliasing(), "TestTransientGBufferAliasing");
    ok &= Check(TestVisMaterialEvaluateAndDualLobeFallback(), "TestVisMaterialEvaluateAndDualLobeFallback");
    ok &= Check(TestMaterialGraphPrewarmContracts(), "TestMaterialGraphPrewarmContracts");

    if (!ok) {
        std::cerr << "[FAIL] KiteM26ResolveAndMaterialsTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM26ResolveAndMaterialsTests checks passed.\n";
    return 0;
}
