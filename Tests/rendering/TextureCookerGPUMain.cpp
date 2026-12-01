#include "RenderTestCommon.hpp"
#include <Kite/CookManifest.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphResources.hpp>
#include <Kite/Package.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/RenderCommand.hpp>
#include <Kite/RHIEnvironment.hpp>
#include <Kite/Window.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glad/glad.h>
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <vector>

using namespace Kite;
using namespace Kite::RHI;

namespace {

    struct CookedFixture {
        std::filesystem::path Root;
        std::filesystem::path Assets;
        std::filesystem::path PakPath;

        ~CookedFixture() {
            FileSystem::UnmountPackage();
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    std::vector<uint8_t> MakeRGBA_TGA(uint16_t w, uint16_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        std::vector<uint8_t> out(18 + size_t(w) * h * 4, 0);
        out[2] = 2;
        out[12] = static_cast<uint8_t>(w & 0xFF);
        out[13] = static_cast<uint8_t>(w >> 8);
        out[14] = static_cast<uint8_t>(h & 0xFF);
        out[15] = static_cast<uint8_t>(h >> 8);
        out[16] = 32;
        out[17] = 0x28;
        for (size_t i = 0; i < size_t(w) * h; ++i) {
            out[18 + i * 4 + 0] = b;
            out[18 + i * 4 + 1] = g;
            out[18 + i * 4 + 2] = r;
            out[18 + i * 4 + 3] = a;
        }
        return out;
    }

    std::vector<uint8_t> MakeRadianceHDR(uint32_t w, uint32_t h, float r, float g, float b) {
        std::ostringstream hdr;
        hdr << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y " << h << " +X " << w << "\n";
        const std::string header = hdr.str();
        std::vector<uint8_t> out(header.begin(), header.end());
        const float maxC = (std::max)({ r, g, b });
        uint8_t rgbe[4]{ 0, 0, 0, 0 };
        if (maxC >= 1e-32f) {
            int exp = 0;
            const float v = std::frexp(maxC, &exp) * 256.0f / maxC;
            rgbe[0] = static_cast<uint8_t>(std::clamp(static_cast<int>(r * v), 0, 255));
            rgbe[1] = static_cast<uint8_t>(std::clamp(static_cast<int>(g * v), 0, 255));
            rgbe[2] = static_cast<uint8_t>(std::clamp(static_cast<int>(b * v), 0, 255));
            rgbe[3] = static_cast<uint8_t>(std::clamp(exp + 128, 0, 255));
        }
        for (uint32_t i = 0; i < w * h; ++i) out.insert(out.end(), rgbe, rgbe + 4);
        return out;
    }

    bool Near(float a, float b, float eps = 0.03f) { return std::abs(a - b) <= eps; }
    bool Near(const glm::vec4& a, const glm::vec4& b, float eps = 0.03f) {
        return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps) && Near(a.w, b.w, eps);
    }

    bool PrepareCookedFixture(CookedFixture& out) {
        using namespace Kite::RenderTests;
        out.Root = std::filesystem::absolute(std::filesystem::path("TempTest") / "TexCookerGPU");
        std::error_code ec;
        std::filesystem::remove_all(out.Root, ec);
        out.Assets = out.Root / "assets";
        std::filesystem::create_directories(out.Assets / "scenes");
        std::filesystem::create_directories(out.Assets / "materials");
        std::filesystem::create_directories(out.Assets / "textures");
        std::filesystem::create_directories(out.Assets / "env");

        const auto projPath = out.Root / "GPUTex.kiteproj";
        FileSystem::WriteTextFile(projPath,
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  Name: GPUTex\n"
            "  StartScene: scenes/Start.kitescene\n"
            "  AssetDirectory: assets\n");

        const uint8_t nxU8 = static_cast<uint8_t>(std::lround((0.6f * 0.5f + 0.5f) * 255.0f));
        const uint8_t nyU8 = static_cast<uint8_t>(std::lround((-0.2f * 0.5f + 0.5f) * 255.0f));
        const auto alb = MakeRGBA_TGA(16, 16, 180, 90, 45, 255);
        const auto norm = MakeRGBA_TGA(16, 16, nxU8, nyU8, 226, 255);
        const auto lin = MakeRGBA_TGA(16, 16, 64, 192, 128, 220);
        const auto hdr = MakeRadianceHDR(16, 8, 2.5f, 0.5f, 4.0f);
        RENDER_CHECK(FileSystem::WriteBinaryFileAtomically(out.Assets / "textures" / "albedo.tga", alb.data(), alb.size()), "Write albedo.tga");
        RENDER_CHECK(FileSystem::WriteBinaryFileAtomically(out.Assets / "textures" / "normal.tga", norm.data(), norm.size()), "Write normal.tga");
        RENDER_CHECK(FileSystem::WriteBinaryFileAtomically(out.Assets / "textures" / "linear.tga", lin.data(), lin.size()), "Write linear.tga");
        RENDER_CHECK(FileSystem::WriteBinaryFileAtomically(out.Assets / "env" / "sky.hdr", hdr.data(), hdr.size()), "Write sky.hdr");

        FileSystem::WriteTextFile(out.Assets / "textures" / "dual_srgb.kiteasset",
            "# KiteFileIdentity: 1 7001\nTexture {\n  name: \"dual_srgb\"\n  source: \"textures/linear.tga\"\n  type: \"Color\"\n}\n");
        FileSystem::WriteTextFile(out.Assets / "textures" / "dual_lin.kiteasset",
            "# KiteFileIdentity: 1 7002\nTexture {\n  name: \"dual_lin\"\n  source: \"textures/linear.tga\"\n  type: \"Data\"\n}\n");
        FileSystem::WriteTextFile(out.Assets / "env" / "sky.kiteasset",
            "# KiteFileIdentity: 1 7003\nTexture {\n  name: \"sky\"\n  source: \"env/sky.hdr\"\n  type: \"CubemapHDR\"\n}\n");

        FileSystem::WriteTextFile(out.Assets / "materials" / "Mat.kiteasset",
            "# KiteFileIdentity: 1 7100\nMaterial {\n  schemaVersion: 1\n"
            "  albedoMap: \"textures/albedo.tga\"\n"
            "  normalMap: \"textures/normal.tga\"\n"
            "  roughnessMap: \"textures/linear.tga\"\n"
            "}\n");
        FileSystem::WriteTextFile(out.Assets / "scenes" / "Start.kitescene",
            "# KiteFileIdentity: 1 7200\nScene: Start\nEntities:\n"
            "  - Entity: 1\n    MaterialComponent:\n      AssetPath: materials/Mat.kiteasset\n"
            "  - Entity: 2\n    SkyboxComponent:\n      HDRPath: env/sky.kiteasset\n");

        CookSettings settings;
        settings.ProjectPath = projPath;
        settings.AssetDirectory = out.Assets;
        settings.OutputDirectory = out.Root / "Export";
        settings.BakeMeshesToBinary = false;
        settings.CookTextures = true;
        settings.StripRawCookedTextures = true;
        settings.IncludeShaders = false;
        settings.CopyExecutables = false;
        settings.EnableDerivedCache = false;
        const CookResult res = ProjectCooker::CookProject(settings);
        RENDER_CHECK(res.Success && res.TexturesCooked >= 4, "Cook fixture project succeeds");
        out.PakPath = res.PackagePath;

        // Wipe loose assets from disk so ONLY Data.kitepak can serve them
        std::filesystem::remove_all(out.Assets, ec);
        FileSystem::SetAssetDirectory(out.Assets);
        RENDER_CHECK(FileSystem::MountPackage(out.PakPath), "Mount stripped Data.kitepak");
        return true;
    }

    bool VerifyMaterialGraphAndRHIEnvironmentResolution() {
        using namespace Kite::RenderTests;

        // Verify MaterialGraphResources resolves cooked .kitetex without raw disk assets
        MaterialGraphDocument doc = MaterialGraph::Create("CookedTexMatGraph");
        MaterialGraphNode tex;
        tex.ID = 2;
        tex.Type = "SampleTexture2D";
        tex.Properties = {
            { "texturePath", std::string("textures/dual_lin.kiteasset"), {} },
            { "colorSpace", std::string("Linear"), {} },
            { "sampler", std::string("LinearClamp"), {} },
            { "fallback", std::string("Error"), {} }
        };
        tex.Inputs = { { "uv", MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, { 0.5f, 0.5f } }, {} } };
        tex.Outputs = { { "rgba", MaterialValueType::Float4, {}, {} }, { "rgb", MaterialValueType::Float3, {}, {} }, { "a", MaterialValueType::Float, {}, {} } };
        doc.Nodes.push_back(std::move(tex));
        doc.Connections = { { { 2, "rgb" }, { 1, "BaseColor" }, {} } };

        MaterialHLSLSource hlsl;
        MaterialGraphDiagnostic diag;
        RENDER_CHECK(MaterialGraphHLSL::Lower(doc, hlsl, &diag), "Lower MaterialGraph for cooked texture");
        MaterialGraphResourceSet mgResources;
        RENDER_CHECK(MaterialGraphResources::Resolve(doc, hlsl, mgResources, &diag) &&
                     mgResources.Images.size() == 1 &&
                     mgResources.Images[0].Source.Image &&
                     mgResources.Images[0].Source.Image->EffectiveFormat() == CookedPixelFormat::BC7_UNORM,
                     "MaterialGraphResources resolves BC7_UNORM .kitetex from stripped Data.kitepak");
        return true;
    }

    bool TestNative(RHIType backend) {
        using namespace Kite::RenderTests;
        CookedFixture fixture;
        RENDER_CHECK(PrepareCookedFixture(fixture), "Prepare stripped cooked Data.kitepak");
        RENDER_CHECK(VerifyMaterialGraphAndRHIEnvironmentResolution(), "MaterialGraphResources cooked .kitetex resolution");

        const auto albSrc = LoadImageSource("textures/albedo.tga", { .FlipVertically = true, .SRGB = true, .GenerateMips = true });
        const auto normSrc = LoadImageSource("textures/normal.tga", { .FlipVertically = true, .SRGB = false, .GenerateMips = true, .RenormalizeNormals = true });
        const auto linSrc = LoadImageSource("textures/dual_lin.kiteasset", { .FlipVertically = true, .SRGB = false, .GenerateMips = true });
        const auto hdrSrc = LoadImageSource("env/sky.kiteasset", { .FlipVertically = false, .SRGB = false, .GenerateMips = true, .ForceFloat = true });

        RENDER_CHECK(albSrc.Image && albSrc.Image->EffectiveFormat() == CookedPixelFormat::BC7_SRGB, "albedo.tga -> BC7_SRGB");
        RENDER_CHECK(normSrc.Image && normSrc.Image->EffectiveFormat() == CookedPixelFormat::BC5_UNORM, "normal.tga -> BC5_UNORM");
        RENDER_CHECK(linSrc.Image && linSrc.Image->EffectiveFormat() == CookedPixelFormat::BC7_UNORM, "dual_lin.kiteasset -> BC7_UNORM");
        RENDER_CHECK(hdrSrc.Image && hdrSrc.Image->EffectiveFormat() == CookedPixelFormat::RGBA16_FLOAT, "sky.kiteasset -> RGBA16_FLOAT");

        auto& device = RHIDevice::Get();
        RHIDeviceDesc init;
        init.PreferredBackend = backend;
        init.AllowFallback = false;
        init.Headless = true;
        init.EnableValidation = true;
        init.EnableNRIValidation = true;
        RENDER_CHECK(RHIDevice::IsGraphicsAPIValidationAvailable(backend), "Graphics validation available");
        RENDER_CHECK(device.Init(init) && device.GetBackend() == backend && !device.IsSoftwareAdapter(), "Physical backend ready");

        struct Guard {
            ~Guard() {
                ImageTextureCache::Clear();
                RHIPipelineCache::Get().Clear();
                RHIShaderCompiler::Get().Shutdown();
                if (RHIDevice::Get().IsInitialized()) RHIDevice::Get().Shutdown();
            }
        } guard;

        {
            // RHIEnvironment resolves & uploads cooked HDR .kitetex from stripped pak cleanly
            RHIEnvironment env;
            RenderSkyboxData sky{};
            sky.Authored = true;
            sky.Enabled = true;
            sky.EnvironmentLighting = true;
            sky.Type = 1;
            sky.HDRPath = "env/sky.kiteasset";
            sky.Intensity = 1.0f;
            sky.Exposure = 1.0f;
            EnvironmentBakeSettings bakeSet{};
            bakeSet.EnvironmentSize = 16;
            bakeSet.IrradianceSize = 4;
            bakeSet.PrefilterSize = 16;
            bakeSet.PrefilterMips = 2;
            bakeSet.BRDFSize = 16;
            bakeSet.Samples = 16;
            env.SetBakeSettings(bakeSet);
            const bool envPrep = env.Prepare(sky);
            if (!envPrep || !env.Ready() || !env.Ready()->IsValid()) {
                std::cerr << "  RHIEnvironment diagnostic: " << env.Diagnostic() << "\n";
            }
            RENDER_CHECK(envPrep && env.Ready() != nullptr && env.Ready()->IsValid() && env.Ready()->Radiance != nullptr,
                         "RHIEnvironment bakes & uploads cooked RGBA16_FLOAT .kitetex from stripped pak");

            auto tAlb = ImageTextureCache::GetNative(albSrc);
            auto tNorm = ImageTextureCache::GetNative(normSrc);
            auto tLin = ImageTextureCache::GetNative(linSrc);
            auto tHdr = ImageTextureCache::GetNative(hdrSrc);
            RENDER_CHECK(tAlb && tNorm && tLin && tHdr, "All cooked .kitetex uploaded to GPU");

            const char* hlsl = R"(
Texture2D<float4> tAlb  : register(t0, space1);
Texture2D<float4> tNorm : register(t1, space1);
Texture2D<float4> tLin  : register(t2, space1);
Texture2D<float4> tHdr  : register(t3, space1);
SamplerState sLinear    : register(s0, space1);
RWStructuredBuffer<float4> OutBuf : register(u0, space2);

float3 DecodeMaterialNormal(float2 rg) {
    float2 xy = rg * 2.0 - 1.0;
    float z = sqrt(saturate(1.0 - dot(xy, xy)));
    return normalize(float3(xy, max(z, 1e-4)));
}

[numthreads(1, 1, 1)]
void CSMain() {
    OutBuf[0] = tAlb.SampleLevel(sLinear, float2(0.5, 0.5), 0.0);
    OutBuf[1] = float4(DecodeMaterialNormal(tNorm.SampleLevel(sLinear, float2(0.5, 0.5), 0.0).rg), 1.0);
    OutBuf[2] = tLin.SampleLevel(sLinear, float2(0.5, 0.5), 0.0);
    OutBuf[3] = tHdr.SampleLevel(sLinear, float2(0.5, 0.5), 0.0);
}
)";
            RENDER_CHECK(RHIShaderCompiler::Get().Init(), "Init DXC compiler");
            RHIShaderCompileDesc sdesc{};
            sdesc.Source = hlsl;
            sdesc.SourcePath = "TextureCookerGPUVerify.hlsl";
            sdesc.EntryPoint = "CSMain";
            sdesc.Stage = RHIShaderStage::Compute;
            sdesc.HLSLVersion = "2021";
            sdesc.ShaderModel = "6_0";
            sdesc.Format = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
            const auto compiled = RHIShaderCompiler::Get().Compile(sdesc);
            RENDER_CHECK(compiled.Success, "Compile verification shader");

            nri::DescriptorRangeDesc texRanges[2]{};
            texRanges[0].baseRegisterIndex = 0; texRanges[0].descriptorNum = 4;
            texRanges[0].descriptorType = nri::DescriptorType::TEXTURE; texRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
            texRanges[1].baseRegisterIndex = 0; texRanges[1].descriptorNum = 1;
            texRanges[1].descriptorType = nri::DescriptorType::SAMPLER; texRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
            nri::DescriptorRangeDesc uavRange{};
            uavRange.baseRegisterIndex = 0; uavRange.descriptorNum = 1;
            uavRange.descriptorType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER; uavRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
            nri::DescriptorSetDesc sets[2]{};
            sets[0].registerSpace = 1; sets[0].ranges = texRanges; sets[0].rangeNum = 2;
            sets[1].registerSpace = 2; sets[1].ranges = &uavRange; sets[1].rangeNum = 1;
            nri::PipelineLayoutDesc layoutDesc{};
            layoutDesc.descriptorSets = sets; layoutDesc.descriptorSetNum = 2;
            layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
            RHIPipelineLayout layout;
            RENDER_CHECK(layout.Init(layoutDesc), "Init layout");

            RHIPipelineCache pipeCache;
            RHIComputePipelineDesc pdesc{}; pdesc.Layout = &layout; pdesc.ComputeShader = compiled.Bytecode;
            nri::Pipeline* pipe = pipeCache.GetOrCreateComputePipeline(pdesc);
            RENDER_CHECK(pipe != nullptr, "Create compute pipeline");

            RHIBuffer storageBuf, readbackBuf;
            RENDER_CHECK(storageBuf.Init(RHIBufferDesc::Structured(4, sizeof(glm::vec4), true, RHIMemoryLocation::Device, "TexGPUOut")),
                         "Init storage buffer");
            RHIBufferDesc rbDesc{}; rbDesc.Size = 4 * sizeof(glm::vec4); rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            RENDER_CHECK(readbackBuf.Init(rbDesc), "Init readback buffer");

            RHISampler sampler;
            RENDER_CHECK(sampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge)), "Init sampler");

            RHIDescriptorPool pool;
            RHIDescriptorPoolDesc pd{}; pd.MaxDescriptorSets = 4; pd.MaxTextures = 8; pd.MaxSamplers = 4; pd.MaxStorageStructuredBuffers = 4;
            RENDER_CHECK(pool.Init(pd), "Init descriptor pool");
            nri::DescriptorSet* texSet = pool.AllocateDescriptorSet(layout, 0);
            nri::DescriptorSet* uavSet = pool.AllocateDescriptorSet(layout, 1);
            RENDER_CHECK(texSet && uavSet &&
                         pool.UpdateTexture(texSet, 0, 0, tAlb->GetSRV()) &&
                         pool.UpdateTexture(texSet, 0, 1, tNorm->GetSRV()) &&
                         pool.UpdateTexture(texSet, 0, 2, tLin->GetSRV()) &&
                         pool.UpdateTexture(texSet, 0, 3, tHdr->GetSRV()) &&
                         pool.UpdateSampler(texSet, 1, 0, sampler.GetNative()) &&
                         pool.UpdateStructuredBuffer(uavSet, 0, 0, storageBuf.GetUAV()),
                         "Update descriptor sets");

            RHICommandBuffer cmd;
            RENDER_CHECK(cmd.Init() && cmd.Begin(), "Begin cmd");
            cmd.TransitionBuffer(storageBuf.GetNative(), RHIAccess::None, RHIAccess::ShaderResourceStorage,
                                 RHIPipelineStage::None, RHIPipelineStage::ComputeShader);
            cmd.SetPipeline(pipe);
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, layout);
            cmd.SetDescriptorPool(pool.GetNative());
            cmd.SetDescriptorSet(nri::BindPoint::COMPUTE, 0, texSet);
            cmd.KeepAlive(storageBuf.AcquireLease());
            nri::SetDescriptorSetDesc uavBinding{};
            uavBinding.bindPoint = nri::BindPoint::COMPUTE;
            uavBinding.setIndex = 1;
            uavBinding.descriptorSet = uavSet;
            device.GetNRICore().CmdSetDescriptorSet(*cmd.GetNative(), uavBinding);
            cmd.Dispatch(1, 1, 1);
            cmd.TransitionBuffer(storageBuf.GetNative(), RHIAccess::ShaderResourceStorage, RHIAccess::CopySource,
                                 RHIPipelineStage::ComputeShader, RHIPipelineStage::Copy);
            cmd.CopyBuffer(*readbackBuf.GetNative(), 0, *storageBuf.GetNative(), 0, 4 * sizeof(glm::vec4));
            RENDER_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Execute & wait");

            const auto* out = static_cast<const glm::vec4*>(readbackBuf.Map(0, 4 * sizeof(glm::vec4)));
            RENDER_CHECK(out != nullptr, "Map readback");
            const auto srgbToLin = [](float c) { return std::pow(c, 2.2f); };
            const glm::vec4 expAlb(srgbToLin(180.0f / 255.0f), srgbToLin(90.0f / 255.0f), srgbToLin(45.0f / 255.0f), 1.0f);
            const float expZ = std::sqrt((std::max)(0.0f, 1.0f - 0.6f * 0.6f - (-0.2f) * (-0.2f)));
            RENDER_CHECK(Near(out[0], expAlb, 0.03f), "BC7_SRGB decoded via hardware sRGB->linear matches authored albedo");
            RENDER_CHECK(Near(out[1], glm::vec4(0.6f, -0.2f, expZ, 1.0f), 0.03f), "BC5_UNORM normal matches RG->XYZ reference");
            RENDER_CHECK(Near(out[2], glm::vec4(64.0f / 255.0f, 192.0f / 255.0f, 128.0f / 255.0f, 220.0f / 255.0f), 0.03f),
                         "BC7_UNORM linear descriptor sample matches authored RGBA");
            RENDER_CHECK(Near(out[3], glm::vec4(2.5f, 0.5f, 4.0f, 1.0f), 0.05f), "RGBA16_FLOAT HDR sample matches authored radiance");
            readbackBuf.Unmap();
        }

        ImageTextureCache::Clear();
        RENDER_CHECK(GetRHIValidationErrorCount() == 0 && device.Shutdown(), "Zero NRI validation errors");
        return true;
    }

    bool TestOpenGL() {
        using namespace Kite::RenderTests;
        CookedFixture fixture;
        RENDER_CHECK(PrepareCookedFixture(fixture), "Prepare stripped cooked Data.kitepak for GL");

        const auto albSrc = LoadImageSource("textures/albedo.tga", { .FlipVertically = true, .SRGB = true, .GenerateMips = true });
        const auto normSrc = LoadImageSource("textures/normal.tga", { .FlipVertically = true, .SRGB = false, .GenerateMips = true, .RenormalizeNormals = true });
        const auto linSrc = LoadImageSource("textures/dual_lin.kiteasset", { .FlipVertically = true, .SRGB = false, .GenerateMips = true });
        const auto hdrSrc = LoadImageSource("env/sky.kiteasset", { .FlipVertically = false, .SRGB = false, .GenerateMips = true, .ForceFloat = true });

        WindowProps props;
        props.Title = "M21-B2.2 GL Cooked Texture Parity";
        props.Width = 64; props.Height = 64; props.Maximized = false;
        props.GraphicsBackend = GraphicsAPI::OpenGL;
        Window window(props);
        RENDER_CHECK(RenderCommand::Init(reinterpret_cast<GLProcAddressFn>(glfwGetProcAddress)), "Init GL");

        const char* vsSrc = R"(
#version 450 core
void main() {
    vec2 pos[3] = vec2[](vec2(-1.0,-1.0), vec2(3.0,-1.0), vec2(-1.0,3.0));
    gl_Position = vec4(pos[gl_VertexID], 0.0, 1.0);
}
)";
        const char* fsSrc = R"(
#version 450 core
uniform sampler2D u_Tex;
uniform int u_Mode;
out vec4 FragColor;
void main() {
    vec4 s = textureLod(u_Tex, vec2(0.5, 0.5), 0.0);
    if (u_Mode == 0) {
        vec2 xy = s.rg * 2.0 - 1.0;
        float z = sqrt(clamp(1.0 - dot(xy, xy), 0.0, 1.0));
        FragColor = vec4(normalize(vec3(xy, max(z, 1e-4))), 1.0);
    } else {
        FragColor = s;
    }
}
)";
        auto comp = [](GLenum t, const char* s) { GLuint id = glCreateShader(t); glShaderSource(id, 1, &s, nullptr); glCompileShader(id); return id; };
        GLuint vs = comp(GL_VERTEX_SHADER, vsSrc), fs = comp(GL_FRAGMENT_SHADER, fsSrc);
        GLuint prog = glCreateProgram(); glAttachShader(prog, vs); glAttachShader(prog, fs); glLinkProgram(prog);
        glDeleteShader(vs); glDeleteShader(fs);

        GLuint vao = 0, fbo = 0, rbo = 0;
        glCreateVertexArrays(1, &vao);
        glCreateFramebuffers(1, &fbo);
        glCreateTextures(GL_TEXTURE_2D, 1, &rbo);
        glBindTexture(GL_TEXTURE_2D, rbo);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 4, 4, 0, GL_RGBA, GL_FLOAT, nullptr);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rbo, 0);

        auto sampleTex = [&](const std::shared_ptr<Texture2D>& tex, int mode) {
            glViewport(0, 0, 4, 4); glUseProgram(prog); glBindVertexArray(vao);
            glUniform1i(glGetUniformLocation(prog, "u_Mode"), mode);
            glUniform1i(glGetUniformLocation(prog, "u_Tex"), 0);
            tex->Bind(0); glDrawArrays(GL_TRIANGLES, 0, 3);
            glm::vec4 px{}; glReadPixels(1, 1, 1, 1, GL_RGBA, GL_FLOAT, &px); return px;
        };

        const float expZ = std::sqrt((std::max)(0.0f, 1.0f - 0.6f * 0.6f - (-0.2f) * (-0.2f)));
        for (bool sw : { false, true }) {
            ImageTextureCache::SetForceGLSoftwareBCnDecode(sw);
            const auto tAlb = ImageTextureCache::GetGL(albSrc);
            const auto tNorm = ImageTextureCache::GetGL(normSrc);
            const auto tLin = ImageTextureCache::GetGL(linSrc);
            const auto tHdr = ImageTextureCache::GetGL(hdrSrc);
            RENDER_CHECK(tAlb && tNorm && tLin && tHdr, "GL uploaded all cooked .kitetex");
            RENDER_CHECK(Near(sampleTex(tNorm, 0), glm::vec4(0.6f, -0.2f, expZ, 1.0f), 0.03f), "GL BC5 normal RG->XYZ parity");
            RENDER_CHECK(Near(sampleTex(tLin, 1), glm::vec4(64.0f / 255.0f, 192.0f / 255.0f, 128.0f / 255.0f, 220.0f / 255.0f), 0.03f), "GL BC7_UNORM parity");
            RENDER_CHECK(Near(sampleTex(tHdr, 1), glm::vec4(2.5f, 0.5f, 4.0f, 1.0f), 0.05f), "GL RGBA16_FLOAT HDR parity");
        }
        ImageTextureCache::SetForceGLSoftwareBCnDecode(false);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteTextures(1, &rbo); glDeleteFramebuffers(1, &fbo); glDeleteVertexArrays(1, &vao); glDeleteProgram(prog);
        ImageTextureCache::Clear();
        RENDER_CHECK(glGetError() == GL_NO_ERROR, "Zero GL errors");
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Kite::RenderTests::ConfigureFailureReporting();
    Kite::Log::Init();

    if (argc < 2) {
        std::cerr << "Usage: KiteTextureGPUTests <dx12|vulkan|opengl>\n";
        return 2;
    }
    const std::string mode = argv[1];
    bool ok = false;
    if (mode == "dx12") ok = TestNative(RHIType::Direct3D12);
    else if (mode == "vulkan") ok = TestNative(RHIType::Vulkan);
    else if (mode == "opengl") ok = TestOpenGL();
    else return 2;

    std::cout << "KiteTextureGPU[" << mode << "] " << (ok ? "PASS" : "FAIL") << "\n";
    return ok ? 0 : 1;
}
