#include "RenderTestCommon.hpp"
#include <Axle/DecodedImage.hpp>
#include <Axle/EnvironmentBake.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/ImageTextureCache.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/MaterialGraph.hpp>
#include <Axle/MaterialGraphHLSL.hpp>
#include <Axle/RenderCommand.hpp>
#include <Axle/Window.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDescriptorPool.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHISampler.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHIStreamer.hpp>
#include <Axle/RHI/RHITexture.hpp>
#include <axle_bcn_decode.hpp>
#include <glad/glad.h>
#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace Axle;
using namespace Axle::RHI;

namespace {

    std::array<uint8_t, 8> MakeSolidBC1Block(uint8_t r, uint8_t g, uint8_t b) {
        const uint16_t c0 = static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        const uint16_t c1 = (c0 > 0) ? static_cast<uint16_t>(c0 - 1) : 1;
        // c0 >= c1 => 4-color mode (except if c0 == 0 && c1 == 1, handle c0==0 specially)
        std::array<uint8_t, 8> blk{};
        blk[0] = static_cast<uint8_t>(c0 & 0xFF);
        blk[1] = static_cast<uint8_t>((c0 >> 8) & 0xFF);
        blk[2] = static_cast<uint8_t>(c1 & 0xFF);
        blk[3] = static_cast<uint8_t>((c1 >> 8) & 0xFF);
        // All 16 texels pick index 0 (or 1 when c0 == 0 so c0 > c1 holds if needed)
        const uint32_t idx = (c0 == 0) ? 0x55555555u : 0x00000000u;
        blk[4] = static_cast<uint8_t>(idx & 0xFF);
        blk[5] = static_cast<uint8_t>((idx >> 8) & 0xFF);
        blk[6] = static_cast<uint8_t>((idx >> 16) & 0xFF);
        blk[7] = static_cast<uint8_t>((idx >> 24) & 0xFF);
        return blk;
    }

    std::array<uint8_t, 8> MakeSolidAlphaBlock(uint8_t val) {
        std::array<uint8_t, 8> blk{};
        blk[0] = val;
        blk[1] = val;
        return blk;
    }

    std::array<uint8_t, 16> MakeSolidBC3Block(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        std::array<uint8_t, 16> blk{};
        const auto alpha = MakeSolidAlphaBlock(a);
        const auto color = MakeSolidBC1Block(r, g, b);
        std::memcpy(blk.data(), alpha.data(), 8);
        std::memcpy(blk.data() + 8, color.data(), 8);
        return blk;
    }

    std::array<uint8_t, 16> MakeSolidBC5Block(uint8_t r, uint8_t g) {
        std::array<uint8_t, 16> blk{};
        const auto ch0 = MakeSolidAlphaBlock(r);
        const auto ch1 = MakeSolidAlphaBlock(g);
        std::memcpy(blk.data(), ch0.data(), 8);
        std::memcpy(blk.data() + 8, ch1.data(), 8);
        return blk;
    }

    // Mode 6 BC7 block: 7-bit endpoints + 1 p-bit = 8-bit exact constant RGBA (when ep0==ep1 and indices=0).
    // Layout LSB->MSB:
    //   bits 0..6:   mode 6 (0b1000000 = 0x40, 7 bits)
    //   bits 7..13:  R0 (7 bits)
    //   bits 14..20: R1 (7 bits)
    //   bits 21..27: G0 (7 bits)
    //   bits 28..34: G1 (7 bits)
    //   bits 35..41: B0 (7 bits)
    //   bits 42..48: B1 (7 bits)
    //   bits 49..55: A0 (7 bits)
    //   bits 56..62: A1 (7 bits)
    //   bit 63:      P0 (1 bit)
    //   bit 64:      P1 (1 bit)
    //   bits 65..127: all 0 indices
    std::array<uint8_t, 16> MakeSolidBC7Block(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        std::array<uint8_t, 16> blk{};
        auto writeBits = [&](size_t bitPos, uint32_t value, int bitCount) {
            for (int i = 0; i < bitCount; ++i) {
                const size_t pos = bitPos + static_cast<size_t>(i);
                if ((value >> i) & 1u) {
                    blk[pos / 8] |= static_cast<uint8_t>(1u << (pos % 8));
                }
            }
        };
        writeBits(0, 0x40u, 7); // Mode 6
        auto writeChannel = [&](size_t startBit, uint8_t v) {
            const uint32_t ep = static_cast<uint32_t>(v >> 1);
            writeBits(startBit, ep, 7);
            writeBits(startBit + 7, ep, 7);
        };
        writeChannel(7, r);
        writeChannel(21, g);
        writeChannel(35, b);
        writeChannel(49, a);
        writeBits(63, r & 1u, 1);
        writeBits(64, r & 1u, 1);
        return blk;
    }

    template <size_t BlockBytes>
    std::shared_ptr<DecodedImage> MakeSolidBCnImage(
        CookedPixelFormat fmt, uint32_t width, uint32_t height, const std::array<uint8_t, BlockBytes>& block) {
        auto img = std::make_shared<DecodedImage>();
        img->Format = fmt;
        img->HDR = false;
        img->SourceChannels = 4;
        img->Options.SRGB = IsSRGBFormat(fmt);
        img->Options.GenerateMips = true;
        for (uint32_t w = width, h = height;; w = (std::max)(1u, w / 2), h = (std::max)(1u, h / 2)) {
            const uint32_t bx = (w + 3u) / 4u;
            const uint32_t by = (h + 3u) / 4u;
            ImageMipData mip{ w, h };
            mip.Pixels.resize(static_cast<size_t>(bx) * by * BlockBytes);
            for (size_t i = 0; i < static_cast<size_t>(bx) * by; ++i) {
                std::memcpy(mip.Pixels.data() + i * BlockBytes, block.data(), BlockBytes);
            }
            img->Mips.push_back(std::move(mip));
            if (w == 1 && h == 1) break;
        }
        return img;
    }

    std::shared_ptr<DecodedImage> MakeSolidRGBA16FImage(
        uint32_t width, uint32_t height, float r, float g, float b, float a, bool generateMips = true) {
        auto img = std::make_shared<DecodedImage>();
        img->Format = CookedPixelFormat::RGBA16_FLOAT;
        img->HDR = true;
        img->SourceChannels = 4;
        img->Options.ForceFloat = true;
        img->Options.GenerateMips = generateMips;
        const uint16_t hpx[4] = { EncodeHalfFloat(r), EncodeHalfFloat(g), EncodeHalfFloat(b), EncodeHalfFloat(a) };
        for (uint32_t w = width, h = height;; w = (std::max)(1u, w / 2), h = (std::max)(1u, h / 2)) {
            ImageMipData mip{ w, h };
            mip.Pixels.resize(static_cast<size_t>(w) * h * 8u);
            for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
                std::memcpy(mip.Pixels.data() + i * 8u, hpx, 8u);
            }
            img->Mips.push_back(std::move(mip));
            if (!generateMips || (w == 1 && h == 1)) break;
        }
        return img;
    }

    ImageSourceData WrapImageSource(const std::string& key, const std::shared_ptr<const DecodedImage>& img) {
        ImageSourceData src;
        src.SourceKey = key;
        src.ImportKey = key;
        src.RequestKey = key;
        src.Revision = 1;
        src.Image = img;
        return src;
    }

    bool TestCPU() {
        using namespace Axle::RenderTests;

        // 1. Pitch & slice helpers
        RENDER_CHECK(ComputeRowPitchBytes(CookedPixelFormat::BC1_UNORM, 16) == 32, "BC1 16px row pitch = 32");
        RENDER_CHECK(ComputeRowPitchBytes(CookedPixelFormat::BC1_UNORM, 7) == 16, "BC1 7px row pitch = 16");
        RENDER_CHECK(ComputeSliceSizeBytes(CookedPixelFormat::BC5_UNORM, 2, 2) == 16, "BC5 2x2 slice = 16");
        RENDER_CHECK(ComputeSliceSizeBytes(CookedPixelFormat::BC7_SRGB, 16, 16) == 256, "BC7 16x16 slice = 256");
        RENDER_CHECK(ComputeRowPitchBytes(CookedPixelFormat::RGBA16_FLOAT, 8) == 64, "RGBA16F 8px row pitch = 64");
        RENDER_CHECK(ComputeSliceSizeBytes(CookedPixelFormat::RGBA16_FLOAT, 8, 4) == 256, "RGBA16F 8x4 slice = 256");

        // 2. Float16 round trip
        for (float v : { 0.0f, 1.0f, -0.25f, 2.5f, 12.75f, 512.0f }) {
            const float rt = DecodeHalfFloat(EncodeHalfFloat(v));
            RENDER_CHECK(Near(rt, v, 1e-2f), "Half-float round trip preserves values");
        }

        // 3. Normal mip renormalization
        {
            std::vector<uint8_t> rawTga(18 + 4 * 4 * 4, 0);
            rawTga[2] = 2;
            rawTga[12] = 4; rawTga[14] = 4; rawTga[16] = 32; rawTga[17] = 8;
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 4; ++x) {
                    const size_t off = 18 + (static_cast<size_t>(y) * 4 + x) * 4;
                    // Alternating tilted +X / -X normals in BGRA order -> average is (0, 0, 1)
                    rawTga[off + 0] = 255; // B
                    rawTga[off + 1] = 128; // G
                    rawTga[off + 2] = (x % 2 == 0) ? 204 : 52; // R
                    rawTga[off + 3] = 255; // A
                }
            }
            ImageDecodeOptions opts;
            opts.GenerateMips = true;
            opts.RenormalizeNormals = true;
            auto normImg = DecodeImage(rawTga, opts);
            RENDER_CHECK(normImg && normImg->Mips.size() == 3, "4x4 normal map generated 3 mips");
            const auto& mip1 = normImg->Mips[1];
            const float mx = (mip1.Pixels[0] / 255.0f) * 2.0f - 1.0f;
            const float my = (mip1.Pixels[1] / 255.0f) * 2.0f - 1.0f;
            const float mz = (mip1.Pixels[2] / 255.0f) * 2.0f - 1.0f;
            const float len = std::sqrt(mx * mx + my * my + mz * mz);
            RENDER_CHECK(Near(len, 1.0f, 0.02f) && mz > 0.95f, "RenormalizeNormals yields unit-length normal mip");
        }

        // 4. AxleBCnDecode accuracy across BC1, BC3, BC4, BC5 (B == 0), BC7
        {
            const auto bc1 = MakeSolidBC1Block(200, 100, 50);
            std::vector<uint8_t> rgba;
            RENDER_CHECK(BCn::DecodeSurfaceToRGBA8(BCn::DecodeFormat::BC1, 6, 5,
                std::vector<uint8_t>(4 * 8, bc1[0]).data(), 0, rgba) == false, "Rejects undersized BC1 buffer");
            std::array<uint8_t, 64> blk{};
            RENDER_CHECK(BCn::DecodeBC1Block(bc1.data(), blk.data()) && blk[0] >= 190 && blk[1] >= 95 && blk[3] == 255,
                         "DecodeBC1Block accurate");
            const auto bc3 = MakeSolidBC3Block(120, 200, 60, 170);
            RENDER_CHECK(BCn::DecodeBC3Block(bc3.data(), blk.data()) && blk[3] == 170, "DecodeBC3Block accurate");
            const auto bc4 = MakeSolidAlphaBlock(188);
            RENDER_CHECK(BCn::DecodeBC4Block(bc4.data(), blk.data()) && blk[0] == 188 && blk[3] == 255, "DecodeBC4Block accurate");
            const uint8_t nxU8 = static_cast<uint8_t>(std::lround((0.6f * 0.5f + 0.5f) * 255.0f)); // 204
            const uint8_t nyU8 = static_cast<uint8_t>(std::lround((-0.2f * 0.5f + 0.5f) * 255.0f)); // 102
            const auto bc5 = MakeSolidBC5Block(nxU8, nyU8);
            RENDER_CHECK(BCn::DecodeBC5Block(bc5.data(), blk.data()) && blk[0] == nxU8 && blk[1] == nyU8 && blk[2] == 0,
                         "DecodeBC5Block accurate (B=0)");
            const auto bc7 = MakeSolidBC7Block(64, 192, 128, 220);
            RENDER_CHECK(BCn::DecodeBC7Block(bc7.data(), blk.data()) &&
                         std::abs(int(blk[0]) - 64) <= 2 && std::abs(int(blk[1]) - 192) <= 2 &&
                         std::abs(int(blk[2]) - 128) <= 2 && std::abs(int(blk[3]) - 220) <= 2,
                         "DecodeBC7Block Mode 6 accurate");
        }

        // 5. EnvironmentBake RGBA16_FLOAT parity vs RGBA32_FLOAT
        {
            auto halfEnv = MakeSolidRGBA16FImage(16, 8, 2.0f, 1.0f, 0.5f, 1.0f, false);
            DecodedImage floatEnv;
            floatEnv.Format = CookedPixelFormat::RGBA32_FLOAT;
            floatEnv.HDR = true;
            floatEnv.Options.ForceFloat = true;
            ImageMipData fm{ 16, 8 };
            fm.Pixels.resize(16 * 8 * 16);
            const float px[4] = { 2.0f, 1.0f, 0.5f, 1.0f };
            for (size_t i = 0; i < 16 * 8; ++i) std::memcpy(fm.Pixels.data() + i * 16, px, 16);
            floatEnv.Mips.push_back(std::move(fm));

            EnvironmentBakeSettings settings;
            settings.EnvironmentSize = 16;
            settings.IrradianceSize = 4;
            settings.PrefilterSize = 16;
            settings.PrefilterMips = 2;
            settings.BRDFSize = 16;
            settings.Samples = 16;
            BakedEnvironment outHalf, outFloat;
            std::string errHalf, errFloat;
            RENDER_CHECK(BakeEnvironment(*halfEnv, settings, outHalf, &errHalf), "BakeEnvironment succeeds on RGBA16_FLOAT");
            RENDER_CHECK(BakeEnvironment(floatEnv, settings, outFloat, &errFloat), "BakeEnvironment succeeds on RGBA32_FLOAT");
            RENDER_CHECK(Near(outHalf.Irradiance.Faces[0][0].Pixels[0], outFloat.Irradiance.Faces[0][0].Pixels[0], 1e-2f),
                         "RGBA16_FLOAT environment bake matches RGBA32_FLOAT");
        }

        // 6. Normal unpack RG -> XYZ across MaterialGraph UnpackNormal, Checkerboard.frag, and VFXParticleUber.hlsl
        {
            MaterialGraphDocument doc = MaterialGraph::Create("BCnNormalTest");
            MaterialGraphNode tex;
            tex.ID = 2;
            tex.Type = "SampleTexture2D";
            tex.Properties = {
                { "texturePath", std::string("textures/n.png"), {} },
                { "colorSpace", std::string("Linear"), {} },
                { "sampler", std::string("LinearClamp"), {} },
                { "fallback", std::string("FlatNormal"), {} }
            };
            tex.Inputs = {
                { "uv", MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } }, {} }
            };
            tex.Outputs = {
                { "rgba", MaterialValueType::Float4, {}, {} },
                { "rgb", MaterialValueType::Float3, {}, {} },
                { "a", MaterialValueType::Float, {}, {} }
            };
            MaterialGraphNode unpack;
            unpack.ID = 3;
            unpack.Type = "UnpackNormal";
            unpack.Inputs = {
                { "rgb", MaterialValueType::Float3, MaterialValue{ MaterialValueType::Float3, { 0.5f, 0.5f, 1.0f } }, {} }
            };
            unpack.Outputs = {
                { "normal", MaterialValueType::Float3, {}, {} }
            };
            doc.Nodes.push_back(std::move(tex));
            doc.Nodes.push_back(std::move(unpack));
            doc.Connections = {
                { { 2, "rgb" }, { 3, "rgb" }, {} },
                { { 3, "normal" }, { 1, "Normal" }, {} }
            };
            MaterialHLSLSource lowered;
            MaterialGraphDiagnostic diag;
            RENDER_CHECK(MaterialGraphHLSL::Lower(doc, lowered, &diag) &&
                         lowered.SurfaceFunction.find("sqrt(saturate(1.0 - dot(") != std::string::npos,
                         "MaterialGraph UnpackNormal lowers to RG -> XYZ Z reconstruction");

            const std::filesystem::path shaderDir = AXLE_SHADER_DIR;
            const std::string checkerFrag = FileSystem::ReadTextFile(shaderDir / "Checkerboard.frag");
            const std::string vfxUber = FileSystem::ReadTextFile(shaderDir / "VFXParticleUber.hlsl");
            RENDER_CHECK(checkerFrag.find("texture(u_NormalMap, texcoord).rg") != std::string::npos &&
                         checkerFrag.find("sqrt(clamp(1.0 - dot(normalXY, normalXY), 0.0, 1.0))") != std::string::npos,
                         "Checkerboard.frag uses RG -> XYZ normal unpack");
            RENDER_CHECK(vfxUber.find("DecodeParticleNormal") != std::string::npos &&
                         vfxUber.find("Sample(u_LinearClampSampler, input.TexCoord * u_VFXUVTransform.xy + u_VFXUVTransform.zw).rg") != std::string::npos &&
                         vfxUber.find("Sample(u_LinearClampSampler, input.TexCoord * u_VFXUVTransform.xy + u_VFXUVTransform.zw).xyz") == std::string::npos,
                         "VFXParticleUber.hlsl EvaluateParticleLighting & PSNormal both use RG -> XYZ normal unpack");
        }
        return true;
    }

    bool TestNativeBackend(RHIType backend) {
        using namespace Axle::RenderTests;
        auto& device = RHIDevice::Get();
        RHIDeviceDesc init;
        init.PreferredBackend = backend;
        init.AllowFallback = false;
        init.Headless = true;
        init.EnableValidation = true;
        init.EnableNRIValidation = true;
        RENDER_CHECK(RHIDevice::IsGraphicsAPIValidationAvailable(backend), "Graphics validation available");
        RENDER_CHECK(device.Init(init) && device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                     "Physical backend initialized");
        struct BackendGuard {
            ~BackendGuard() {
                ImageTextureCache::Clear();
                RHIPipelineCache::Get().Clear();
                RHIShaderCompiler::Get().Shutdown();
                if (RHIDevice::Get().IsInitialized()) {
                    RHIDevice::Get().Shutdown();
                }
            }
        } backendGuard;

        {
            const uint8_t nxU8 = static_cast<uint8_t>(std::lround((0.6f * 0.5f + 0.5f) * 255.0f));
            const uint8_t nyU8 = static_cast<uint8_t>(std::lround((-0.2f * 0.5f + 0.5f) * 255.0f));

            auto bc1Tex = ImageTextureCache::GetNative(WrapImageSource("bc1_unorm",
                MakeSolidBCnImage(CookedPixelFormat::BC1_UNORM, 16, 16, MakeSolidBC1Block(200, 100, 50))));
            auto bc1Srgb = ImageTextureCache::GetNative(WrapImageSource("bc1_srgb",
                MakeSolidBCnImage(CookedPixelFormat::BC1_SRGB, 16, 16, MakeSolidBC1Block(200, 100, 50))));
            auto bc3Tex = ImageTextureCache::GetNative(WrapImageSource("bc3_unorm",
                MakeSolidBCnImage(CookedPixelFormat::BC3_UNORM, 16, 16, MakeSolidBC3Block(100, 180, 220, 128))));
            auto bc3Srgb = ImageTextureCache::GetNative(WrapImageSource("bc3_srgb",
                MakeSolidBCnImage(CookedPixelFormat::BC3_SRGB, 16, 16, MakeSolidBC3Block(100, 180, 220, 128))));
            auto bc4Tex = ImageTextureCache::GetNative(WrapImageSource("bc4_unorm",
                MakeSolidBCnImage(CookedPixelFormat::BC4_UNORM, 16, 16, MakeSolidAlphaBlock(192))));
            auto bc5Tex = ImageTextureCache::GetNative(WrapImageSource("bc5_unorm",
                MakeSolidBCnImage(CookedPixelFormat::BC5_UNORM, 16, 16, MakeSolidBC5Block(nxU8, nyU8))));
            auto bc7Tex = ImageTextureCache::GetNative(WrapImageSource("bc7_unorm",
                MakeSolidBCnImage(CookedPixelFormat::BC7_UNORM, 16, 16, MakeSolidBC7Block(64, 192, 128, 220))));
            auto bc7Srgb = ImageTextureCache::GetNative(WrapImageSource("bc7_srgb",
                MakeSolidBCnImage(CookedPixelFormat::BC7_SRGB, 16, 16, MakeSolidBC7Block(128, 128, 128, 255))));
            auto rgba16Tex = ImageTextureCache::GetNative(WrapImageSource("rgba16f",
                MakeSolidRGBA16FImage(8, 8, 2.5f, 0.5f, 4.0f, 1.0f, true)));

            RENDER_CHECK(bc1Tex && bc1Srgb && bc3Tex && bc3Srgb && bc4Tex && bc5Tex && bc7Tex && bc7Srgb && rgba16Tex,
                         "All BC1..BC5/BC7 + RGBA16F textures uploaded through ImageTextureCache::GetNative cleanly");

            // Exercise RHIStreamer::StreamTextureMip with block-compressed pitches
            {
                RHIStreamer streamer;
                RENDER_CHECK(streamer.Init(), "Init RHIStreamer");
                RHITexture streamedTex;
                RHITextureDesc tdesc{};
                tdesc.Width = 8;
                tdesc.Height = 8;
                tdesc.MipLevels = 4;
                tdesc.Format = RHITextureFormat::BC7_UNORM;
                tdesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
                tdesc.DebugName = "StreamedBC7";
                RENDER_CHECK(streamedTex.Init(tdesc), "Init streamed BC7 texture");
                const auto bc7Blk = MakeSolidBC7Block(50, 100, 150, 255);
                std::vector<uint8_t> mip0(4 * 16);
                for (int i = 0; i < 4; ++i) std::memcpy(mip0.data() + i * 16, bc7Blk.data(), 16);
                RHICopyBatch batch = streamer.BeginCopyBatch();
                RENDER_CHECK(batch != 0 && streamer.StreamTextureMip(batch, streamedTex, 0, 0, mip0.data()).IsValid(),
                             "StreamTextureMip enqueued BC7 mip 0 cleanly");
                RHICommandBuffer cmd;
                RENDER_CHECK(cmd.Init() && cmd.Begin(), "Begin streamer copy command");
                cmd.TransitionTexture(streamedTex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::CopyDest);
                streamer.CmdCopyStreamedData(cmd, batch);
                cmd.TransitionTexture(streamedTex.GetNative(), RHIResourceLayout::CopyDest, RHIResourceLayout::ShaderResource);
                RENDER_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Submit streamed BC7 mip copy");
                streamer.EndFrame();
            }

            // Real compute shader sampling BC5_UNORM (reconstructing Z), BC7_UNORM, and RGBA16_FLOAT
            const char* hlsl = R"(
Texture2D<float4> tBC5 : register(t0, space1);
Texture2D<float4> tBC7 : register(t1, space1);
Texture2D<float4> tHDR : register(t2, space1);
SamplerState sLinear   : register(s0, space1);
RWStructuredBuffer<float4> OutBuf : register(u0, space2);

float3 DecodeMaterialNormal(float2 rg) {
    float2 xy = rg * 2.0 - 1.0;
    float z = sqrt(saturate(1.0 - dot(xy, xy)));
    return normalize(float3(xy, max(z, 1e-4)));
}

[numthreads(1, 1, 1)]
void CSMain() {
    float3 n = DecodeMaterialNormal(tBC5.SampleLevel(sLinear, float2(0.5, 0.5), 0.0).rg);
    float4 c7 = tBC7.SampleLevel(sLinear, float2(0.5, 0.5), 0.0);
    float4 hdr = tHDR.SampleLevel(sLinear, float2(0.5, 0.5), 0.0);
    OutBuf[0] = float4(n, 1.0);
    OutBuf[1] = c7;
    OutBuf[2] = hdr;
}
)";
            RENDER_CHECK(RHIShaderCompiler::Get().Init(), "Init DXC shader compiler");
            RHIShaderCompileDesc sdesc{};
            sdesc.Source = hlsl;
            sdesc.SourcePath = "BCnRuntimeUploadVerify.hlsl";
            sdesc.EntryPoint = "CSMain";
            sdesc.Stage = RHIShaderStage::Compute;
            sdesc.HLSLVersion = "2021";
            sdesc.ShaderModel = "6_0";
            sdesc.Format = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
            sdesc.Optimization = true;
            const auto compiled = RHIShaderCompiler::Get().Compile(sdesc);
            RENDER_CHECK(compiled.Success, "Compile BCn verification compute shader");

            nri::DescriptorRangeDesc texRanges[2]{};
            texRanges[0].baseRegisterIndex = 0;
            texRanges[0].descriptorNum = 3;
            texRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
            texRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
            texRanges[1].baseRegisterIndex = 0;
            texRanges[1].descriptorNum = 1;
            texRanges[1].descriptorType = nri::DescriptorType::SAMPLER;
            texRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorRangeDesc uavRange{};
            uavRange.baseRegisterIndex = 0;
            uavRange.descriptorNum = 1;
            uavRange.descriptorType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
            uavRange.shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorSetDesc sets[2]{};
            sets[0].registerSpace = 1;
            sets[0].ranges = texRanges;
            sets[0].rangeNum = 2;
            sets[1].registerSpace = 2;
            sets[1].ranges = &uavRange;
            sets[1].rangeNum = 1;

            nri::PipelineLayoutDesc layoutDesc{};
            layoutDesc.descriptorSets = sets;
            layoutDesc.descriptorSetNum = 2;
            layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

            RHIPipelineLayout layout;
            RENDER_CHECK(layout.Init(layoutDesc), "Init compute pipeline layout");

            RHIPipelineCache pipeCache;
            RHIComputePipelineDesc pdesc{};
            pdesc.Layout = &layout;
            pdesc.ComputeShader = compiled.Bytecode;
            nri::Pipeline* pipe = pipeCache.GetOrCreateComputePipeline(pdesc);
            RENDER_CHECK(pipe != nullptr, "Init compute pipeline");

            RHIBuffer storageBuf, readbackBuf;
            RENDER_CHECK(storageBuf.Init(RHIBufferDesc::Structured(3, sizeof(glm::vec4), true, RHIMemoryLocation::Device, "BCnOut")),
                         "Init storage buffer");
            RHIBufferDesc rbDesc{};
            rbDesc.Size = 3 * sizeof(glm::vec4);
            rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "BCnReadback";
            RENDER_CHECK(readbackBuf.Init(rbDesc), "Init readback buffer");

            RHISampler sampler;
            RENDER_CHECK(sampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge)), "Create sampler");

            RHIDescriptorPool pool;
            RHIDescriptorPoolDesc poolDesc{};
            poolDesc.MaxDescriptorSets = 4;
            poolDesc.MaxTextures = 8;
            poolDesc.MaxSamplers = 4;
            poolDesc.MaxStorageStructuredBuffers = 4;
            RENDER_CHECK(pool.Init(poolDesc), "Init descriptor pool");

            nri::DescriptorSet* texSet = pool.AllocateDescriptorSet(layout, 0);
            nri::DescriptorSet* uavSet = pool.AllocateDescriptorSet(layout, 1);
            RENDER_CHECK(texSet != nullptr && uavSet != nullptr &&
                         pool.UpdateTexture(texSet, 0, 0, bc5Tex->GetSRV()) &&
                         pool.UpdateTexture(texSet, 0, 1, bc7Tex->GetSRV()) &&
                         pool.UpdateTexture(texSet, 0, 2, rgba16Tex->GetSRV()) &&
                         pool.UpdateSampler(texSet, 1, 0, sampler.GetNative()) &&
                         pool.UpdateStructuredBuffer(uavSet, 0, 0, storageBuf.GetUAV()),
                         "Allocate & populate compute descriptor sets");

            RHICommandBuffer cmd;
            RENDER_CHECK(cmd.Init() && cmd.Begin(), "Begin compute command");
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
            cmd.CopyBuffer(*readbackBuf.GetNative(), 0, *storageBuf.GetNative(), 0, 3 * sizeof(glm::vec4));
            RENDER_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Submit & wait compute verify");

            const auto* out = static_cast<const glm::vec4*>(readbackBuf.Map(0, 3 * sizeof(glm::vec4)));
            RENDER_CHECK(out != nullptr, "Map readback buffer");
            const float expectedZ = std::sqrt((std::max)(0.0f, 1.0f - 0.6f * 0.6f - (-0.2f) * (-0.2f)));
            if (!Near(out[0], glm::vec4(0.6f, -0.2f, expectedZ, 1.0f), 0.02f) ||
                !Near(out[1], glm::vec4(64.0f / 255.0f, 192.0f / 255.0f, 128.0f / 255.0f, 220.0f / 255.0f), 0.02f) ||
                !Near(out[2], glm::vec4(2.5f, 0.5f, 4.0f, 1.0f), 0.01f)) {
                std::cerr << "  Readback out[0]=(" << out[0].x << "," << out[0].y << "," << out[0].z << "," << out[0].w << ")"
                          << " out[1]=(" << out[1].x << "," << out[1].y << "," << out[1].z << "," << out[1].w << ")"
                          << " out[2]=(" << out[2].x << "," << out[2].y << "," << out[2].z << "," << out[2].w << ")\n";
            }
            RENDER_CHECK(Near(out[0], glm::vec4(0.6f, -0.2f, expectedZ, 1.0f), 0.02f),
                         "GPU BC5_UNORM normal RG->XYZ matches ForwardPBR reference");
            RENDER_CHECK(Near(out[1], glm::vec4(64.0f / 255.0f, 192.0f / 255.0f, 128.0f / 255.0f, 220.0f / 255.0f), 0.02f),
                         "GPU BC7_UNORM sampled color matches encoded RGBA");
            RENDER_CHECK(Near(out[2], glm::vec4(2.5f, 0.5f, 4.0f, 1.0f), 0.01f),
                         "GPU RGBA16_FLOAT HDR sample matches authored radiance");
            readbackBuf.Unmap();
        }

        ImageTextureCache::Clear();
        RENDER_CHECK(GetRHIValidationErrorCount() == 0 && device.Shutdown(),
                     "Clean RHI shutdown with 0 NRI validation errors");
        return true;
    }

    bool TestOpenGL() {
        using namespace Axle::RenderTests;
        WindowProps props;
        props.Title = "M21-B2.1 GL BCn Upload & Decode Parity";
        props.Width = 64;
        props.Height = 64;
        props.Maximized = false;
        props.GraphicsBackend = GraphicsAPI::OpenGL;
        Window window(props);
        RENDER_CHECK(RenderCommand::Init(reinterpret_cast<GLProcAddressFn>(glfwGetProcAddress)), "Init OpenGL context");

        const uint8_t nxU8 = static_cast<uint8_t>(std::lround((0.6f * 0.5f + 0.5f) * 255.0f));
        const uint8_t nyU8 = static_cast<uint8_t>(std::lround((-0.2f * 0.5f + 0.5f) * 255.0f));

        const auto bc5Src = WrapImageSource("gl_bc5",
            MakeSolidBCnImage(CookedPixelFormat::BC5_UNORM, 16, 16, MakeSolidBC5Block(nxU8, nyU8)));
        const auto bc7Src = WrapImageSource("gl_bc7",
            MakeSolidBCnImage(CookedPixelFormat::BC7_UNORM, 16, 16, MakeSolidBC7Block(64, 192, 128, 220)));
        const auto bc1Src = WrapImageSource("gl_bc1",
            MakeSolidBCnImage(CookedPixelFormat::BC1_UNORM, 16, 16, MakeSolidBC1Block(200, 100, 50)));
        const auto bc3Src = WrapImageSource("gl_bc3",
            MakeSolidBCnImage(CookedPixelFormat::BC3_SRGB, 16, 16, MakeSolidBC3Block(128, 128, 128, 200)));
        const auto bc4Src = WrapImageSource("gl_bc4",
            MakeSolidBCnImage(CookedPixelFormat::BC4_UNORM, 16, 16, MakeSolidAlphaBlock(192)));
        const auto hdrSrc = WrapImageSource("gl_rgba16f",
            MakeSolidRGBA16FImage(8, 8, 2.5f, 0.5f, 4.0f, 1.0f, true));

        // 1. Hardware compressed upload path (when driver supports extensions) + software AxleBCnDecode fallback path
        for (bool forceSW : { false, true }) {
            ImageTextureCache::SetForceGLSoftwareBCnDecode(forceSW);
            auto t1 = ImageTextureCache::GetGL(bc1Src);
            auto t3 = ImageTextureCache::GetGL(bc3Src);
            auto t4 = ImageTextureCache::GetGL(bc4Src);
            auto t5 = ImageTextureCache::GetGL(bc5Src);
            auto t7 = ImageTextureCache::GetGL(bc7Src);
            auto th = ImageTextureCache::GetGL(hdrSrc);
            RENDER_CHECK(t1 && t3 && t4 && t5 && t7 && th, "All BCn + RGBA16F uploaded on GL path");
        }
        ImageTextureCache::SetForceGLSoftwareBCnDecode(false);

        // 2. Compile tiny GL fullscreen sampler using exact Checkerboard.frag RG -> XYZ formula & readback FBO pixels
        const char* vsSrc = R"(
#version 450 core
out vec2 v_UV;
void main() {
    vec2 p = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);
    v_UV = p * 0.5 + 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)";
        const char* fsSrc = R"(
#version 450 core
layout(location = 0) out vec4 o_Color;
uniform sampler2D u_Tex;
uniform int u_Mode; // 0 = RG->XYZ normal, 1 = raw sample
in vec2 v_UV;
void main() {
    vec4 s = texture(u_Tex, v_UV);
    if (u_Mode == 0) {
        vec2 xy = s.rg * 2.0 - 1.0;
        float z = sqrt(clamp(1.0 - dot(xy, xy), 0.0, 1.0));
        o_Color = vec4(normalize(vec3(xy, max(z, 1e-4))), 1.0);
    } else {
        o_Color = s;
    }
}
)";
        auto compileShader = [](GLenum type, const char* src) -> GLuint {
            GLuint id = glCreateShader(type);
            glShaderSource(id, 1, &src, nullptr);
            glCompileShader(id);
            return id;
        };
        GLuint vs = compileShader(GL_VERTEX_SHADER, vsSrc);
        GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsSrc);
        GLuint prog = glCreateProgram();
        glAttachShader(prog, vs);
        glAttachShader(prog, fs);
        glLinkProgram(prog);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint linked = 0;
        glGetProgramiv(prog, GL_LINK_STATUS, &linked);
        RENDER_CHECK(linked == GL_TRUE, "GL test program linked");

        GLuint vao = 0;
        glCreateVertexArrays(1, &vao);
        GLuint fbo = 0, rboTex = 0;
        glCreateFramebuffers(1, &fbo);
        glCreateTextures(GL_TEXTURE_2D, 1, &rboTex);
        glBindTexture(GL_TEXTURE_2D, rboTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 4, 4, 0, GL_RGBA, GL_FLOAT, nullptr);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rboTex, 0);
        RENDER_CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "GL RGBA32F FBO complete");

        auto sampleTexGL = [&](const std::shared_ptr<Texture2D>& tex, int mode) -> glm::vec4 {
            glViewport(0, 0, 4, 4);
            glUseProgram(prog);
            glBindVertexArray(vao);
            glUniform1i(glGetUniformLocation(prog, "u_Mode"), mode);
            glUniform1i(glGetUniformLocation(prog, "u_Tex"), 0);
            tex->Bind(0);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glm::vec4 pixel{};
            glReadPixels(1, 1, 1, 1, GL_RGBA, GL_FLOAT, &pixel);
            return pixel;
        };

        const float expectedZ = std::sqrt((std::max)(0.0f, 1.0f - 0.6f * 0.6f - (-0.2f) * (-0.2f)));
        for (bool forceSW : { false, true }) {
            ImageTextureCache::SetForceGLSoftwareBCnDecode(forceSW);
            const glm::vec4 normPx = sampleTexGL(ImageTextureCache::GetGL(bc5Src), 0);
            const glm::vec4 bc7Px = sampleTexGL(ImageTextureCache::GetGL(bc7Src), 1);
            const glm::vec4 hdrPx = sampleTexGL(ImageTextureCache::GetGL(hdrSrc), 1);
            RENDER_CHECK(Near(normPx, glm::vec4(0.6f, -0.2f, expectedZ, 1.0f), 0.02f),
                         "GL BC5 normal RG->XYZ matches ForwardPBR reference");
            RENDER_CHECK(Near(bc7Px, glm::vec4(64.0f / 255.0f, 192.0f / 255.0f, 128.0f / 255.0f, 220.0f / 255.0f), 0.02f),
                         "GL BC7 sampled color matches authored RGBA");
            RENDER_CHECK(Near(hdrPx, glm::vec4(2.5f, 0.5f, 4.0f, 1.0f), 0.01f),
                         "GL RGBA16_FLOAT HDR sample matches authored radiance");
        }
        ImageTextureCache::SetForceGLSoftwareBCnDecode(false);

        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteTextures(1, &rboTex);
        glDeleteFramebuffers(1, &fbo);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(prog);
        ImageTextureCache::Clear();
        RENDER_CHECK(glGetError() == GL_NO_ERROR, "Zero GL errors during BCn + RGBA16F test");
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Axle::RenderTests::ConfigureFailureReporting();
    Axle::Log::Init();

    if (argc < 2) {
        std::cerr << "Usage: AxleBCnRuntimeUploadTests <cpu|dx12|vulkan|opengl>\n";
        return 2;
    }

    const std::string mode = argv[1];
    bool ok = false;
    if (mode == "cpu") {
        ok = TestCPU();
    } else if (mode == "dx12") {
        ok = TestNativeBackend(RHIType::Direct3D12);
    } else if (mode == "vulkan") {
        ok = TestNativeBackend(RHIType::Vulkan);
    } else if (mode == "opengl") {
        ok = TestOpenGL();
    } else {
        std::cerr << "Unknown test mode: " << mode << "\n";
        return 2;
    }

    std::cout << "BCnRuntimeUpload[" << mode << "] " << (ok ? "PASS" : "FAIL") << "\n";
    return ok ? 0 : 1;
}
