#include <Axle/ClusteredLightData.hpp>
#include <Axle/ClusterLightCuller.hpp>
#include <Axle/GPUInstanceData.hpp>
#include <Axle/GPUInstanceStream.hpp>
#include <Axle/GeometryVisibilityPolicy.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/RenderGraph.hpp>
#include <Axle/RHISceneRenderer.hpp>
#include <Axle/RenderWorld.hpp>
#include <Axle/UnifiedGeometryArena.hpp>
#include <Axle/VisibilityBufferData.hpp>
#include <Axle/VisibilityBufferPass.hpp>
#include <Axle/RHI/RHIBindless.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIDiagnostics.hpp>
#include <Axle/RHI/RHILight.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHIMesh.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHITexture.hpp>
#include <Axle/RHI/RHITransform.hpp>
#include <Axle/RHI/RHIVertexLayout.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#define VB_CHECK(cond, msg)                                                                   \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";   \
            return false;                                                                     \
        }                                                                                     \
    } while (0)

namespace {
    using namespace Axle;
    using namespace Axle::RHI;

    float HalfToFloat(uint16_t h) {
        const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16u;
        uint32_t exp = (h >> 10u) & 0x1Fu;
        uint32_t mant = h & 0x3FFu;
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) {
                bits = sign;
            } else {
                exp = 1u;
                while ((mant & 0x400u) == 0u) {
                    mant <<= 1u;
                    --exp;
                }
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

    std::vector<glm::uvec2> ReadbackRG32UInt(RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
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
        std::vector<glm::uvec2> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint32_t*>(mapped + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                out[static_cast<size_t>(y) * w + x] = { row[x * 2u + 0u], row[x * 2u + 1u] };
            }
        }
        rb.Unmap();
        return out;
    }

    std::vector<uint32_t> ReadbackR32UInt(RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
        auto& device = RHIDevice::Get();
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        if (!w || !h) return {};
        const uint32_t rawRow = w * 4u;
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
        std::vector<uint32_t> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint32_t*>(mapped + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                out[static_cast<size_t>(y) * w + x] = row[x];
            }
        }
        rb.Unmap();
        return out;
    }

    std::vector<glm::vec4> ReadbackRGBA16F(RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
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
                                                           uint32_t mipLevels,
                                                           const char* name,
                                                           PixelFn&& pixelFn) {
        auto& device = RHIDevice::Get();
        RHITextureDesc desc{};
        desc.Width = size;
        desc.Height = size;
        desc.MipLevels = mipLevels;
        desc.Format = RHITextureFormat::RGBA8_UNORM;
        desc.Usage = RHITextureUsage::ShaderResource;
        desc.DebugName = name;
        auto tex = std::make_shared<RHITexture>();
        if (!tex->Init(desc)) return nullptr;

        const uint32_t rowAlign = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t sliceAlign = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureSlice);

        uint64_t totalBytes = 0ull;
        struct MipCopy {
            uint64_t offset;
            uint32_t rowPitch;
            uint32_t size;
            uint16_t mip;
        };
        std::vector<MipCopy> mips;
        for (uint32_t m = 0u; m < mipLevels; ++m) {
            const uint32_t ms = std::max(1u, size >> m);
            const uint32_t rp = (ms * 4u + rowAlign - 1u) & ~(rowAlign - 1u);
            const uint64_t alignedOff = (totalBytes + sliceAlign - 1u) & ~(static_cast<uint64_t>(sliceAlign) - 1u);
            mips.push_back({ alignedOff, rp, ms, static_cast<uint16_t>(m) });
            totalBytes = alignedOff + static_cast<uint64_t>(rp) * ms;
        }

        std::vector<uint8_t> stagingData(static_cast<size_t>(totalBytes), 0u);
        for (const auto& mc : mips) {
            for (uint32_t y = 0u; y < mc.size; ++y) {
                uint8_t* dstRow = stagingData.data() + mc.offset + static_cast<size_t>(y) * mc.rowPitch;
                for (uint32_t x = 0u; x < mc.size; ++x) {
                    const std::array<uint8_t, 4> c = pixelFn(x, y, mc.size, mc.mip);
                    dstRow[x * 4u + 0u] = c[0];
                    dstRow[x * 4u + 1u] = c[1];
                    dstRow[x * 4u + 2u] = c[2];
                    dstRow[x * 4u + 3u] = c[3];
                }
            }
        }

        RHIBufferDesc uploadDesc{};
        uploadDesc.Size = totalBytes;
        uploadDesc.MemoryLocation = RHIMemoryLocation::HostUpload;
        uploadDesc.DebugName = "TexUpload";
        RHIBuffer uploadBuf;
        RHICommandBuffer cmd;
        if (!uploadBuf.Init(uploadDesc, stagingData.data()) ||
            !cmd.Init() || !cmd.Begin()) {
            return nullptr;
        }
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::CopyDest);
        for (const auto& mc : mips) {
            nri::TextureRegionDesc region{};
            region.width = static_cast<nri::Dim_t>(mc.size);
            region.height = static_cast<nri::Dim_t>(mc.size);
            region.depth = 1;
            region.mipOffset = mc.mip;
            nri::TextureDataLayoutDesc layout{};
            layout.offset = mc.offset;
            layout.rowPitch = mc.rowPitch;
            layout.slicePitch = static_cast<uint64_t>(mc.rowPitch) * mc.size;
            cmd.UploadBufferToTexture(*tex->GetNative(), region, *uploadBuf.GetNative(), layout);
        }
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::CopyDest, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            return nullptr;
        }
        return tex;
    }

    std::shared_ptr<RHITexture> CreateUploadedCubemapRGBA8(uint32_t size, const char* name) {
        auto& device = RHIDevice::Get();
        RHITextureDesc desc = RHITextureDesc::Cubemap(size, 1u, RHITextureFormat::RGBA8_UNORM, name);
        auto tex = std::make_shared<RHITexture>();
        if (!tex->Init(desc)) return nullptr;

        const uint32_t rowAlign = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (size * 4u + rowAlign - 1u) & ~(rowAlign - 1u);
        std::vector<uint8_t> faceData(static_cast<size_t>(rowPitch) * size, 200u);
        RHIBufferDesc cubeUploadDesc{};
        cubeUploadDesc.Size = faceData.size();
        cubeUploadDesc.MemoryLocation = RHIMemoryLocation::HostUpload;
        cubeUploadDesc.DebugName = "CubeUpload";
        RHIBuffer uploadBuf;
        RHICommandBuffer cmd;
        if (!uploadBuf.Init(cubeUploadDesc, faceData.data()) ||
            !cmd.Init() || !cmd.Begin()) {
            return nullptr;
        }
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::CopyDest);
        for (nri::Dim_t face = 0; face < 6; ++face) {
            nri::TextureRegionDesc region{};
            region.width = static_cast<nri::Dim_t>(size);
            region.height = static_cast<nri::Dim_t>(size);
            region.depth = 1;
            region.layerOffset = face;
            nri::TextureDataLayoutDesc layout{};
            layout.rowPitch = rowPitch;
            layout.slicePitch = static_cast<uint64_t>(rowPitch) * size;
            cmd.UploadBufferToTexture(*tex->GetNative(), region, *uploadBuf.GetNative(), layout);
        }
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::CopyDest, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            return nullptr;
        }
        return tex;
    }

    std::shared_ptr<RHIMesh> MakeQuadMesh(float halfW, float halfH, float uvScale, const glm::vec4& color, const char* name) {
        std::vector<RHIVertex3D> verts(4);
        verts[0] = { { -halfW, -halfH, 0.0f }, { 0, 0, 1 }, { 1, 0, 0, 1 }, { 0.0f,    0.0f },    color };
        verts[1] = { {  halfW, -halfH, 0.0f }, { 0, 0, 1 }, { 1, 0, 0, 1 }, { uvScale, 0.0f },    color };
        verts[2] = { {  halfW,  halfH, 0.0f }, { 0, 0, 1 }, { 1, 0, 0, 1 }, { uvScale, uvScale }, color };
        verts[3] = { { -halfW,  halfH, 0.0f }, { 0, 0, 1 }, { 1, 0, 0, 1 }, { 0.0f,    uvScale }, color };
        const std::vector<uint32_t> indices = { 0, 1, 2, 0, 2, 3 };
        auto mesh = std::make_shared<RHIMesh>();
        if (!mesh->Init(verts, indices, name)) return nullptr;
        return mesh;
    }

    std::shared_ptr<RHIMesh> MakeNearCrossingTriangleMesh(const char* name) {
        std::vector<RHIVertex3D> verts(3);
        // Local triangle extending from z = +1.8 (behind near plane when translated to z = -1.5) to z = -5.5
        verts[0] = { {  0.0f, -0.55f,  1.8f }, { 0, 1, 0 }, { 1, 0, 0, 1 }, { 0.5f, 0.0f }, { 1, 1, 1, 1 } };
        verts[1] = { {  1.6f, -0.55f, -5.5f }, { 0, 1, 0 }, { 1, 0, 0, 1 }, { 2.0f, 3.0f }, { 1, 1, 1, 1 } };
        verts[2] = { { -1.6f, -0.55f, -5.5f }, { 0, 1, 0 }, { 1, 0, 0, 1 }, { 0.0f, 3.0f }, { 1, 1, 1, 1 } };
        const std::vector<uint32_t> indices = { 0, 1, 2 };
        auto mesh = std::make_shared<RHIMesh>();
        if (!mesh->Init(verts, indices, name)) return nullptr;
        return mesh;
    }

    void PackWorldColumns(const glm::mat4& m, GPUInstanceData& out) {
        out.WorldCol0 = m[0];
        out.WorldCol1 = m[1];
        out.WorldCol2 = m[2];
        out.WorldCol3 = m[3];
        out.PrevWorldCol0 = m[0];
        out.PrevWorldCol1 = m[1];
        out.PrevWorldCol2 = m[2];
        out.PrevWorldCol3 = m[3];
    }

    bool RunCPUTests() {
        static_assert(sizeof(GPUBindlessMaterialRecord) == 128);
        static_assert(sizeof(VisDrawRecord) == 32);
        static_assert(sizeof(VisResolveConstants) == 240);

        // 1. Visibility ID encoding/decoding and partition identity
        const glm::uvec2 bg = { kVisBufferClearDrawID, 0u };
        uint32_t dIdx = 999u, pIdx = 999u;
        VB_CHECK(!DecodeVisBufferID(bg, dIdx, pIdx), "Clear ID (0, *) must decode as background");
        const auto encA = EncodeVisBufferID(0u, 17u);
        const auto encB = EncodeVisBufferID(kVisBufferMaxDrawRecords - 1u, 17u);
        VB_CHECK(DecodeVisBufferID(encA, dIdx, pIdx) && dIdx == 0u && pIdx == 17u, "DecodeVisBufferID(0, 17) failed");
        VB_CHECK(DecodeVisBufferID(encB, dIdx, pIdx) && dIdx == (kVisBufferMaxDrawRecords - 1u) && pIdx == 17u,
                 "DecodeVisBufferID(max-1, 17) failed");

        const uint32_t corrA = ComputeSurfaceCorrespondenceID(42u, 1u, 1u);
        const uint32_t corrB = ComputeSurfaceCorrespondenceID(42u, 2u, 1u);
        const uint32_t corrC = ComputeSurfaceCorrespondenceID(43u, 1u, 1u);
        VB_CHECK(corrA != 0u && corrA == ComputeSurfaceCorrespondenceID(42u, 1u, 1u) && corrA != corrB && corrA != corrC,
                 "ComputeSurfaceCorrespondenceID determinism/uniqueness failed");

        // 2. Homogeneous clip-space barycentric derivatives vs finite differences (oblique + near-plane clipped!)
        PerspectiveCamera cam(60.0f, 1.0f, 0.5f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0, 0, 0), glm::vec3(0, 0, -5), glm::vec3(0, 1, 0)), glm::vec3(0));
        const glm::mat4 vp = cam.GetProjectionMatrixZO() * cam.GetViewMatrix();

        struct TriCase {
            glm::vec3 p0, p1, p2;
            float px, py;
            const char* label;
        };
        const TriCase cases[] = {
            { { -1.0f, -1.0f, -4.0f }, { 1.5f, -0.5f, -4.0f }, { 0.0f, 1.5f, -4.0f }, 120.5f, 128.5f, "Frontal" },
            { { -1.2f, -1.0f, -2.2f }, { 1.2f, -1.0f, -6.8f }, { 0.2f, 1.4f, -4.5f }, 135.5f, 118.5f, "Oblique" },
            { {  0.0f, -0.6f,  0.4f }, { 1.5f, -0.6f, -5.0f }, { -1.5f, -0.6f, -5.0f }, 128.5f, 160.5f, "NearClipped" }
        };
        for (const auto& tc : cases) {
            const glm::vec4 c0 = vp * glm::vec4(tc.p0, 1.0f);
            const glm::vec4 c1 = vp * glm::vec4(tc.p1, 1.0f);
            const glm::vec4 c2 = vp * glm::vec4(tc.p2, 1.0f);
            const auto b = EvaluateHomogeneousBarycentricsCPU(c0, c1, c2, tc.px, tc.py, 256.0f, 256.0f);
            VB_CHECK(b.Valid, std::string(tc.label) + ": barycentrics invalid");
            VB_CHECK(std::abs((b.Lambda.x + b.Lambda.y + b.Lambda.z) - 1.0f) < 1e-4f,
                     std::string(tc.label) + ": lambda sum != 1");
            VB_CHECK(b.DepthZO >= 0.0f && b.DepthZO <= 1.0f, std::string(tc.label) + ": depthZO out of [0,1]");

            constexpr float eps = 0.01f;
            const auto bxP = EvaluateHomogeneousBarycentricsCPU(c0, c1, c2, tc.px + eps, tc.py, 256.0f, 256.0f);
            const auto bxM = EvaluateHomogeneousBarycentricsCPU(c0, c1, c2, tc.px - eps, tc.py, 256.0f, 256.0f);
            const auto byP = EvaluateHomogeneousBarycentricsCPU(c0, c1, c2, tc.px, tc.py + eps, 256.0f, 256.0f);
            const auto byM = EvaluateHomogeneousBarycentricsCPU(c0, c1, c2, tc.px, tc.py - eps, 256.0f, 256.0f);
            const glm::vec3 fdX = (bxP.Lambda - bxM.Lambda) / (2.0f * eps);
            const glm::vec3 fdY = (byP.Lambda - byM.Lambda) / (2.0f * eps);
            VB_CHECK(glm::length(b.DLambdaDX - fdX) < 5e-4f && glm::length(b.DLambdaDY - fdY) < 5e-4f,
                     std::string(tc.label) + ": analytic barycentric derivatives diverge from finite difference");
        }

        // 3. Bindless tier budgets + root signature validation
        RHIDeviceCapabilities caps{};
        caps.IsBindlessSupported = false;
        caps.BindlessTier = 0u;
        VB_CHECK(!RHIBindlessRegistry::EvaluateTierBudget(caps).Supported, "Tier-0 must report Unsupported");

        caps.IsBindlessSupported = true;
        caps.BindlessTier = 2u;
        const auto tier1 = RHIBindlessRegistry::EvaluateTierBudget(caps, 2048u, 64u, 1024u, true);
        VB_CHECK(tier1.Supported && tier1.Tier == 1u && tier1.MaxTextures2D <= 512u && tier1.MaxMaterials <= 256u,
                 "Forced Tier-1 downgrade must cap capacities");
        const auto tier2 = RHIBindlessRegistry::EvaluateTierBudget(caps);
        VB_CHECK(tier2.Supported && tier2.Tier == 2u && tier2.MaxTextures2D == 2048u && tier2.MaxMaterials == 1024u,
                 "Tier-2 budget mismatch");

        const auto rasterVal = ValidateM23PipelineRootSignature(
            BuildReferenceM23PipelineLayout(M23PipelineFamily::VisibilityRasterIndexed),
            M23PipelineFamily::VisibilityRasterIndexed);
        const auto resolveVal = ValidateM23PipelineRootSignature(
            BuildReferenceM23PipelineLayout(M23PipelineFamily::VisibilityResolveCompute),
            M23PipelineFamily::VisibilityResolveCompute);
        VB_CHECK(rasterVal.Valid && rasterVal.RootDwords < 64u, "Reference VisibilityRaster layout validation failed");
        VB_CHECK(resolveVal.Valid && resolveVal.RootDwords < 64u, "Reference VisibilityResolve layout validation failed");

        std::cout << "PASS VisibilityBufferBindless CPU\n";
        return true;
    }

    bool RunBindlessLifecycleGPU() {
        auto& registry = RHIBindlessRegistry::Get();
        registry.Shutdown();

        // Check Tier-1 downgrade initialization & capacity bounds
        RHIBindlessDesc t1Desc{};
        t1Desc.ForceTier1Downgrade = true;
        VB_CHECK(registry.InitWithDesc(t1Desc), "RHIBindlessRegistry Tier-1 downgrade init failed");
        VB_CHECK(registry.GetTierBudget().Tier == 1u && registry.GetTierBudget().MaxTextures2D <= 512u &&
                 registry.GetTierBudget().MaxMaterials <= 256u,
                 "Tier-1 budget mismatch on GPU");
        registry.Shutdown();

        // Full Tier-2 space9 typed registry lifecycle
        VB_CHECK(registry.InitWithDesc({}), "RHIBindlessRegistry Tier-2 init failed");

        auto texA = CreateUploadedRGBA8Texture(8u, 1u, "BindlessA", [](uint32_t, uint32_t, uint32_t, uint32_t) {
            return std::array<uint8_t, 4>{ 220u, 80u, 40u, 255u };
        });
        auto cubeA = CreateUploadedCubemapRGBA8(4u, "BindlessCubeA");
        VB_CHECK(texA && cubeA, "Failed creating bindless test textures");

        const auto hTex = registry.RegisterTextureHandle(*texA);
        const auto hCube = registry.RegisterCubeTexture(*cubeA);
        GPUBindlessMaterialRecord matRec{};
        matRec.BaseColor = { 0.8f, 0.4f, 0.2f, 1.0f };
        matRec.TextureIndices0 = { hTex.Index, registry.GetFallbackFlatNormalIndex(),
                                   registry.GetFallbackHalfRoughnessIndex(), registry.GetFallbackBlackIndex() };
        matRec.TextureIndices1AndMeta = {
            registry.GetFallbackWhiteIndex(), registry.GetFallbackBlackIndex(),
            PackBindlessMaterialMeta(RHIBindlessRegistry::SamplerAniso16xIndex, 5u, kVisMaterialFlagHasAlbedoTex),
            1u
        };
        const auto hMat = registry.RegisterMaterialRecord(matRec);
        VB_CHECK(hTex.IsValid() && hTex.Index >= 4u &&
                 hCube.IsValid() && hCube.Index >= 1u &&
                 hMat.IsValid() && hMat.Index >= 1u,
                 "Typed space9 handle registration failed");
        VB_CHECK(registry.ResolveTexture2DIndex(hTex) == hTex.Index &&
                 registry.ResolveCubeTextureIndex(hCube) == hCube.Index &&
                 registry.ResolveMaterialIndex(hMat) == hMat.Index,
                 "Live generation lookup failed");

        // Stale generation lookup check
        auto staleTex = hTex;
        staleTex.Generation += 1u;
        VB_CHECK(registry.ResolveTexture2DIndex(staleTex) == RHIBindlessRegistry::FallbackWhiteIndex,
                 "Stale Texture2D generation must return FallbackWhiteIndex");
        auto staleMat = hMat;
        staleMat.Generation += 1u;
        VB_CHECK(registry.ResolveMaterialIndex(staleMat) == 0u,
                 "Stale MaterialRecord generation must return slot 0");
        VB_CHECK(registry.GetDiagnostics().StaleHandleLookups >= 2u, "Expected StaleHandleLookups increment");

        // Deferred retirement held while descriptor set is pinned/in-flight, then reclaimed after WaitIdle
        RHICommandBuffer dummyCmd;
        VB_CHECK(dummyCmd.Init() && dummyCmd.Begin() && dummyCmd.End() && dummyCmd.Submit(),
                 "Dummy command submission failed");
        const RHICompletionToken token = RHIDevice::Get().GetLastSubmittedToken();
        {
            auto setLease = RHIDevice::Get().GetResources().AcquireNative(registry.GetDescriptorSet());
            auto pin = RHIDevice::Get().GetResources().Pin(setLease);
            VB_CHECK(registry.UnregisterTextureDeferred(hTex, token) &&
                     registry.UnregisterCubeTextureDeferred(hCube, token) &&
                     registry.UnregisterMaterialRecord(hMat, token),
                     "Deferred unregistration failed");
            VB_CHECK(registry.GetDiagnostics().DeferredPendingRetirements >= 2u,
                     "Pinned bindless descriptors must defer reclamation");
        }
        VB_CHECK(RHIDevice::Get().WaitIdle(), "WaitIdle failed");
        registry.ReclaimRetiredSlots();
        const auto diag = registry.GetDiagnostics();
        VB_CHECK(diag.ReclaimedRetirements >= 3u && diag.DeferredPendingRetirements == 0u,
                 "Retired space9 slots were not reclaimed after WaitIdle");

        const auto hTex2 = registry.RegisterTextureHandle(*texA);
        VB_CHECK(hTex2.IsValid() && hTex2.Generation > hTex.Generation,
                 "Reused Texture2D slot must advance generation");
        registry.Shutdown();
        return true;
    }

    bool RunVisBufferEncodingAndDepthArbitrationGPU() {
        auto& device = RHIDevice::Get();
        auto& bindless = RHIBindlessRegistry::Get();
        VB_CHECK(bindless.InitWithDesc({}), "Bindless init failed");

        VisibilityBufferPass visPass;
        VB_CHECK(visPass.Init({ 2u, 256u, "VisArbitrationTest" }),
                 "VisibilityBufferPass::Init failed: " + visPass.GetDiagnostic());
        VB_CHECK(visPass.GetRasterLayoutValidation().Valid && visPass.GetRasterLayoutValidation().RootDwords < 64u &&
                 visPass.GetResolveLayoutValidation().Valid && visPass.GetResolveLayoutValidation().RootDwords < 64u,
                 "VisibilityBufferPass root signature exceeded limits");

        constexpr uint32_t W = 128u, H = 128u;
        RHITexture visTex, depthTex, hdrTex, corrTex;
        RHITextureDesc visDesc = RHITextureDesc::RenderTarget2D(W, H, kVisBufferFormat, "VisBufferTex");
        visDesc.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        RHITextureDesc depDesc = RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SharedSceneDepth");
        depDesc.Usage = RHITextureUsage::DepthStencil | RHITextureUsage::ShaderResource;
        RHITextureDesc hdrDesc = RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA16_FLOAT, "SharedHDR");
        hdrDesc.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        RHITextureDesc corrDesc = RHITextureDesc::StorageTexture2D(W, H, RHITextureFormat::R32_UINT, "CorrespondenceID");
        corrDesc.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        VB_CHECK(visTex.Init(visDesc) && depthTex.Init(depDesc) && hdrTex.Init(hdrDesc) && corrTex.Init(corrDesc),
                 "Failed creating VisBuffer/Depth/HDR/Correspondence targets");

        auto quadMesh = MakeQuadMesh(1.0f, 1.0f, 1.0f, { 1, 1, 1, 1 }, "UnitQuad");
        VB_CHECK(quadMesh != nullptr, "MakeQuadMesh failed");
        auto quadView = quadMesh->CaptureView();

        UnifiedGeometryArena arena;
        VB_CHECK(arena.Init(), "UnifiedGeometryArena init failed");
        AssetGeometryAdmissionRequest req0{};
        req0.AssetKey = 101u;
        req0.AssetName = "UnitQuad";
        req0.FallbackMeshView = quadView;
        const auto adm0 = arena.AdmitAssetGeneration(req0);
        VB_CHECK(adm0.Valid, "Arena admission failed");

        // 2 materials in space9: Solid bright red/orange vs Solid blue
        GPUBindlessMaterialRecord mRec0{}, mRec1{};
        mRec0.BaseColor = { 0.90f, 0.25f, 0.15f, 1.0f };
        mRec0.PBRParams = { 0.45f, 0.0f, 1.0f, 1.0f };
        mRec0.TextureIndices1AndMeta = { 0u, 0u, PackBindlessMaterialMeta(0u, 3u, 0u), 1u };
        mRec1.BaseColor = { 0.15f, 0.35f, 0.90f, 1.0f };
        mRec1.PBRParams = { 0.45f, 0.0f, 1.0f, 1.0f };
        mRec1.TextureIndices1AndMeta = { 0u, 0u, PackBindlessMaterialMeta(0u, 3u, 0u), 1u };
        const auto hm0 = bindless.RegisterMaterialRecord(mRec0);
        const auto hm1 = bindless.RegisterMaterialRecord(mRec1);
        VB_CHECK(hm0.IsValid() && hm1.IsValid() && bindless.FlushMaterialHeap(), "Material registration failed");

        PerspectiveCamera cam(60.0f, 1.0f, 0.2f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0, 0, 0), glm::vec3(0, 0, -5), glm::vec3(0, 1, 0)), glm::vec3(0));
        const glm::mat4 vp = cam.GetProjectionMatrixZO() * cam.GetViewMatrix();

        // 2 VisBuffer instances (overlapping in middle; Partition 10 is closer at z=-4.5, Partition 20 is farther at z=-5.5)
        GPUInstanceData cpuInst[2]{};
        PackWorldColumns(glm::translate(glm::mat4(1.0f), { -0.35f, 0.0f, -4.5f }), cpuInst[0]);
        cpuInst[0].IdentityAndGeneration = { 1001u, 1u, 0u, 1u };
        PackWorldColumns(glm::translate(glm::mat4(1.0f), { 0.55f, 0.0f, -5.5f }), cpuInst[1]);
        cpuInst[1].IdentityAndGeneration = { 1002u, 2u, 0u, 1u };
        RHIBuffer instBuf;
        VB_CHECK(instBuf.Init(RHIBufferDesc::Structured(2u, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "ArbInstBuf"), cpuInst),
                 "Instance buffer upload failed");

        const VisDrawRecord drawRecs[2] = {
            { 0u, 0xFFFFFFFFu, adm0.BaseIndex, adm0.BaseVertex, hm0.Index, 0u, 10u, 1u },
            { 1u, 0xFFFFFFFFu, adm0.BaseIndex, adm0.BaseVertex, hm1.Index, 0u, 20u, 2u }
        };

        // Build simple Fallback Forward graphics PSO sharing SharedSceneDepth & writing HDRColor
        const char* fwdFallbackHLSL = R"(
            struct FwdFallbackConstants {
                float4x4 u_MVP;
                float4   u_Color;
            };
            #if defined(__spirv__)
            [[vk::push_constant]]
            FwdFallbackConstants u_FwdCB;
            #else
            cbuffer FwdFallbackCB : register(b0, space0) {
                FwdFallbackConstants u_FwdCB;
            };
            #endif
            struct VSIn {
                float3 Pos : POSITION;
                float3 Nrm : NORMAL;
                float4 Tan : TANGENT;
                float2 UV  : TEXCOORD0;
                float4 Col : COLOR0;
            };
            float4 VSMain(VSIn i) : SV_Position { return mul(u_FwdCB.u_MVP, float4(i.Pos, 1.0)); }
            float4 PSMain() : SV_Target0 { return u_FwdCB.u_Color; }
        )";
        RHIShaderCompileDesc cd{};
        cd.Source = fwdFallbackHLSL;
        cd.Format = (device.GetBackend() == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
        cd.Stage = RHIShaderStage::Vertex;
        cd.EntryPoint = "VSMain";
        const auto fwdVS = RHIShaderCompiler::Get().Compile(cd);
        cd.Stage = RHIShaderStage::Fragment;
        cd.EntryPoint = "PSMain";
        const auto fwdPS = RHIShaderCompiler::Get().Compile(cd);
        VB_CHECK(fwdVS.Success && fwdPS.Success, "Forward fallback test shader failed");

        nri::RootConstantDesc fwdRC{ 0u, 80u, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER };
        nri::PipelineLayoutDesc fwdPLDesc{};
        fwdPLDesc.rootRegisterSpace = 0u;
        fwdPLDesc.rootConstants = &fwdRC;
        fwdPLDesc.rootConstantNum = 1u;
        fwdPLDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        RHIPipelineLayout fwdPL;
        VB_CHECK(fwdPL.Init(fwdPLDesc), "Forward fallback layout init failed");

        RHIGraphicsPipelineDesc fwdGfx{};
        fwdGfx.Layout = &fwdPL;
        fwdGfx.Shaders = { fwdVS.Bytecode, fwdPS.Bytecode };
        fwdGfx.VertexInput.Streams.push_back({ 0u, static_cast<uint16_t>(sizeof(RHIVertex3D)), nri::VertexStreamStepRate::PER_VERTEX });
        fwdGfx.VertexInput.Attributes = {
            { "POSITION", 0u, 0u, static_cast<uint32_t>(offsetof(RHIVertex3D, Position)), nri::Format::RGB32_SFLOAT,  0u },
            { "NORMAL",   0u, 1u, static_cast<uint32_t>(offsetof(RHIVertex3D, Normal)),   nri::Format::RGB32_SFLOAT,  0u },
            { "TANGENT",  0u, 2u, static_cast<uint32_t>(offsetof(RHIVertex3D, Tangent)),  nri::Format::RGBA32_SFLOAT, 0u },
            { "TEXCOORD", 0u, 3u, static_cast<uint32_t>(offsetof(RHIVertex3D, TexCoord)), nri::Format::RG32_SFLOAT,   0u },
            { "COLOR",    0u, 4u, static_cast<uint32_t>(offsetof(RHIVertex3D, Color)),    nri::Format::RGBA32_SFLOAT, 0u }
        };
        fwdGfx.Rasterizer.CullMode = nri::CullMode::NONE;
        fwdGfx.DepthStencil.DepthTestEnable = true;
        fwdGfx.DepthStencil.DepthWriteEnable = true;
        fwdGfx.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        fwdGfx.DepthStencil.DepthStencilFormat = nri::Format::D32_SFLOAT;
        fwdGfx.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        fwdGfx.ColorAttachmentFormats = { nri::Format::RGBA16_SFLOAT };
        nri::Pipeline* fwdPSO = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(fwdGfx);
        VB_CHECK(fwdPSO != nullptr, "Forward fallback PSO failed");

        // Setup basic lighting CB (Sun light illuminating Z+ faces)
        RHIBuffer sceneCB;
        RHIMultiLightBuffer lightBuf;
        RHISceneConstants sc{};
        sc.ViewProjection = vp;
        sc.View = cam.GetViewMatrix();
        sc.Projection = cam.GetProjectionMatrixZO();
        sc.CameraPosition = { 0.0f, 0.0f, 0.0f, 1.0f };
        sc.AmbientLight = { 0.2f, 0.2f, 0.25f, 1.0f };
        sc.SunDirection = { 0.0f, 0.0f, 1.0f, 2.0f };
        sc.SunColor = { 1.0f, 0.98f, 0.95f, 1.0f };
        VB_CHECK(sceneCB.Init(RHIBufferDesc::Constant(sizeof(RHISceneConstants), RHIMemoryLocation::HostUpload, "ArbSceneCB")) &&
                 sceneCB.UpdateData(&sc, sizeof(RHISceneConstants)) &&
                 lightBuf.Init(device), "Scene/light CB init failed");

        RHIMultiLightBufferData ld{};
        ld.SunLight.DirectionAndIlluminance = { 0.0f, 0.0f, 1.0f, 80000.0f };
        ld.SunLight.ColorAndAmbient = { 1.0f, 0.98f, 0.95f, 0.25f };
        ld.SunLight.AmbientColor = { 0.2f, 0.22f, 0.28f, 0.1f };
        ld.LightCounts = { 0u, 0u, 1u, 0u };
        ld.CameraPosAndExposure = { 0.0f, 0.0f, 0.0f, 1.0f };
        ld.ReservedHeader[0] = { 1.0f, 0.35f, 0.0f, 0.0f };
        VB_CHECK(lightBuf.Update(ld), "Light update failed");

        RHICommandBuffer cmd;
        VB_CHECK(cmd.Init() && cmd.Begin(), "Command buffer begin failed");

        RenderGraph graph;
        VB_CHECK(visPass.PrepareDrawData(vp, { 0, 0, 0 }, drawRecs, &instBuf), "PrepareDrawData failed");
        VB_CHECK(visPass.DeclareRasterPass(graph, "VisRaster", visTex, depthTex, *arena.GetBuffer(), instBuf, true),
                 "DeclareRasterPass failed");

        const auto hdrRes = graph.Import("SharedHDR", hdrTex.GetNative(), false);
        const auto depResFwd = graph.Import("SharedDepthFwd", depthTex.GetNative(), true);
        graph.AddPass("FwdSkeletalFallback", {
            { hdrRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
            { depResFwd, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load }
        });
        VB_CHECK(graph.DeclareBuffer("FwdSkeletalFallback", quadView->AcquireVertexLease(), RHIAccess::VertexBuffer) &&
                 graph.DeclareBuffer("FwdSkeletalFallback", quadView->AcquireIndexLease(), RHIAccess::IndexBuffer),
                 "Declare FwdSkeletalFallback mesh reads failed");

        VisResolveDispatchInputs resolveIn{};
        resolveIn.ResolveConstants.ViewProjection = vp;
        resolveIn.ResolveConstants.PrevViewProjection = vp;
        resolveIn.ResolveConstants.Projection = cam.GetProjectionMatrixZO();
        resolveIn.ResolveConstants.CameraPosAndHDR = { 0, 0, 0, 1 };
        resolveIn.ResolveConstants.ViewportParams = { float(W), float(H), 1.0f / float(W), 1.0f / float(H) };
        resolveIn.ResolveConstants.ConfigParams = { 2u, kVisResolveFlagDepthOwnerCheck | kVisResolveFlagWriteReceiverOutputs, 0u, 1u };
        resolveIn.VisBuffer = &visTex;
        resolveIn.SceneDepth = &depthTex;
        resolveIn.GeometryArena = arena.GetBuffer();
        resolveIn.Instances = &instBuf;
        resolveIn.OutHDRColor = &hdrTex;
        resolveIn.OutCorrespondenceID = &corrTex;
        resolveIn.SceneCBV = sceneCB.GetCBV();
        resolveIn.MultiLightCBV = lightBuf.GetCBV();
        VB_CHECK(visPass.DeclareResolvePass(graph, "VisResolve", resolveIn), "DeclareResolvePass failed");

        VB_CHECK(graph.Compile(true), "VisBuffer + SharedDepth RenderGraph compile failed: " + graph.GetError());

        // 1. Visibility Buffer raster pass
        VB_CHECK(graph.BeginPass("VisRaster", cmd), "BeginPass VisRaster failed");
        nri::AttachmentDesc visCol{};
        visCol.descriptor = visTex.GetRTV();
        visCol.loadOp = nri::LoadOp::CLEAR;
        visCol.storeOp = nri::StoreOp::STORE;
        visCol.clearValue.color.ui = { 0u, 0u, 0u, 0u };
        nri::AttachmentDesc visDep{};
        visDep.descriptor = depthTex.GetDSV();
        visDep.loadOp = nri::LoadOp::CLEAR;
        visDep.storeOp = nri::StoreOp::STORE;
        visDep.clearValue.depthStencil.depth = 1.0f;
        nri::RenderingDesc visRD{};
        visRD.colors = &visCol;
        visRD.colorNum = 1u;
        visRD.depth = visDep;
        cmd.BeginRendering(visRD);
        VB_CHECK(arena.BindVertexAndIndexBuffers(cmd), "BindVertexAndIndexBuffers failed");
        const VisRasterDrawItem rasterItems[2] = {
            { adm0.IndexCount, 1u, adm0.BaseIndex, adm0.BaseVertex, 0u, CullMode::None, false },
            { adm0.IndexCount, 1u, adm0.BaseIndex, adm0.BaseVertex, 1u, CullMode::None, false }
        };
        VB_CHECK(visPass.RecordRasterDraws(cmd, nri::Format::D32_SFLOAT, rasterItems, W, H), "RecordRasterDraws failed");
        cmd.EndRendering();
        VB_CHECK(cmd.IsRecording(), "Cmd stopped recording after VisRaster: " + graph.GetError());

        // 2. Shared-depth Forward fallback pass (simulates Skeletal space6 & Cutout draws)
        VB_CHECK(graph.BeginPass("FwdSkeletalFallback", cmd), "BeginPass FwdSkeletalFallback failed");
        nri::AttachmentDesc fCol{};
        fCol.descriptor = hdrTex.GetRTV();
        fCol.loadOp = nri::LoadOp::CLEAR;
        fCol.storeOp = nri::StoreOp::STORE;
        fCol.clearValue.color.f = { 0.05f, 0.10f, 0.20f, 1.0f };
        nri::AttachmentDesc fDep{};
        fDep.descriptor = depthTex.GetDSV();
        fDep.loadOp = nri::LoadOp::LOAD;
        fDep.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc fRD{};
        fRD.colors = &fCol;
        fRD.colorNum = 1u;
        fRD.depth = fDep;
        cmd.BeginRendering(fRD);
        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, fwdPL);
        cmd.SetPipeline(fwdPSO);
        cmd.SetViewport({ 0, 0, float(W), float(H), 0, 1 });
        cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(W), static_cast<nri::Dim_t>(H) });
        quadView->Bind(cmd);

        struct FwdPC { glm::mat4 mvp; glm::vec4 col; };
        // Nearer green skeletal stand-in at z=-3.0 covering bottom-left overlap of VisBuffer
        FwdPC nearDraw{
            vp * glm::translate(glm::mat4(1.0f), { -1.1f, -0.55f, -3.0f }) * glm::scale(glm::mat4(1.0f), { 0.65f, 0.65f, 1.0f }),
            { 0.10f, 0.90f, 0.20f, 1.0f }
        };
        cmd.SetRootConstants(0u, &nearDraw, sizeof(nearDraw));
        quadView->Draw(cmd, 1u);

        // Farther magenta draw at z=-8.0 overlapping VisBuffer & extending cleanly past right edge
        FwdPC farDraw{
            vp * glm::translate(glm::mat4(1.0f), { 2.40f, 0.0f, -8.0f }) * glm::scale(glm::mat4(1.0f), { 1.10f, 0.50f, 1.0f }),
            { 0.90f, 0.10f, 0.80f, 1.0f }
        };
        cmd.SetRootConstants(0u, &farDraw, sizeof(farDraw));
        quadView->Draw(cmd, 1u);
        cmd.EndRendering();
        VB_CHECK(cmd.IsRecording(), "Cmd stopped recording after FwdSkeletalFallback: " + graph.GetError());

        // 3. Compute VisBufferResolve pass with shared depth arbitration
        VB_CHECK(graph.BeginPass("VisResolve", cmd), "BeginPass VisResolve failed");
        VB_CHECK(visPass.RecordResolve(cmd, resolveIn, bindless), "RecordResolve failed");
        VB_CHECK(cmd.IsRecording(), "Cmd stopped recording after VisResolve: " + graph.GetError());
        graph.EndRecording();

        const bool recEndOk = cmd.IsRecording();
        const std::string gErrBeforeEnd = graph.GetError();
        const bool cmdEndOk = cmd.End();
        const bool cmdSubOk = cmdEndOk && cmd.Submit();
        VB_CHECK(cmdSubOk, "Submit VisBuffer arbitration cmd failed (recBeforeEnd=" +
                 std::string(recEndOk ? "1" : "0") + ", cmdEnd=" + (cmdEndOk ? "1" : "0") +
                 ", graphErr=" + gErrBeforeEnd + ")");
        const RHICompletionToken tok = device.GetLastSubmittedToken();
        visPass.StampCompletion(tok);
        VB_CHECK(device.WaitIdle(), "WaitIdle failed");

        const auto visPixels = ReadbackRG32UInt(visTex, RHIResourceLayout::ShaderResource);
        const auto hdrPixels = ReadbackRGBA16F(hdrTex, RHIResourceLayout::ShaderResourceStorage);
        const auto corrPixels = ReadbackR32UInt(corrTex, RHIResourceLayout::ShaderResourceStorage);
        VB_CHECK(visPixels.size() == W * H && hdrPixels.size() == W * H && corrPixels.size() == W * H,
                 "Readback sizes invalid");

        // Verify VisBuffer background, partition 0, partition 1
        uint32_t bgCount = 0u, p0Count = 0u, p1Count = 0u;
        for (const auto& px : visPixels) {
            uint32_t d = 0u, pr = 0u;
            if (!DecodeVisBufferID(px, d, pr)) {
                ++bgCount;
            } else if (d == 0u && pr < 2u) {
                ++p0Count;
            } else if (d == 1u && pr < 2u) {
                ++p1Count;
            } else {
                VB_CHECK(false, "Unexpected VisBuffer ID decoded");
            }
        }
        VB_CHECK(bgCount > 1000u && p0Count > 400u && p1Count > 400u,
                 "Expected substantial background, Partition0, and Partition1 pixel coverage");

        // Check specific pixel zones in HDR + CorrespondenceID:
        // Top-left (8, 8): sky background -> (0.05, 0.10, 0.20), corr == 0
        const auto skyPx = hdrPixels[8u * W + 8u];
        VB_CHECK(std::abs(skyPx.r - 0.05f) < 0.01f && std::abs(skyPx.g - 0.10f) < 0.01f &&
                 std::abs(skyPx.b - 0.20f) < 0.01f && corrPixels[8u * W + 8u] == 0u,
                 "Background sky pixel corrupted");

        // Nearer green overlap region around (x=36, y=82): must remain green (0.10, 0.90, 0.20), NOT overwritten by VisBuffer!
        uint32_t greenOwnedCount = 0u;
        uint32_t vis0LitCount = 0u, vis1LitCount = 0u;
        uint32_t farMagentaOutsideCount = 0u;
        const uint32_t expectedCorr0 = ComputeSurfaceCorrespondenceID(1001u, 1u, 1u);
        const uint32_t expectedCorr1 = ComputeSurfaceCorrespondenceID(1002u, 2u, 1u);
        for (uint32_t y = 0u; y < H; ++y) {
            for (uint32_t x = 0u; x < W; ++x) {
                const size_t idx = static_cast<size_t>(y) * W + x;
                const glm::vec4& c = hdrPixels[idx];
                uint32_t d = 0u, pr = 0u;
                const bool inVis = DecodeVisBufferID(visPixels[idx], d, pr);
                if (c.g > 0.80f && c.r < 0.20f && c.b < 0.30f) {
                    if (inVis) {
                        VB_CHECK(corrPixels[idx] == 0u, "Nearer skeletal overlap pixel must clear VisBuffer correspondence");
                        ++greenOwnedCount;
                    }
                } else if (c.r > 0.80f && c.b > 0.70f && c.g < 0.20f) {
                    VB_CHECK(!inVis, "Farther magenta draw must NEVER overwrite VisBuffer pixels");
                    ++farMagentaOutsideCount;
                }
                if (inVis && corrPixels[idx] == expectedCorr0 && c.r > c.b) ++vis0LitCount;
                if (inVis && corrPixels[idx] == expectedCorr1 && c.b > c.r) ++vis1LitCount;
            }
        }
        VB_CHECK(greenOwnedCount > 80u, "Nearer Forward overlap region was overwritten instead of winning shared depth");
        VB_CHECK(vis0LitCount > 300u && vis1LitCount > 300u, "Unoccluded VisBuffer partitions did not shade or write correspondence");
        VB_CHECK(farMagentaOutsideCount > 50u, "Farther Forward draw outside VisBuffer silhouette was lost");

        visPass.Shutdown();
        arena.Shutdown();
        bindless.Shutdown();
        RHIMaterial::ReleaseDefaultTextures();
        return true;
    }

    bool RunParityWithForwardPBRAndSampleGradGPU() {
        auto& device = RHIDevice::Get();
        auto& bindless = RHIBindlessRegistry::Get();
        VB_CHECK(bindless.InitWithDesc({}), "Bindless init failed");

        constexpr uint32_t W = 128u, H = 128u;

        // Mipmapped checkerboard albedo + tilted normal map (64x64, 7 mips -> genuinely tests SampleGrad + non-flat TBN)
        auto albedoTex = CreateUploadedRGBA8Texture(64u, 7u, "ParityCheckerAlbedo",
            [](uint32_t x, uint32_t y, uint32_t, uint32_t mip) -> std::array<uint8_t, 4> {
                const uint32_t cell = std::max(1u, 8u >> mip);
                const bool odd = (((x / cell) + (y / cell)) & 1u) != 0u;
                return odd ? std::array<uint8_t, 4>{ 235u, 210u, 175u, 255u }
                           : std::array<uint8_t, 4>{  45u,  70u, 120u, 255u };
            });
        auto normalTex = CreateUploadedRGBA8Texture(64u, 7u, "ParityWaveNormal",
            [](uint32_t x, uint32_t y, uint32_t sz, uint32_t) -> std::array<uint8_t, 4> {
                const float u = static_cast<float>(x) / static_cast<float>(sz);
                const float v = static_cast<float>(y) / static_cast<float>(sz);
                const float nx = 0.25f * std::sin(u * 12.56637f);
                const float ny = 0.25f * std::cos(v * 12.56637f);
                const float nz = std::sqrt(std::max(0.0f, 1.0f - nx * nx - ny * ny));
                return {
                    static_cast<uint8_t>(std::clamp((nx * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f)),
                    static_cast<uint8_t>(std::clamp((ny * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f)),
                    static_cast<uint8_t>(std::clamp((nz * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f)),
                    255u
                };
            });
        VB_CHECK(albedoTex && normalTex, "Failed creating mipmapped parity textures");

        auto rhiMat = std::make_shared<RHIMaterial>("ParityTexturedPBR");
        rhiMat->SetShadingModel(RHIShadingModel::TexturedPBR);
        rhiMat->SetBaseColor({ 1.0f, 1.0f, 1.0f, 1.0f });
        rhiMat->SetRoughness(0.35f);
        rhiMat->SetMetallic(0.10f);
        rhiMat->SetNormalStrength(1.0f);
        rhiMat->SetAlbedoTexture(albedoTex);
        rhiMat->SetNormalTexture(normalTex);

        auto obliqueQuad = MakeQuadMesh(2.2f, 1.8f, 1.0f, { 1, 1, 1, 1 }, "ObliqueQuad");
        auto nearFloor = MakeNearCrossingTriangleMesh("NearFloorTri");
        VB_CHECK(obliqueQuad && nearFloor, "Parity meshes failed");

        const glm::mat4 obliqueXform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.25f, -3.8f }) *
                                       glm::rotate(glm::mat4(1.0f), glm::radians(55.0f), { 0.0f, 1.0f, 0.0f });
        const glm::mat4 floorXform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -1.5f });

        const glm::vec3 camPos{ 0.0f, 0.12f, 1.4f };
        PerspectiveCamera cam(60.0f, 1.0f, 0.5f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(camPos, glm::vec3(0.0f, 0.0f, -4.0f), glm::vec3(0, 1, 0)), camPos);
        cam.SetPosition(camPos);

        RenderWorld world;
        world.Skybox.Type = 0;
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.35f, 0.70f, 0.60f));
        sun.Color = { 1.0f, 0.96f, 0.90f };
        sun.Intensity = 2.0f;
        sun.AmbientIntensity = 0.22f;
        sun.CastsShadows = false;
        world.DirectionalLight = sun;

        RenderPointLight pl{};
        pl.EntityID = 9001u;
        pl.Position = { -0.6f, 0.6f, -2.5f };
        pl.Color = { 0.35f, 0.85f, 1.0f };
        pl.Intensity = 28.0f;
        pl.Radius = 7.0f;
        world.PointLights.push_back(pl);

        auto addMeshItem = [&](uint32_t id, const std::shared_ptr<RHIMesh>& m, const glm::mat4& xform) {
            RenderMeshInstance inst{};
            inst.EntityID = id;
            inst.NativeMesh = m;
            inst.NativeView = m->CaptureView();
            inst.WorldTransform = xform;
            inst.CastsShadows = false;
            inst.Material.RHIMaterialAsset = rhiMat;
            inst.Material.PatternMode = 5;
            inst.Material.AlbedoColor = { 1, 1, 1, 1 };
            inst.Material.Roughness = 0.35f;
            inst.Material.Metallic = 0.10f;
            world.Meshes.push_back(inst);
        };
        addMeshItem(201u, obliqueQuad, obliqueXform);
        addMeshItem(202u, nearFloor, floorXform);

        // Path A: Render through existing fixed-slot ForwardPBR + Clustered Forward+
        RHISceneRenderer renderer;
        VB_CHECK(renderer.Init(device), "RHISceneRenderer::Init failed");

        RHITexture fwdColor, fwdDepth;
        RHITextureDesc fwdColDesc = RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA16_FLOAT, "FwdParityHDR");
        fwdColDesc.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        RHITextureDesc depDesc = RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "FwdParityDepth");
        depDesc.Usage = RHITextureUsage::DepthStencil | RHITextureUsage::ShaderResource;
        VB_CHECK(fwdColor.Init(fwdColDesc) && fwdDepth.Init(depDesc), "Fwd parity targets failed");

        SceneRenderSettings settings{};
        settings.EnableSkybox = false;
        settings.EnableParticles = false;
        settings.EnableShadows = false;
        settings.EnableStudioLightLobes = false;
        settings.EnableGTAO = false;
        settings.EnableSSR = false;
        settings.EnableBloom = false;
        settings.EnableToneMapping = false;
        settings.EnableFXAA = false;
        settings.EnableClusteredLighting = true;
        settings.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
        renderer.RenderWorldView(world, cam, &fwdColor, &fwdDepth, settings);
        VB_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "ForwardPBR parity render failed");
        const auto fwdPixels = ReadbackRGBA16F(fwdColor, RHIResourceLayout::ShaderResource);
        renderer.Shutdown();

        // Path B: VisibilityBuffer + Compute Resolve (space8 + space9 SampleGrad + space3 ClusterLightCuller)
        const auto hAlbedo = bindless.RegisterTextureHandle(*albedoTex);
        const auto hNormal = bindless.RegisterTextureHandle(*normalTex);
        GPUBindlessMaterialRecord pbrMat{};
        pbrMat.BaseColor = { 1, 1, 1, 1 };
        pbrMat.SecondaryColor = { 0, 0, 0, 0 };
        pbrMat.PBRParams = { 0.35f, 0.10f, 1.0f, 1.0f };
        pbrMat.UVAndCoat = { 1, 1, 0, 0 };
        pbrMat.TextureIndices0 = { hAlbedo.Index, hNormal.Index, bindless.GetFallbackHalfRoughnessIndex(), bindless.GetFallbackBlackIndex() };
        pbrMat.TextureIndices1AndMeta = {
            bindless.GetFallbackWhiteIndex(), bindless.GetFallbackBlackIndex(),
            PackBindlessMaterialMeta(RHIBindlessRegistry::SamplerAniso16xIndex, 5u,
                                     kVisMaterialFlagHasAlbedoTex | kVisMaterialFlagHasNormalTex),
            1u
        };
        const auto hMat = bindless.RegisterMaterialRecord(pbrMat);
        VB_CHECK(hMat.IsValid() && bindless.FlushMaterialHeap(), "Bindless PBR material registration failed");

        UnifiedGeometryArena arena;
        VB_CHECK(arena.Init(), "Arena init failed");
        const auto admQ = arena.AdmitAssetGeneration({ 201u, "ObliqueQuad", obliqueQuad->CaptureView() });
        const auto admF = arena.AdmitAssetGeneration({ 202u, "NearFloorTri", nearFloor->CaptureView() });
        VB_CHECK(admQ.Valid && admF.Valid, "Parity arena admission failed");

        GPUInstanceData cpuInst[2]{};
        PackWorldColumns(obliqueXform, cpuInst[0]);
        cpuInst[0].IdentityAndGeneration = { 201u, 1u, 0u, 1u };
        PackWorldColumns(floorXform, cpuInst[1]);
        cpuInst[1].IdentityAndGeneration = { 202u, 2u, 0u, 1u };
        RHIBuffer instBuf;
        VB_CHECK(instBuf.Init(RHIBufferDesc::Structured(2u, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "ParityInstBuf"), cpuInst),
                 "Parity instance upload failed");

        const glm::mat4 vp = cam.GetProjectionMatrixZO() * cam.GetViewMatrix();
        RHISceneConstants sc{};
        sc.ViewProjection = vp;
        sc.View = cam.GetViewMatrix();
        sc.Projection = cam.GetProjectionMatrixZO();
        sc.CameraPosition = glm::vec4(camPos, 0.0f);
        sc.AmbientLight = { 0.22f, 0.25f, 0.32f, sun.AmbientIntensity };
        sc.SunDirection = glm::vec4(sun.Direction, sun.Intensity * 100000.0f);
        sc.SunColor = glm::vec4(sun.Color, sun.AmbientIntensity);
        RHIBuffer sceneCB;
        RHIMultiLightBuffer lightBuf;
        VB_CHECK(sceneCB.Init(RHIBufferDesc::Constant(sizeof(RHISceneConstants), RHIMemoryLocation::HostUpload, "ParitySceneCB")) &&
                 sceneCB.UpdateData(&sc, sizeof(RHISceneConstants)) &&
                 lightBuf.Init(device), "Parity CB init failed");
        RHIMultiLightBufferData ld{};
        ld.SunLight.DirectionAndIlluminance = glm::vec4(sun.Direction, sun.Intensity * 100000.0f);
        ld.SunLight.ColorAndAmbient = glm::vec4(sun.Color, sun.AmbientIntensity);
        ld.SunLight.AmbientColor = { 0.22f, 0.25f, 0.32f, 1.0f };
        ld.LightCounts = { 1u, 0u, 1u, 0u };
        ld.CameraPosAndExposure = glm::vec4(camPos, 1.0f);
        ld.ReservedHeader[0] = { 1.0f, sun.AmbientIntensity, 0.0f, 0.0f };
        ld.PointLights[0].PositionAndRadius = glm::vec4(pl.Position, pl.Radius);
        ld.PointLights[0].ColorAndIntensity = glm::vec4(pl.Color, pl.Intensity * 1000.0f);
        ld.PointLights[0].Params = { 1.0f, 0.0025f, 0.0f, 0.0f };
        VB_CHECK(lightBuf.Update(ld), "Parity MultiLight update failed");

        ClusterLightCuller clusterCuller;
        VB_CHECK(clusterCuller.Init() &&
                 clusterCuller.PrepareFromWorld(world, cam.GetViewMatrix(), cam.GetProjectionMatrixZO(),
                                                W, H, cam.GetNearClip(), cam.GetFarClip(), true),
                 "Parity ClusterLightCuller prepare failed");

        VisibilityBufferPass visPass;
        VB_CHECK(visPass.Init({ 2u, 256u, "VisParityPass" }), "Parity VisibilityBufferPass init failed");

        RHITexture visTex, visDepth, visHDR, recNormal, recMat, corrTex;
        RHITextureDesc visD = RHITextureDesc::RenderTarget2D(W, H, kVisBufferFormat, "ParityVis");
        visD.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        RHITextureDesc hdrD = RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA16_FLOAT, "ParityVisHDR");
        hdrD.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        RHITextureDesc recD = RHITextureDesc::StorageTexture2D(W, H, RHITextureFormat::RGBA16_FLOAT, "ParityRec");
        recD.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        RHITextureDesc corD = RHITextureDesc::StorageTexture2D(W, H, RHITextureFormat::R32_UINT, "ParityCorr");
        corD.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        VB_CHECK(visTex.Init(visD) && visDepth.Init(depDesc) && visHDR.Init(hdrD) &&
                 recNormal.Init(recD) && recMat.Init(recD) && corrTex.Init(corD),
                 "Failed creating parity VisBuffer targets");

        const VisDrawRecord drawRecs[2] = {
            { 0u, 0xFFFFFFFFu, admQ.BaseIndex, admQ.BaseVertex, hMat.Index, 0u, 1u, 1u },
            { 1u, 0xFFFFFFFFu, admF.BaseIndex, admF.BaseVertex, hMat.Index, 0u, 2u, 1u }
        };

        RHICommandBuffer cmd;
        VB_CHECK(cmd.Init() && cmd.Begin(), "Parity cmd begin failed");
        RenderGraph graph;
        VB_CHECK(clusterCuller.DeclareCullPass(graph, "ClusterCull"), "Declare cluster cull failed");
        VB_CHECK(visPass.PrepareDrawData(vp, camPos, drawRecs, &instBuf), "PrepareDrawData failed");
        VB_CHECK(visPass.DeclareRasterPass(graph, "VisRaster", visTex, visDepth, *arena.GetBuffer(), instBuf, true),
                 "DeclareRasterPass failed");

        VisResolveDispatchInputs resIn{};
        resIn.ResolveConstants.ViewProjection = vp;
        resIn.ResolveConstants.PrevViewProjection = vp;
        resIn.ResolveConstants.Projection = cam.GetProjectionMatrixZO();
        resIn.ResolveConstants.CameraPosAndHDR = glm::vec4(camPos, 0.0f);
        resIn.ResolveConstants.ViewportParams = { float(W), float(H), 1.0f / float(W), 1.0f / float(H) };
        resIn.ResolveConstants.ConfigParams = { 2u, kVisResolveFlagWriteReceiverOutputs, 0u, 1u };
        resIn.VisBuffer = &visTex;
        resIn.SceneDepth = &visDepth;
        resIn.GeometryArena = arena.GetBuffer();
        resIn.Instances = &instBuf;
        resIn.OutHDRColor = &visHDR;
        resIn.OutReceiverNormal = &recNormal;
        resIn.OutReceiverMaterial = &recMat;
        resIn.OutCorrespondenceID = &corrTex;
        resIn.SceneCBV = sceneCB.GetCBV();
        resIn.MultiLightCBV = lightBuf.GetCBV();
        resIn.ClusterHeaderSRV = clusterCuller.GetActiveHeaderSRV();
        resIn.ClusterGridSRV = clusterCuller.GetActiveGridSRV();
        resIn.ClusterIndicesSRV = clusterCuller.GetActiveIndicesSRV();
        resIn.ClusteredLightsSRV = clusterCuller.GetActiveLightsSRV();
        VB_CHECK(visPass.DeclareResolvePass(graph, "VisResolve", resIn) &&
                 clusterCuller.DeclareConsumerReads(graph, "VisResolve", true),
                 "DeclareResolvePass failed");
        VB_CHECK(graph.Compile(true), "Parity graph compile failed: " + graph.GetError());

        VB_CHECK(graph.BeginPass("ClusterCull", cmd) && clusterCuller.RecordCull(cmd), "ClusterCull failed");
        VB_CHECK(graph.BeginPass("VisRaster", cmd), "Begin VisRaster failed");
        nri::AttachmentDesc vc{};
        vc.descriptor = visTex.GetRTV(); vc.loadOp = nri::LoadOp::CLEAR; vc.storeOp = nri::StoreOp::STORE;
        vc.clearValue.color.ui = { 0u, 0u, 0u, 0u };
        nri::AttachmentDesc vd{};
        vd.descriptor = visDepth.GetDSV(); vd.loadOp = nri::LoadOp::CLEAR; vd.storeOp = nri::StoreOp::STORE;
        vd.clearValue.depthStencil.depth = 1.0f;
        nri::RenderingDesc vrd{};
        vrd.colors = &vc; vrd.colorNum = 1u; vrd.depth = vd;
        cmd.BeginRendering(vrd);
        VB_CHECK(arena.BindVertexAndIndexBuffers(cmd), "Arena bind failed");
        const VisRasterDrawItem rItems[2] = {
            { admQ.IndexCount, 1u, admQ.BaseIndex, admQ.BaseVertex, 0u, CullMode::None, false },
            { admF.IndexCount, 1u, admF.BaseIndex, admF.BaseVertex, 1u, CullMode::None, false }
        };
        VB_CHECK(visPass.RecordRasterDraws(cmd, nri::Format::D32_SFLOAT, rItems, W, H), "RecordRasterDraws failed");
        cmd.EndRendering();

        VB_CHECK(graph.BeginPass("VisResolve", cmd) && visPass.RecordResolve(cmd, resIn, bindless), "RecordResolve failed");
        graph.EndRecording();
        VB_CHECK(cmd.End() && cmd.Submit(), "Parity cmd submit failed");
        const RHICompletionToken tok = device.GetLastSubmittedToken();
        clusterCuller.StampCompletion(tok);
        visPass.StampCompletion(tok);
        VB_CHECK(device.WaitIdle(), "WaitIdle failed");

        const auto visBufPx = ReadbackRG32UInt(visTex, RHIResourceLayout::ShaderResource);
        const auto visPixels = ReadbackRGBA16F(visHDR, RHIResourceLayout::ShaderResourceStorage);
        const auto nrmPixels = ReadbackRGBA16F(recNormal, RHIResourceLayout::ShaderResourceStorage);
        const auto matPixels = ReadbackRGBA16F(recMat, RHIResourceLayout::ShaderResourceStorage);
        VB_CHECK(fwdPixels.size() == W * H && visPixels.size() == W * H &&
                 nrmPixels.size() == W * H && matPixels.size() == W * H,
                 "Parity readback size mismatch");

        uint32_t obliqueCount = 0u, nearClippedCount = 0u, finiteCount = 0u;
        float sumAbsDiff = 0.0f;
        float minLuma = 1e9f, maxLuma = -1e9f;
        for (uint32_t y = 0u; y < H; ++y) {
            for (uint32_t x = 0u; x < W; ++x) {
                const size_t i = static_cast<size_t>(y) * W + x;
                const glm::vec4& v = visPixels[i];
                const glm::vec4& f = fwdPixels[i];
                VB_CHECK(std::isfinite(v.r) && std::isfinite(v.g) && std::isfinite(v.b),
                         "VisBufferResolve produced non-finite HDR radiance");
                ++finiteCount;
                uint32_t d = 0u, pr = 0u;
                if (!DecodeVisBufferID(visBufPx[i], d, pr)) continue;
                if (d == 0u) ++obliqueCount;
                if (d == 1u) ++nearClippedCount;

                // Receiver outputs populated
                VB_CHECK(std::abs(matPixels[i].r - 0.35f) < 0.02f && std::abs(matPixels[i].g - 0.10f) < 0.02f,
                         "ReceiverMaterial mismatch on resolved pixel");
                VB_CHECK(glm::length(glm::vec3(nrmPixels[i])) > 0.9f, "ReceiverNormal degenerate");

                const float luma = 0.2126f * v.r + 0.7152f * v.g + 0.0722f * v.b;
                minLuma = std::min(minLuma, luma);
                maxLuma = std::max(maxLuma, luma);

                // Compare interior pixels (skip 1px silhouette edge where analytic MSAA/coverage may differ slightly)
                if (x > 1u && y > 1u && x + 2u < W && y + 2u < H) {
                    uint32_t dL, dR, dU, dD, pTmp;
                    if (DecodeVisBufferID(visBufPx[i - 1], dL, pTmp) &&
                        DecodeVisBufferID(visBufPx[i + 1], dR, pTmp) &&
                        DecodeVisBufferID(visBufPx[i - W], dU, pTmp) &&
                        DecodeVisBufferID(visBufPx[i + W], dD, pTmp) &&
                        dL == d && dR == d && dU == d && dD == d) {
                        const glm::vec3 absDiff = glm::abs(glm::vec3(v) - glm::vec3(f));
                        sumAbsDiff += (absDiff.r + absDiff.g + absDiff.b) / 3.0f;
                    }
                }
            }
        }
        const float meanDiff = sumAbsDiff / static_cast<float>(std::max(1u, obliqueCount + nearClippedCount));
        float fwdMin = 1e9f, fwdMax = -1e9f;
        for (size_t i = 0; i < fwdPixels.size(); ++i) {
            uint32_t dt, pt;
            if (!DecodeVisBufferID(visBufPx[i], dt, pt)) continue;
            const float fl = 0.2126f * fwdPixels[i].r + 0.7152f * fwdPixels[i].g + 0.0722f * fwdPixels[i].b;
            fwdMin = std::min(fwdMin, fl);
            fwdMax = std::max(fwdMax, fl);
        }
        std::cout << "  [VisBufferParity][" << RHITypeToString(device.GetBackend())
                  << "] obliquePx=" << obliqueCount << ", nearClippedPx=" << nearClippedCount
                  << ", visLuma=[" << minLuma << ", " << maxLuma
                  << "], fwdLuma=[" << fwdMin << ", " << fwdMax << "], meanAbsDiff=" << meanDiff << "\n";
        VB_CHECK(obliqueCount > 800u && nearClippedCount > 300u,
                 "Expected coverage of both oblique quad and near-plane clipped triangle");
        VB_CHECK(maxLuma - minLuma > 0.05f,
                 "Checkerboard texture/normal contrast lost in SampleGrad resolve");
        VB_CHECK(meanDiff < 0.03f,
                 "VisBufferResolve vs ForwardPBR meanAbsDiff exceeded threshold: " + std::to_string(meanDiff));

        visPass.Shutdown();
        clusterCuller.Shutdown();
        arena.Shutdown();
        bindless.Shutdown();
        RHIMaterial::ReleaseDefaultTextures();
        return true;
    }

    bool RunGPUTests(RHIType backend) {
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        auto& device = RHIDevice::Get();
        VB_CHECK(device.Init(devDesc), "RHIDevice::Init failed");

        bool ok = RunBindlessLifecycleGPU() &&
                  RunVisBufferEncodingAndDepthArbitrationGPU() &&
                  RunParityWithForwardPBRAndSampleGradGPU();

        const uint32_t valErrors = GetRHIValidationErrorCount();
        device.Shutdown();
        VB_CHECK(valErrors == 0u, "Expected 0 RHI validation errors, saw " + std::to_string(valErrors));
        VB_CHECK(ok, "VisibilityBuffer & Bindless GPU checks failed");
        std::cout << "PASS VisibilityBufferBindless GPU ("
                  << (backend == RHIType::Vulkan ? "vulkan" : "dx12")
                  << ") (C23-08.1, C23-08.2, C23-09.1, C23-09.2)\n";
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: AxleVisibilityBufferBindlessTests <cpu|dx12|vulkan>\n";
        return 2;
    }
    const std::string mode = argv[1];
    try {
        if (mode == "cpu") {
            return RunCPUTests() ? 0 : 1;
        }
        if (mode == "dx12") {
            return RunGPUTests(RHIType::Direct3D12) ? 0 : 1;
        }
        if (mode == "vulkan") {
            return RunGPUTests(RHIType::Vulkan) ? 0 : 1;
        }
        std::cerr << "Unknown test mode: " << mode << "\n";
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << "\n";
        return 1;
    }
}
