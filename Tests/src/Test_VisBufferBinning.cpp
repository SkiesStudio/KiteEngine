#include <Kite/AssetSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VisBufferBinningData.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/VisibilityBufferPass.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHITransform.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#define VBIN_CHECK(cond, msg)                                                                  \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    float HalfToFloat(uint16_t h) {
        const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16u;
        uint32_t exp = (h >> 10u) & 0x1Fu;
        uint32_t mant = h & 0x3FFu;
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) bits = sign;
            else {
                exp = 1u;
                while ((mant & 0x400u) == 0u) { mant <<= 1u; --exp; }
                mant &= 0x3FFu;
                bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
            }
        } else if (exp == 31u) {
            bits = sign | 0x7F800000u | (mant << 13u);
        } else {
            bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
        }
        float out = 0.0f;
        std::memcpy(&out, &bits, sizeof(float));
        return out;
    }

    std::vector<glm::vec4> ReadbackRGBA16F(RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResourceStorage) {
        auto& device = RHIDevice::Get();
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        if (!w || !h) return {};
        const uint32_t rawRow = w * 8u;
        const uint32_t align = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (rawRow + align - 1u) & ~(align - 1u);
        RHIBufferDesc desc{};
        desc.Size = static_cast<uint64_t>(rowPitch) * h;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(desc) || !cmd.Init() || !cmd.Begin()) return {};
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return {};
        std::vector<glm::vec4> pixels(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint16_t*>(mapped + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                pixels[static_cast<size_t>(y) * w + x] = glm::vec4(
                    HalfToFloat(row[x * 4u + 0u]),
                    HalfToFloat(row[x * 4u + 1u]),
                    HalfToFloat(row[x * 4u + 2u]),
                    HalfToFloat(row[x * 4u + 3u]));
            }
        }
        rb.Unmap();
        return pixels;
    }

    template <typename PixelFn>
    std::shared_ptr<RHITexture> CreateUploadedRGBA8Texture(uint32_t size,
                                                           const char* name,
                                                           PixelFn&& pixelFn) {
        auto& device = RHIDevice::Get();
        RHITextureDesc desc{};
        desc.Width = size;
        desc.Height = size;
        desc.MipLevels = 1u;
        desc.Format = RHITextureFormat::RGBA8_UNORM;
        desc.Usage = RHITextureUsage::ShaderResource;
        desc.DebugName = name;
        auto tex = std::make_shared<RHITexture>();
        if (!tex->Init(desc)) return nullptr;

        const uint32_t rowAlign = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rp = (size * 4u + rowAlign - 1u) & ~(rowAlign - 1u);
        std::vector<uint8_t> stagingData(static_cast<size_t>(rp) * size, 0u);
        for (uint32_t y = 0u; y < size; ++y) {
            uint8_t* dstRow = stagingData.data() + static_cast<size_t>(y) * rp;
            for (uint32_t x = 0u; x < size; ++x) {
                const std::array<uint8_t, 4> c = pixelFn(x, y);
                dstRow[x * 4u + 0u] = c[0];
                dstRow[x * 4u + 1u] = c[1];
                dstRow[x * 4u + 2u] = c[2];
                dstRow[x * 4u + 3u] = c[3];
            }
        }

        RHIBufferDesc uploadDesc{};
        uploadDesc.Size = static_cast<uint64_t>(rp) * size;
        uploadDesc.MemoryLocation = RHIMemoryLocation::HostUpload;
        uploadDesc.DebugName = "VisBinTexUpload";
        RHIBuffer uploadBuf;
        RHICommandBuffer cmd;
        if (!uploadBuf.Init(uploadDesc, stagingData.data()) || !cmd.Init() || !cmd.Begin()) {
            return nullptr;
        }
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::CopyDest);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(size);
        region.height = static_cast<nri::Dim_t>(size);
        region.depth = 1;
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rp;
        layout.slicePitch = static_cast<uint64_t>(rp) * size;
        cmd.UploadBufferToTexture(*tex->GetNative(), region, *uploadBuf.GetNative(), layout);
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::CopyDest, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            return nullptr;
        }
        return tex;
    }

    std::shared_ptr<RHIMesh> CreateQuadMesh(const std::string& name, float minX, float maxX, float minY, float maxY, float z) {
        RHIRawMeshLODInput inp{};
        inp.Positions = {
            { minX, minY, z },
            { maxX, minY, z },
            { maxX, maxY, z },
            { minX, maxY, z }
        };
        inp.Normals = {
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 1.0f }
        };
        inp.UVs = {
            { 0.0f, 0.0f },
            { 2.0f, 0.0f },
            { 2.0f, 2.0f },
            { 0.0f, 2.0f }
        };
        inp.Indices = { 0u, 1u, 2u, 0u, 2u, 3u };
        return RHIMesh::CreateFromRawWithLODs({ inp }, glm::vec4(1.0f), name);
    }

    GPUInstanceData MakeQuadInstance(uint32_t entityId,
                                     const glm::mat4& world,
                                     const ArenaGeometryHandle& geo,
                                     const glm::vec3& bMin,
                                     const glm::vec3& bMax) {
        GPUInstanceData inst{};
        PackMatrixColumns(world, inst.WorldCol0, inst.WorldCol1, inst.WorldCol2, inst.WorldCol3);
        PackMatrixColumns(world, inst.PrevWorldCol0, inst.PrevWorldCol1, inst.PrevWorldCol2, inst.PrevWorldCol3);
        const glm::vec3 c = glm::vec3(world * glm::vec4(0.5f * (bMin + bMax), 1.0f));
        inst.WorldBoundsSphere = glm::vec4(c, 0.5f * glm::length(bMax - bMin));
        inst.LocalBoundsMinAndScale = glm::vec4(bMin, 1.0f);
        inst.LocalBoundsMaxAndPad = glm::vec4(bMax, 0.0f);
        inst.IdentityAndGeneration = { entityId, entityId, 0u, static_cast<uint32_t>(geo.GeometryGeneration & 0xFFFFFFFFull) };
        inst.ArenaOffsets = {
            static_cast<uint32_t>(geo.VertexByteOffset),
            static_cast<uint32_t>(geo.IndexByteOffset),
            0u,
            static_cast<uint32_t>(geo.LODRecordByteOffset)
        };
        inst.MaterialAndFlags = {
            0u,
            PackLODSurfaceCull(1u, 0u, SurfaceType::Opaque, CullMode::None),
            kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident,
            kGPUPipelineBucketOpaqueCullBack
        };
        inst.PrimaryGeometryAndMatGen = {
            geo.BaseIndex, geo.IndexCount, static_cast<uint32_t>(geo.BaseVertex), 1u
        };
        return inst;
    }

    float MaxImageDiffRGBA(const std::vector<glm::vec4>& a, const std::vector<glm::vec4>& b, uint32_t* outDiffCount = nullptr) {
        if (a.size() != b.size()) {
            if (outDiffCount) *outDiffCount = static_cast<uint32_t>(std::max(a.size(), b.size()));
            return 1e9f;
        }
        float maxD = 0.0f;
        uint32_t diffs = 0u;
        for (size_t i = 0u; i < a.size(); ++i) {
            float d = 0.0f;
            for (int c = 0; c < 4; ++c) {
                d = std::max(d, std::abs(a[i][c] - b[i][c]));
            }
            if (d > 1e-3f) {
                ++diffs;
            }
            maxD = std::max(maxD, d);
        }
        if (outDiffCount) *outDiffCount = diffs;
        return maxD;
    }

    bool RunCPUTests() {
        // 1. Verify byte-locked struct contracts & bounded permutation cap
        VBIN_CHECK(sizeof(VisBinConstants) == 32, "VisBinConstants size must be 32 bytes");
        VBIN_CHECK(sizeof(VisBinDispatchArg) == 16, "VisBinDispatchArg size must be 16 bytes");
        VBIN_CHECK(sizeof(VisResolveBinPushConstants) == 16, "VisResolveBinPushConstants size must be 16 bytes");
        VBIN_CHECK(sizeof(VisBinTelemetry) == 64, "VisBinTelemetry size must be 64 bytes");
        VBIN_CHECK(kVisBinFamilyCount == 4u && kVisBinGenericSlot == 4u &&
                   kVisBinTotalDispatchSlots == 5u && kVisBinMaxShaderPermutations == 5u,
                   "Bounded binning slot/permutation constants mismatch");

        // 2. Material family classification & permutation invariance (`C23-16.1`)
        {
            const uint32_t solidMeta = PackBindlessMaterialMeta(0u, 3u, kVisMaterialFlagBuiltInOpaque);
            const uint32_t vertSolidMeta = PackBindlessMaterialMeta(0u, 4u, kVisMaterialFlagBuiltInOpaque);
            const uint32_t procMeta0 = PackBindlessMaterialMeta(0u, 0u, kVisMaterialFlagBuiltInOpaque);
            const uint32_t procMeta1 = PackBindlessMaterialMeta(0u, 1u, kVisMaterialFlagBuiltInOpaque);
            const uint32_t procMeta2 = PackBindlessMaterialMeta(0u, 2u, kVisMaterialFlagBuiltInOpaque);
            const uint32_t texPBRMeta = PackBindlessMaterialMeta(0u, 5u, kVisMaterialFlagHasAlbedoTex | kVisMaterialFlagHasNormalTex);
            const uint32_t packedORMMeta = PackBindlessMaterialMeta(0u, 6u, kVisMaterialFlagHasAlbedoTex | kVisMaterialFlagPackedORM);

            VBIN_CHECK(ClassifyVisMaterialFamilyCPU(0u, solidMeta) == VisMaterialFamily::SolidColorPBR,
                       "Mode 3 solid expected SolidColorPBR");
            VBIN_CHECK(ClassifyVisMaterialFamilyCPU(0u, vertSolidMeta) == VisMaterialFamily::SolidColorPBR,
                       "Mode 4 solid expected SolidColorPBR");
            VBIN_CHECK(ClassifyVisMaterialFamilyCPU(0u, procMeta0) == VisMaterialFamily::ProceduralPatternPBR &&
                       ClassifyVisMaterialFamilyCPU(0u, procMeta1) == VisMaterialFamily::ProceduralPatternPBR &&
                       ClassifyVisMaterialFamilyCPU(0u, procMeta2) == VisMaterialFamily::ProceduralPatternPBR,
                       "Modes 0..2 procedural without textures expected ProceduralPatternPBR");
            VBIN_CHECK(ClassifyVisMaterialFamilyCPU(0u, texPBRMeta) == VisMaterialFamily::StandardTexturedPBR,
                       "Mode 5 expected StandardTexturedPBR");
            VBIN_CHECK(ClassifyVisMaterialFamilyCPU(0u, packedORMMeta) == VisMaterialFamily::PackedORMTexturedPBR,
                       "Mode 6 expected PackedORMTexturedPBR");

            // Negative / GenericFallback gates:
            VBIN_CHECK(ClassifyVisMaterialFamilyCPU(kVisMaterialFlagMaterialGraph, solidMeta) == VisMaterialFamily::GenericFallback,
                       "MaterialGraph flag must route to GenericFallback");
            VBIN_CHECK(ClassifyVisMaterialFamilyCPU(kVisMaterialFlagMaterialGraph, packedORMMeta) == VisMaterialFamily::GenericFallback,
                       "MaterialGraph + Mode 6 must route to GenericFallback");
            VBIN_CHECK(ClassifyVisMaterialFamilyCPU(kVisMaterialFlagHasNormalTex, procMeta0) == VisMaterialFamily::GenericFallback,
                       "Procedural mode with normal map flag must route to GenericFallback");
            VBIN_CHECK(ClassifyVisMaterialFamilyCPU(0u, PackBindlessMaterialMeta(0u, 7u, 0u)) == VisMaterialFamily::GenericFallback,
                       "Unknown shading mode must route to GenericFallback");
        }

        // 3. DXIL & SPIR-V compile + root signature check for binning & all 5 resolve permutations (`C23-16.1`, `C23-16.2`)
        {
            auto& compiler = RHIShaderCompiler::Get();
            VBIN_CHECK(compiler.Init(), "RHIShaderCompiler::Init failed");
            FileSystem::SetAssetDirectory(std::filesystem::path(KITE_TEST_WORKSPACE_DIR));
            const std::filesystem::path shaderDir = std::filesystem::path(KITE_SHADER_DIR);
            const std::filesystem::path binPath = shaderDir / "VisBufferBinning.hlsl";
            const std::filesystem::path resPath = shaderDir / "VisBufferResolve.hlsl";
            const std::string binSrc = FileSystem::ReadTextFile(binPath);
            const std::string resSrc = FileSystem::ReadTextFile(resPath);
            VBIN_CHECK(!binSrc.empty() && !resSrc.empty(), "Failed reading VisBufferBinning/Resolve HLSL sources");

            for (const auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                for (const char* entry : { "CSBinClear", "CSBinClassify", "CSBinFinalize" }) {
                    RHIShaderCompileDesc cd{};
                    cd.Source = binSrc;
                    cd.SourcePath = binPath.string();
                    cd.IncludeDirs = { shaderDir.string() };
                    cd.EntryPoint = entry;
                    cd.Stage = RHIShaderStage::Compute;
                    cd.Format = fmt;
                    cd.ShaderModel = "6_0";
                    cd.HLSLVersion = "2021";
                    const auto res = compiler.Compile(cd);
                    VBIN_CHECK(res.Success && res.Bytecode.IsValid(),
                               std::string("VisBufferBinning compile failed (") + entry + "): " + res.ErrorMessage);
                    const auto val = ValidateM23PipelineRootSignature(res.Reflection.BuildPipelineLayoutDesc(0u),
                                                                      M23PipelineFamily::VisibilityResolveCompute);
                    VBIN_CHECK(val.Valid && val.RootDwords < 64u,
                               std::string("VisBufferBinning root validation failed (") + entry + "): " + val.Diagnostic);
                }

                // Generic + 4 specialized resolve permutations = kVisBinMaxShaderPermutations (5)
                for (int fam = -1; fam < static_cast<int>(kVisBinFamilyCount); ++fam) {
                    RHIShaderCompileDesc cd{};
                    cd.Source = resSrc;
                    cd.SourcePath = resPath.string();
                    cd.IncludeDirs = { shaderDir.string() };
                    cd.EntryPoint = "CSMain";
                    cd.Stage = RHIShaderStage::Compute;
                    cd.Format = fmt;
                    cd.ShaderModel = "6_0";
                    cd.HLSLVersion = "2021";
                    cd.Macros.push_back({ "KITE_BINDLESS_CUBE_CAPACITY", "8" });
                    cd.Macros.push_back({ "KITE_VIS_WAVE_FAST_PATH", "1" });
                    if (fam >= 0) {
                        cd.Macros.push_back({ "KITE_VIS_FIXED_FAMILY", std::to_string(fam) });
                    }
                    const auto res = compiler.Compile(cd);
                    VBIN_CHECK(res.Success && res.Bytecode.IsValid(),
                               "VisBufferResolve permutation compile failed (fam=" + std::to_string(fam) + "): " + res.ErrorMessage);
                    const auto val = ValidateM23PipelineRootSignature(res.Reflection.BuildPipelineLayoutDesc(0u),
                                                                      M23PipelineFamily::VisibilityResolveCompute);
                    VBIN_CHECK(val.Valid && val.RootDwords < 64u,
                               "VisBufferResolve permutation root validation failed: " + val.Diagnostic);
                }
            }
        }

        std::cout << "PASS VisBufferBinning CPU\n";
        return true;
    }

    bool RunGPUTests(RHIType backend) {
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        auto& device = RHIDevice::Get();
        VBIN_CHECK(device.Init(devDesc), "RHIDevice::Init failed");
        VBIN_CHECK(RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed");
        VBIN_CHECK(RHIBindlessRegistry::Get().InitWithDesc({}), "RHIBindlessRegistry init failed");
        struct RhiGuard {
            RHIDevice& dev;
            ~RhiGuard() {
                dev.WaitIdle();
                RHIBindlessRegistry::Get().Shutdown();
                RHIMaterial::ReleaseDefaultTextures();
                RHIShaderCompiler::Get().Shutdown();
                dev.Shutdown();
            }
        } guard{ device };

        const uint32_t initialErrCount = GetRHIValidationErrorCount();
        const auto& caps = device.GetCapabilities();
        VBIN_CHECK(caps.SupportsWaveOpsCompute && caps.WaveLaneMinCount >= 4u,
                   "Expected WaveOps compute support on test GPU");

        auto& bindless = RHIBindlessRegistry::Get();

        // Upload real bindless textures for StandardTexturedPBR & PackedORMTexturedPBR
        auto albedoTex = CreateUploadedRGBA8Texture(16u, "BinTestAlbedo", [](uint32_t x, uint32_t y) -> std::array<uint8_t, 4> {
            const bool c = ((x / 4u + y / 4u) & 1u) != 0u;
            return c ? std::array<uint8_t, 4>{ 220u, 180u, 80u, 255u } : std::array<uint8_t, 4>{ 90u, 140u, 210u, 255u };
        });
        auto normalTex = CreateUploadedRGBA8Texture(16u, "BinTestNormal", [](uint32_t x, uint32_t y) -> std::array<uint8_t, 4> {
            const uint8_t nx = static_cast<uint8_t>(112u + (x & 3u) * 8u);
            const uint8_t ny = static_cast<uint8_t>(116u + (y & 3u) * 6u);
            return { nx, ny, 248u, 255u };
        });
        auto ormTex = CreateUploadedRGBA8Texture(16u, "BinTestORM", [](uint32_t x, uint32_t) -> std::array<uint8_t, 4> {
            const uint8_t rough = static_cast<uint8_t>(80u + (x % 8u) * 16u);
            const uint8_t metal = (x >= 8u) ? 200u : 25u;
            return { 230u, rough, metal, 255u };
        });
        VBIN_CHECK(albedoTex && normalTex && ormTex, "Failed uploading bindless test textures");
        const auto hAlbedo = bindless.RegisterTextureHandle(*albedoTex);
        const auto hNormal = bindless.RegisterTextureHandle(*normalTex);
        const auto hORM = bindless.RegisterTextureHandle(*ormTex);
        VBIN_CHECK(hAlbedo.IsValid() && hNormal.IsValid() && hORM.IsValid(), "Bindless texture registration failed");

        // Register 5 materials covering all 4 specialized families + MaterialGraph GenericFallback
        std::array<GPUBindlessMaterialRecord, 5> matRecs{};
        // [0] SolidColorPBR (mode 3, no textures)
        matRecs[0].BaseColor = { 0.85f, 0.25f, 0.20f, 1.0f };
        matRecs[0].SecondaryColor = { 0.10f, 0.04f, 0.02f, 0.5f };
        matRecs[0].PBRParams = { 0.35f, 0.15f, 1.0f, 1.0f };
        matRecs[0].UVAndCoat = { 1.0f, 1.0f, 0.0f, 0.0f };
        matRecs[0].TextureIndices1AndMeta = { 0u, 0u, PackBindlessMaterialMeta(0u, 3u, kVisMaterialFlagBuiltInOpaque), 1u };

        // [1] ProceduralPatternPBR (mode 0 checker, no textures)
        matRecs[1].BaseColor = { 0.20f, 0.72f, 0.35f, 1.0f };
        matRecs[1].SecondaryColor = { 0.65f, 0.85f, 0.35f, 1.0f };
        matRecs[1].PBRParams = { 0.55f, 0.05f, 1.0f, 1.0f };
        matRecs[1].UVAndCoat = { 4.0f, 4.0f, 0.0f, 0.0f };
        matRecs[1].TextureIndices1AndMeta = { 0u, 0u, PackBindlessMaterialMeta(0u, 0u, kVisMaterialFlagBuiltInOpaque), 1u };

        // [2] StandardTexturedPBR (mode 5 + albedo + normal + rough + metal)
        matRecs[2].BaseColor = { 1.0f, 0.92f, 0.88f, 1.0f };
        matRecs[2].PBRParams = { 0.6f, 0.4f, 1.0f, 0.85f };
        matRecs[2].UVAndCoat = { 2.0f, 2.0f, 0.0f, 0.0f };
        matRecs[2].TextureIndices0 = { hAlbedo.Index, hNormal.Index, RHIBindlessRegistry::FallbackHalfRoughnessIndex, RHIBindlessRegistry::FallbackBlackIndex };
        matRecs[2].TextureIndices1AndMeta = {
            RHIBindlessRegistry::FallbackWhiteIndex,
            RHIBindlessRegistry::FallbackBlackIndex,
            PackBindlessMaterialMeta(RHIBindlessRegistry::SamplerAniso16xIndex, 5u,
                                     kVisMaterialFlagHasAlbedoTex | kVisMaterialFlagHasNormalTex | kVisMaterialFlagHasRoughTex),
            1u
        };

        // [3] PackedORMTexturedPBR (mode 6 + albedo + normal + packed ORM)
        matRecs[3].BaseColor = { 0.90f, 0.95f, 1.0f, 1.0f };
        matRecs[3].PBRParams = { 0.85f, 1.0f, 1.0f, 0.75f };
        matRecs[3].UVAndCoat = { 2.0f, 2.0f, 0.0f, 0.0f };
        matRecs[3].TextureIndices0 = { hAlbedo.Index, hNormal.Index, hORM.Index, RHIBindlessRegistry::FallbackBlackIndex };
        matRecs[3].TextureIndices1AndMeta = {
            RHIBindlessRegistry::FallbackWhiteIndex,
            RHIBindlessRegistry::FallbackBlackIndex,
            PackBindlessMaterialMeta(RHIBindlessRegistry::SamplerAniso16xIndex, 6u,
                                     kVisMaterialFlagHasAlbedoTex | kVisMaterialFlagHasNormalTex | kVisMaterialFlagPackedORM),
            1u
        };

        // [4] GenericFallback (MaterialGraph)
        matRecs[4].BaseColor = { 0.75f, 0.45f, 0.90f, 1.0f };
        matRecs[4].PBRParams = { 0.25f, 0.85f, 1.0f, 1.0f };
        matRecs[4].UVAndCoat = { 1.0f, 1.0f, 0.0f, 0.0f };
        matRecs[4].TextureIndices1AndMeta = {
            0u, 0u,
            PackBindlessMaterialMeta(0u, 3u, kVisMaterialFlagBuiltInOpaque | kVisMaterialFlagMaterialGraph),
            1u
        };

        std::array<BindlessResourceHandle, 5> matHandles{};
        for (size_t i = 0u; i < 5u; ++i) {
            matHandles[i] = bindless.RegisterMaterialRecord(matRecs[i]);
            VBIN_CHECK(matHandles[i].IsValid(), "Failed registering bindless test material");
        }
        VBIN_CHECK(bindless.FlushMaterialHeap(), "Failed flushing material heap");

        VisibilityBufferPass visPass;
        VisibilityBufferPassDesc passDesc{};
        passDesc.FrameSlotCount = 3u;
        passDesc.MaxDrawRecords = 512u;
        passDesc.DebugName = "VisBinningTestPass";
        passDesc.EnableMaterialBinning = true;
        passDesc.BinningTileCapacity = 4096u;
        VBIN_CHECK(visPass.Init(passDesc), "VisibilityBufferPass::Init failed: " + visPass.GetDiagnostic());
        VBIN_CHECK(visPass.HasBinnedResolvePipelines(), "Expected active binned resolve pipelines: " + visPass.GetBinnedDiagnostic());
        VBIN_CHECK(visPass.GetSpecializedFamilyPipelineCount() == kVisBinFamilyCount,
                   "Expected exactly kVisBinFamilyCount specialized family PSOs");
        VBIN_CHECK(visPass.GetBinningLayoutValidation().Valid && visPass.GetBinningLayoutValidation().RootDwords < 64u,
                   "Binning layout validation failed: " + visPass.GetBinningLayoutValidation().Diagnostic);
        VBIN_CHECK(visPass.GetResolveLayoutValidation().Valid && visPass.GetResolveLayoutValidation().RootDwords < 64u,
                   "Resolve layout validation failed: " + visPass.GetResolveLayoutValidation().Diagnostic);

        UnifiedGeometryArena arena;
        UnifiedGeometryArenaDesc arenaDesc{};
        arenaDesc.InitialCapacityBytes = 2ull * 1024ull * 1024ull;
        arenaDesc.MaxCapacityBytes = 8ull * 1024ull * 1024ull;
        VBIN_CHECK(arena.Init(arenaDesc), "UnifiedGeometryArena::Init failed");

        auto quadMesh = CreateQuadMesh("BinTestQuad", -0.55f, 0.55f, -0.45f, 0.45f, 0.0f);
        auto quadView = quadMesh ? quadMesh->CaptureView() : nullptr;
        VBIN_CHECK(quadView && quadView->IsValid(), "Quad mesh creation failed");
        const ArenaGeometryHandle hQuad = arena.AdmitAssetGeneration({ 901ull, "BinTestQuad", quadView });
        VBIN_CHECK(hQuad.Valid, "Quad arena admission failed");

        // Build 5 screen-space-separated quads + central seam overlap at z=0 (+ sky borders)
        const std::array<glm::vec3, 5> patchOffsets = {
            glm::vec3(-0.92f,  0.62f, 0.00f), // top-left: SolidColorPBR
            glm::vec3( 0.92f,  0.62f, 0.00f), // top-right: ProceduralPatternPBR
            glm::vec3(-0.92f, -0.62f, 0.00f), // bottom-left: StandardTexturedPBR
            glm::vec3( 0.92f, -0.62f, 0.00f), // bottom-right: PackedORMTexturedPBR
            glm::vec3( 0.00f,  0.00f, 0.12f)  // center slightly forward overlapping edges: MaterialGraph
        };

        std::array<GPUInstanceData, 5> cpuInst{};
        for (size_t i = 0u; i < 5u; ++i) {
            cpuInst[i] = MakeQuadInstance(static_cast<uint32_t>(i + 1u),
                                          glm::translate(glm::mat4(1.0f), patchOffsets[i]),
                                          hQuad,
                                          { -0.55f, -0.45f, -0.05f },
                                          {  0.55f,  0.45f,  0.05f });
        }
        RHIBuffer instBuf;
        VBIN_CHECK(instBuf.Init(RHIBufferDesc::Structured(5u, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "BinTestInst"),
                                cpuInst.data()),
                   "Instance buffer init failed");

        auto makeDrawRecords = [&](const std::array<uint32_t, 4>& familyAssign) -> std::vector<VisDrawRecord> {
            std::vector<VisDrawRecord> recs(5u);
            for (uint32_t i = 0u; i < 4u; ++i) {
                const uint32_t mSlot = familyAssign[i];
                recs[i] = { i, 0xFFFFFFFFu, hQuad.BaseIndex, hQuad.BaseVertex, matHandles[mSlot].Index, 0u, i + 1u, 1u };
            }
            recs[4] = { 4u, 0xFFFFFFFFu, hQuad.BaseIndex, hQuad.BaseVertex, matHandles[4].Index, kVisMaterialFlagMaterialGraph, 5u, 1u };
            return recs;
        };

        // Non-multiple-of-8 resolution (`157x119` -> 20x15 = 300 tiles)
        constexpr uint32_t kW = 157u;
        constexpr uint32_t kH = 119u;
        constexpr uint32_t kTileX = (kW + kVisBinTileSize - 1u) / kVisBinTileSize;
        constexpr uint32_t kTileY = (kH + kVisBinTileSize - 1u) / kVisBinTileSize;
        constexpr uint32_t kTotalTiles = kTileX * kTileY;

        PerspectiveCamera cam(60.0f, float(kW) / float(kH), 0.1f, 30.0f);
        const glm::vec3 eye(0.0f, 0.0f, 3.2f);
        cam.SetViewMatrix(glm::lookAtRH(eye, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);
        const glm::mat4 vp = cam.GetProjectionMatrixZO() * cam.GetViewMatrix();
        const glm::mat4 proj = cam.GetProjectionMatrixZO();

        struct alignas(16) SceneCBData {
            glm::mat4 ViewProjection;
            glm::mat4 View;
            glm::mat4 Projection;
            glm::vec4 CameraPos;
            glm::vec4 Ambient;
            glm::vec4 SunDir;
            glm::vec4 SunCol;
        } sceneData{};
        sceneData.ViewProjection = vp;
        sceneData.View = cam.GetViewMatrix();
        sceneData.Projection = proj;
        sceneData.CameraPos = glm::vec4(eye, 1.0f);
        sceneData.Ambient = { 0.12f, 0.12f, 0.14f, 1.0f };
        sceneData.SunDir = glm::normalize(glm::vec4(0.35f, 0.7f, 0.6f, 0.0f));
        sceneData.SunCol = { 2.4f, 2.3f, 2.1f, 1.0f };
        RHIBuffer sceneCB;
        VBIN_CHECK(sceneCB.Init(RHIBufferDesc::Constant(sizeof(SceneCBData), RHIMemoryLocation::HostUpload, "BinSceneCB"), &sceneData),
                   "SceneCB init failed");

        RHITexture visTex, depthTex, hdrGeneric, hdrWave, hdrBinned, nrmGeneric, nrmBinned, matGeneric, matBinned;
        VBIN_CHECK(visTex.Init(RHITextureDesc::RenderTarget2D(kW, kH, kVisBufferFormat, "BinVisTex")) &&
                   depthTex.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "BinDepTex")) &&
                   hdrGeneric.Init(RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "BinHdrGen")) &&
                   hdrWave.Init(RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "BinHdrWave")) &&
                   hdrBinned.Init(RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "BinHdrBin")) &&
                   nrmGeneric.Init(RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "BinNrmGen")) &&
                   nrmBinned.Init(RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "BinNrmBin")) &&
                   matGeneric.Init(RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "BinMatGen")) &&
                   matBinned.Init(RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "BinMatBin")),
                   "Binning test textures init failed");

        auto rasterizeScene = [&](const std::vector<VisDrawRecord>& records) -> bool {
            VBIN_CHECK(visPass.PrepareDrawData(vp, eye, records, &instBuf), "PrepareDrawData failed");
            std::vector<VisRasterDrawItem> draws;
            draws.reserve(records.size());
            for (uint32_t i = 0u; i < records.size(); ++i) {
                draws.push_back({ hQuad.IndexCount, 1u, hQuad.BaseIndex, hQuad.BaseVertex, i, CullMode::None, false });
            }
            RenderGraph graph;
            VBIN_CHECK(visPass.DeclareRasterPass(graph, "VisRaster", visTex, depthTex, *arena.GetBuffer(), instBuf, true),
                       "DeclareRasterPass failed");
            VBIN_CHECK(graph.Compile(true), "Raster graph compile failed: " + graph.GetError());
            RHICommandBuffer cmd;
            VBIN_CHECK(cmd.Init() && cmd.Begin(), "Raster cmd begin failed");
            VBIN_CHECK(graph.BeginPass("VisRaster", cmd), "Raster BeginPass failed: " + graph.GetError());
            nri::AttachmentDesc col{};
            col.descriptor = visTex.GetRTV();
            col.loadOp = nri::LoadOp::CLEAR;
            col.storeOp = nri::StoreOp::STORE;
            col.clearValue.color.ui = { 0u, 0u, 0u, 0u };
            nri::AttachmentDesc dep{};
            dep.descriptor = depthTex.GetDSV();
            dep.loadOp = nri::LoadOp::CLEAR;
            dep.storeOp = nri::StoreOp::STORE;
            dep.clearValue.depthStencil.depth = 1.0f;
            nri::RenderingDesc rd{};
            rd.colors = &col;
            rd.colorNum = 1u;
            rd.depth = dep;
            cmd.BeginRendering(rd);
            VBIN_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                       visPass.RecordRasterDraws(cmd, nri::Format::D32_SFLOAT, draws, kW, kH),
                       "RecordRasterDraws failed");
            cmd.EndRendering();
            graph.EndRecording();
            VBIN_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Raster submit failed");
            visPass.StampCompletion(device.GetLastSubmittedToken());
            return true;
        };

        auto makeResolveInputs = [&](uint32_t recCount, RHITexture& outHdr, RHITexture* outNrm, RHITexture* outMat) {
            VisResolveDispatchInputs in{};
            in.ResolveConstants.ViewProjection = vp;
            in.ResolveConstants.PrevViewProjection = vp;
            in.ResolveConstants.Projection = proj;
            in.ResolveConstants.CameraPosAndHDR = glm::vec4(eye, 1.0f);
            in.ResolveConstants.ViewportParams = { float(kW), float(kH), 1.0f / float(kW), 1.0f / float(kH) };
            in.ResolveConstants.ConfigParams = { recCount, kVisResolveFlagWriteReceiverOutputs, 1u, 1u };
            in.VisBuffer = &visTex;
            in.SceneDepth = &depthTex;
            in.GeometryArena = arena.GetBuffer();
            in.Instances = &instBuf;
            in.OutHDRColor = &outHdr;
            in.OutReceiverNormal = outNrm;
            in.OutReceiverMaterial = outMat;
            in.SceneCBV = sceneCB.GetCBV();
            return in;
        };

        // =====================================================================
        // Subtest A: Multi-family Binned vs Generic vs Generic+Wave Parity + Telemetry (`157x119`)
        // =====================================================================
        const auto defaultRecords = makeDrawRecords({ 0u, 1u, 2u, 3u });
        VBIN_CHECK(rasterizeScene(defaultRecords), "Subtest A rasterize failed");

        auto runGeneric = [&](RHITexture& hdrOut, RHITexture* nrmOut, RHITexture* matOut, uint32_t modeFlags) -> bool {
            auto rIn = makeResolveInputs(static_cast<uint32_t>(defaultRecords.size()), hdrOut, nrmOut, matOut);
            rIn.HasBinModeFlagsOverride = true;
            rIn.BinModeFlagsOverride = modeFlags;
            if (modeFlags == kVisResolveBinFlagRecordWaveStats || modeFlags == 0u ||
                nrmOut != nullptr || matOut != nullptr) {
                rIn.ResolveConstants.ConfigParams.y = kVisResolveFlagWriteReceiverOutputs;
            } else {
                rIn.ResolveConstants.ConfigParams.y = 0u;
            }
            VBIN_CHECK(visPass.PrepareDrawData(vp, eye, defaultRecords, &instBuf), "PrepareDrawData failed");
            RenderGraph graph;
            VBIN_CHECK(visPass.DeclareResolvePass(graph, "VisResolveGen", rIn), "DeclareResolvePass failed");
            VBIN_CHECK(graph.Compile(true), "Resolve graph compile failed: " + graph.GetError());
            RHICommandBuffer cmd;
            VBIN_CHECK(cmd.Init() && cmd.Begin(), "Resolve cmd begin failed");
            VBIN_CHECK(graph.BeginPass("VisResolveGen", cmd) && visPass.RecordResolve(cmd, rIn, bindless),
                       "RecordResolve failed: " + graph.GetError());
            graph.EndRecording();
            VBIN_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Resolve submit failed");
            visPass.StampCompletion(device.GetLastSubmittedToken());
            return true;
        };

        auto runBinned = [&](const std::vector<VisDrawRecord>& records,
                             RHITexture& hdrOut, RHITexture& nrmOut, RHITexture& matOut,
                             uint32_t specCap, uint32_t tileCapOverride, uint32_t modeFlags,
                             VisBinTelemetry& outTelemetry) -> bool {
            auto rIn = makeResolveInputs(static_cast<uint32_t>(records.size()), hdrOut, &nrmOut, &matOut);
            VBIN_CHECK(visPass.PrepareDrawData(vp, eye, records, &instBuf), "PrepareDrawData failed");
            VBIN_CHECK(visPass.PrepareBinnedResolve(rIn, specCap, tileCapOverride, modeFlags),
                       "PrepareBinnedResolve failed: " + visPass.GetBinnedDiagnostic());
            RenderGraph graph;
            VBIN_CHECK(visPass.DeclareBinnedResolvePasses(graph, "VisBinClassify", "VisBinnedResolve", rIn),
                       "DeclareBinnedResolvePasses failed");
            VBIN_CHECK(graph.Compile(true), "Binned graph compile failed: " + graph.GetError());
            RHICommandBuffer cmd;
            VBIN_CHECK(cmd.Init() && cmd.Begin(), "Binned cmd begin failed");
            VBIN_CHECK(graph.BeginPass("VisBinClassify", cmd) && visPass.RecordBinClassify(cmd, rIn, bindless),
                       "RecordBinClassify failed: " + graph.GetError() + " | " + visPass.GetBinnedDiagnostic());
            VBIN_CHECK(graph.BeginPass("VisBinnedResolve", cmd) && visPass.RecordBinnedResolveDispatch(cmd, rIn, bindless),
                       "RecordBinnedResolveDispatch failed: " + graph.GetError() + " | " + visPass.GetBinnedDiagnostic());
            graph.EndRecording();
            VBIN_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Binned submit failed");
            VBIN_CHECK(visPass.ReadbackBinnedTelemetry(outTelemetry), "ReadbackBinnedTelemetry failed");
            visPass.StampCompletion(device.GetLastSubmittedToken());
            return true;
        };

        VBIN_CHECK(runGeneric(hdrGeneric, &nrmGeneric, &matGeneric, kVisResolveBinFlagRecordWaveStats),
                   "Generic baseline failed");
        uint32_t genOffFast = 0u, genOffSlow = 0u;
        VBIN_CHECK(visPass.ReadbackWaveTelemetry(genOffFast, genOffSlow), "ReadbackWaveTelemetry failed");
        VBIN_CHECK(genOffFast == 0u && genOffSlow > 0u, "Wave OFF mode must execute slow fallback only");

        VBIN_CHECK(runGeneric(hdrWave, nullptr, nullptr, kVisResolveBinFlagEnableWave | kVisResolveBinFlagRecordWaveStats),
                   "Generic WaveFastPath failed");
        uint32_t genOnFast = 0u, genOnSlow = 0u;
        VBIN_CHECK(visPass.ReadbackWaveTelemetry(genOnFast, genOnSlow), "ReadbackWaveTelemetry failed");
        VBIN_CHECK(genOnFast > 0u && genOnSlow > 0u, "Mixed 157x119 frame with Wave ON must record both fast & edge fallback executions");

        VisBinTelemetry baseTelem{};
        VBIN_CHECK(runBinned(defaultRecords, hdrBinned, nrmBinned, matBinned,
                             kVisBinDefaultTileCapacity, 0u,
                             kVisResolveBinFlagEnableWave | kVisResolveBinFlagRecordWaveStats,
                             baseTelem),
                   "Binned multi-family run failed");

        const auto pxHdrGen  = ReadbackRGBA16F(hdrGeneric);
        const auto pxHdrWave = ReadbackRGBA16F(hdrWave);
        const auto pxHdrBin  = ReadbackRGBA16F(hdrBinned);
        const auto pxNrmGen  = ReadbackRGBA16F(nrmGeneric);
        const auto pxNrmBin  = ReadbackRGBA16F(nrmBinned);
        const auto pxMatGen  = ReadbackRGBA16F(matGeneric);
        const auto pxMatBin  = ReadbackRGBA16F(matBinned);

        uint32_t diffCnt = 0u;
        const float waveDiff = MaxImageDiffRGBA(pxHdrGen, pxHdrWave, &diffCnt);
        VBIN_CHECK(waveDiff < 1e-3f, "Generic vs GenericWaveFastPath HDR mismatch: maxDiff=" + std::to_string(waveDiff));
        const float binHdrDiff = MaxImageDiffRGBA(pxHdrGen, pxHdrBin, &diffCnt);
        const float binNrmDiff = MaxImageDiffRGBA(pxNrmGen, pxNrmBin, &diffCnt);
        const float binMatDiff = MaxImageDiffRGBA(pxMatGen, pxMatBin, &diffCnt);
        VBIN_CHECK(binHdrDiff < 1e-3f && binNrmDiff < 1e-3f && binMatDiff < 1e-3f,
                   "Binned vs Generic parity mismatch: hdr=" + std::to_string(binHdrDiff) +
                   " nrm=" + std::to_string(binNrmDiff) + " mat=" + std::to_string(binMatDiff));

        VBIN_CHECK(baseTelem.TileCountX == kTileX && baseTelem.TileCountY == kTileY && baseTelem.TotalTiles == kTotalTiles,
                   "Unexpected binned tile dimensions");
        VBIN_CHECK(baseTelem.ActiveForegroundTiles + baseTelem.EmptySkyTiles == kTotalTiles,
                   "Tile conservation failed");
        VBIN_CHECK(baseTelem.EmptySkyTiles > 0u && baseTelem.HomogeneousTileCount > 0u && baseTelem.MixedFallbackTileCount > 0u,
                   "Expected sky, homogeneous, and mixed tiles in Subtest A");
        for (uint32_t s = 0u; s < kVisBinTotalDispatchSlots; ++s) {
            VBIN_CHECK(baseTelem.FamilyTileCounts[s] > 0u,
                       "Expected non-zero tile count for dispatch slot " + std::to_string(s));
        }
        VBIN_CHECK(baseTelem.OverflowTileCount == 0u && baseTelem.Flags == 0u,
                   "Unexpected overflow flags in default binning capacity test");
        VBIN_CHECK(baseTelem.WaveFastPathExecutions > 0u && baseTelem.WaveSlowFallbackExecutions > 0u,
                   "Expected both wave fast-path and edge/mixed slow fallback executions");

        // =====================================================================
        // Subtest B: Material Assignment Permutation Invariance
        // =====================================================================
        {
            const auto permRecords = makeDrawRecords({ 3u, 2u, 1u, 0u });
            VBIN_CHECK(rasterizeScene(permRecords), "Subtest B rasterize failed");
            VBIN_CHECK(runBinned(permRecords, hdrBinned, nrmBinned, matBinned,
                                 kVisBinDefaultTileCapacity, 0u,
                                 kVisResolveBinFlagEnableWave,
                                 baseTelem),
                       "Subtest B binned failed");
            for (uint32_t s = 0u; s < kVisBinTotalDispatchSlots; ++s) {
                VBIN_CHECK(baseTelem.FamilyTileCounts[s] > 0u,
                           "Expected non-zero tile count after material permutation in slot " + std::to_string(s));
            }
            // Compare against generic with same permuted materials
            auto rPermGen = makeResolveInputs(static_cast<uint32_t>(permRecords.size()), hdrGeneric, &nrmGeneric, &matGeneric);
            rPermGen.HasBinModeFlagsOverride = true;
            rPermGen.BinModeFlagsOverride = 0u;
            VBIN_CHECK(visPass.PrepareDrawData(vp, eye, permRecords, &instBuf), "Perm generic prepare failed");
            RenderGraph pGraph;
            VBIN_CHECK(visPass.DeclareResolvePass(pGraph, "PermGen", rPermGen) && pGraph.Compile(true), "PermGen compile failed");
            RHICommandBuffer pCmd;
            VBIN_CHECK(pCmd.Init() && pCmd.Begin() && pGraph.BeginPass("PermGen", pCmd) &&
                       visPass.RecordResolve(pCmd, rPermGen, bindless) &&
                       (pGraph.EndRecording(), true) && pCmd.End() && pCmd.Submit() && device.WaitIdle(),
                       "PermGen submit failed");
            visPass.StampCompletion(device.GetLastSubmittedToken());
            const float permDiff = MaxImageDiffRGBA(ReadbackRGBA16F(hdrGeneric), ReadbackRGBA16F(hdrBinned), &diffCnt);
            VBIN_CHECK(permDiff < 1e-3f, "Permuted material binned parity mismatch: " + std::to_string(permDiff));
        }

        // Restore default scene for overflow tests
        VBIN_CHECK(rasterizeScene(defaultRecords), "Overflow baseline rasterize failed");

        // =====================================================================
        // Subtest C: Specialized-Bin Cap Overflow -> Generic Spill (Zero Lost Pixels)
        // =====================================================================
        {
            VisBinTelemetry capTelem{};
            VBIN_CHECK(runBinned(defaultRecords, hdrBinned, nrmBinned, matBinned,
                                 /*specializedBinCap=*/1u, /*tileCapOverride=*/0u,
                                 kVisResolveBinFlagEnableWave, capTelem),
                       "Subtest C specialized cap overflow run failed");
            VBIN_CHECK(capTelem.OverflowTileCount > 0u &&
                       (capTelem.Flags & kVisBinTelemetryFlagGlobalFallback) == 0u &&
                       capTelem.FamilyTileCounts[kVisBinGenericSlot] > 0u,
                       "Expected specialized-bin spill to generic without global fallback");
            const float capDiff = MaxImageDiffRGBA(pxHdrGen, ReadbackRGBA16F(hdrBinned), &diffCnt);
            VBIN_CHECK(capDiff < 1e-3f, "Specialized overflow lost pixel parity: " + std::to_string(capDiff));
        }

        // =====================================================================
        // Subtest D: Global Tile-Buffer Capacity Overflow -> Full-Screen Fallback (Zero Lost Pixels)
        // =====================================================================
        {
            VisBinTelemetry globTelem{};
            VBIN_CHECK(runBinned(defaultRecords, hdrBinned, nrmBinned, matBinned,
                                 /*specializedBinCap=*/1u, /*tileCapOverride=*/2u,
                                 kVisResolveBinFlagEnableWave, globTelem),
                       "Subtest D global overflow fallback run failed");
            const uint32_t expectedFlags = kVisBinTelemetryFlagOverflow | kVisBinTelemetryFlagGlobalFallback;
            VBIN_CHECK((globTelem.Flags & expectedFlags) == expectedFlags,
                       "Expected GlobalFallback + Overflow flags when TotalTileCapacity < TotalTiles");
            const float globDiff = MaxImageDiffRGBA(pxHdrGen, ReadbackRGBA16F(hdrBinned), &diffCnt);
            VBIN_CHECK(globDiff < 1e-3f, "Global overflow full-screen fallback lost pixel parity: " + std::to_string(globDiff));
        }

        // =====================================================================
        // Subtest E: Fine-Grained Wave Divergence vs Pure Coherent Fast Path (64x64)
        // =====================================================================
        {
            constexpr uint32_t kDW = 64u, kDH = 64u;
            PerspectiveCamera camD(60.0f, 1.0f, 0.1f, 30.0f);
            camD.SetViewMatrix(glm::lookAtRH(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);
            const glm::mat4 vpD = camD.GetProjectionMatrixZO() * camD.GetViewMatrix();
            const glm::mat4 projD = camD.GetProjectionMatrixZO();

            // Big full-screen quad covering 100% of 64x64 pixels
            auto bigQuad = CreateQuadMesh("BigCoherentQuad", -3.0f, 3.0f, -3.0f, 3.0f, 0.0f);
            const ArenaGeometryHandle hBig = arena.AdmitAssetGeneration({ 902ull, "BigCoherentQuad", bigQuad->CaptureView() });
            // Narrow 2px-wide vertical strip quad (at z=0, visible width=3.696, so 2px ~ 0.1155 world units)
            auto stripQuad = CreateQuadMesh("StripDivQuad", 0.0f, 0.12f, -3.0f, 3.0f, 0.0f);
            const ArenaGeometryHandle hStrip = arena.AdmitAssetGeneration({ 903ull, "StripDivQuad", stripQuad->CaptureView() });
            VBIN_CHECK(hBig.Valid && hStrip.Valid, "Subtest E meshes failed arena admission");

            RHITexture dVis, dDep, dHdr0, dHdr1;
            VBIN_CHECK(dVis.Init(RHITextureDesc::RenderTarget2D(kDW, kDH, kVisBufferFormat, "DivVis")) &&
                       dDep.Init(RHITextureDesc::DepthStencil2D(kDW, kDH, RHITextureFormat::D32_FLOAT, "DivDep")) &&
                       dHdr0.Init(RHITextureDesc::StorageTexture2D(kDW, kDH, RHITextureFormat::RGBA16_FLOAT, "DivHdr0")) &&
                       dHdr1.Init(RHITextureDesc::StorageTexture2D(kDW, kDH, RHITextureFormat::RGBA16_FLOAT, "DivHdr1")),
                       "Subtest E textures failed");

            auto runWaveCase = [&](const std::vector<GPUInstanceData>& insts,
                                   const std::vector<VisDrawRecord>& recs,
                                   const std::vector<VisRasterDrawItem>& draws,
                                   uint32_t resolveFlags,
                                   RHITexture& outHdr) -> bool {
                RHIBuffer ib;
                VBIN_CHECK(ib.Init(RHIBufferDesc::Structured(insts.size(), sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "DivInst"),
                                   insts.data()),
                           "Subtest E instBuf failed");
                VBIN_CHECK(visPass.PrepareDrawData(vpD, eye, recs, &ib), "Subtest E prepare failed");
                RenderGraph graph;
                VBIN_CHECK(visPass.DeclareRasterPass(graph, "DivRas", dVis, dDep, *arena.GetBuffer(), ib, true), "DivRas declare failed");
                VisResolveDispatchInputs rIn{};
                rIn.ResolveConstants.ViewProjection = vpD;
                rIn.ResolveConstants.PrevViewProjection = vpD;
                rIn.ResolveConstants.Projection = projD;
                rIn.ResolveConstants.CameraPosAndHDR = glm::vec4(eye, 1.0f);
                rIn.ResolveConstants.ViewportParams = { float(kDW), float(kDH), 1.0f / float(kDW), 1.0f / float(kDH) };
                rIn.ResolveConstants.ConfigParams = { static_cast<uint32_t>(recs.size()), 0u, 1u, 1u };
                rIn.VisBuffer = &dVis;
                rIn.SceneDepth = &dDep;
                rIn.GeometryArena = arena.GetBuffer();
                rIn.Instances = &ib;
                rIn.OutHDRColor = &outHdr;
                rIn.SceneCBV = sceneCB.GetCBV();
                rIn.HasBinModeFlagsOverride = true;
                rIn.BinModeFlagsOverride = resolveFlags;
                VBIN_CHECK(visPass.DeclareResolvePass(graph, "DivRes", rIn) && graph.Compile(true),
                           "Subtest E resolve graph failed: " + graph.GetError());
                RHICommandBuffer cmd;
                VBIN_CHECK(cmd.Init() && cmd.Begin() && graph.BeginPass("DivRas", cmd), "Subtest E begin failed");
                nri::AttachmentDesc col{};
                col.descriptor = dVis.GetRTV();
                col.loadOp = nri::LoadOp::CLEAR;
                col.storeOp = nri::StoreOp::STORE;
                col.clearValue.color.ui = { 0u, 0u, 0u, 0u };
                nri::AttachmentDesc dep{};
                dep.descriptor = dDep.GetDSV();
                dep.loadOp = nri::LoadOp::CLEAR;
                dep.storeOp = nri::StoreOp::STORE;
                dep.clearValue.depthStencil.depth = 1.0f;
                nri::RenderingDesc rd{};
                rd.colors = &col;
                rd.colorNum = 1u;
                rd.depth = dep;
                cmd.BeginRendering(rd);
                VBIN_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                           visPass.RecordRasterDraws(cmd, nri::Format::D32_SFLOAT, draws, kDW, kDH),
                           "Subtest E raster draws failed");
                cmd.EndRendering();
                VBIN_CHECK(graph.BeginPass("DivRes", cmd) && visPass.RecordResolve(cmd, rIn, bindless),
                           "Subtest E RecordResolve failed");
                graph.EndRecording();
                VBIN_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Subtest E submit failed");
                visPass.StampCompletion(device.GetLastSubmittedToken());
                return true;
            };

            // E1: 100% single-material full-screen coverage -> 0 slow fallbacks, >0 fast path executions
            {
                const std::vector<GPUInstanceData> insts = {
                    MakeQuadInstance(501u, glm::mat4(1.0f), hBig, { -3.0f, -3.0f, -0.1f }, { 3.0f, 3.0f, 0.1f })
                };
                const std::vector<VisDrawRecord> recs = {
                    { 0u, 0xFFFFFFFFu, hBig.BaseIndex, hBig.BaseVertex, matHandles[0].Index, 0u, 1u, 1u }
                };
                const std::vector<VisRasterDrawItem> draws = {
                    { hBig.IndexCount, 1u, hBig.BaseIndex, hBig.BaseVertex, 0u, CullMode::None, false }
                };
                VBIN_CHECK(runWaveCase(insts, recs, draws, kVisResolveBinFlagEnableWave | kVisResolveBinFlagRecordWaveStats, dHdr0),
                           "Subtest E1 failed");
                uint32_t fCnt = 0u, sCnt = 0u;
                VBIN_CHECK(visPass.ReadbackWaveTelemetry(fCnt, sCnt), "Subtest E1 readback failed");
                VBIN_CHECK(fCnt > 0u && sCnt == 0u,
                           "Coherent 64x64 full-screen wave expected fCnt>0 & sCnt==0, got fast=" +
                           std::to_string(fCnt) + " slow=" + std::to_string(sCnt));
            }

            // E2: Alternating 2px vertical strips (materials 0 & 2) across 64x64 -> wave divergence fallback + exact parity
            {
                std::vector<GPUInstanceData> insts;
                std::vector<VisDrawRecord> recs;
                std::vector<VisRasterDrawItem> draws;
                constexpr uint32_t kStrips = 32u;
                for (uint32_t k = 0u; k < kStrips; ++k) {
                    const float xPos = -1.92f + float(k) * 0.12f;
                    insts.push_back(MakeQuadInstance(600u + k,
                                                     glm::translate(glm::mat4(1.0f), { xPos, 0.0f, 0.0f }),
                                                     hStrip, { 0.0f, -3.0f, -0.1f }, { 0.12f, 3.0f, 0.1f }));
                    const uint32_t matIdx = (k & 1u) ? matHandles[2].Index : matHandles[0].Index;
                    recs.push_back({ k, 0xFFFFFFFFu, hStrip.BaseIndex, hStrip.BaseVertex, matIdx, 0u, k + 1u, 1u });
                    draws.push_back({ hStrip.IndexCount, 1u, hStrip.BaseIndex, hStrip.BaseVertex, k, CullMode::None, false });
                }
                VBIN_CHECK(runWaveCase(insts, recs, draws, kVisResolveBinFlagRecordWaveStats, dHdr0), "Subtest E2 Wave OFF failed");
                VBIN_CHECK(runWaveCase(insts, recs, draws, kVisResolveBinFlagEnableWave | kVisResolveBinFlagRecordWaveStats, dHdr1),
                           "Subtest E2 Wave ON failed");
                uint32_t fCnt = 0u, sCnt = 0u;
                VBIN_CHECK(visPass.ReadbackWaveTelemetry(fCnt, sCnt), "Subtest E2 readback failed");
                VBIN_CHECK(sCnt > 0u, "Alternating 2px strip divergence must exercise wave slow fallback");
                const float divDiff = MaxImageDiffRGBA(ReadbackRGBA16F(dHdr0), ReadbackRGBA16F(dHdr1), &diffCnt);
                VBIN_CHECK(divDiff < 1e-3f, "Divergent wave parity mismatch: " + std::to_string(divDiff));
            }
        }

        // =====================================================================
        // Subtest F: 512x512 Controlled Micro-Benchmark Breakdown (Scorecard Telemetry)
        // =====================================================================
        {
            constexpr uint32_t kBW = 512u, kBH = 512u;
            RHITexture bVis, bDep, bHdr;
            VBIN_CHECK(bVis.Init(RHITextureDesc::RenderTarget2D(kBW, kBH, kVisBufferFormat, "BenchVis")) &&
                       bDep.Init(RHITextureDesc::DepthStencil2D(kBW, kBH, RHITextureFormat::D32_FLOAT, "BenchDep")) &&
                       bHdr.Init(RHITextureDesc::StorageTexture2D(kBW, kBH, RHITextureFormat::RGBA16_FLOAT, "BenchHdr")),
                       "Bench targets init failed");

            VBIN_CHECK(visPass.PrepareDrawData(vp, eye, defaultRecords, &instBuf), "Bench raster prepare failed");
            std::vector<VisRasterDrawItem> bDraws;
            for (uint32_t i = 0u; i < 5u; ++i) {
                bDraws.push_back({ hQuad.IndexCount, 1u, hQuad.BaseIndex, hQuad.BaseVertex, i, CullMode::None, false });
            }
            {
                RenderGraph rg;
                VBIN_CHECK(visPass.DeclareRasterPass(rg, "BenchRas", bVis, bDep, *arena.GetBuffer(), instBuf, true) && rg.Compile(true),
                           "Bench raster graph failed");
                RHICommandBuffer cmd;
                VBIN_CHECK(cmd.Init() && cmd.Begin() && rg.BeginPass("BenchRas", cmd), "Bench raster begin failed");
                nri::AttachmentDesc col{};
                col.descriptor = bVis.GetRTV();
                col.loadOp = nri::LoadOp::CLEAR;
                col.storeOp = nri::StoreOp::STORE;
                col.clearValue.color.ui = { 0u, 0u, 0u, 0u };
                nri::AttachmentDesc dep{};
                dep.descriptor = bDep.GetDSV();
                dep.loadOp = nri::LoadOp::CLEAR;
                dep.storeOp = nri::StoreOp::STORE;
                dep.clearValue.depthStencil.depth = 1.0f;
                nri::RenderingDesc rd{};
                rd.colors = &col;
                rd.colorNum = 1u;
                rd.depth = dep;
                cmd.BeginRendering(rd);
                VBIN_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                           visPass.RecordRasterDraws(cmd, nri::Format::D32_SFLOAT, bDraws, kBW, kBH),
                           "Bench raster record failed");
                cmd.EndRendering();
                rg.EndRecording();
                VBIN_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Bench raster submit failed");
                visPass.StampCompletion(device.GetLastSubmittedToken());
            }

            auto timeModeMs = [&](const char* label, bool useBinned, uint32_t waveFlags) -> double {
                constexpr int kWarmups = 3;
                constexpr int kIters = 15;
                double totalMs = 0.0;
                for (int it = 0; it < kWarmups + kIters; ++it) {
                    VisResolveDispatchInputs bIn{};
                    bIn.ResolveConstants.ViewProjection = vp;
                    bIn.ResolveConstants.PrevViewProjection = vp;
                    bIn.ResolveConstants.Projection = proj;
                    bIn.ResolveConstants.CameraPosAndHDR = glm::vec4(eye, 1.0f);
                    bIn.ResolveConstants.ViewportParams = { float(kBW), float(kBH), 1.0f / float(kBW), 1.0f / float(kBH) };
                    bIn.ResolveConstants.ConfigParams = { static_cast<uint32_t>(defaultRecords.size()), 0u, 1u, 1u };
                    bIn.VisBuffer = &bVis;
                    bIn.SceneDepth = &bDep;
                    bIn.GeometryArena = arena.GetBuffer();
                    bIn.Instances = &instBuf;
                    bIn.OutHDRColor = &bHdr;
                    bIn.SceneCBV = sceneCB.GetCBV();
                    bIn.HasBinModeFlagsOverride = !useBinned;
                    bIn.BinModeFlagsOverride = waveFlags;

                    if (!visPass.PrepareDrawData(vp, eye, defaultRecords, &instBuf)) return -1.0;
                    if (useBinned && !visPass.PrepareBinnedResolve(bIn, kVisBinDefaultTileCapacity, 0u, waveFlags)) return -1.0;
                    RenderGraph rg;
                    if (useBinned) {
                        if (!visPass.DeclareBinnedResolvePasses(rg, "BClass", "BRes", bIn)) return -1.0;
                    } else {
                        if (!visPass.DeclareResolvePass(rg, "GRes", bIn)) return -1.0;
                    }
                    if (!rg.Compile(true)) return -1.0;
                    RHICommandBuffer cmd;
                    if (!cmd.Init() || !cmd.Begin()) return -1.0;
                    if (useBinned) {
                        if (!rg.BeginPass("BClass", cmd) || !visPass.RecordBinClassify(cmd, bIn, bindless)) return -1.0;
                        if (!rg.BeginPass("BRes", cmd) || !visPass.RecordBinnedResolveDispatch(cmd, bIn, bindless)) return -1.0;
                    } else {
                        if (!rg.BeginPass("GRes", cmd) || !visPass.RecordResolve(cmd, bIn, bindless)) return -1.0;
                    }
                    rg.EndRecording();
                    const auto t0 = std::chrono::steady_clock::now();
                    if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return -1.0;
                    const auto t1 = std::chrono::steady_clock::now();
                    visPass.StampCompletion(device.GetLastSubmittedToken());
                    if (it >= kWarmups) {
                        totalMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
                    }
                }
                const double avg = totalMs / double(kIters);
                std::cout << "[VisBufferBinning][Benchmark " << (backend == RHIType::Direct3D12 ? "dx12" : "vulkan")
                          << "] " << label << ": " << avg << " ms\n";
                return avg;
            };

            const double msGen = timeModeMs("Generic (Wave OFF)", false, 0u);
            const double msWave = timeModeMs("Generic + WaveFastPath", false, kVisResolveBinFlagEnableWave);
            const double msBin = timeModeMs("TiledBinned + WaveFastPath", true, kVisResolveBinFlagEnableWave);
            VBIN_CHECK(msGen > 0.0 && msWave > 0.0 && msBin > 0.0, "Benchmark timing returned non-positive duration");
        }

        const uint32_t finalErrCount = GetRHIValidationErrorCount();
        VBIN_CHECK(finalErrCount == initialErrCount,
                   "RHI validation errors detected during VisBufferBinning GPU tests: " +
                   std::to_string(finalErrCount - initialErrCount));

        std::cout << "[VisBufferBinning] GPU tests PASSED on backend "
                  << (backend == RHIType::Direct3D12 ? "dx12" : "vulkan")
                  << " (validation errors: 0)\n";
        return true;
    }
} // namespace

int main(int argc, char** argv) {
    const std::string mode = (argc > 1) ? argv[1] : "cpu";
    if (mode == "cpu") {
        return RunCPUTests() ? 0 : 1;
    }
    if (mode == "dx12") {
        return RunGPUTests(RHI::RHIType::Direct3D12) ? 0 : 1;
    }
    if (mode == "vulkan") {
        return RunGPUTests(RHI::RHIType::Vulkan) ? 0 : 1;
    }
    std::cerr << "Unknown mode '" << mode << "'. Expected cpu, dx12, or vulkan.\n";
    return 1;
}
